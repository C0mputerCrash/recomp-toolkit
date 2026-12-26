// x86 registration-chain dispatch and host checkpoints for Delphi frames.
#include "seh.h"
#include "imports.h"
#include "memory.h"
#include "mods_seam.h"
#include "profile.h"
#include "../platform/os.h"
// kernel32.cpp: a guest exception unwinding past an atomic stretch ends it.
void sched_atomic_unwind_to_esp(uint32_t esp);
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <new>
#include <cstring>
#include <vector>

namespace {
constexpr uint32_t END_CHAIN = 0xffffffffu;
constexpr uint32_t RECORD_BYTES = 0x50;
constexpr uint32_t CONTEXT_BYTES = 0x2cc;
constexpr uint32_t MAX_LINKS = 4096;

struct SehFrame {
    X86 *cpu;
    uint32_t registration;
    uint32_t establishing_eip;
    uint64_t generation;
    size_t dispatch_depth;
    uint32_t profile_depth;
    uint32_t callback_depth;
    uint32_t landing_depth;
    bool orphan;
    bool active_landing;
    bool retired;
    bool finished;
    jmp_buf env;
};

// Heap records outlive guest callbacks, including those abandoned by longjmp.
// A checkpoint remembers the dispatch depth before the exception. Its landing
// releases abandoned records only AFTER the block has finished using them.
struct SehDispatch {
    X86 *cpu;
    uint32_t storage;
    uint32_t record;
    uint32_t context;
    uint32_t callback_depth;
};

void release_dispatch(SehDispatch *d) {
    if (g_mem)
        heap_free(d->storage);
    delete d;
}

// Cached frames have no live checkpoint. Never move or copy a live jmp_buf.
bool frame_pool_enabled() {
    static const bool enabled = [] {
        const char *value = recomp_env("SEH_FRAME_POOL");
        return !value || std::strcmp(value, "0") != 0;
    }();
    return enabled;
}

struct SehState {
    static constexpr size_t pool_limit = 64;
    SehFrame *pool[pool_limit]{};
    size_t pool_size = 0;
    const size_t pool_room = frame_pool_enabled() ? pool_limit : 0;
    const uint32_t *const callback_depth = recomp_callback_depth_here();

    // The caller sets every other field; env stays uninitialised until setjmp.
    SehFrame *acquire_frame() {
        SehFrame *f = pool_size ? new (pool[--pool_size]) SehFrame : new SehFrame;
        f->orphan = f->active_landing = f->retired = f->finished = false;
        f->landing_depth = 0;
        return f;
    }
    void release_frame(SehFrame *f) {
        if (pool_size < pool_room)
            pool[pool_size++] = f;
        else
            delete f;
    }
    void clear_pool() {
        while (pool_size)
            delete pool[--pool_size];
    }
    // The removed frame is almost always the newest one.
    void drop_frame(size_t i) {
        SehFrame *f = frames[i];
        if (i + 1 == frames.size())
            frames.pop_back();
        else
            frames.erase(frames.begin() + i);
        release_frame(f);
    }

    uint64_t generation = 0;
    std::vector<SehFrame *> frames;
    std::vector<SehDispatch *> dispatches;
    uint32_t g_seh_pending_target = 0;
    X86 *pending_cpu = nullptr;
    SehFrame *landing = nullptr;
    struct Diagnostic {
        bool failed = false;
        uint32_t eip = 0, esp = 0, head = 0;
        char phase[32] = {}, detail[512] = {};
    };
    std::map<X86 *, Diagnostic> diagnostics;
    ~SehState();
};
// SehState needs a guarded thread_local, which costs a check on every access.
thread_local SehState *tls_pointer = nullptr;
// Threads with a pending unwind target. Computed jumps test it first.
std::atomic<uint32_t> pending_threads{0};

void set_pending(SehState &state, uint32_t target, X86 *c) {
    if (!state.g_seh_pending_target != !target)
        pending_threads.fetch_add(target ? 1u : ~0u, std::memory_order_relaxed);
    state.g_seh_pending_target = target;
    state.pending_cpu = target ? c : nullptr;
}

SehState::~SehState() {
    set_pending(*this, 0, nullptr);
    tls_pointer = nullptr;
    clear_pool();
    for (SehFrame *f : frames)
        delete f;
    for (SehDispatch *d : dispatches)
        release_dispatch(d);
}
thread_local SehState tls_storage;

[[gnu::noinline]] SehState &first_seh_state() {
    tls_pointer = &tls_storage;
    return *tls_pointer;
}
[[gnu::always_inline]] inline SehState &seh_state() {
    SehState *state = tls_pointer;
    return RECOMP_UNLIKELY(!state) ? first_seh_state() : *state;
}
#ifdef POPM_TESTING
thread_local RecompSehUnhandledHook unhandled_hook = nullptr;
#endif

// Verbose traces retain guest addresses only; they distinguish an omitted
// establishment from a checkpoint retired while its registration remains live.
void trace_frames(X86 *c, const char *phase) {
    SehState &state = seh_state();
    LOGV("SEH %s: pending=%08x EIP=%08x ESP=%08x live=%zu", phase, state.g_seh_pending_target,
         c->eip, c->r[R_ESP], state.frames.size());
    if (log_level() < 2)
        return;
    for (const SehFrame *f : state.frames)
        if (f->cpu == c)
            LOGV("SEH live: registration=%08x established=%08x", f->registration,
                 f->establishing_eip);
}

// abort() drops what stdio still holds, and a stderr redirected to a file is
// buffered on glibc: the one line that says why would be lost with it.
[[noreturn]] void fatal_abort() {
    fflush(stdout);
    fflush(stderr);
    abort();
}

[[noreturn, gnu::cold]] void invalid_chain(X86 *c, uint32_t reg, uint32_t target, const char *why) {
    LOGW("SEH: %s (registration=%08x target=%08x FS=%08x ESP=%08x)", why, reg, target, c->fs_base,
         c->r[R_ESP]);
    fatal_abort();
}

// Bounds come from this guest thread's TEB, so heap-backed worker stacks are
// checked as strictly as the main stack. Validate before any registration read.
[[gnu::always_inline]] inline uint32_t chain_head(X86 *c) {
    if (!c->fs_base || !gm_valid(c->fs_base, 12))
        invalid_chain(c, 0, 0, "invalid TEB");
    return rd32(c->fs_base);
}

// Only after chain_head, which checks the TEB.
[[gnu::always_inline]] inline void check_registration(X86 *c, uint32_t reg, uint32_t target) {
    uint32_t lo = rd32(c->fs_base + 8), hi = rd32(c->fs_base + 4);
    if (lo >= hi || !gm_valid(lo, hi - lo) || hi - lo < 8 || reg < lo || reg > hi - 8 || (reg & 3))
        invalid_chain(c, reg, target, "registration outside guest stack");
}

void validate_registration(X86 *c, uint32_t reg, uint32_t target) {
    chain_head(c);
    check_registration(c, reg, target);
}

// Trivial automatic storage only: a handler can leave this walk by longjmp.
struct ChainWalk {
    uint32_t visited[MAX_LINKS];
    uint32_t count = 0;
    void visit(X86 *c, uint32_t reg, uint32_t target) {
        validate_registration(c, reg, target);
        if (count == MAX_LINKS)
            invalid_chain(c, reg, target, "chain exceeds 4096 links");
        for (uint32_t i = 0; i < count; ++i)
            if (visited[i] == reg)
                invalid_chain(c, reg, target, "cyclic chain");
        visited[count++] = reg;
    }
};

// Windows' x86 integer/control CONTEXT fields, always guest arena offsets.
// `eip` is the instruction the context resumes at: the faulting instruction
// for a CPU fault, or the caller's return address for RaiseException.
void fill_context(X86 *c, uint32_t context, uint32_t eip) {
    wr32(context, 0x10003); // CONTEXT_i386 | CONTROL | INTEGER
    recomp_context_fill(c, context, eip);
}

SehDispatch *new_dispatch(X86 *c, uint32_t supplied_record = 0, uint32_t fault_eip = 0) {
    SehState &state = seh_state();
    if (supplied_record && !gm_valid(supplied_record, RECORD_BYTES))
        invalid_chain(c, 0, supplied_record, "invalid exception record");
    uint32_t storage = heap_alloc(RECORD_BYTES + CONTEXT_BYTES, true);
    if (!storage)
        invalid_chain(c, 0, 0, "cannot allocate exception records");
    SehDispatch *d = new SehDispatch{c, storage, supplied_record ? supplied_record : storage,
                                     storage + RECORD_BYTES, recomp_callback_depth()};
    state.dispatches.push_back(d);
    fill_context(c, d->context, fault_eip ? fault_eip : rd32(c->r[R_ESP]));
    return d;
}

void finish_dispatch(SehDispatch *d) {
    SehState &state = seh_state();
    if (state.dispatches.empty() || state.dispatches.back() != d)
        invalid_chain(d->cpu, 0, d->record, "dispatch ownership mismatch");
    state.dispatches.pop_back();
    release_dispatch(d);
}

uint32_t call_handler(X86 *c, uint32_t reg, SehDispatch *d);

int raise_dispatch(X86 *c, uint32_t code, uint32_t flags, uint32_t nargs, uint32_t args,
                   uint32_t exception_address) {
    recomp_seh_validate_chain(c, "raise", "");
    X86 saved = *c;
    if (nargs > 15)
        nargs = 15;
    if (nargs && (!args || !gm_valid(args, nargs * 4)))
        invalid_chain(c, 0, args, "invalid exception information");
    SehDispatch *d = new_dispatch(c, 0, exception_address);
    wr32(d->record, code);
    wr32(d->record + 4, flags);
    wr32(d->record + 12, exception_address);
    wr32(d->record + 16, nargs);
    for (uint32_t i = 0; i < nargs; ++i)
        wr32(d->record + 20 + i * 4, rd32(args + i * 4));
    ChainWalk walk;
    for (uint32_t reg = chain_head(c); reg != END_CHAIN;) {
        walk.visit(c, reg, 0);
        uint32_t next = rd32(reg);
        call_handler(c, reg, d);
        reg = next;
    }
    *c = saved; // retain the original raise's registers for the existing diagnostics
    int intercepted = 0;
#ifdef POPM_TESTING
    if (unhandled_hook) {
        unhandled_hook(c, d->record, d->context);
        intercepted = 1;
    }
#endif
    if (!intercepted)
        LOGW("SEH: unhandled exception record=%08x context=%08x code=%08x flags=%08x", d->record,
             d->context, code, flags);
    finish_dispatch(d);
    return intercepted;
}

uint32_t call_handler(X86 *c, uint32_t reg, SehDispatch *d) {
    uint32_t handler = rd32(reg + 4);
    if (!handler || !gm_valid(handler, 1))
        invalid_chain(c, reg, handler, "invalid handler");
    LOGV("SEH handler: registration=%08x handler=%08x flags=%08x", reg, handler,
         rd32(d->record + 4));
    uint32_t args[] = {d->record, reg, d->context, 0};
    uint32_t disposition = guest_call(c, handler, args, 4);
    if (disposition == 0) {
        LOGW("ExceptionContinueExecution requested; not supported (record=%08x code=%08x "
             "registration=%08x handler=%08x)",
             d->record, rd32(d->record), reg, handler);
        fatal_abort();
    }
    if (disposition != 1) {
        LOGW("SEH: unsupported disposition %u (record=%08x registration=%08x handler=%08x)",
             disposition, d->record, reg, handler);
        fatal_abort();
    }
    return disposition;
}
} // namespace

extern "C" {

// Windows x86 CONTEXT register offsets. Writes the control, integer and
// segment sets; the caller owns ContextFlags and the floating-point/debug
// areas, matching CONTEXT_FULL's coverage.
void recomp_context_fill(X86 *src, uint32_t context, uint32_t eip) {
    wr32(context + 0x90, 0x3b); // FS (TEB)
    wr32(context + 0x94, 0x23); // ES
    wr32(context + 0x98, 0x23); // DS
    const int regs[] = {R_EDI, R_ESI, R_EBX, R_EDX, R_ECX, R_EAX, R_EBP};
    for (uint32_t i = 0; i < 7; ++i)
        wr32(context + 0x9c + i * 4, src->r[regs[i]]);
    wr32(context + 0xb8, eip);
    wr32(context + 0xbc, 0x1b); // CS
    wr32(context + 0xc0, x86_get_eflags(src));
    wr32(context + 0xc4, src->r[R_ESP]);
    wr32(context + 0xc8, 0x23); // SS
}

// Inspection only: do not repair or dereference an invalid link. Retain the
// last valid boundary so one message bounds the first corrupting guest code.
void recomp_seh_validate_chain_body(X86 *c, const char *phase, const char *detail) {
    SehState &state = seh_state();
    auto &last = state.diagnostics[c];
    if (last.failed)
        return;
    uint32_t head = 0, reg = 0, previous = 0, lo = 0, hi = 0;
    const char *why = nullptr;
    if (!c->fs_base || !gm_valid(c->fs_base, 12)) {
        why = "invalid TEB";
    } else {
        head = reg = rd32(c->fs_base);
        lo = rd32(c->fs_base + 8);
        hi = rd32(c->fs_base + 4);
        if (lo >= hi || !gm_valid(lo, hi - lo) || hi - lo < 8)
            why = "invalid stack bounds";
        for (uint32_t count = 0; !why && reg != END_CHAIN; ++count) {
            if (count == 64)
                why = "more than 64 links";
            else if (reg < lo || reg > hi - 8 || (reg & 3))
                why = "link outside guest stack";
            else if (previous && reg <= previous)
                why = "link does not ascend";
            if (!why) {
                previous = reg;
                reg = rd32(reg);
            }
        }
    }
    if (why) {
        last.failed = true;
        LOGV("SEH chain violation: %s at %s %s EIP=%08x ESP=%08x head=%08x "
             "previous=%08x link=%08x stack=%08x..%08x; last valid: %s %s "
             "EIP=%08x ESP=%08x head=%08x",
             why, phase, detail, c->eip, c->r[R_ESP], head, previous, reg, lo, hi, last.phase,
             last.detail, last.eip, last.esp, last.head);
        return;
    }
    last.eip = c->eip;
    last.esp = c->r[R_ESP];
    last.head = head;
    snprintf(last.phase, sizeof last.phase, "%s", phase);
    snprintf(last.detail, sizeof last.detail, "%s", detail);
}

[[gnu::noinline]] static void discard_stale_frames(SehState &state, X86 *c, uint32_t reg) {
    // A new registration at REG is the live chain head at the current stack
    // top: no older record of this thread at or below REG can still be live.
    // Such records are left behind when a split function's epilogue restored
    // FS:[0] without a matching leave, and each one would slow every leave.
    // Ordinary records of one CPU therefore descend towards the newest, so the
    // first one above REG ends the search.
    for (size_t i = state.frames.size(); i-- > 0;) {
        SehFrame *old = state.frames[i];
        if (old->cpu != c || old->active_landing || old->retired)
            continue;
        if (old->registration > reg)
            break;
        state.drop_frame(i);
    }
}

jmp_buf *recomp_seh_frame_enter(X86 *c) {
    SehState &state = seh_state();
    recomp_seh_validate_chain(c, "enter", "");
    const uint32_t reg = chain_head(c);
    check_registration(c, reg, 0);
    if (!state.frames.empty()) {
        const SehFrame *last = state.frames.back();
        if (RECOMP_UNLIKELY(last->cpu != c || last->active_landing || last->retired ||
                            last->registration <= reg))
            discard_stale_frames(state, c, reg);
    }
    SehFrame *f = state.acquire_frame();
    f->cpu = c;
    // Some helpers fill caller-reserved words above their own saved registers.
    // The published chain head identifies the record, independently of ESP.
    f->registration = reg;
    f->generation = ++state.generation;
    f->establishing_eip = c->eip;
    f->profile_depth = recomp_profile_enabled ? recomp_profile_depth() : 0;
    f->dispatch_depth = state.dispatches.size();
    f->callback_depth = *state.callback_depth;
    state.frames.push_back(f); // individually allocated: growing the vector cannot move env
    LOGV("SEH enter: registration=%08x established=%08x ESP=%08x handler=%08x", f->registration,
         f->establishing_eip, c->r[R_ESP], rd32(f->registration + 4));
    return &f->env;
}

uint64_t recomp_seh_frame_mark(X86 *) {
    SehState &state = seh_state();
    return state.generation;
}

void recomp_seh_frame_orphan(X86 *c, uint64_t mark) {
    SehState &state = seh_state();
    for (SehFrame *f : state.frames)
        if (f->cpu == c && f->generation > mark && !f->retired &&
            f->callback_depth == *state.callback_depth && f->registration >= c->r[R_ESP]) {
            f->orphan = true;
            LOGV("SEH orphan: registration=%08x established=%08x EIP=%08x ESP=%08x",
                 f->registration, f->establishing_eip, c->eip, c->r[R_ESP]);
        }
}

jmp_buf *recomp_seh_frame_adopt(X86 *c) {
    SehState &state = seh_state();
    for (size_t i = state.frames.size(); i-- > 0;) {
        SehFrame *f = state.frames[i];
        if (f->cpu != c || !f->orphan || f->callback_depth != recomp_callback_depth())
            continue;
        if (f->registration < c->r[R_ESP] || chain_head(c) != f->registration)
            return nullptr;
        f->orphan = false;
        f->profile_depth = recomp_profile_depth();
        f->dispatch_depth = state.dispatches.size();
        LOGV("SEH adopt: registration=%08x established=%08x EIP=%08x ESP=%08x", f->registration,
             f->establishing_eip, c->eip, c->r[R_ESP]);
        return &f->env;
    }
    return nullptr;
}

[[gnu::noinline]] static void leave_slow(SehState &state, X86 *c, uint32_t limit, uint32_t depth) {
    bool removed = false;
    for (size_t i = state.frames.size(); i-- > 0;) {
        SehFrame *f = state.frames[i];
        if (f->cpu != c)
            continue;
        if (f->registration >= limit && !f->active_landing && !f->retired)
            break; // see enter: older ordinary records lie higher still
        if (f->registration < limit && (f->callback_depth == depth || f->active_landing)) {
            LOGV("SEH leave: registration=%08x established=%08x EIP=%08x ESP=%08x", f->registration,
                 f->establishing_eip, c->eip, c->r[R_ESP]);
            if (f->active_landing)
                f->retired = true; // intercept still needs this stable environment
            else
                state.drop_frame(i);
            removed = true;
        }
    }
    if (!removed)
        LOGV("SEH leave: no retired frame at ESP=%08x", c->r[R_ESP]);
}

void recomp_seh_frame_leave(X86 *c) {
    SehState &state = seh_state();
    recomp_seh_validate_chain(c, "leave", "");
    // FS:[0] has already been restored by the guest epilogue. It may do
    // this before popping local storage, while ESP is still below the removed
    // record. In the ascending x86 chain, records below the restored head
    // are unlinked even when the stack has not yet passed them.
    const uint32_t head = chain_head(c), esp = c->r[R_ESP];
    const uint32_t limit = head > esp ? head : esp;
    const uint32_t depth = *state.callback_depth;
    // For ordinary returns the live suffix is contiguous. Stop at precisely
    // the same boundary as leave_slow. Keep verbose logging, callback crossings,
    // landings and all deallocation in the general path.
    if (log_level() < 2) {
        while (!state.frames.empty()) {
            SehFrame *f = state.frames.back();
            if (RECOMP_UNLIKELY(f->cpu != c || f->active_landing || f->retired))
                break;
            if (f->registration >= limit)
                return;
            if (RECOMP_UNLIKELY(f->callback_depth != depth || state.pool_size == state.pool_room))
                break;
            state.frames.pop_back();
            state.pool[state.pool_size++] = f;
        }
        if (state.frames.empty())
            return;
    }
    leave_slow(state, c, limit, depth);
}

uint32_t recomp_seh_pending_target(void) {
    if (!RECOMP_UNLIKELY(pending_threads.load(std::memory_order_relaxed)))
        return 0;
    return seh_state().g_seh_pending_target;
}

// Called only for computed jumps, before even an existing dispatch-table hit.
// The dispatcher keeps its own ESP; the pending registration identifies env.
void recomp_seh_intercept(X86 *c, uint32_t target) {
    SehState &state = seh_state();
    recomp_seh_validate_chain(c, "intercept", "");
    trace_frames(c, "intercept");
    uint32_t reg = state.g_seh_pending_target;
    SehFrame *landing = nullptr;
    for (size_t i = state.frames.size(); i-- > 0;)
        if (state.frames[i]->cpu == c && state.frames[i]->registration == reg) {
            landing = state.frames[i];
            break;
        }
    if (!landing || landing->orphan || state.pending_cpu != c)
        invalid_chain(c, reg, target, "unwind target has no live checkpoint");
    set_pending(state, 0, nullptr);
    landing->active_landing = true;
    landing->landing_depth = recomp_callback_depth();
    c->eip = target;
    // Windows runs the block on the dispatcher's live stack. It may return
    // a disposition to that dispatcher via a callback sentinel, or raise
    // again while both dispatch walks are still live. Only a normal return
    // here has completed the establishing function's guest RET.
    recomp_call(c, target);
    landing->finished = true;
    bool above = true;
    for (size_t i = state.frames.size(); i-- > 0;) {
        SehFrame *f = state.frames[i];
        if (f == landing)
            above = false;
        if (f->cpu == c && above) {
            state.frames.erase(state.frames.begin() + i);
            state.release_frame(f);
        }
    }
    mods_hooks_unwind_to_esp(reg);
    sched_atomic_unwind_to_esp(reg);
    recomp_profile_truncate(landing->profile_depth);
    recomp_callback_truncate(landing->callback_depth);
    state.landing = landing;
    RECOMP_LONGJMP(landing->env, 1);
}

void recomp_seh_land(X86 *c) {
    SehState &state = seh_state();
    trace_frames(c, "landing");
    SehFrame *landing = state.landing;
    if (!landing || landing->cpu != c || !landing->finished)
        invalid_chain(c, 0, c->eip, "landing without a checkpoint");
    size_t depth = landing->dispatch_depth;
    state.landing = nullptr;
    // The block already completed on the dispatcher's stack. The generated
    // checkpoint returns to the establishing function's host caller once.
    for (size_t i = state.frames.size(); i-- > 0;)
        if (state.frames[i] == landing) {
            state.frames.erase(state.frames.begin() + i);
            state.release_frame(landing);
            break;
        }
    while (state.dispatches.size() > depth) {
        SehDispatch *d = state.dispatches.back();
        state.dispatches.pop_back();
        release_dispatch(d);
    }
}

void recomp_seh_callback_leave(X86 *c, uint32_t depth) {
    SehState &state = seh_state();
    for (size_t i = state.frames.size(); i-- > 0;) {
        SehFrame *f = state.frames[i];
        if (f->cpu != c)
            continue;
        if (f->active_landing && f->landing_depth >= depth)
            f->active_landing = false;
        if (f->callback_depth >= depth || (f->retired && !f->active_landing)) {
            state.frames.erase(state.frames.begin() + i);
            state.release_frame(f);
        }
    }
    for (size_t i = state.dispatches.size(); i-- > 0;)
        if (state.dispatches[i]->cpu == c && state.dispatches[i]->callback_depth >= depth) {
            release_dispatch(state.dispatches[i]);
            state.dispatches.erase(state.dispatches.begin() + i);
        }
}

void recomp_seh_reset(X86 *c) {
    SehState &state = seh_state();
    if (c)
        state.diagnostics.erase(c);
    else
        state.diagnostics.clear();
    recomp_callback_reset(c);
    for (size_t i = state.frames.size(); i-- > 0;)
        if (!c || state.frames[i]->cpu == c) {
            if (state.landing == state.frames[i])
                state.landing = nullptr;
            SehFrame *f = state.frames[i];
            state.frames.erase(state.frames.begin() + i);
            state.release_frame(f);
        }
    for (size_t i = state.dispatches.size(); i-- > 0;)
        if (!c || state.dispatches[i]->cpu == c) {
            release_dispatch(state.dispatches[i]);
            state.dispatches.erase(state.dispatches.begin() + i);
        }
    if (!c)
        state.clear_pool();
    if (!c || state.pending_cpu == c)
        set_pending(state, 0, nullptr);
}

int recomp_seh_raise(X86 *c, uint32_t code, uint32_t flags, uint32_t nargs, uint32_t args) {
    return raise_dispatch(c, code, flags, nargs, args, rd32(c->r[R_ESP]));
}

int recomp_seh_raise_fault(X86 *c, uint32_t code, uint32_t fault_eip) {
    return raise_dispatch(c, code, 0, 0, 0, fault_eip);
}

// Delphi passes its own next instruction as TargetIp. Returning through the
// import shim performs that transfer; only its later computed JMP abandons
// the dispatcher and lands on the saved host checkpoint.
void recomp_seh_unwind(X86 *c, uint32_t target, uint32_t target_ip, uint32_t record,
                       uint32_t retval) {
    SehState &state = seh_state();
    recomp_seh_validate_chain(c, "unwind", "");
    trace_frames(c, "unwind begin");
    SehDispatch *d = new_dispatch(c, record);
    if (!record) {
        wr32(d->record, 0xc0000027u); // STATUS_UNWIND
        wr32(d->record + 12, rd32(c->r[R_ESP]));
    }
    wr32(d->record + 4, rd32(d->record + 4) | 2u);
    ChainWalk walk;
    uint32_t reg = chain_head(c);
    uint32_t end = target ? target : END_CHAIN;
    while (reg != end) {
        if (reg == END_CHAIN)
            invalid_chain(c, reg, target, "unwind target is absent from chain");
        walk.visit(c, reg, target);
        uint32_t next = rd32(reg);
        call_handler(c, reg, d);
        wr32(c->fs_base, next);
        reg = next;
    }
    if (target)
        validate_registration(c, target, target);
    wr32(c->fs_base, end);
    set_pending(state, target, c);
    c->r[R_EAX] = retval;
    LOGV("RtlUnwind: registration=%08x target_ip=%08x retval=%08x", target, target_ip, retval);
    trace_frames(c, "unwind ready");
    finish_dispatch(d);
}

#ifdef POPM_TESTING
uint32_t recomp_seh_test_pool_count(void) {
    return static_cast<uint32_t>(seh_state().pool_size);
}
void recomp_seh_test_unhandled_hook(RecompSehUnhandledHook hook) {
    unhandled_hook = hook;
}
uint32_t recomp_seh_test_frame_count(X86 *c) {
    SehState &state = seh_state();
    uint32_t n = 0;
    for (SehFrame *f : state.frames)
        if (f->cpu == c)
            ++n;
    return n;
}
#endif
} // extern "C"
