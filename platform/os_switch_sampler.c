#include "os_switch_sampler.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#define MAX_THREADS 48
#define MAX_DEPTH 48
#define BUFFER_BYTES (256 * 1024)
#define FLUSH_MS 2000
#define MAX_FILE_BYTES (96u * 1024 * 1024)

// __start__ is an absolute symbol, which a position independent link leaves at 0.
extern const char _start[];
extern const char __rodata_start[];

typedef struct {
    Thread *thread;
    uint32_t id;
    uint32_t repeat;
    uint64_t pc, sp, lr;
} Slot;

typedef struct {
    uint32_t ms;
    uint16_t thread;
    uint16_t depth;
    uint32_t repeat;
} Record;

static Mutex slots_mutex;
static Slot slots[MAX_THREADS];
static uint32_t next_id;
static Thread worker;
static bool running;
static atomic_bool stopping;
static FILE *output;
static uint32_t period;
static uint8_t buffer[BUFFER_BYTES];
static size_t used;
static size_t written;

void os_switch_sampler_enter(void) {
    Thread *self = threadGetSelf();
    mutexLock(&slots_mutex);
    for (size_t i = 0; self && i < MAX_THREADS; ++i) {
        if (!slots[i].thread) {
            slots[i] = (Slot){.thread = self, .id = next_id++};
            break;
        }
    }
    mutexUnlock(&slots_mutex);
}

void os_switch_sampler_leave(void) {
    Thread *self = threadGetSelf();
    mutexLock(&slots_mutex);
    for (size_t i = 0; self && i < MAX_THREADS; ++i) {
        if (slots[i].thread == self)
            slots[i].thread = NULL;
    }
    mutexUnlock(&slots_mutex);
}

static uint32_t text_offset(uint64_t address) {
    const uint64_t base = (uint64_t)_start;
    return address >= base && address < (uint64_t)__rodata_start ? (uint32_t)(address - base)
                                                                 : UINT32_MAX;
}

static void append(const Slot *slot, uint32_t ms, const uint32_t *stack, uint32_t depth) {
    const Record record = {ms, (uint16_t)slot->id, (uint16_t)depth, slot->repeat};
    if (used + sizeof record + depth * sizeof *stack > sizeof buffer)
        return;
    memcpy(buffer + used, &record, sizeof record);
    used += sizeof record;
    memcpy(buffer + used, stack, depth * sizeof *stack);
    used += depth * sizeof *stack;
}

// Thread id 0xffff carries a failed kernel result in `repeat`.
static void failed(Result rc, uint32_t ms) {
    static uint32_t reported;
    if (reported < 8) {
        ++reported;
        append(&(Slot){.id = 0xffff, .repeat = rc}, ms, NULL, 0);
    }
}

static void sample(Slot *slot, uint32_t ms) {
    static ThreadContext context;
    uint32_t stack[MAX_DEPTH];
    uint32_t depth = 0;
    Thread *thread = slot->thread;
    // The paused thread can own any lock, so nothing here may call into libc.
    Result rc = threadPause(thread);
    if (R_FAILED(rc)) {
        failed(rc, ms);
        return;
    }
    bool repeated = false;
    rc = threadDumpContext(&context, thread);
    const bool valid = R_SUCCEEDED(rc);
    if (valid) {
        repeated = slot->pc == context.pc.x && slot->sp == context.sp && slot->lr == context.lr;
        if (!repeated) {
            const uint64_t low = (uint64_t)thread->stack_mirror;
            const uint64_t high = low + thread->stack_sz;
            stack[depth++] = text_offset(context.pc.x);
            stack[depth++] = text_offset(context.lr);
            uint64_t frame = context.fp;
            while (depth < MAX_DEPTH && frame >= low && frame + 16 <= high && !(frame & 7)) {
                const uint64_t *link = (const uint64_t *)frame;
                stack[depth++] = text_offset(link[1]);
                if (link[0] <= frame)
                    break;
                frame = link[0];
            }
        }
    }
    threadResume(thread);
    if (!valid) {
        failed(rc, ms);
        return;
    }
    if (repeated) {
        ++slot->repeat;
        return;
    }
    append(slot, ms, stack, depth);
    slot->repeat = 0;
    slot->pc = context.pc.x;
    slot->sp = context.sp;
    slot->lr = context.lr;
}

static void flush(uint32_t ms) {
    mutexLock(&slots_mutex);
    for (size_t i = 0; i < MAX_THREADS; ++i) {
        if (slots[i].thread && slots[i].repeat) {
            append(&slots[i], ms, NULL, 0);
            slots[i].repeat = 0;
        }
    }
    mutexUnlock(&slots_mutex);
    if (used && written < MAX_FILE_BYTES) {
        written += fwrite(buffer, 1, used, output);
        fflush(output);
    }
    used = 0;
}

static void sampler_main(void *arg) {
    (void)arg;
    const uint64_t start = armGetSystemTick();
    uint64_t next = 0;
    uint32_t flushed = 0;
    while (!atomic_load_explicit(&stopping, memory_order_acquire)) {
        const uint64_t now = armTicksToNs(armGetSystemTick() - start);
        const uint32_t ms = (uint32_t)(now / 1000000);
        mutexLock(&slots_mutex);
        for (size_t i = 0; i < MAX_THREADS; ++i) {
            if (slots[i].thread)
                sample(&slots[i], ms);
        }
        mutexUnlock(&slots_mutex);
        if (ms - flushed >= FLUSH_MS || used > sizeof buffer / 2) {
            flush(ms);
            flushed = ms;
        }
        next += (uint64_t)period * 1000000;
        const uint64_t done = armTicksToNs(armGetSystemTick() - start);
        if (next <= done)
            next = done + 1000000;
        svcSleepThread((s64)(next - done));
    }
    flush((uint32_t)(armTicksToNs(armGetSystemTick() - start) / 1000000));
}

bool os_switch_sampler_start(const char *path, uint32_t period_ms) {
    if (running || !(output = fopen(path, "wb")))
        return false;
    period = period_ms ? period_ms : 10;
    const uint32_t header[4] = {0x504d5352u, 1, period, (uint32_t)(__rodata_start - _start)};
    written = fwrite(header, 1, sizeof header, output);
    atomic_store(&stopping, false);
    // The busiest threads keep to the first three cores.
    Result rc = threadCreate(&worker, sampler_main, NULL, NULL, 0x8000, 0x2c, 3);
    if (R_FAILED(rc))
        rc = threadCreate(&worker, sampler_main, NULL, NULL, 0x8000, 0x2c, 2);
    if (R_FAILED(rc))
        rc = threadCreate(&worker, sampler_main, NULL, NULL, 0x8000, 0x2c, -2);
    if (R_SUCCEEDED(rc) && R_FAILED(rc = threadStart(&worker)))
        threadClose(&worker);
    running = R_SUCCEEDED(rc);
    if (!running) {
        fclose(output);
        output = NULL;
    }
    return running;
}

void os_switch_sampler_stop(void) {
    if (!running)
        return;
    atomic_store_explicit(&stopping, true, memory_order_release);
    threadWaitForExit(&worker);
    threadClose(&worker);
    fclose(output);
    output = NULL;
    running = false;
}
