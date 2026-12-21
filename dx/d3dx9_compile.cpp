#include "com.h"
#include "../platform/os.h"
#include "../runtime/guest.h"
#include "../runtime/memory.h"
#include "d3dx9effect_shim.h"
#include "d3dx9shader_shim.h"
#include "d3dx9_effect_cache.h"
#include "d3dx9_effect_disk_cache.h"
#include "d3dx9_effect_failure_capture.h"
#include "d3dx9_fxo_source_capture.h"
#include "d3dx9_effect_recovery.h"
#include "d3dx9_hlsl_preproc.h"
#if !defined(RECOMP_NULL_HOST) && !defined(RECOMP_NO_VKD3D)
#include <vkd3d_shader.h>
#endif
#include <atomic>
#include <cctype>
#include <cstring>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

uint32_t d3dx_make_buffer(const void *data, uint32_t size) {
    uint32_t guest_data = heap_alloc(size ? size : 1, true, 16);
    if (!guest_data)
        return 0;
    if (size)
        std::memcpy(gm_ptr(guest_data), data, size);
    ComObj *object = com_new(K_D3DXCONSTANTTABLE);
    if (!object) {
        heap_free(guest_data);
        return 0;
    }
    object->d3dx_ctab_buffer = guest_data;
    object->d3dx_ctab_size = size;
    uint32_t view = com_view(object, IF_D3DXBUFFER);
    if (!view)
        com_release(object);
    return view;
}

#if defined(RECOMP_NULL_HOST)
void X_D3DXCompileShader(X86 *c) {
    LOGW("D3DXCompileShader: unavailable on the null host");
    com_ret(c, 0x80004001);
}
void X_D3DXCreateEffectCompiler(X86 *c) {
    imports_unsupported(c);
}
void EfxCompiler_CompileEffect(X86 *c) {
    imports_unsupported(c);
}
#else
struct D3dxEffectCompilerHost {
    std::string source;
    std::string portable_source;
    uint32_t flags = 0;
    uint64_t source_id = 0;
    bool source_id_known = false;
};

namespace {
constexpr uint32_t kEFail = 0x80004005;
constexpr uint32_t kEInvalidArg = 0x80070057;
constexpr uint32_t kEOutOfMemory = 0x8007000e;
constexpr uint32_t kEPointer = 0x80004003;
constexpr uint32_t kSkipValidation = 0x2;
constexpr uint32_t kPackMatrixRowMajor = 0x8;
constexpr uint32_t kPackMatrixColumnMajor = 0x10;
constexpr uint32_t kPartialPrecision = 0x20;
constexpr uint32_t kD3dxCompileFlags =
    kSkipValidation | kPackMatrixRowMajor | kPackMatrixColumnMajor | kPartialPrecision;

bool trace_shader_sources() {
    static const bool enabled = [] {
        const char *value = recomp_env("D3DX_TRACE_SOURCE");
        return value && std::strcmp(value, "1") == 0;
    }();
    return enabled;
}

// Diagnostic identity only, not a cache key or a proof of equality.
uint64_t source_fingerprint(const void *data, size_t size) {
    auto bytes = static_cast<const uint8_t *>(data);
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

EffectFailureCapture &effect_failure_capture() {
    static EffectFailureCapture capture(recomp_env("D3DX_FAILURE_DIR"));
    return capture;
}

FxoSourceCapture &fxo_source_capture() {
    static FxoSourceCapture capture(recomp_env("D3DX_FXO_SOURCE_DIR"));
    return capture;
}

void record_effect_failure(X86 *c, const D3dxEffectCompilerHost &fx, const char *backend,
                           const char *stage, uint32_t flags, uint32_t result) {
    const uint64_t id = source_fingerprint(fx.source.data(), fx.source.size());
    const uint32_t sp = c->r[R_ESP];
    const uint32_t caller = gm_valid(sp, 4) ? rd32(sp) : 0;
    std::fprintf(stderr,
                 "[d3dx-effect-failure] backend=%s stage=%s hr=%08x flags=%08x caller=%08x "
                 "raw_known=%u raw=%016llx preprocessed=%016llx bytes=%zu\n",
                 backend, stage, result, flags, caller, unsigned(fx.source_id_known),
                 (unsigned long long)fx.source_id, (unsigned long long)id, fx.source.size());
    auto &capture = effect_failure_capture();
    if (capture.enabled()) {
        auto path = capture.save(id, fx.source);
        if (path)
            std::fprintf(stderr, "[d3dx-effect-failure] captured preprocessed=%016llx path=%s\n",
                         (unsigned long long)id, path->c_str());
        else
            std::fprintf(stderr, "[d3dx-effect-failure] capture-skipped preprocessed=%016llx\n",
                         (unsigned long long)id);
    }
}

bool guest_string(uint32_t address, size_t limit, std::string &value) {
    if (!address)
        return false;
    value.clear();
    for (size_t i = 0; i < limit; ++i) {
        uint64_t current = uint64_t(address) + i;
        if (current >= GUEST_SIZE)
            return false;
        char c = char(rd8(uint32_t(current)));
        if (!c)
            return true;
        value.push_back(c);
    }
    return false;
}

void error_buffer(uint32_t output, const char *message) {
    if (!output || !gm_valid(output, 4) || !message)
        return;
    size_t length = std::strlen(message);
    if (length >= std::numeric_limits<uint32_t>::max())
        return;
    uint32_t size = uint32_t(length + 1);
    uint32_t view = d3dx_make_buffer(message, size);
    if (view)
        wr32(output, view);
}

void fail(X86 *c, uint32_t result, uint32_t errors, const char *message) {
    error_buffer(errors, message);
    com_ret(c, result);
}

struct MacroDefinition {
    std::string name;
    std::string definition;
};

bool read_macros(uint32_t address, std::vector<MacroDefinition> &definitions) {
    if (!address)
        return true;
    for (unsigned i = 0; i < 4096 && gm_valid(address, 8); ++i, address += 8) {
        uint32_t name = rd32(address);
        if (!name)
            return true;
        auto &macro = definitions.emplace_back();
        if (!guest_string(name, 65536, macro.name) ||
            !guest_string(rd32(address + 4), 65536, macro.definition))
            return false;
    }
    return false;
}

struct EffectIncludes {
    X86 *cpu;
    uint32_t object;
    uint32_t source;
    uint32_t open;
    uint32_t close;
    uint64_t source_id = 0;
    unsigned trace_count = 0;
    uint64_t trace_id = 0;
    uint32_t caller = 0;
    uint32_t source_size = 0;
    unsigned open_sequence = 0;
    unsigned failed_opens = 0;
    const char *last_open_failure = nullptr;
};

// Use one call ID for the entire preprocessing invocation. A source hash
// alone is not unique: the same effect can be compiled repeatedly or by
// different guest threads and include-handler instances.
void initialize_include_trace(EffectIncludes &include, uint32_t size) {
    include.source_size = size;
    const uint32_t sp = include.cpu->r[R_ESP];
    include.caller = gm_valid(sp, 4) ? rd32(sp) : 0;
    if (trace_shader_sources()) {
        static std::atomic<uint64_t> next_id{1};
        include.trace_id = next_id.fetch_add(1, std::memory_order_relaxed);
        std::fprintf(stderr,
                     "[d3dx-include] begin call=%llu raw=%016llx source=%08x bytes=%u "
                     "caller=%08x object=%08x open=%08x close=%08x\n",
                     (unsigned long long)include.trace_id, (unsigned long long)include.source_id,
                     include.source, size, include.caller, include.object, include.open,
                     include.close);
    }
}

void finish_include_trace(const EffectIncludes &include, int result) {
    if (include.trace_id)
        std::fprintf(stderr,
                     "[d3dx-include] end call=%llu raw=%016llx result=%d opens=%u "
                     "failed_opens=%u\n",
                     (unsigned long long)include.trace_id, (unsigned long long)include.source_id,
                     result, include.open_sequence, include.failed_opens);
    // Capture only when the caller opted into the existing bounded
    // failure directory. Raw source is not an FXO replay/cache input.
    if (result < 0 && include.failed_opens && effect_failure_capture().enabled() &&
        include.source && gm_valid(include.source, include.source_size)) {
        const auto *raw = reinterpret_cast<const char *>(gm_ptr(include.source));
        auto path = effect_failure_capture().save(include.source_id,
                                                  std::string_view(raw, include.source_size));
        if (path)
            std::fprintf(stderr, "[d3dx-include] raw_failure call=%llu raw=%016llx path=%s\n",
                         (unsigned long long)include.trace_id,
                         (unsigned long long)include.source_id, path->c_str());
    }
}

void identify_failed_include(EffectIncludes &include) {
    if (!include.source_id && include.source && include.source_size &&
        gm_valid(include.source, include.source_size))
        include.source_id = source_fingerprint(gm_ptr(include.source), include.source_size);
}

bool trace_include(EffectIncludes &include) {
    if (!trace_shader_sources() || include.trace_count >= 128)
        return false;
    ++include.trace_count;
    return true;
}

int effect_include_open_span(const char *filename, bool local, const char *parent, void *opaque,
                             const void *&out_code, size_t &out_size) {
    auto *include = static_cast<EffectIncludes *>(opaque);
    out_code = nullptr;
    out_size = 0;
    if (include)
        include->last_open_failure = nullptr;
    if (!include || !include->open) {
        if (include) {
            ++include->failed_opens;
            include->last_open_failure = "no guest include handler";
            identify_failed_include(*include);
        }
        LOGW("D3DX include: no guest include handler for %.240s (raw=%016llx, caller=%08x)",
             filename, (unsigned long long)(include ? include->source_id : 0),
             include ? include->caller : 0);
        return -2;
    }
    const unsigned sequence = ++include->open_sequence;
    size_t length = std::strlen(filename);
    if (length >= std::numeric_limits<uint32_t>::max() - 9) {
        ++include->failed_opens;
        include->last_open_failure = "include name exceeds guest address range";
        return -2;
    }
    uint32_t scratch = heap_alloc(8 + uint32_t(length) + 1, true);
    if (!scratch) {
        ++include->failed_opens;
        include->last_open_failure = "guest include scratch allocation failed";
        return -3;
    }
    wr32(scratch, 0);
    wr32(scratch + 4, 0);
    gm_put_str(scratch + 8, filename, uint32_t(length) + 1);
    uint32_t parent_address = 0;
    if (parent) {
        const auto address = reinterpret_cast<uintptr_t>(parent);
        const auto base = reinterpret_cast<uintptr_t>(g_mem);
        if (address < base || address - base >= GUEST_SIZE) {
            heap_free(scratch);
            ++include->failed_opens;
            include->last_open_failure = "include parent is outside guest memory";
            LOGW("D3DX effect include: parent is outside guest memory: %s", filename);
            return -2;
        }
        parent_address = uint32_t(address - base);
        if (parent_address == include->source)
            parent_address = 0;
    }
    const uint32_t args[] = {include->object, local ? 0u : 1u, scratch + 8,
                             parent_address,  scratch,         scratch + 4};
    const bool trace = trace_include(*include);
    if (trace)
        std::fprintf(stderr,
                     "[d3dx-include] open call=%llu seq=%u raw=%016llx source=%08x object=%08x "
                     "callback=%08x "
                     "parent=%08x type=%u file=\"%.240s\"\n",
                     (unsigned long long)include->trace_id, sequence,
                     (unsigned long long)include->source_id, include->source, include->object,
                     include->open, parent_address, local ? 0u : 1u, filename);
    uint32_t hr = guest_call(include->cpu, include->open, args, 6);
    uint32_t data = rd32(scratch), size = rd32(scratch + 4);
    // The returned data may be empty (a valid non-null span of length 0),
    // but must not point into our temporary filename/output allocation.
    const uint64_t scratch_end = uint64_t(scratch) + 9 + length;
    const bool aliases_scratch =
        data && uint64_t(data) < scratch_end && uint64_t(data) + (size ? size : 1) > scratch;
    const bool valid = data && gm_valid(data, size) && !aliases_scratch;
    const bool succeeded = int32_t(hr) >= 0;
    const bool content_known = trace && succeeded && valid && size <= (16u << 20);
    const uint64_t content_id = content_known ? source_fingerprint(gm_ptr(data), size) : 0;
    heap_free(scratch);
    if (trace)
        std::fprintf(
            stderr,
            "[d3dx-include] result call=%llu seq=%u raw=%016llx parent=%08x hr=%08x data=%08x "
            "size=%u valid_span=%u aliases_scratch=%u content_known=%u content=%016llx "
            "file=\"%.240s\"\n",
            (unsigned long long)include->trace_id, sequence, (unsigned long long)include->source_id,
            parent_address, hr, data, size, unsigned(valid), unsigned(aliases_scratch),
            unsigned(content_known), (unsigned long long)content_id, filename);
    if (!succeeded) {
        ++include->failed_opens;
        include->last_open_failure = "guest Open returned a failed HRESULT";
        identify_failed_include(*include);
        LOGW("D3DX effect include: Open failed for %.240s (parent %08x, HRESULT %08x, "
             "raw=%016llx, caller=%08x, object=%08x, callback=%08x)",
             filename, parent_address, hr, (unsigned long long)include->source_id, include->caller,
             include->object, include->open);
        return -1;
    }
    if (!valid) {
        ++include->failed_opens;
        include->last_open_failure = !data && !size ? "guest Open succeeded without data"
                                     : !data        ? "guest Open returned NULL with nonzero size"
                                     : aliases_scratch ? "guest Open returned temporary scratch"
                                                       : "guest Open returned an invalid span";
        identify_failed_include(*include);
        LOGW("D3DX include: Open returned invalid span for %.240s "
             "(source %08x, parent %08x, type %u, HRESULT %08x, data %08x, size %u, "
             "raw=%016llx, caller=%08x, object=%08x, callback=%08x, reason=%s)",
             filename, include->source, parent_address, local ? 0u : 1u, hr, data, size,
             (unsigned long long)include->source_id, include->caller, include->object,
             include->open, include->last_open_failure);
        // A successful Open with no returned data has no guest buffer to
        // close. Never pass NULL or our own freed scratch allocation back
        // into the guest callback. A non-null malformed guest span still
        // follows the existing ownership rule: Close its returned pointer.
        if (data && !aliases_scratch) {
            const uint32_t close_hr =
                guest_call(include->cpu, include->close, include->object, data);
            if (trace_include(*include))
                std::fprintf(stderr,
                             "[d3dx-include] close call=%llu raw=%016llx data=%08x size=%u hr=%08x "
                             "invalid_span=1\n",
                             (unsigned long long)include->trace_id,
                             (unsigned long long)include->source_id, data, size, close_hr);
        } else if (trace) {
            std::fprintf(stderr, "[d3dx-include] close_skipped call=%llu seq=%u reason=%s\n",
                         (unsigned long long)include->trace_id, sequence,
                         aliases_scratch ? "scratch_alias" : "null_data");
        }
        return -2;
    }
    out_code = gm_ptr(data);
    out_size = size;
    return 0;
}

void effect_include_close_span(const void *code, size_t size, void *opaque) {
    auto *include = static_cast<EffectIncludes *>(opaque);
    uint32_t data = uint32_t(static_cast<const uint8_t *>(code) - g_mem);
    const uint32_t result = guest_call(include->cpu, include->close, include->object, data);
    if (trace_include(*include))
        std::fprintf(stderr,
                     "[d3dx-include] close call=%llu raw=%016llx data=%08x size=%zu hr=%08x\n",
                     (unsigned long long)include->trace_id, (unsigned long long)include->source_id,
                     data, size, result);
}

bool preprocess_portable_effect(const void *src, size_t size,
                                const std::vector<MacroDefinition> &definitions,
                                EffectIncludes &include, std::string &out, std::string &err) {
    std::vector<HlslMacroDefinition> macros;
    macros.reserve(definitions.size());
    for (const auto &d : definitions)
        macros.push_back({d.name, d.definition});
    auto open_fn = [&](const std::string &filename, bool local, const char *parent,
                       std::string &out_text, const char *&out_parent_ptr,
                       uint32_t &out_guest_data) -> bool {
        const void *code = nullptr;
        size_t inc_size = 0;
        if (effect_include_open_span(filename.c_str(), local, parent, &include, code, inc_size) !=
            0)
            return false;
        out_text.assign(static_cast<const char *>(code), inc_size);
        out_parent_ptr = static_cast<const char *>(code);
        out_guest_data = uint32_t(static_cast<const uint8_t *>(code) - g_mem);
        return true;
    };
    auto close_fn = [&](uint32_t guest_data) {
        if (guest_data)
            effect_include_close_span(g_mem + guest_data, 0, &include);
    };
    const bool ok = preprocess_hlsl_portable(std::string_view(static_cast<const char *>(src), size),
                                             static_cast<const char *>(src), macros, open_fn,
                                             close_fn, out, err);
    if (!ok && include.last_open_failure)
        err += std::string(": ") + include.last_open_failure;
    return ok;
}

#if !defined(RECOMP_NO_VKD3D)
int effect_include_open(const char *filename, bool local, const char *parent, void *opaque,
                        vkd3d_shader_code *out) {
    if (!out)
        return VKD3D_ERROR_INVALID_ARGUMENT;
    *out = {};
    const int rc = effect_include_open_span(filename, local, parent, opaque, out->code, out->size);
    if (rc == 0)
        return VKD3D_OK;
    if (rc == -3)
        return VKD3D_ERROR_OUT_OF_MEMORY;
    if (rc == -2)
        return VKD3D_ERROR_INVALID_ARGUMENT;
    return VKD3D_ERROR;
}

void effect_include_close(const vkd3d_shader_code *code, void *opaque) {
    effect_include_close_span(code->code, code->size, opaque);
}

struct ShaderOutput {
    vkd3d_shader_code code{};
    char *messages = nullptr;

    ~ShaderOutput() {
        vkd3d_shader_free_shader_code(&code);
        vkd3d_shader_free_messages(messages);
    }
};
#endif

bool compiler_outputs(X86 *c, uint32_t out, uint32_t errors) {
    if (errors && gm_valid(errors, 4))
        wr32(errors, 0);
    if (out && gm_valid(out, 4))
        wr32(out, 0);
    if (!out || !gm_valid(out, 4) || (errors && !gm_valid(errors, 4)) || out == errors) {
        com_ret(c, kEPointer);
        return false;
    }
    return true;
}

bool valid_compiler_flags(uint32_t flags) {
    constexpr uint32_t matrix_order = kPackMatrixRowMajor | kPackMatrixColumnMajor;
    return !(flags & ~kD3dxCompileFlags) && (flags & matrix_order) != matrix_order;
}

#if !defined(RECOMP_NO_VKD3D)
template <typename Method> Method d3dx_native_method(void *object, unsigned slot) {
    return reinterpret_cast<Method>((*static_cast<void ***>(object))[slot]);
}

void release_d3dx_native(void *object) {
    d3dx_native_method<uint32_t (*)(void *)>(object, 2)(object);
}

using NativeD3dxObject = std::unique_ptr<void, decltype(&release_d3dx_native)>;
using NativeFxCreate = int32_t (*)(const void *, uint32_t, const void *, void *, uint32_t, void **,
                                   void **);

NativeFxCreate native_effect_compiler() {
    static const auto create = [] {
        void *module = os_dlopen_system("d3dx9_40.dll");
        if (!module)
            return NativeFxCreate{};
        auto fn = reinterpret_cast<NativeFxCreate>(os_dlsym(module, "D3DXCreateEffectCompiler"));
        if (!fn)
            os_dlclose(module);
        return fn;
    }();
    return create;
}

const char *native_blob_data(void *blob) {
    return d3dx_native_method<const char *(*)(void *)>(blob, 3)(blob);
}

uint32_t native_blob_size(void *blob) {
    return d3dx_native_method<uint32_t (*)(void *)>(blob, 4)(blob);
}

void trace_native_source_error(uint64_t source_id, const std::string &source,
                               const std::string &diagnostics) {
    if (!trace_shader_sources())
        return;

    const char *position = diagnostics.c_str();
    unsigned emitted = 0;
    while ((position = std::strstr(position, "memory(")) && emitted < 4) {
        char *end = nullptr;
        const unsigned long target = std::strtoul(position + 7, &end, 10);
        if (end == position + 7 || *end != ',' || !target) {
            position += 7;
            continue;
        }

        size_t source_offset = 0;
        unsigned source_line = 1;
        std::string technique;
        std::string line;
        while (source_offset <= source.size() && source_line <= target) {
            const size_t line_end = source.find('\n', source_offset);
            const size_t length =
                (line_end == std::string::npos ? source.size() : line_end) - source_offset;
            line.assign(source, source_offset, length);

            size_t token = line.find("technique");
            if (token != std::string::npos &&
                (token == 0 || !std::isalnum(static_cast<unsigned char>(line[token - 1])))) {
                size_t name = token + 9;
                while (name < line.size() &&
                       (std::isdigit(static_cast<unsigned char>(line[name])) ||
                        std::isspace(static_cast<unsigned char>(line[name]))))
                    ++name;
                size_t name_end = name;
                while (name_end < line.size() &&
                       (std::isalnum(static_cast<unsigned char>(line[name_end])) ||
                        line[name_end] == '_'))
                    ++name_end;
                if (name_end > name)
                    technique.assign(line, name, name_end - name);
            }

            if (source_line == target)
                break;
            if (line_end == std::string::npos)
                break;
            source_offset = line_end + 1;
            ++source_line;
        }

        if (source_line == target) {
            std::fprintf(
                stderr, "d3dx source: native-error raw=%016llx line=%lu technique=%s text=%.240s\n",
                (unsigned long long)source_id, target,
                technique.empty() ? "unknown" : technique.c_str(), line.c_str());
            ++emitted;
        }
        position = end;
    }
}
#endif

// Opt-in for A/B tests. The compiler backend is fixed within a process.
// Thread-local ownership avoids sharing mutable cache state between callers.
EffectCompileCache *effect_cache() {
    static const bool enabled = [] {
        const char *v = recomp_env("D3DX_EFFECT_CACHE");
        return v && std::strcmp(v, "1") == 0;
    }();
    if (!enabled)
        return nullptr;
    static thread_local EffectCompileCache cache;
    return &cache;
}

const EffectCompileDiskCache *effect_disk_cache() {
    static const auto disk = []() -> std::optional<EffectCompileDiskCache> {
        const char *dir = recomp_env("D3DX_EFFECT_CACHE_DIR");
        const char *identity = recomp_env("D3DX_EFFECT_CACHE_ID");
        OsStat st{};
        if (!dir || !*dir || !identity || !*identity || std::strlen(identity) > 256 ||
            os_lstat(dir, &st) || !st.is_dir || st.is_symlink)
            return std::nullopt;
        return EffectCompileDiskCache(dir, identity);
    }();
    return disk ? &*disk : nullptr;
}

void cache_effect_result(EffectCompileCache *cache, const EffectCompileDiskCache *disk,
                         const EffectCompileKey &key, const void *data, size_t size,
                         const char *messages) {
    if (cache)
        cache->insert(key, data, size, messages);
    if (disk) {
        const bool stored = disk->store(key, data, size, messages);
        if (trace_shader_sources())
            std::fprintf(stderr, "[d3dx-effect-cache] disk-store ok=%d backend=%s\n", int(stored),
                         key.native ? "native" : "vkd3d");
    }
}

void write_effect_bytecode(X86 *c, uint32_t out, uint32_t errors, const void *data, uint32_t size,
                           const char *messages) {
    uint32_t view = d3dx_make_buffer(data, size);
    if (!view) {
        com_ret(c, kEOutOfMemory);
        return;
    }
    if (messages && *messages)
        error_buffer(errors, messages);
    wr32(out, view);
    com_ret(c, 0);
}

bool effect_recovery_enabled() {
    static const bool enabled = [] {
        const char *value = recomp_env("D3DX_SM2_RECOVERY");
        return !value || std::strcmp(value, "0") != 0;
    }();
    return enabled;
}

const EffectCompileDiskCache *native_fxo_replay_disk() {
    static const auto disk = []() -> std::optional<EffectCompileDiskCache> {
        const char *dir = recomp_env("D3DX_NATIVE_FXO_REPLAY_DIR");
        const char *identity = recomp_env("D3DX_NATIVE_FXO_REPLAY_ID");
        OsStat st{};
        if (!dir || !*dir || !identity || !*identity || std::strlen(identity) > 256 ||
            os_lstat(dir, &st) || !st.is_dir || st.is_symlink) {
            if (dir && *dir)
                LOGW("D3DX FXO replay directory or identity rejected: dir=%s identity=%s", dir,
                     identity ? identity : "(unset)");
            return std::nullopt;
        }
        LOGW("D3DX FXO replay enabled: dir=%s identity=%s", dir, identity);
        return EffectCompileDiskCache(dir, identity);
    }();
    return disk ? &*disk : nullptr;
}

const EffectCompileDiskCache *portable_fxo_export_disk() {
    static const auto disk = []() -> std::optional<EffectCompileDiskCache> {
        const char *dir = recomp_env("D3DX_PORTABLE_FXO_DIR");
        OsStat st{};
        if (!dir || !*dir || os_lstat(dir, &st) || !st.is_dir || st.is_symlink)
            return std::nullopt;
        const char *id = recomp_env("D3DX_PORTABLE_FXO_ID");
        const char *identity = (id && *id && std::strlen(id) <= 256) ? id : "anno-fxo-v1";
        return EffectCompileDiskCache(dir, identity);
    }();
    return disk ? &*disk : nullptr;
}

#if !defined(RECOMP_NO_VKD3D)
void compile_native_effect(NativeFxCreate create, X86 *c, const D3dxEffectCompilerHost &fx,
                           uint32_t flags, uint32_t out, uint32_t errors, EffectCompileCache *cache,
                           const EffectCompileDiskCache *disk, const EffectCompileKey *key) {
    const uint64_t source_id = fx.source_id;
    if (fx.source.size() > std::numeric_limits<uint32_t>::max()) {
        com_ret(c, kEInvalidArg);
        return;
    }
    std::string source = fx.source;
    constexpr unsigned max_attempts = 8;
    for (unsigned attempt = 0; attempt < max_attempts; ++attempt) {
        void *raw_compiler = nullptr, *raw_messages = nullptr, *raw_bytecode = nullptr;
        int32_t result = create(source.data(), uint32_t(source.size()), nullptr, nullptr, flags,
                                &raw_compiler, &raw_messages);
        NativeD3dxObject compiler(raw_compiler, release_d3dx_native);
        NativeD3dxObject parse_messages(raw_messages, release_d3dx_native);
        raw_messages = nullptr;
        const bool entered_compile = result >= 0 && compiler;
        if (entered_compile) {
            constexpr unsigned compile_effect_slot = 59;
            using Compile = int32_t (*)(void *, uint32_t, void **, void **);
            result = d3dx_native_method<Compile>(compiler.get(), compile_effect_slot)(
                compiler.get(), flags, &raw_bytecode, &raw_messages);
        }
        NativeD3dxObject compile_messages(raw_messages, release_d3dx_native);
        NativeD3dxObject bytecode(raw_bytecode, release_d3dx_native);
        void *messages = compile_messages ? compile_messages.get() : parse_messages.get();
        std::string diagnostics;
        if (messages && native_blob_size(messages))
            diagnostics.assign(native_blob_data(messages), native_blob_size(messages));
        if (result < 0 || !bytecode || !native_blob_size(bytecode.get())) {
            if (entered_compile && effect_recovery_enabled() && attempt + 1 < max_attempts) {
                std::string command;
                const unsigned replacements =
                    promote_over_budget_effect_shader(source, diagnostics, command);
                if (replacements) {
                    const uint64_t preprocessed_id =
                        source_fingerprint(fx.source.data(), fx.source.size());
                    std::fprintf(stderr,
                                 "[d3dx-effect-recovery] retry reason=X5608 target=ps_3_0 "
                                 "raw_known=%u raw=%016llx preprocessed=%016llx replacements=%u "
                                 "command=\"%s\"\n",
                                 unsigned(fx.source_id_known), (unsigned long long)source_id,
                                 (unsigned long long)preprocessed_id, replacements,
                                 command.c_str());
                    continue;
                }
            }
            const char *message =
                diagnostics.empty() ? "D3DX9: no effect bytecode" : diagnostics.c_str();
            trace_native_source_error(source_id, source, message);
            LOGW("ID3DXEffectCompiler::CompileEffect (native d3dx9_40): %s", message);
            const uint32_t hr = result < 0 ? uint32_t(result) : kEFail;
            record_effect_failure(c, fx, "native", entered_compile ? "compile" : "parse", flags,
                                  hr);
            fail(c, hr, errors, message);
            return;
        }
        if (attempt) {
            const uint64_t preprocessed_id = source_fingerprint(fx.source.data(), fx.source.size());
            const uint64_t bytecode_id = source_fingerprint(native_blob_data(bytecode.get()),
                                                            native_blob_size(bytecode.get()));
            std::fprintf(stderr,
                         "[d3dx-effect-recovery] success raw_known=%u raw=%016llx "
                         "preprocessed=%016llx bytecode=%016llx bytes=%u\n",
                         unsigned(fx.source_id_known), (unsigned long long)source_id,
                         (unsigned long long)preprocessed_id, (unsigned long long)bytecode_id,
                         native_blob_size(bytecode.get()));
        }
        if (key)
            cache_effect_result(cache, disk, *key, native_blob_data(bytecode.get()),
                                native_blob_size(bytecode.get()), diagnostics.c_str());
        if (const auto *port = portable_fxo_export_disk();
            port && !fx.portable_source.empty() && fx.source == fx.portable_source) {
            const EffectCompileKey port_key{fx.source, flags, true};
            const bool stored = port->store(port_key, native_blob_data(bytecode.get()),
                                            native_blob_size(bytecode.get()), diagnostics.c_str());
            std::fprintf(stderr,
                         "[d3dx-portable-fxo] %s source=%016llx flags=%08x source_bytes=%zu "
                         "bytecode_bytes=%u slot=%s\n",
                         stored ? "stored" : "store-failed",
                         (unsigned long long)source_fingerprint(fx.source.data(), fx.source.size()),
                         flags, fx.source.size(), native_blob_size(bytecode.get()),
                         port->slot_path(port_key).c_str());
        }
        write_effect_bytecode(c, out, errors, native_blob_data(bytecode.get()),
                              native_blob_size(bytecode.get()), diagnostics.c_str());
        return;
    }
}
#endif
} // namespace

#if defined(RECOMP_NO_VKD3D)
void X_D3DXCompileShader(X86 *c) {
    LOGW("D3DXCompileShader: unavailable without vkd3d-shader");
    com_ret(c, 0x80004001);
}
#else
void X_D3DXCompileShader(X86 *c) {
    uint32_t shader_output = arg(c, 7), errors_output = arg(c, 8), table_output = arg(c, 9);
    if (shader_output && gm_valid(shader_output, 4))
        wr32(shader_output, 0);
    if (errors_output && gm_valid(errors_output, 4))
        wr32(errors_output, 0);
    if (table_output && gm_valid(table_output, 4))
        wr32(table_output, 0);
    if (!shader_output || !gm_valid(shader_output, 4)) {
        com_ret(c, kEPointer);
        return;
    }
    if ((errors_output && !gm_valid(errors_output, 4)) ||
        (table_output && !gm_valid(table_output, 4))) {
        fail(c, kEInvalidArg, 0, "D3DXCompileShader: invalid optional output pointer");
        return;
    }
    uint32_t source = arg(c, 0), source_size = arg(c, 1), flags = arg(c, 6);
    if (shader_output == errors_output || shader_output == table_output ||
        (errors_output && errors_output == table_output)) {
        com_ret(c, kEInvalidArg);
        return;
    }
    if (!valid_compiler_flags(flags) || !source || !source_size || !gm_valid(source, source_size)) {
        LOGW("D3DXCompileShader: unsupported flags %08x or invalid source span", flags);
        fail(c, kEInvalidArg, errors_output, "D3DXCompileShader: invalid flags or source span");
        return;
    }
    std::string entry, profile;
    if (!guest_string(arg(c, 4), 128, entry) || !guest_string(arg(c, 5), 32, profile)) {
        fail(c, kEInvalidArg, errors_output,
             "D3DXCompileShader: invalid entry point or profile string");
        return;
    }
    const uint64_t shader_id = (trace_shader_sources() || effect_failure_capture().enabled())
                                   ? source_fingerprint(gm_ptr(source), source_size)
                                   : 0;
    if (trace_shader_sources())
        std::fprintf(
            stderr,
            "d3dx source: shader raw=%016llx bytes=%u entry=%s profile=%s flags=%08x include=%u\n",
            (unsigned long long)shader_id, source_size, entry.c_str(), profile.c_str(), flags,
            unsigned(arg(c, 3) != 0));
    std::vector<MacroDefinition> definitions;
    if (!read_macros(arg(c, 2), definitions)) {
        fail(c, kEInvalidArg, errors_output, "D3DXCompileShader: invalid macro table");
        return;
    }
    std::vector<vkd3d_shader_macro> macros;
    macros.reserve(definitions.size());
    for (const auto &macro : definitions)
        macros.push_back({macro.name.c_str(), macro.definition.c_str()});
    EffectIncludes include{c, arg(c, 3), source, 0, 0, shader_id};
    if (include.object) {
        uint32_t vtable = gm_valid(include.object, 4) ? rd32(include.object) : 0;
        if (!vtable || !gm_valid(vtable, 8) || !(include.open = rd32(vtable)) ||
            !(include.close = rd32(vtable + 4))) {
            fail(c, kEInvalidArg, errors_output, "D3DXCompileShader: invalid include handler");
            return;
        }
    }
    initialize_include_trace(include, source_size);
    vkd3d_shader_preprocess_info preprocess{};
    preprocess.type = VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO;
    preprocess.macros = macros.data();
    preprocess.macro_count = unsigned(macros.size());
    preprocess.pfn_open_include = effect_include_open;
    preprocess.pfn_close_include = effect_include_close;
    preprocess.include_context = &include;

    if (flags & kSkipValidation)
        LOGV("D3DXCompileShader: vkd3d-shader still parses and validates HLSL structure");
    if (flags & kPartialPrecision)
        LOGV("D3DXCompileShader: partial precision accepted; vkd3d-shader emits full precision "
             "bytecode");

    vkd3d_shader_compile_option options[2]{};
    options[0].name = VKD3D_SHADER_COMPILE_OPTION_API_VERSION;
    options[0].value = VKD3D_SHADER_API_VERSION_2_1;
    options[1].name = VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ORDER;
    options[1].value = (flags & kPackMatrixRowMajor)
                           ? VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ROW_MAJOR
                           : VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_COLUMN_MAJOR;
    vkd3d_shader_hlsl_source_info hlsl{};
    hlsl.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    hlsl.next = &preprocess;
    hlsl.entry_point = entry.c_str();
    hlsl.profile = profile.c_str();
    vkd3d_shader_compile_info info{};
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &hlsl;
    info.source.code = gm_ptr(source);
    info.source.size = source_size;
    info.source_type = VKD3D_SHADER_SOURCE_HLSL;
    info.target_type = VKD3D_SHADER_TARGET_D3D_BYTECODE;
    info.options = options;
    info.option_count = 2;
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    vkd3d_shader_code bytecode{};
    char *messages = nullptr;
    int result = vkd3d_shader_compile(&info, &bytecode, &messages);
    finish_include_trace(include, result);
    if (result < 0) {
        const char *message =
            messages && *messages ? messages : "D3DXCompileShader: vkd3d-shader compilation failed";
        LOGW("D3DXCompileShader: entry=%s profile=%s: %s", entry.c_str(), profile.c_str(), message);
        fail(c, kEFail, errors_output, message);
        vkd3d_shader_free_shader_code(&bytecode);
        vkd3d_shader_free_messages(messages);
        return;
    }
    if (!bytecode.code || !bytecode.size || bytecode.size > std::numeric_limits<uint32_t>::max()) {
        LOGW("D3DXCompileShader: vkd3d-shader returned invalid bytecode size %zu", bytecode.size);
        fail(c, kEFail, errors_output, "D3DXCompileShader: compiler returned invalid bytecode");
        vkd3d_shader_free_shader_code(&bytecode);
        vkd3d_shader_free_messages(messages);
        return;
    }
    uint32_t table_view = 0;
    if (table_output) {
        if (bytecode.size % sizeof(uint32_t)) {
            fail(c, kEFail, errors_output, "D3DXCompileShader: unaligned shader bytecode");
            vkd3d_shader_free_shader_code(&bytecode);
            vkd3d_shader_free_messages(messages);
            return;
        }
        // Copy to aligned words, without allocating a temporary guest blob.
        std::vector<uint32_t> words(bytecode.size / sizeof(uint32_t));
        std::memcpy(words.data(), bytecode.code, bytecode.size);
        uint32_t hr = d3dx_create_constant_table(nullptr, words.data(), words.size(), table_view);
        if (hr || !table_view) {
            fail(c, hr ? hr : kEFail, errors_output,
                 "D3DXCompileShader: could not reflect compiled constant table");
            vkd3d_shader_free_shader_code(&bytecode);
            vkd3d_shader_free_messages(messages);
            return;
        }
    }
    uint32_t shader_view = d3dx_make_buffer(bytecode.code, uint32_t(bytecode.size));
    if (!shader_view) {
        if (table_view)
            com_release(com_this(table_view));
        fail(c, kEOutOfMemory, errors_output,
             "D3DXCompileShader: could not allocate shader buffer");
        vkd3d_shader_free_shader_code(&bytecode);
        vkd3d_shader_free_messages(messages);
        return;
    }
    if (messages && *messages) {
        error_buffer(errors_output, messages);
        LOGV("D3DXCompileShader: %s", messages);
    }
    wr32(shader_output, shader_view);
    if (table_output)
        wr32(table_output, table_view);
    com_ret(c, 0);
    vkd3d_shader_free_shader_code(&bytecode);
    vkd3d_shader_free_messages(messages);
}
#endif

void X_D3DXCreateEffectCompiler(X86 *c) {
    uint32_t source = arg(c, 0), size = arg(c, 1), flags = arg(c, 4);
    uint32_t out = arg(c, 5), errors = arg(c, 6);
    if (!compiler_outputs(c, out, errors))
        return;
    if (!source || !size || !gm_valid(source, size) || !valid_compiler_flags(flags)) {
        LOGW("D3DXCreateEffectCompiler: invalid source span or unsupported flags %08x", flags);
        fail(c, kEInvalidArg, errors, "D3DXCreateEffectCompiler: invalid source or flags");
        return;
    }
    const bool trace = trace_shader_sources();
    const bool identify = trace || effect_failure_capture().enabled();
    const uint64_t id = identify ? source_fingerprint(gm_ptr(source), size) : 0;
    if (trace)
        std::fprintf(stderr, "d3dx source: fx raw=%016llx bytes=%u flags=%08x include=%u\n",
                     (unsigned long long)id, size, flags, unsigned(arg(c, 3) != 0));
    std::vector<MacroDefinition> definitions;
    if (!read_macros(arg(c, 2), definitions)) {
        fail(c, kEInvalidArg, errors, "D3DXCreateEffectCompiler: invalid macro table");
        return;
    }

    EffectIncludes include{c, arg(c, 3), source, 0, 0, id};
    if (include.object) {
        uint32_t vtable = gm_valid(include.object, 4) ? rd32(include.object) : 0;
        if (!vtable || !gm_valid(vtable, 8) || !(include.open = rd32(vtable)) ||
            !(include.close = rd32(vtable + 4))) {
            fail(c, kEInvalidArg, errors, "D3DXCreateEffectCompiler: invalid include handler");
            return;
        }
    }

    auto compiler = std::make_shared<D3dxEffectCompilerHost>();
    compiler->flags = flags;
    compiler->source_id = id;
    compiler->source_id_known = identify;

#if defined(RECOMP_NO_VKD3D)
    const bool portable_only = true;
#else
    const char *export_dir = recomp_env("D3DX_PORTABLE_FXO_DIR");
    const bool portable_only = export_dir && *export_dir;
    if (portable_only && !portable_fxo_export_disk()) {
        fail(c, kEInvalidArg, errors, "D3DX portable FXO export directory is invalid");
        return;
    }
#endif
    if (portable_only) {
        initialize_include_trace(include, size);
        std::string preproc_err;
        const bool ok = preprocess_portable_effect(gm_ptr(source), size, definitions, include,
                                                   compiler->source, preproc_err);
        finish_include_trace(include, ok ? 0 : -1);
        if (!ok) {
            const char *message = preproc_err.empty()
                                      ? "D3DXCreateEffectCompiler: preprocessing failed"
                                      : preproc_err.c_str();
            LOGW("D3DXCreateEffectCompiler: %s", message);
            fail(c, kEFail, errors, message);
            return;
        }
#if !defined(RECOMP_NO_VKD3D)
        compiler->portable_source = compiler->source;
#endif
    }
#if !defined(RECOMP_NO_VKD3D)
    else {
        std::vector<vkd3d_shader_macro> macros;
        macros.reserve(definitions.size());
        for (const auto &macro : definitions)
            macros.push_back({macro.name.c_str(), macro.definition.c_str()});

        initialize_include_trace(include, size);
        vkd3d_shader_preprocess_info preprocess{};
        preprocess.type = VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO;
        preprocess.macros = macros.data();
        preprocess.macro_count = unsigned(macros.size());
        preprocess.pfn_open_include = effect_include_open;
        preprocess.pfn_close_include = effect_include_close;
        preprocess.include_context = &include;
        vkd3d_shader_compile_info info{};
        info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
        info.next = &preprocess;
        info.source = {gm_ptr(source), size};
        info.source_type = VKD3D_SHADER_SOURCE_HLSL;
        info.target_type = VKD3D_SHADER_TARGET_FX;
        info.log_level = VKD3D_SHADER_LOG_WARNING;
        ShaderOutput preprocessed;
        int result = vkd3d_shader_preprocess(&info, &preprocessed.code, &preprocessed.messages);
        finish_include_trace(include, result);
        if (result < 0 || !preprocessed.code.code) {
            const char *message = preprocessed.messages && *preprocessed.messages
                                      ? preprocessed.messages
                                      : "D3DXCreateEffectCompiler: preprocessing failed";
            LOGW("D3DXCreateEffectCompiler: %s", message);
            fail(c, result == VKD3D_ERROR_OUT_OF_MEMORY ? kEOutOfMemory : kEFail, errors, message);
            return;
        }

        compiler->source.assign(static_cast<const char *>(preprocessed.code.code),
                                preprocessed.code.size);
        const char *replay_option = recomp_env("D3DX_NATIVE_FXO_REPLAY");
        if (replay_option && std::strcmp(replay_option, "1") == 0) {
            EffectIncludes port_inc{c, arg(c, 3), source, include.open, include.close, id};
            std::string port_err;
            initialize_include_trace(port_inc, size);
            const bool port_ok = preprocess_portable_effect(
                gm_ptr(source), size, definitions, port_inc, compiler->portable_source, port_err);
            finish_include_trace(port_inc, port_ok ? 0 : -1);
            if (!port_ok) {
                compiler->portable_source.clear();
                LOGW("D3DX portable FXO preprocessing failed: %s", port_err.c_str());
            } else if (trace) {
                std::fprintf(
                    stderr, "[d3dx-portable-fxo] raw=%016llx source=%016llx source_bytes=%zu\n",
                    (unsigned long long)id,
                    (unsigned long long)source_fingerprint(compiler->portable_source.data(),
                                                           compiler->portable_source.size()),
                    compiler->portable_source.size());
            }
        }
        if (preprocessed.messages && *preprocessed.messages)
            error_buffer(errors, preprocessed.messages);
    }
#endif
    if (trace)
        std::fprintf(stderr, "d3dx source: fx raw=%016llx preprocessed=%016llx bytes=%zu\n",
                     (unsigned long long)id,
                     (unsigned long long)source_fingerprint(compiler->source.data(),
                                                            compiler->source.size()),
                     compiler->source.size());
    ComObj *object = com_new(K_D3DXEFFECTCOMPILER);
    if (!object) {
        com_ret(c, kEOutOfMemory);
        return;
    }
    object->d3dx_effect_compiler = std::move(compiler);
    uint32_t view = com_view(object, IF_D3DXEFFECTCOMPILER);
    if (!view) {
        com_release(object);
        com_ret(c, kEOutOfMemory);
        return;
    }
    wr32(out, view);
    com_ret(c, 0);
}

void EfxCompiler_CompileEffect(X86 *c) {
    uint32_t out = arg(c, 2), errors = arg(c, 3);
    if (!compiler_outputs(c, out, errors))
        return;
    const ComObj *object = com_this_arg(c, IF_D3DXEFFECTCOMPILER);
    if (!object || !object->d3dx_effect_compiler) {
        com_ret(c, kEInvalidArg);
        return;
    }
    const auto &compiler = *object->d3dx_effect_compiler;
    uint32_t flags = arg(c, 1);
    constexpr uint32_t matrix_order = kPackMatrixRowMajor | kPackMatrixColumnMajor;
    if (flags & matrix_order)
        flags |= compiler.flags & ~matrix_order;
    else
        flags |= compiler.flags;
    if (!valid_compiler_flags(flags)) {
        LOGW("ID3DXEffectCompiler::CompileEffect: unsupported flags %08x", flags);
        fail(c, kEInvalidArg, errors, "ID3DXEffectCompiler::CompileEffect: unsupported flags");
        return;
    }
    const char *force = recomp_env("D3DX_FORCE_VKD3D");
    const bool force_vkd3d = force && std::strcmp(force, "1") == 0;
#if defined(RECOMP_NO_VKD3D)
    (void)force_vkd3d;
    const auto *replay_disk = native_fxo_replay_disk();
    if (replay_disk) {
        static const bool use_ram = [] {
            const char *v = recomp_env("D3DX_FXO_REPLAY_RAM");
            return !v || std::strcmp(v, "0") != 0;
        }();
        static const bool use_pack = [] {
            const char *v = recomp_env("D3DX_FXO_PACK");
            return !v || std::strcmp(v, "0") != 0;
        }();
        static NativeFxoReplayCache replay_cache(*replay_disk, 8u << 20, 128, use_ram && use_pack);
        static const bool reported_pack = [&] {
            if (use_ram && use_pack)
                std::fprintf(stderr, "[d3dx-fxo-pack] entries=%zu\n", replay_cache.stats().pack_entries);
            return true;
        }();
        (void)reported_pack;
        auto hit = use_ram ? replay_cache.find(compiler.source, flags, true)
                           : find_native_fxo_replay(*replay_disk, compiler.source, flags, true);
        if (use_ram) {
            const auto stats = replay_cache.stats();
            if ((stats.hits + stats.reads + stats.pack_hits) % 128 == 0)
                std::fprintf(stderr,
                             "[d3dx-fxo-ram] hits=%llu disk_lookups=%llu pack_hits=%llu "
                             "pack_entries=%zu entries=%zu bytes=%zu\n",
                             (unsigned long long)stats.hits, (unsigned long long)stats.reads,
                             (unsigned long long)stats.pack_hits, stats.pack_entries,
                             stats.entries, stats.bytes);
        }
        static unsigned lookups = 0;
        if (trace_shader_sources() || !hit || lookups < 128)
            std::fprintf(stderr,
                         "[d3dx-native-fxo-replay] %s source=%016llx flags=%08x bytes=%zu "
                         "source_bytes=%zu\n",
                         hit ? "hit" : "miss",
                         (unsigned long long)source_fingerprint(compiler.source.data(),
                                                                compiler.source.size()), flags,
                         hit ? hit->bytes.size() : size_t(0), compiler.source.size());
        if (lookups < 128)
            ++lookups;
        if (hit) {
            write_effect_bytecode(c, out, errors, hit->bytes.data(), uint32_t(hit->bytes.size()),
                                  hit->diagnostics.c_str());
            return;
        }
    }
    const uint64_t source_fnv = source_fingerprint(compiler.source.data(), compiler.source.size());
    if (auto saved = fxo_source_capture().save(source_fnv, flags, compiler.source))
        std::fprintf(stderr,
                     "[d3dx-fxo-source] saved source=%016llx flags=%08x bytes=%zu path=%s\n",
                     (unsigned long long)source_fnv, flags, compiler.source.size(), saved->c_str());
    LOGW("ID3DXEffectCompiler::CompileEffect: no FXO replay hit (dir=%s)",
         recomp_env("D3DX_NATIVE_FXO_REPLAY_DIR") ? recomp_env("D3DX_NATIVE_FXO_REPLAY_DIR") : "");
    fail(c, kEFail, errors,
         "ID3DXEffectCompiler::CompileEffect: no precompiled FXO in replay cache");
}
#else
    const char *replay_option = recomp_env("D3DX_NATIVE_FXO_REPLAY");
    const bool replay =
        native_fxo_replay_enabled(replay_option && std::strcmp(replay_option, "1") == 0,
                                  force_vkd3d, effect_recovery_enabled());
    if (replay) {
        const auto *replay_disk = native_fxo_replay_disk();
        if (!replay_disk) {
            fail(c, kEInvalidArg, errors, "D3DX native FXO replay: invalid directory or identity");
            return;
        }
        const std::string_view replay_source = compiler.portable_source.empty()
                                                   ? std::string_view(compiler.source)
                                                   : std::string_view(compiler.portable_source);
        auto hit = find_native_fxo_replay(*replay_disk, replay_source, flags, true);
        // Keep exact-key compatibility with existing desktop-only caches.
        if (!hit && replay_source != compiler.source)
            hit = find_native_fxo_replay(*replay_disk, compiler.source, flags, true);
        if (trace_shader_sources() || !hit)
            std::fprintf(stderr,
                         "[d3dx-native-fxo-replay] %s source=%016llx flags=%08x bytes=%zu\n",
                         hit ? "hit" : "miss",
                         (unsigned long long)source_fingerprint(compiler.source.data(),
                                                                compiler.source.size()),
                         flags, hit ? hit->bytes.size() : size_t(0));
        if (hit) {
            write_effect_bytecode(c, out, errors, hit->bytes.data(), uint32_t(hit->bytes.size()),
                                  hit->diagnostics.c_str());
            return;
        }
    }
    const auto create = (force_vkd3d || replay) ? NativeFxCreate{} : native_effect_compiler();
    // An export is compiled from exactly the portable source used by replay,
    // never from a cached result for a different preprocessing implementation.
    if (portable_fxo_export_disk()) {
        if (!create) {
            fail(c, kEFail, errors, "D3DX portable FXO export requires the native compiler");
            return;
        }
        if (compiler.portable_source.empty()) {
            fail(c, kEFail, errors, "D3DX portable FXO export requires portable preprocessing");
            return;
        }
        auto portable = compiler;
        portable.source = portable.portable_source;
        compile_native_effect(create, c, portable, flags, out, errors, nullptr, nullptr, nullptr);
        return;
    }
    auto *cache = create && !effect_recovery_enabled() ? nullptr : effect_cache();
    const auto *disk = cache && !replay ? effect_disk_cache() : nullptr;
    // Never cache unprocessed source or bypass guest macro/include callbacks.
    const EffectCompileKey key{compiler.source, flags, create != nullptr};
    if (cache && compiler.source.size() <= (16u << 20)) {
        if (const auto *hit = cache->find(key)) {
            if (trace_shader_sources())
                std::fprintf(stderr, "[d3dx-effect-cache] hit backend=%s entries=%zu bytes=%zu\n",
                             create ? "native" : "vkd3d", cache->size(), cache->bytes());
            write_effect_bytecode(c, out, errors, hit->bytes.data(), uint32_t(hit->bytes.size()),
                                  hit->diagnostics.c_str());
            return;
        }
        if (disk) {
            if (auto hit = disk->find(key)) {
                if (trace_shader_sources())
                    std::fprintf(stderr, "[d3dx-effect-cache] disk-hit backend=%s\n",
                                 key.native ? "native" : "vkd3d");
                cache->insert(key, hit->bytes.data(), hit->bytes.size(), hit->diagnostics.c_str());
                write_effect_bytecode(c, out, errors, hit->bytes.data(),
                                      uint32_t(hit->bytes.size()), hit->diagnostics.c_str());
                return;
            }
            if (trace_shader_sources())
                std::fprintf(stderr, "[d3dx-effect-cache] disk-miss backend=%s\n",
                             key.native ? "native" : "vkd3d");
        }
        if (trace_shader_sources())
            std::fprintf(stderr, "[d3dx-effect-cache] miss backend=%s entries=%zu bytes=%zu\n",
                         create ? "native" : "vkd3d", cache->size(), cache->bytes());
    } else {
        cache = nullptr;
        disk = nullptr;
    }
    if (!force_vkd3d && !replay) {
        if (create) {
            LOGV("ID3DXEffectCompiler::CompileEffect: native d3dx9_40 backend");
            if (trace_shader_sources())
                std::fprintf(stderr,
                             "d3dx source: compile fx raw=%016llx backend=native flags=%08x\n",
                             (unsigned long long)compiler.source_id, flags);
            compile_native_effect(create, c, compiler, flags, out, errors, cache, disk, &key);
            return;
        }
    }
    LOGV("ID3DXEffectCompiler::CompileEffect: vkd3d backend%s", force_vkd3d ? " (forced)" : "");
    if (trace_shader_sources())
        std::fprintf(stderr, "d3dx source: compile fx raw=%016llx backend=vkd3d flags=%08x\n",
                     (unsigned long long)compiler.source_id, flags);

    vkd3d_shader_compile_option options[] = {
        {VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_2_1},
        {VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ORDER,
         unsigned(flags & kPackMatrixRowMajor
                      ? VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ROW_MAJOR
                      : VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_COLUMN_MAJOR)},
    };
    vkd3d_shader_preprocess_info preprocess{};
    preprocess.type = VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO;
    preprocess.pfn_open_include = effect_include_open;
    preprocess.pfn_close_include = effect_include_close;
    vkd3d_shader_hlsl_source_info hlsl{};
    hlsl.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    hlsl.next = &preprocess;
    hlsl.profile = "fx_2_0";
    vkd3d_shader_compile_info info{};
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &hlsl;
    info.source = {compiler.source.data(), compiler.source.size()};
    info.source_type = VKD3D_SHADER_SOURCE_HLSL;
    info.target_type = VKD3D_SHADER_TARGET_FX;
    info.options = options;
    info.option_count = std::size(options);
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    ShaderOutput compiled;
    int result = vkd3d_shader_compile(&info, &compiled.code, &compiled.messages);
    if (result < 0 || !compiled.code.code || !compiled.code.size ||
        compiled.code.size > std::numeric_limits<uint32_t>::max()) {
        const char *message = compiled.messages && *compiled.messages
                                  ? compiled.messages
                                  : "ID3DXEffectCompiler::CompileEffect: no effect bytecode";
        LOGW("ID3DXEffectCompiler::CompileEffect (vkd3d): %s", message);
        const uint32_t hr = result == VKD3D_ERROR_OUT_OF_MEMORY ? kEOutOfMemory : kEFail;
        record_effect_failure(c, compiler, "vkd3d", "compile", flags, hr);
        fail(c, hr, errors, message);
        return;
    }
    cache_effect_result(cache, disk, key, compiled.code.code, compiled.code.size,
                        compiled.messages);
    write_effect_bytecode(c, out, errors, compiled.code.code, uint32_t(compiled.code.size),
                          compiled.messages);
}
#endif
#endif
