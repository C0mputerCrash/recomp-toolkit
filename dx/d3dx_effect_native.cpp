#include "d3d_bridge_native_internal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace recomp::d3d {

namespace {

constexpr uint32_t kFxTag = 0xfeff0901u;

constexpr uint32_t kFxcScalar = 0u;
constexpr uint32_t kFxcVector = 1u;
constexpr uint32_t kFxcMatrixRows = 2u;
constexpr uint32_t kFxcMatrixColumns = 3u;
constexpr uint32_t kFxcObject = 4u;
constexpr uint32_t kFxcStruct = 5u;

constexpr uint32_t kFxtBool = 1u;
constexpr uint32_t kFxtInt = 2u;
constexpr uint32_t kFxtFloat = 3u;
constexpr uint32_t kFxtString = 4u;
constexpr uint32_t kFxtTexture = 5u;
constexpr uint32_t kFxtTextureCube = 9u;
constexpr uint32_t kFxtSampler = 10u;
constexpr uint32_t kFxtSamplerLast = 14u;

constexpr uint32_t kD3dxrsBool = 0u;
constexpr uint32_t kD3dxrsInt4 = 1u;
constexpr uint32_t kD3dxrsFloat4 = 2u;
constexpr uint32_t kD3dxrsSampler = 3u;

constexpr uint32_t kHParam = 0x01000000u;
constexpr uint32_t kHTech = 0x02000000u;
constexpr uint32_t kHPass = 0x03000000u;
constexpr uint32_t kHAnnot = 0x04000000u;
constexpr uint32_t kHChild = 0x05000000u;
constexpr uint32_t kHMask = 0xff000000u;

constexpr uint32_t kKParam = 0u;
constexpr uint32_t kKTech = 1u;
constexpr uint32_t kKPass = 2u;
constexpr uint32_t kKAnnot = 3u;
constexpr uint32_t kKElem = 4u;

constexpr uint32_t kFxsFvf = 122u;
constexpr uint32_t kFxsVertexShader = 146u;
constexpr uint32_t kFxsPixelShader = 147u;
constexpr uint32_t kFxsSamplerTexture = 164u;
constexpr uint32_t kFxsSamplerFirst = 165u;
constexpr uint32_t kFxsSamplerLast = 177u;
constexpr uint32_t kFxsSetSampler = 178u;

constexpr uint32_t kD3dtsTexture0 = 16u;
constexpr uint32_t kFxParamShared = 1u;
constexpr uint32_t kD3dPoolDefault = 0u;

constexpr std::array<uint32_t, 103> kRenderStates = {
    7,   8,   9,   14,  15,  16,  19,  20,  22,  23,  24,  25,  26,  27,  28,  29,  34,  35,
    36,  37,  38,  48,  52,  53,  54,  55,  56,  57,  58,  59,  60,  128, 129, 130, 131, 132,
    133, 134, 135, 198, 199, 200, 201, 202, 203, 204, 205, 136, 137, 139, 140, 141, 142, 143,
    145, 146, 147, 148, 151, 152, 154, 155, 166, 156, 157, 158, 159, 160, 161, 162, 163, 165,
    167, 168, 170, 171, 172, 173, 174, 175, 176, 178, 179, 180, 181, 182, 183, 184, 185, 186,
    187, 188, 189, 190, 191, 192, 193, 194, 195, 206, 207, 208, 209,
};

constexpr std::array<uint32_t, 18> kStageStates = {
    1, 26, 2, 3, 4, 27, 5, 6, 28, 7, 8, 9, 10, 11, 22, 23, 24, 32,
};

constexpr uint32_t kSetValue = 0u;
constexpr uint32_t kSetBool = 1u;
constexpr uint32_t kSetBoolArray = 2u;
constexpr uint32_t kSetInt = 3u;
constexpr uint32_t kSetIntArray = 4u;
constexpr uint32_t kSetFloat = 5u;
constexpr uint32_t kSetFloatArray = 6u;
constexpr uint32_t kSetVector = 7u;
constexpr uint32_t kSetVectorArray = 8u;
constexpr uint32_t kSetMatrix = 9u;
constexpr uint32_t kSetMatrixArray = 10u;
constexpr uint32_t kSetMatrixPointerArray = 11u;
constexpr uint32_t kSetMatrixTranspose = 12u;
constexpr uint32_t kSetMatrixTransposeArray = 13u;
constexpr uint32_t kSetMatrixTransposePointerArray = 14u;
constexpr uint32_t kSetLast = kSetMatrixTransposePointerArray;

constexpr uint32_t kReadFloat = 0u;
constexpr uint32_t kReadInt = 1u;
constexpr uint32_t kReadBool = 2u;
constexpr uint32_t kReadValue = 3u;
constexpr uint32_t kReadFloatArray = 4u;
constexpr uint32_t kReadIntArray = 5u;
constexpr uint32_t kReadBoolArray = 6u;
constexpr uint32_t kReadVector = 7u;
constexpr uint32_t kReadVectorArray = 8u;
constexpr uint32_t kReadMatrix = 9u;
constexpr uint32_t kReadMatrixArray = 10u;
constexpr uint32_t kReadMatrixTranspose = 11u;
constexpr uint32_t kReadMatrixTransposeArray = 12u;
constexpr uint32_t kReadString = 13u;
constexpr uint32_t kReadTexture = 14u;

constexpr uint32_t kMaxNesting = 32u;
constexpr size_t kMaxNodes = 4096u;
constexpr uint32_t kMaxSamplerStates = 256u;

std::atomic<uint32_t> g_next_effect{1u};
std::atomic<uint32_t> g_next_pool{1u};
std::atomic<uint64_t> g_next_version{1u};

uint64_t next_version() {
    return g_next_version.fetch_add(1u, std::memory_order_relaxed);
}

struct FxError {
    StatusCode code = StatusCode::Ok;
    std::string message;
    explicit operator bool() const {
        return code != StatusCode::Ok;
    }
};

FxError invalid_data(const std::string &msg) {
    return {StatusCode::InvalidData, msg};
}

FxError invalid_arg(const std::string &msg) {
    return {StatusCode::InvalidArgument, msg};
}

FxError unsupported(const char *op, const std::string &msg) {
    return {StatusCode::Unsupported, std::string(op) + ": " + msg};
}

Status failed(const char *op, const FxError &e) {
    return err_status(e.code, std::string(op) + ": " + e.message);
}

Status invalid_call(const char *op) {
    return err_status(StatusCode::InvalidArgument, op);
}

bool rd_u32(const uint8_t *data, size_t len, size_t offset, uint32_t &out, FxError &err) {
    if (offset > len || len - offset < 4u) {
        err = invalid_data("u32 read past effect end");
        return false;
    }
    std::memcpy(&out, data + offset, 4u);
    return true;
}

bool texture_type(uint32_t t) {
    return t >= kFxtTexture && t <= kFxtTextureCube;
}

uint64_t effect_fingerprint(const uint8_t *bytes, size_t len) {
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < len; ++i) {
        hash ^= uint64_t(bytes[i]);
        hash *= 0x100000001b3ull;
    }
    return hash;
}

std::vector<uint8_t> trim_nul(const uint8_t *data, size_t len) {
    size_t nul = 0;
    while (nul < len && data[nul] != 0)
        ++nul;
    return std::vector<uint8_t>(data, data + nul);
}

// ============================================================================
// Preshader (FXLC / CLIT / PRES)
// ============================================================================

namespace preshader {

constexpr uint32_t kFourccFxlc = 0x434c5846u;
constexpr uint32_t kFourccClit = 0x54494c43u;
constexpr uint32_t kFourccPres = 0x53455250u;

constexpr uint32_t kOpMask = 0x7ff00000u;
constexpr uint32_t kOpShift = 20u;
constexpr uint32_t kScalarFlag = 0x80000000u;
constexpr uint32_t kNcompMask = 0x0000ffffu;

constexpr size_t kTableCount = 8u;
constexpr uint32_t kTableImmed = 1u;
constexpr uint32_t kTableConst = 2u;
constexpr uint32_t kTableInput = 3u;
constexpr uint32_t kTableOConst = 4u;
constexpr uint32_t kTableOBConst = 5u;
constexpr uint32_t kTableOIConst = 6u;
constexpr uint32_t kTableTemp = 7u;

constexpr size_t kMaxInputs = 3u;
constexpr uint32_t kMaxTableComponents = 4096u * 4u;

struct Operand {
    uint32_t table = 0;
    uint32_t offset = 0;
    bool has_index = false;
    uint32_t index_table = 0;
    uint32_t index_offset = 0;
};

struct Ins {
    uint32_t op = 0;
    bool scalar = false;
    uint32_t count = 0;
    uint32_t num_inputs = 0;
    std::array<Operand, kMaxInputs> inputs{};
    Operand output{};
};

struct Preshader {
    std::vector<Ins> ins;
    std::vector<double> literals;
    std::array<uint32_t, kTableCount> components{};

    std::vector<uint32_t> output_registers() const {
        std::set<uint32_t> regs;
        for (const auto &i : ins) {
            if (i.output.table == kTableOConst) {
                const uint32_t cnt = i.op == 0x500u ? 1u : i.count;
                for (uint32_t c = 0; c < cnt; ++c)
                    regs.insert((i.output.offset + c) / 4u);
            }
        }
        return std::vector<uint32_t>(regs.begin(), regs.end());
    }

    size_t registers(uint32_t table) const {
        return (size_t(components[table]) + 3u) / 4u;
    }
};

bool comment_blocks(const uint8_t *code, size_t len, size_t start,
                    std::vector<std::pair<size_t, size_t>> &out, FxError &err) {
    out.clear();
    if ((len % 4u) != 0) {
        err = invalid_data("preshader is not DWORD aligned");
        return false;
    }
    size_t p = start;
    while (p + 4u <= len) {
        uint32_t tok = 0;
        if (!rd_u32(code, len, p, tok, err))
            return false;
        if ((tok & 0xffffu) != 0xfffeu)
            break;
        const size_t words = (tok >> 16) & 0x7fffu;
        const size_t bytes = words * 4u;
        if (bytes > len - (p + 4u)) {
            err = invalid_data("preshader comment overruns blob");
            return false;
        }
        out.emplace_back(p, bytes);
        p += 4u + bytes;
    }
    return true;
}

bool find_block(const uint8_t *code, size_t len, uint32_t fourcc,
                std::optional<std::pair<size_t, size_t>> &out, FxError &err) {
    out.reset();
    std::vector<std::pair<size_t, size_t>> blocks;
    if (!comment_blocks(code, len, 4u, blocks, err))
        return false;
    for (const auto &[offset, size] : blocks) {
        if (size < 4u)
            continue;
        uint32_t tag = 0;
        if (!rd_u32(code, len, offset + 4u, tag, err))
            return false;
        if (tag == fourcc) {
            out = {offset + 8u, size - 4u};
            return true;
        }
    }
    return true;
}

bool shader_preshader(const uint8_t *code, size_t len,
                      std::optional<std::pair<const uint8_t *, size_t>> &out, FxError &err) {
    out.reset();
    std::optional<std::pair<size_t, size_t>> found;
    if (!find_block(code, len, kFourccPres, found, err))
        return false;
    if (!found.has_value() || found->second == 0)
        return true;
    out = {code + found->first, found->second};
    return true;
}

bool read_literals(const uint8_t *code, size_t len, std::vector<double> &out, FxError &err) {
    out.clear();
    std::optional<std::pair<size_t, size_t>> found;
    if (!find_block(code, len, kFourccClit, found, err))
        return false;
    if (!found.has_value())
        return true;
    const auto [start, size] = *found;
    if (size < 4u) {
        err = invalid_data("CLIT block has no literal count");
        return false;
    }
    uint32_t count = 0;
    if (!rd_u32(code, len, start, count, err))
        return false;
    const size_t avail = (size - 4u) / 8u;
    if (count > avail) {
        err = invalid_data("CLIT literal count exceeds block");
        return false;
    }
    out.resize(count);
    for (uint32_t i = 0; i < count; ++i)
        std::memcpy(&out[i], code + start + 4u + size_t(i) * 8u, 8u);
    return true;
}

bool parse_reg(uint32_t word, uint32_t &out, FxError &err) {
    if (word >= 1u && word <= 7u) {
        out = word;
        return true;
    }
    err = unsupported("Preshader",
                      "preshader register table " + std::to_string(word) + " is unsupported");
    return false;
}

bool parse_operand(const std::vector<uint32_t> &words, size_t &at, Operand &out, FxError &err) {
    if (at >= words.size()) {
        err = invalid_data("preshader operand truncated");
        return false;
    }
    const uint32_t relative = words[at++];
    out = {};
    if (relative != 0) {
        if (relative != 1u) {
            err = unsupported("Preshader", "preshader relative addressing flag " +
                                               std::to_string(relative) + " is unsupported");
            return false;
        }
        if (at + 2u > words.size()) {
            err = invalid_data("preshader index operand truncated");
            return false;
        }
        if (!parse_reg(words[at++], out.index_table, err))
            return false;
        out.index_offset = words[at++];
        out.has_index = true;
    }
    if (at + 2u > words.size()) {
        err = invalid_data("preshader register operand truncated");
        return false;
    }
    if (!parse_reg(words[at++], out.table, err))
        return false;
    out.offset = words[at++];
    return true;
}

std::optional<uint32_t> op_inputs(uint32_t op) {
    switch (op) {
    case 0x100u:
    case 0x101u:
    case 0x103u:
    case 0x104u:
    case 0x105u:
    case 0x106u:
    case 0x107u:
    case 0x108u:
    case 0x109u:
    case 0x10au:
    case 0x10bu:
    case 0x10cu:
        return 1u;
    case 0x200u:
    case 0x201u:
    case 0x202u:
    case 0x203u:
    case 0x204u:
    case 0x205u:
    case 0x206u:
    case 0x208u:
    case 0x500u:
        return 2u;
    case 0x300u:
    case 0x301u:
        return 3u;
    default:
        return std::nullopt;
    }
}

bool bump(std::array<uint32_t, kTableCount> &components, uint32_t table, uint32_t end,
          FxError &err) {
    if (end > kMaxTableComponents) {
        err = invalid_data("preshader register span exceeds the allocation bound");
        return false;
    }
    if (table == kTableOBConst || table == kTableOIConst) {
        err = unsupported("Preshader",
                          "preshader boolean and integer register tables are not implemented");
        return false;
    }
    if (table >= kTableCount) {
        err = unsupported("Preshader", "preshader table " + std::to_string(table) + " unsupported");
        return false;
    }
    components[table] = std::max(components[table], end);
    return true;
}

bool parse(const uint8_t *code, size_t len, Preshader &out, FxError &err) {
    out = {};
    if (len < 4u) {
        err = invalid_data("preshader shorter than a version token");
        return false;
    }
    uint32_t version = 0;
    if (!rd_u32(code, len, 0, version, err))
        return false;
    if ((version >> 16) != 0x4658u || ((version >> 8) & 0xffu) != 2u) {
        err = unsupported("Preshader", "preshader version is unsupported");
        return false;
    }
    std::optional<std::pair<size_t, size_t>> fxlc;
    if (!find_block(code, len, kFourccFxlc, fxlc, err))
        return false;
    if (!fxlc.has_value()) {
        err = unsupported("Preshader", "preshader has no FXLC block");
        return false;
    }
    const auto [start, size] = *fxlc;
    if (size < 4u) {
        err = invalid_data("FXLC block has no instruction count");
        return false;
    }
    if (!read_literals(code, len, out.literals, err))
        return false;
    uint32_t count = 0;
    if (!rd_u32(code, len, start, count, err))
        return false;
    if (count > 4096u) {
        err = invalid_data("preshader instruction count is unreasonable");
        return false;
    }
    const size_t payload = (size - 4u) / 4u;
    std::vector<uint32_t> words(payload);
    if (payload > 0)
        std::memcpy(words.data(), code + start + 4u, payload * 4u);

    size_t at = 0;
    out.ins.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        if (at + 2u > words.size()) {
            err = invalid_data("preshader instruction truncated");
            return false;
        }
        const uint32_t raw = words[at++];
        const uint32_t nin = words[at++];
        const uint32_t op = (raw & kOpMask) >> kOpShift;
        const uint32_t ncomp = raw & kNcompMask;
        if (ncomp < 1u || ncomp > 4u) {
            err = invalid_data("preshader component count is out of range");
            return false;
        }
        if (nin > kMaxInputs) {
            err = unsupported("Preshader", "preshader input count is unsupported");
            return false;
        }
        const auto expected = op_inputs(op);
        if (!expected.has_value()) {
            err = unsupported("Preshader", "preshader opcode is unsupported");
            return false;
        }
        if (nin != *expected) {
            err = invalid_data("preshader opcode input count is invalid");
            return false;
        }
        Ins ins{};
        ins.op = op;
        ins.scalar = (raw & kScalarFlag) != 0;
        ins.count = ncomp;
        ins.num_inputs = nin;
        for (uint32_t slot = 0; slot < nin; ++slot) {
            if (!parse_operand(words, at, ins.inputs[slot], err))
                return false;
            if (ins.inputs[slot].has_index) {
                err = unsupported("Preshader", "preshader relative addressing is not implemented");
                return false;
            }
            const uint32_t lane = (ins.scalar && slot == 0) ? 0u : (ncomp - 1u);
            if (ins.inputs[slot].offset > UINT32_MAX - lane - 1u) {
                err = invalid_data("preshader operand span overflow");
                return false;
            }
            if (!bump(out.components, ins.inputs[slot].table, ins.inputs[slot].offset + lane + 1u,
                      err))
                return false;
        }
        if (!parse_operand(words, at, ins.output, err))
            return false;
        if (ins.output.has_index) {
            err =
                unsupported("Preshader", "preshader relative output addressing is not implemented");
            return false;
        }
        const uint32_t out_span = op == 0x500u ? 1u : ncomp;
        if (ins.output.offset > UINT32_MAX - out_span) {
            err = invalid_data("preshader output span overflow");
            return false;
        }
        if (!bump(out.components, ins.output.table, ins.output.offset + out_span, err))
            return false;
        out.ins.push_back(ins);
    }
    return true;
}

bool read_component(const Preshader &ps, const std::vector<std::array<float, 4>> &inputs,
                    const std::vector<float> &output, const std::vector<float> &temp,
                    const Operand &op, uint32_t component, double &val, FxError &err) {
    if (op.has_index) {
        err = unsupported("Preshader", "preshader relative addressing is not implemented");
        return false;
    }
    if (op.offset > UINT32_MAX - component) {
        err = invalid_data("preshader operand offset overflow");
        return false;
    }
    const uint32_t off = op.offset + component;
    switch (op.table) {
    case kTableImmed:
        if (off >= ps.literals.size()) {
            err = invalid_data("preshader literal read is out of bounds");
            return false;
        }
        val = ps.literals[off];
        return true;
    case kTableConst:
    case kTableInput: {
        const size_t reg = off / 4u;
        const size_t lane = off % 4u;
        if (reg >= inputs.size()) {
            err = invalid_data("preshader input register read is out of bounds");
            return false;
        }
        val = double(inputs[reg][lane]);
        return true;
    }
    case kTableOConst: {
        if (off >= output.size()) {
            err = invalid_data("preshader output register read is out of bounds");
            return false;
        }
        val = output[off];
        return true;
    }
    case kTableTemp: {
        if (off >= temp.size()) {
            err = invalid_data("preshader temporary read is out of bounds");
            return false;
        }
        val = temp[off];
        return true;
    }
    case kTableOBConst:
    case kTableOIConst:
        err = unsupported("Preshader",
                          "preshader boolean and integer register tables are not implemented");
        return false;
    default:
        err = unsupported("Preshader", "preshader table is unsupported");
        return false;
    }
}

bool write_component(std::vector<float> &output, std::vector<float> &temp, const Operand &op,
                     uint32_t component, double raw, FxError &err) {
    const float val = float(raw);
    if (op.has_index) {
        err = unsupported("Preshader", "preshader relative addressing is not implemented");
        return false;
    }
    if (op.offset > UINT32_MAX - component) {
        err = invalid_data("preshader output offset overflow");
        return false;
    }
    const uint32_t off = op.offset + component;
    if (op.table == kTableOConst) {
        if (off >= output.size()) {
            err = invalid_data("preshader output register write is out of bounds");
            return false;
        }
        output[off] = val;
        return true;
    }
    if (op.table == kTableTemp) {
        if (off >= temp.size()) {
            err = invalid_data("preshader temporary write is out of bounds");
            return false;
        }
        temp[off] = val;
        return true;
    }
    if (op.table == kTableOBConst || op.table == kTableOIConst) {
        err = unsupported("Preshader",
                          "preshader boolean and integer register tables are not implemented");
        return false;
    }
    err = unsupported("Preshader", "preshader output table is unsupported");
    return false;
}

bool eval_op(uint32_t op, const std::array<double, kMaxInputs> &a, double &out, FxError &err) {
    switch (op) {
    case 0x100u:
        out = a[0];
        return true;
    case 0x101u:
        out = -a[0];
        return true;
    case 0x103u:
        out = 1.0 / a[0];
        return true;
    case 0x104u:
        out = a[0] - std::floor(a[0]);
        return true;
    case 0x105u:
        out = std::pow(2.0, a[0]);
        return true;
    case 0x106u: {
        const double v = std::fabs(a[0]);
        out = v == 0.0 ? 0.0 : std::log2(v);
        return true;
    }
    case 0x107u: {
        const double v = std::fabs(a[0]);
        out = v == 0.0 ? std::numeric_limits<double>::infinity() : (1.0 / std::sqrt(v));
        return true;
    }
    case 0x108u:
        out = std::sin(a[0]);
        return true;
    case 0x109u:
        out = std::cos(a[0]);
        return true;
    case 0x10au:
        out = std::asin(a[0]);
        return true;
    case 0x10bu:
        out = std::acos(a[0]);
        return true;
    case 0x10cu:
        out = std::atan(a[0]);
        return true;
    case 0x200u:
        out = std::fmin(a[0], a[1]);
        return true;
    case 0x201u:
        out = std::fmax(a[0], a[1]);
        return true;
    case 0x202u:
        out = a[0] < a[1] ? 1.0 : 0.0;
        return true;
    case 0x203u:
        out = a[0] >= a[1] ? 1.0 : 0.0;
        return true;
    case 0x204u:
        out = a[0] + a[1];
        return true;
    case 0x205u:
        out = a[0] * a[1];
        return true;
    case 0x206u:
        out = std::atan2(a[0], a[1]);
        return true;
    case 0x208u:
        out = a[0] / a[1];
        return true;
    case 0x300u:
        out = a[0] >= 0.0 ? a[1] : a[2];
        return true;
    case 0x301u:
        out = a[0] != 0.0 ? a[1] : a[2];
        return true;
    default:
        err = unsupported("Preshader", "preshader opcode is unsupported");
        return false;
    }
}

bool evaluate(const Preshader &ps, const std::vector<std::array<float, 4>> &inputs,
              std::vector<float> &output, FxError &err) {
    static thread_local std::vector<float> temp;
    temp.assign(ps.registers(kTableTemp) * 4u, 0.f);
    output.assign(ps.registers(kTableOConst) * 4u, 0.f);
    for (const auto &ins : ps.ins) {
        if (ins.op == 0x500u) {
            double sum = 0.0;
            for (uint32_t c = 0; c < ins.count; ++c) {
                double left = 0.0, right = 0.0;
                if (!read_component(ps, inputs, output, temp, ins.inputs[0], ins.scalar ? 0u : c,
                                    left, err) ||
                    !read_component(ps, inputs, output, temp, ins.inputs[1], c, right, err))
                    return false;
                sum += left * right;
            }
            if (!write_component(output, temp, ins.output, 0u, sum, err))
                return false;
            continue;
        }
        std::array<double, 4> results{};
        for (uint32_t c = 0; c < ins.count; ++c) {
            std::array<double, kMaxInputs> args{};
            for (uint32_t slot = 0; slot < ins.num_inputs; ++slot) {
                const uint32_t lane = (ins.scalar && slot == 0) ? 0u : c;
                if (!read_component(ps, inputs, output, temp, ins.inputs[slot], lane, args[slot],
                                    err))
                    return false;
            }
            if (!eval_op(ins.op, args, results[c], err))
                return false;
        }
        for (uint32_t c = 0; c < ins.count; ++c) {
            if (!write_component(output, temp, ins.output, c, results[c], err))
                return false;
        }
    }
    return true;
}

} // namespace preshader

// ============================================================================
// Effect Data Model
// ============================================================================

struct EfxType {
    uint32_t type_ = 0;
    uint32_t class_ = 0;
    uint32_t rows = 0;
    uint32_t cols = 0;
    uint32_t elements = 0;
    std::vector<uint8_t> name;
    std::vector<uint8_t> semantic;
    std::vector<EfxType> members;
    uint32_t bytes = 0;

    bool object_type() const {
        return class_ == kFxcObject;
    }
    bool sampler() const {
        return class_ == kFxcObject && type_ >= kFxtSampler && type_ <= kFxtSamplerLast;
    }
    bool texture() const {
        return class_ == kFxcObject && texture_type(type_);
    }
    uint32_t count() const {
        return elements == 0 ? 1u : elements;
    }
};

struct EfxState;

struct EfxValue {
    enum class Kind : uint8_t { Numeric, Object, Sampler };
    Kind kind = Kind::Numeric;
    std::vector<uint8_t> numeric;
    std::vector<uint32_t> objects;
    std::vector<EfxState> sampler;
};

enum class RegisterShape : uint8_t {
    Copy,
    Transpose4x4,
    Vector,
    General,
    InvalidClass,
    InvalidSpan,
    InvalidType
};

struct RegisterLayout {
    size_t needed = 0;
    uint32_t rows = 1;
    uint32_t cols = 1;
    uint32_t stride = 1;
    uint32_t param_type = 0;
    uint8_t lanes = 0;
    bool columns = false;
    RegisterShape shape = RegisterShape::General;

    size_t index(size_t element, size_t reg, size_t lane) const {
        const size_t base = element * rows * cols;
        return columns ? (base + lane * cols + reg) : (base + reg * cols + lane);
    }

    float convert_u32(uint32_t word) const {
        if (param_type == kFxtFloat) {
            float f = 0.f;
            std::memcpy(&f, &word, 4u);
            return f;
        }
        if (param_type == kFxtInt)
            return float(static_cast<int32_t>(word));
        if (param_type == kFxtBool)
            return word != 0 ? 1.f : 0.f;
        return 0.f;
    }

    bool write(const uint8_t *data, size_t data_len, float *out, size_t out_floats,
               FxError &err) const {
        if (needed > data_len) {
            err = invalid_data("shader constant data is too short");
            return false;
        }
        const size_t regs = out_floats / 4u;
        if (shape == RegisterShape::Copy) {
            std::memcpy(out, data, out_floats * 4u);
            return true;
        }
        if (shape == RegisterShape::Vector) {
            std::memcpy(out, data, 4u);
            out[1] = out[2] = out[3] = 0.f;
            if (lanes >= 2u)
                std::memcpy(out + 1, data + 4u, 4u);
            if (lanes == 3u)
                std::memcpy(out + 2, data + 8u, 4u);
            return true;
        }
        if (shape == RegisterShape::Transpose4x4) {
            size_t r = 0;
            for (; r + 4u <= regs; r += 4u) {
                for (size_t col = 0; col < 4u; ++col)
                    for (size_t row = 0; row < 4u; ++row)
                        std::memcpy(out + r * 4u + col * 4u + row,
                                    data + r * 16u + row * 16u + col * 4u, 4u);
            }
            for (; r < regs; ++r) {
                const size_t base = (r / 4u * 16u + (r % 4u)) * 4u;
                for (size_t lane = 0; lane < 4u; ++lane) {
                    float v = 0.f;
                    std::memcpy(&v, data + base + lane * 16u, 4u);
                    out[r * 4u + lane] = v;
                }
            }
            return true;
        }
        std::fill_n(out, out_floats, 0.f);
        if (needed > 0) {
            const size_t valid = columns ? cols : rows;
            const size_t step = columns ? size_t(cols) * 4u : 4u;
            for (size_t r = 0; r < regs; ++r) {
                const size_t element = r / stride;
                const size_t reg = r % stride;
                if (reg >= valid)
                    continue;
                size_t idx = index(element, reg, 0) * 4u;
                for (size_t lane = 0; lane < lanes; ++lane) {
                    uint32_t word = 0;
                    std::memcpy(&word, data + idx, 4u);
                    if (param_type == kFxtFloat) {
                        std::memcpy(&out[r * 4u + lane], &word, 4u);
                    } else {
                        out[r * 4u + lane] = convert_u32(word);
                    }
                    idx += step;
                }
            }
        }
        return true;
    }
};

struct ShaderBinding {
    uint32_t param, register_set, register_index, register_count;
};

struct CompiledPreshader {
    preshader::Preshader program;
    std::vector<ShaderBinding> constants;
    std::vector<size_t> params;
    std::vector<RegisterLayout> layouts;
    std::vector<uint32_t> outputs;
    std::vector<std::array<float, 4>> inputs = std::vector<std::array<float, 4>>(256u);
    bool has_cached = false;
    uint32_t cached_effect_id = 0;
    uint64_t cached_stamp = 0;
    std::vector<float> cached_values;
};

struct EfxState {
    uint32_t op = 0;
    uint32_t index = 0;
    EfxType type_{};
    EfxValue value{};
    std::optional<std::vector<uint8_t>> shader;
    std::optional<std::vector<uint8_t>> preshader;
    std::optional<std::vector<uint8_t>> referenced;
    std::optional<std::vector<uint8_t>> selector;

    mutable bool preshader_init = false;
    mutable std::shared_ptr<CompiledPreshader> preshader_program;
    mutable FxError preshader_error{};

    mutable bool selector_init = false;
    mutable std::shared_ptr<CompiledPreshader> selector_program;
    mutable FxError selector_error{};

    mutable bool deps_init = false;
    mutable std::optional<std::vector<size_t>> deps;

    mutable bool ref_param_init = false;
    mutable std::optional<size_t> referenced_param;
};

struct EfxParam {
    EfxType type_{};
    EfxValue value{};
    uint32_t flags = 0;
    std::vector<uint32_t> annotations;
    uint64_t version = 0;
    std::optional<size_t> pool_slot;
    std::shared_ptr<std::atomic<uint64_t>> pool_version;
};

// Device calls of a state list. States with a fixed value are resolved once, the
// others name the state to evaluate.
struct EfxStep {
    enum class Kind : uint8_t { Evaluate, Render, Stage, Sampler };
    Kind kind = Kind::Evaluate;
    uint32_t index = 0, state = 0, value = 0;
};
struct EfxPlan {
    bool ready = false;
    std::vector<EfxStep> all;
    std::vector<uint32_t> varying; // states whose value can change after BeginPass
};

struct EfxPass {
    std::vector<uint8_t> name;
    std::shared_ptr<std::vector<EfxState>> states;
    std::vector<uint32_t> annotations;
    mutable EfxPlan plan;
};

struct EfxTechnique {
    std::vector<uint8_t> name;
    std::vector<EfxPass> passes;
    std::vector<uint32_t> annotations;
};

struct EfxObject {
    std::vector<uint8_t> data;
    std::vector<uint8_t> param;

    mutable bool ctab_init = false;
    mutable std::vector<CtabConstInfo> ctab;
    mutable FxError ctab_error{};

    mutable bool saved_outputs_init = false;
    mutable std::vector<uint32_t> saved_outputs;
    mutable FxError saved_outputs_error{};

    mutable bool ctab_params_init = false;
    mutable std::vector<ShaderBinding> bindings;
    mutable FxError ctab_params_error{};

    mutable bool preshader_init = false;
    mutable std::shared_ptr<CompiledPreshader> preshader;
    mutable FxError preshader_error{};

    mutable std::vector<RegisterLayout> layouts;

    mutable uint64_t const_version = 0;
    // The effect's parameter layout and shader table are immutable after loading.
    // Unknown state dependencies keep the original per-state evaluation path.
    mutable bool dependencies_initialized = false;
    mutable bool dependencies_known = false;
    mutable std::vector<size_t> constant_dependencies;
    mutable std::vector<size_t> sampler_dependencies;
    mutable std::vector<EfxPlan> sampler_plans;
};

struct ParamShape {
    std::vector<uint8_t> name;
    uint32_t type_ = 0;
    uint32_t class_ = 0;
    uint32_t rows = 0;
    uint32_t cols = 0;
    uint32_t elements = 0;
    std::vector<ParamShape> members;

    static ParamShape of(const EfxType &t) {
        ParamShape s{};
        s.name = t.name;
        s.type_ = t.type_;
        s.class_ = t.class_;
        s.rows = t.rows;
        s.cols = t.cols;
        s.elements = t.elements;
        s.members.reserve(t.members.size());
        for (const auto &m : t.members)
            s.members.push_back(of(m));
        return s;
    }

    bool matches(const EfxType &t) const {
        if (name != t.name || type_ != t.type_ || class_ != t.class_ || rows != t.rows ||
            cols != t.cols || elements != t.elements || members.size() != t.members.size())
            return false;
        for (size_t i = 0; i < members.size(); ++i)
            if (!members[i].matches(t.members[i]))
                return false;
        return true;
    }
};

struct PoolEntry {
    ParamShape shape;
    std::vector<uint8_t> value;
    std::vector<uint32_t> objects;
    std::set<uint32_t> members;
    std::shared_ptr<std::atomic<uint64_t>> version;
};

struct PoolState {
    std::optional<uint32_t> device_id;
    std::vector<std::optional<PoolEntry>> entries;
    std::map<std::vector<uint8_t>, std::vector<size_t>> names;
    std::vector<size_t> free_slots;

    const PoolEntry *slot(size_t s) const {
        if (s >= entries.size() || !entries[s].has_value())
            return nullptr;
        return &*entries[s];
    }

    PoolEntry *slot_mut(size_t s) {
        if (s >= entries.size() || !entries[s].has_value())
            return nullptr;
        return &*entries[s];
    }

    std::optional<size_t> find_slot(const EfxType &t) const {
        const auto it = names.find(t.name);
        if (it == names.end())
            return std::nullopt;
        for (size_t s : it->second) {
            if (const PoolEntry *e = slot(s); e && e->shape.matches(t))
                return s;
        }
        return std::nullopt;
    }

    size_t insert(const EfxType &t, std::vector<uint8_t> value, std::vector<uint32_t> objects,
                  uint32_t member, uint64_t version) {
        PoolEntry entry{};
        entry.shape = ParamShape::of(t);
        entry.value = std::move(value);
        entry.objects = std::move(objects);
        entry.members.insert(member);
        entry.version = std::make_shared<std::atomic<uint64_t>>(version);
        size_t s = 0;
        if (!free_slots.empty()) {
            s = free_slots.back();
            free_slots.pop_back();
            entries[s] = std::move(entry);
        } else {
            s = entries.size();
            entries.push_back(std::move(entry));
        }
        names[t.name].push_back(s);
        return s;
    }

    void remove_member(uint32_t id) {
        for (size_t s = 0; s < entries.size(); ++s) {
            if (!entries[s].has_value())
                continue;
            entries[s]->members.erase(id);
            if (!entries[s]->members.empty())
                continue;
            const auto name = entries[s]->shape.name;
            entries[s].reset();
            free_slots.push_back(s);
            if (auto it = names.find(name); it != names.end()) {
                auto &vec = it->second;
                vec.erase(std::remove(vec.begin(), vec.end(), s), vec.end());
                if (vec.empty())
                    names.erase(it);
            }
        }
    }
};

struct PoolMutexState {
    std::mutex mutex;
    PoolState state;
};

struct ChildLink {
    uint32_t parent = 0;
    uint32_t step = 0;
};

struct ChildState {
    uint32_t next = 0;
    std::map<uint32_t, ChildLink> links;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> cache;
};

enum class EffectBatchKind : uint8_t { None, BeginPass, Commit, ManagerChange };

struct EffectBatch {
    EffectBatchKind kind = EffectBatchKind::None;
    uint32_t pass_index = 0;
    bool active() const {
        return kind != EffectBatchKind::None;
    }
};

struct ParamTarget {
    std::shared_ptr<EfxType> ty;
    uint32_t flags = 0;
    uint32_t annotation_count = 0;
    std::optional<size_t> root;
    std::optional<size_t> annot;
    size_t offset = 0;
    std::optional<size_t> object;
};

struct EffectKeys {
    std::vector<uint32_t> render;
    std::vector<std::pair<uint32_t, uint32_t>> tss;
    std::vector<std::pair<uint32_t, uint32_t>> sampler;
    std::vector<uint32_t> transform;
    std::vector<uint32_t> textures;
    bool vertex_shader = false;
    bool pixel_shader = false;
    bool fvf = false;
    std::vector<std::pair<uint32_t, uint32_t>> vs_const_f;
    std::vector<std::pair<uint32_t, uint32_t>> ps_const_f;
};

struct CachedKeys {
    bool ok = false;
    EffectKeys keys;
    FxError error;
    std::unique_ptr<d3d9_gl::NativeStateBlock> block;
};

struct BytesHash {
    size_t operator()(const std::vector<uint8_t> &v) const noexcept {
        size_t h = 1469598103934665603ull;
        for (uint8_t b : v) {
            h ^= b;
            h *= 1099511628211ull;
        }
        return h;
    }
};

} // namespace

struct D3dxEffectPool {
    uint32_t id = 0;
    std::shared_ptr<PoolMutexState> state;

    D3dxEffectPool()
        : id(g_next_pool.fetch_add(1u, std::memory_order_relaxed)),
          state(std::make_shared<PoolMutexState>()) {}
};

// The names one shader or preshader blob reads. The blobs live as long as the
// effect and never change, so their address identifies them.
struct CtabNames {
    bool valid = false, preshader_valid = false;
    std::vector<CtabConstInfo> constants;
    std::optional<std::pair<const uint8_t *, size_t>> preshader;
};

struct D3dxEffect {
    uint32_t id = g_next_effect.fetch_add(1u, std::memory_order_relaxed);
    uint64_t source_hash = 0;
    uint32_t device_id = 0;
    std::vector<EfxParam> params;
    std::vector<uint64_t> versions; // of params, side by side for the checks before a draw
    std::vector<EfxTechnique> techniques;
    std::vector<EfxParam> annotations;
    std::unordered_map<uint32_t, EfxObject> objects;
    std::unordered_map<uint32_t, std::pair<bool, uint32_t>> shaders;
    std::shared_ptr<PoolMutexState> pool;
    uint32_t pool_id = 0;
    uint32_t technique = UINT32_MAX;
    int32_t pass = -1;
    bool started = false;
    uint32_t begin_flags = 0;
    uint32_t creation_flags = 0;
    // Points into saved_keys, whose blocks keep their masks between Begin calls.
    d3d9_gl::NativeStateBlock *saved = nullptr;
    bool lost = false;
    bool manager_mode = false;
    EffectBatch batch{};
    mutable ChildState children{};
    std::unordered_map<std::vector<uint8_t>, size_t, BytesHash> param_names;
    uint64_t pass_version = 0;
    // The device's texture bindings as the last BeginPass or CommitChanges left them.
    const D3d9Device *pass_device = nullptr;
    uint64_t pass_textures = 0;
    rust::Vec<D3dxEffectCommand> spare_commands;
    rust::Vec<float> spare_values;
    mutable std::unordered_map<uint32_t, ParamTarget> targets;
    // Recently used entries of targets.
    mutable std::array<std::pair<uint32_t, const ParamTarget *>, 64> recent_targets{};
    std::map<std::pair<uint32_t, bool>, CachedKeys> saved_keys;
    mutable bool texture_params_init = false;
    mutable std::vector<size_t> texture_params;
    mutable std::unordered_map<const uint8_t *, CtabNames> ctab_names;

    ~D3dxEffect() {
        if (pool) {
            std::lock_guard<std::mutex> lock(pool->mutex);
            pool->state.remove_member(id);
            pool.reset();
        }
    }

    D3dxEffect() = default;
    D3dxEffect(D3dxEffect &&) = default;
    D3dxEffect &operator=(D3dxEffect &&) = default;
};

namespace {

// ============================================================================
// FX 2.0 Parser
// ============================================================================

bool type_bytes(const EfxType &t, uint32_t &out, FxError &err) {
    switch (t.class_) {
    case kFxcScalar:
    case kFxcVector:
    case kFxcMatrixRows:
    case kFxcMatrixColumns: {
        const uint64_t total =
            uint64_t(4u) * uint64_t(t.rows) * uint64_t(t.cols) * uint64_t(t.count());
        if (total > UINT32_MAX) {
            err = invalid_data("parameter byte size overflow");
            return false;
        }
        out = uint32_t(total);
        return true;
    }
    case kFxcStruct: {
        uint64_t total = 0;
        for (const auto &m : t.members) {
            total += m.bytes;
            if (total > UINT32_MAX) {
                err = invalid_data("struct byte size overflow");
                return false;
            }
        }
        total *= t.count();
        if (total > UINT32_MAX) {
            err = invalid_data("struct byte size overflow");
            return false;
        }
        out = uint32_t(total);
        return true;
    }
    case kFxcObject: {
        const uint64_t total = uint64_t(4u) * uint64_t(t.count());
        if (total > UINT32_MAX) {
            err = invalid_data("object byte size overflow");
            return false;
        }
        out = uint32_t(total);
        return true;
    }
    default:
        err = invalid_data("unknown parameter class");
        return false;
    }
}

bool read_name(const uint8_t *body, size_t len, uint32_t offset, std::vector<uint8_t> &out,
               FxError &err) {
    out.clear();
    if (offset == 0)
        return true;
    uint32_t size = 0;
    if (!rd_u32(body, len, offset, size, err))
        return false;
    const size_t start = size_t(offset) + 4u;
    if (start > len || size > len - start) {
        err = invalid_data("name string runs past the effect");
        return false;
    }
    out = trim_nul(body + start, size);
    return true;
}

bool read_state(const uint8_t *body, size_t len, size_t at, EfxState &out, size_t &next,
                FxError &err);

bool read_type(const uint8_t *body, size_t len, uint32_t offset, uint32_t depth, EfxType &out,
               FxError &err) {
    if (depth > kMaxNesting) {
        err = unsupported("Parse", "parameter type nesting is too deep");
        return false;
    }
    out = {};
    const size_t base = offset;
    uint32_t name_off = 0, sem_off = 0;
    if (!rd_u32(body, len, base, out.type_, err) ||
        !rd_u32(body, len, base + 4u, out.class_, err) ||
        !rd_u32(body, len, base + 8u, name_off, err) ||
        !rd_u32(body, len, base + 12u, sem_off, err) ||
        !read_name(body, len, name_off, out.name, err) ||
        !read_name(body, len, sem_off, out.semantic, err) ||
        !rd_u32(body, len, base + 16u, out.elements, err))
        return false;
    if (out.type_ < 1u || out.type_ > 16u) {
        err = invalid_data("parameter type is not a D3DXPT value");
        return false;
    }
    switch (out.class_) {
    case kFxcScalar:
    case kFxcVector:
    case kFxcMatrixRows:
    case kFxcMatrixColumns: {
        uint32_t a = 0, b = 0;
        if (!rd_u32(body, len, base + 20u, a, err) || !rd_u32(body, len, base + 24u, b, err))
            return false;
        if (out.class_ == kFxcVector) {
            out.cols = a;
            out.rows = b;
        } else {
            out.rows = a;
            out.cols = b;
        }
        if (out.rows == 0 || out.cols == 0 || out.rows > 4u || out.cols > 4u) {
            err = invalid_data("parameter dimensions exceed four");
            return false;
        }
        break;
    }
    case kFxcObject:
        if (out.type_ < 4u || out.type_ > 16u) {
            err = unsupported("Parse", "object parameter type is unsupported");
            return false;
        }
        break;
    case kFxcStruct:
        err = unsupported("Parse", "struct effect parameters are unsupported");
        return false;
    default:
        err = invalid_data("parameter class is not a D3DXPC value");
        return false;
    }
    return type_bytes(out, out.bytes, err);
}

bool read_value(const uint8_t *body, size_t len, const EfxType &t, uint32_t offset, bool sampler,
                EfxValue &out, FxError &err) {
    out = {};
    if (t.class_ == kFxcObject && t.sampler() && sampler) {
        uint32_t count = 0;
        if (!rd_u32(body, len, offset, count, err))
            return false;
        if (count > kMaxSamplerStates) {
            err = unsupported("Parse", "sampler state count is unreasonable");
            return false;
        }
        out.kind = EfxValue::Kind::Sampler;
        out.sampler.reserve(count);
        size_t at = size_t(offset) + 4u;
        for (uint32_t i = 0; i < count; ++i) {
            EfxState st{};
            size_t next = 0;
            if (!read_state(body, len, at, st, next, err))
                return false;
            out.sampler.push_back(std::move(st));
            at = next;
        }
        return true;
    }
    const size_t start = offset;
    if (t.object_type()) {
        const size_t count = t.count();
        out.kind = EfxValue::Kind::Object;
        out.objects.resize(count);
        for (size_t i = 0; i < count; ++i) {
            if (!rd_u32(body, len, start + 4u * i, out.objects[i], err))
                return false;
        }
        return true;
    }
    if (start > len || t.bytes > len - start) {
        err = invalid_data("value runs past the effect");
        return false;
    }
    out.kind = EfxValue::Kind::Numeric;
    out.numeric.assign(body + start, body + start + t.bytes);
    return true;
}

bool read_state(const uint8_t *body, size_t len, size_t at, EfxState &out, size_t &next,
                FxError &err) {
    out = {};
    uint32_t type_off = 0, val_off = 0;
    if (!rd_u32(body, len, at, out.op, err) || !rd_u32(body, len, at + 4u, out.index, err) ||
        !rd_u32(body, len, at + 8u, type_off, err) || !rd_u32(body, len, at + 12u, val_off, err) ||
        !read_type(body, len, type_off, 0, out.type_, err) ||
        !read_value(body, len, out.type_, val_off, false, out.value, err))
        return false;
    next = at + 16u;
    return true;
}

bool read_annotations(const uint8_t *body, size_t len, size_t &at, uint32_t count,
                      std::vector<EfxParam> &annotations, std::vector<uint32_t> &out,
                      FxError &err) {
    if (count > kMaxNodes) {
        err = unsupported("Parse", "annotation count is unreasonable");
        return false;
    }
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t type_off = 0, val_off = 0;
        if (!rd_u32(body, len, at, type_off, err) || !rd_u32(body, len, at + 4u, val_off, err))
            return false;
        at += 8u;
        EfxParam a{};
        if (!read_type(body, len, type_off, 0, a.type_, err) ||
            !read_value(body, len, a.type_, val_off, false, a.value, err))
            return false;
        out.push_back(uint32_t(annotations.size()));
        annotations.push_back(std::move(a));
    }
    return true;
}

bool parse_effect(const uint8_t *blob, size_t blob_len, D3dxEffect &effect, FxError &err) {
    if (blob_len < 8u) {
        err = invalid_data("effect is shorter than its header");
        return false;
    }
    uint32_t tag = 0, start32 = 0;
    if (!rd_u32(blob, blob_len, 0, tag, err) || !rd_u32(blob, blob_len, 4u, start32, err))
        return false;
    if (tag != kFxTag) {
        err = unsupported("Parse", "effect is not a compiled fx_2_0 blob");
        return false;
    }
    const uint8_t *body = blob + 8u;
    const size_t body_len = blob_len - 8u;
    size_t at = start32;
    uint32_t nparams = 0, ntech = 0, nshader = 0, nobjects = 0;
    if (!rd_u32(body, body_len, at, nparams, err) || !rd_u32(body, body_len, at + 4u, ntech, err) ||
        !rd_u32(body, body_len, at + 8u, nshader, err) ||
        !rd_u32(body, body_len, at + 12u, nobjects, err))
        return false;
    (void)nshader;
    (void)nobjects;
    at += 16u;
    if (nparams > kMaxNodes || ntech > kMaxNodes) {
        err = unsupported("Parse", "effect header counts are unreasonable");
        return false;
    }

    D3dxEffect parsed{};
    parsed.source_hash = effect_fingerprint(blob, blob_len);
    parsed.technique = ntech > 0 ? 0u : UINT32_MAX;
    parsed.params.reserve(nparams);
    for (uint32_t i = 0; i < nparams; ++i) {
        uint32_t type_off = 0, val_off = 0, flags = 0, annot_count = 0;
        if (!rd_u32(body, body_len, at, type_off, err) ||
            !rd_u32(body, body_len, at + 4u, val_off, err) ||
            !rd_u32(body, body_len, at + 8u, flags, err) ||
            !rd_u32(body, body_len, at + 12u, annot_count, err))
            return false;
        at += 16u;
        EfxParam p{};
        p.flags = flags;
        if (!read_annotations(body, body_len, at, annot_count, parsed.annotations, p.annotations,
                              err) ||
            !read_type(body, body_len, type_off, 0, p.type_, err) ||
            !read_value(body, body_len, p.type_, val_off, true, p.value, err))
            return false;
        parsed.params.push_back(std::move(p));
    }

    parsed.techniques.reserve(ntech);
    for (uint32_t ti = 0; ti < ntech; ++ti) {
        uint32_t name_off = 0, nann = 0, npass = 0;
        if (!rd_u32(body, body_len, at, name_off, err) ||
            !rd_u32(body, body_len, at + 4u, nann, err) ||
            !rd_u32(body, body_len, at + 8u, npass, err))
            return false;
        at += 12u;
        EfxTechnique tech{};
        if (!read_name(body, body_len, name_off, tech.name, err) ||
            !read_annotations(body, body_len, at, nann, parsed.annotations, tech.annotations, err))
            return false;
        tech.passes.reserve(npass);
        for (uint32_t pi = 0; pi < npass; ++pi) {
            uint32_t pname_off = 0, pann = 0, nstate = 0;
            if (!rd_u32(body, body_len, at, pname_off, err) ||
                !rd_u32(body, body_len, at + 4u, pann, err) ||
                !rd_u32(body, body_len, at + 8u, nstate, err))
                return false;
            at += 12u;
            EfxPass pass{};
            if (!read_name(body, body_len, pname_off, pass.name, err) ||
                !read_annotations(body, body_len, at, pann, parsed.annotations, pass.annotations,
                                  err))
                return false;
            auto states = std::make_shared<std::vector<EfxState>>();
            states->reserve(nstate);
            for (uint32_t si = 0; si < nstate; ++si) {
                EfxState st{};
                size_t next = 0;
                if (!read_state(body, body_len, at, st, next, err))
                    return false;
                states->push_back(std::move(st));
                at = next;
            }
            pass.states = std::move(states);
            tech.passes.push_back(std::move(pass));
        }
        parsed.techniques.push_back(std::move(tech));
    }

    uint32_t nstrings = 0, nresources = 0;
    if (!rd_u32(body, body_len, at, nstrings, err) ||
        !rd_u32(body, body_len, at + 4u, nresources, err))
        return false;
    at += 8u;
    if (nstrings > kMaxNodes || nresources > kMaxNodes) {
        err = unsupported("Parse", "string or resource count is unreasonable");
        return false;
    }

    for (uint32_t i = 0; i < nstrings; ++i) {
        uint32_t id = 0, size = 0;
        if (!rd_u32(body, body_len, at, id, err) || !rd_u32(body, body_len, at + 4u, size, err))
            return false;
        at += 8u;
        if (at > body_len || size > body_len - at) {
            err = invalid_data("string data runs past the effect");
            return false;
        }
        EfxObject obj{};
        obj.data.assign(body + at, body + at + size);
        parsed.objects[id] = std::move(obj);
        at += size + ((4u - (size & 3u)) & 3u);
    }

    for (uint32_t i = 0; i < nresources; ++i) {
        uint32_t tech_idx = 0, idx = 0, element = 0, state_idx = 0, usage = 0, size = 0;
        if (!rd_u32(body, body_len, at, tech_idx, err) ||
            !rd_u32(body, body_len, at + 4u, idx, err) ||
            !rd_u32(body, body_len, at + 8u, element, err) ||
            !rd_u32(body, body_len, at + 12u, state_idx, err) ||
            !rd_u32(body, body_len, at + 16u, usage, err) ||
            !rd_u32(body, body_len, at + 20u, size, err))
            return false;
        at += 24u;
        if (at > body_len || size > body_len - at) {
            err = invalid_data("resource data runs past the effect");
            return false;
        }
        std::vector<uint8_t> data(body + at, body + at + size);
        at += size + ((4u - (size & 3u)) & 3u);

        EfxState *state = nullptr;
        if (tech_idx == UINT32_MAX) {
            if (idx >= parsed.params.size()) {
                err = invalid_data("resource names a parameter that does not exist");
                return false;
            }
            EfxParam &param = parsed.params[idx];
            if (element != UINT32_MAX) {
                if (param.type_.elements > 1u) {
                    err = unsupported("Parse", "sampler parameter arrays are unsupported");
                    return false;
                }
                if (element >= std::max(param.type_.elements, 1u)) {
                    err =
                        invalid_data("resource element index exceeds the parameter element count");
                    return false;
                }
            }
            if (param.value.kind != EfxValue::Kind::Sampler) {
                err = invalid_data("resource names a non-sampler parameter");
                return false;
            }
            if (state_idx >= param.value.sampler.size()) {
                err = invalid_data("resource names a sampler state that does not exist");
                return false;
            }
            state = &param.value.sampler[state_idx];
        } else {
            if (tech_idx >= parsed.techniques.size()) {
                err = invalid_data("resource names a technique that does not exist");
                return false;
            }
            auto &tech = parsed.techniques[tech_idx];
            if (idx >= tech.passes.size()) {
                err = invalid_data("resource names a pass that does not exist");
                return false;
            }
            auto &pass = tech.passes[idx];
            if (!pass.states || state_idx >= pass.states->size()) {
                err = invalid_data("resource names a pass state that does not exist");
                return false;
            }
            state = &(*pass.states)[state_idx];
        }

        if (usage == 0 && state->type_.class_ != kFxcObject) {
            state->preshader = std::move(data);
            continue;
        }

        if (state->value.kind != EfxValue::Kind::Object) {
            err = invalid_data("object state has a non-object value");
            return false;
        }
        const auto &ids = state->value.objects;
        uint32_t id = 0;
        if (element == UINT32_MAX) {
            if (ids.empty()) {
                err = invalid_data("object state has no object id");
                return false;
            }
            id = ids[0];
        } else {
            if (element >= ids.size()) {
                err = invalid_data("resource element index exceeds the object array");
                return false;
            }
            id = ids[element];
        }

        if (usage == 0) {
            state->shader = std::move(data);
        } else if (usage == 1u) {
            state->referenced = trim_nul(data.data(), data.size());
        } else if (usage == 2u) {
            if (data.size() < 4u) {
                err = invalid_data("array selector is shorter than its name field");
                return false;
            }
            uint32_t str_size = 0;
            if (!rd_u32(data.data(), data.size(), 0, str_size, err))
                return false;
            if (str_size > data.size() - 4u) {
                err = invalid_data("array selector name runs past the blob");
                return false;
            }
            state->referenced = trim_nul(data.data() + 4u, str_size);
            state->selector = std::move(data);
        } else {
            err = unsupported("Parse", "resource usage is unsupported");
            return false;
        }

        if (state->op == kFxsSetSampler)
            continue;

        EfxObject &obj = parsed.objects[id];
        if (usage == 0)
            obj.data = state->shader.value_or(std::vector<uint8_t>{});
        else if (usage == 1u || usage == 2u)
            obj.param = state->referenced.value_or(std::vector<uint8_t>{});
    }

    for (auto &param : parsed.params) {
        if (!param.type_.texture())
            continue;
        if (param.value.kind == EfxValue::Kind::Object)
            std::fill(param.value.objects.begin(), param.value.objects.end(), 0u);
    }

    for (size_t i = 0; i < parsed.params.size(); ++i)
        parsed.param_names.emplace(parsed.params[i].type_.name, i);

    effect = std::move(parsed);
    return true;
}

// ============================================================================
// Helpers: CTAB, Handles, Type Conversion, Pool Access
// ============================================================================

bool parse_ctab(const uint8_t *code, size_t len, std::vector<CtabConstInfo> &out, FxError &err) {
    StatusCode sc = StatusCode::Ok;
    std::string msg;
    if (!ctab_constants(code, len, out, sc, msg)) {
        err = {sc, msg};
        return false;
    }
    for (auto &c : out)
        c.elements = std::max(c.elements, 1u);
    return true;
}

const std::vector<CtabConstInfo> *object_ctab(const EfxObject &object, FxError &err) {
    if (!object.ctab_init) {
        object.ctab_init = true;
        FxError e{};
        if (!parse_ctab(object.data.data(), object.data.size(), object.ctab, e))
            object.ctab_error = std::move(e);
    }
    if (object.ctab_error) {
        err = object.ctab_error;
        return nullptr;
    }
    return &object.ctab;
}

std::optional<uint32_t> handle_index(uint32_t handle, uint32_t tag) {
    if ((handle & kHMask) == tag)
        return handle & 0x00ffffffu;
    return std::nullopt;
}

uint32_t pass_handle(uint32_t tech, uint32_t pass) {
    return kHPass | ((tech & 0xfffu) << 12) | (pass & 0xfffu);
}

std::optional<std::pair<uint32_t, uint32_t>> pass_parts(uint32_t handle) {
    if ((handle & kHMask) != kHPass)
        return std::nullopt;
    const uint32_t body = handle & 0x00ffffffu;
    return std::make_pair(body >> 12, body & 0xfffu);
}

uint32_t convert_word(uint32_t input, uint32_t word, uint32_t target) {
    if (target == kFxtBool) {
        bool truth = false;
        if (input == kFxtFloat) {
            float f = 0.f;
            std::memcpy(&f, &word, 4u);
            truth = f != 0.f;
        } else {
            truth = word != 0u;
        }
        return truth ? 1u : 0u;
    }
    if (target == kFxtInt) {
        if (input == kFxtBool)
            return word != 0u ? 1u : 0u;
        if (input == kFxtFloat) {
            float f = 0.f;
            std::memcpy(&f, &word, 4u);
            return static_cast<uint32_t>(static_cast<int32_t>(f));
        }
        return word;
    }
    float val = 0.f;
    if (input == kFxtBool)
        val = word != 0u ? 1.f : 0.f;
    else if (input == kFxtInt)
        val = float(static_cast<int32_t>(word));
    else
        std::memcpy(&val, &word, 4u);
    uint32_t bits = 0;
    std::memcpy(&bits, &val, 4u);
    return bits;
}

uint32_t setter_input_type(uint32_t setter) {
    if (setter == kSetBool || setter == kSetBoolArray)
        return kFxtBool;
    if (setter == kSetInt || setter == kSetIntArray)
        return kFxtInt;
    return kFxtFloat;
}

bool setter_applies(uint32_t setter, uint32_t cls) {
    switch (setter) {
    case kSetBool:
    case kSetInt:
    case kSetFloat:
        return cls == kFxcScalar;
    case kSetVector:
        return cls != kFxcMatrixRows && cls != kFxcMatrixColumns;
    case kSetValue:
    case kSetBoolArray:
    case kSetIntArray:
    case kSetFloatArray:
    case kSetVectorArray:
    case kSetMatrix:
    case kSetMatrixArray:
    case kSetMatrixPointerArray:
    case kSetMatrixTranspose:
    case kSetMatrixTransposeArray:
    case kSetMatrixTransposePointerArray:
        return true;
    default:
        return false;
    }
}

std::optional<size_t> setter_element_words(uint32_t setter) {
    switch (setter) {
    case kSetBool:
    case kSetBoolArray:
    case kSetInt:
    case kSetIntArray:
    case kSetFloat:
    case kSetFloatArray:
        return 1u;
    case kSetVector:
    case kSetVectorArray:
        return 4u;
    case kSetMatrix:
    case kSetMatrixArray:
    case kSetMatrixPointerArray:
    case kSetMatrixTranspose:
    case kSetMatrixTransposeArray:
    case kSetMatrixTransposePointerArray:
        return 16u;
    default:
        return std::nullopt;
    }
}

bool matrix_transpose(uint32_t setter) {
    return setter == kSetMatrixTranspose || setter == kSetMatrixTransposeArray ||
           setter == kSetMatrixTransposePointerArray;
}

void write_matrix(uint8_t *dst, size_t dst_len, size_t rows, size_t cols, const uint32_t *src,
                  bool transpose, uint32_t input, uint32_t target) {
    for (size_t r = 0; r < rows; ++r) {
        for (size_t c = 0; c < cols; ++c) {
            const size_t sr = transpose ? c : r;
            const size_t sc = transpose ? r : c;
            if (sr < 4u && sc < 4u) {
                const size_t at = (r * cols + c) * 4u;
                if (at + 4u <= dst_len) {
                    const uint32_t word = convert_word(input, src[sr * 4u + sc], target);
                    std::memcpy(dst + at, &word, 4u);
                }
            }
        }
    }
}

bool resolve_node(const EfxType &ty, const std::vector<uint32_t> &path, EfxType &out_node,
                  size_t &out_offset, std::optional<size_t> &out_object) {
    EfxType node = ty;
    size_t offset = 0;
    std::optional<size_t> object;
    for (uint32_t step32 : path) {
        const size_t step = step32;
        if (node.class_ == kFxcObject) {
            if (node.elements > 1u && step < node.elements) {
                object = step;
                node.elements = 1u;
                continue;
            }
            return false;
        }
        if (node.elements > 1u) {
            if (step >= node.elements)
                return false;
            const size_t elem_bytes = node.bytes / node.elements;
            offset += step * elem_bytes;
            node.elements = 1u;
            continue;
        }
        if (node.class_ == kFxcStruct) {
            if (step >= node.members.size())
                return false;
            size_t base = 0;
            for (size_t i = 0; i < step; ++i)
                base += node.members[i].bytes;
            offset += base;
            node = node.members[step];
            continue;
        }
        return false;
    }
    out_node = std::move(node);
    out_offset = offset;
    out_object = object;
    return true;
}

bool effect_resolve_handle(const D3dxEffect &effect, uint32_t handle, size_t &root,
                           std::vector<uint32_t> &path) {
    if ((handle & kHMask) == kHParam) {
        const auto idx = handle_index(handle, kHParam);
        if (!idx.has_value() || *idx >= effect.params.size())
            return false;
        root = *idx;
        path.clear();
        return true;
    }
    if ((handle & kHMask) == kHChild) {
        const auto it = effect.children.links.find(handle);
        if (it == effect.children.links.end())
            return false;
        if (!effect_resolve_handle(effect, it->second.parent, root, path))
            return false;
        path.push_back(it->second.step);
        return true;
    }
    return false;
}

uint32_t effect_child_handle(const D3dxEffect &effect, uint32_t parent, uint32_t step) {
    const auto key = std::make_pair(parent, step);
    if (const auto it = effect.children.cache.find(key); it != effect.children.cache.end())
        return it->second;
    const uint32_t slot = effect.children.next++;
    const uint32_t handle = kHChild | slot;
    effect.children.links[handle] = {parent, step};
    effect.children.cache[key] = handle;
    return handle;
}

const EfxParam *effect_param(const D3dxEffect &effect, uint32_t handle) {
    const auto idx = handle_index(handle, kHParam);
    if (!idx.has_value() || *idx >= effect.params.size())
        return nullptr;
    return &effect.params[*idx];
}

const EfxTechnique *effect_technique(const D3dxEffect &effect, uint32_t handle) {
    const auto idx = handle_index(handle, kHTech);
    if (!idx.has_value() || *idx >= effect.techniques.size())
        return nullptr;
    return &effect.techniques[*idx];
}

const EfxPass *effect_pass(const D3dxEffect &effect, uint32_t handle) {
    const auto parts = pass_parts(handle);
    if (!parts.has_value())
        return nullptr;
    const auto [ti, pi] = *parts;
    if (ti >= effect.techniques.size() || pi >= effect.techniques[ti].passes.size())
        return nullptr;
    return &effect.techniques[ti].passes[pi];
}

std::optional<ParamTarget> effect_resolve_target(const D3dxEffect &effect, uint32_t handle) {
    if ((handle & kHMask) == kHAnnot) {
        const auto idx = handle_index(handle, kHAnnot);
        if (!idx.has_value() || *idx >= effect.annotations.size())
            return std::nullopt;
        const auto &p = effect.annotations[*idx];
        ParamTarget t{};
        t.ty = std::make_shared<EfxType>(p.type_);
        t.flags = p.flags;
        t.annotation_count = uint32_t(p.annotations.size());
        t.annot = size_t(*idx);
        return t;
    }
    size_t root = 0;
    std::vector<uint32_t> path;
    if (!effect_resolve_handle(effect, handle, root, path))
        return std::nullopt;
    const auto &p = effect.params[root];
    EfxType node{};
    size_t offset = 0;
    std::optional<size_t> object;
    if (!resolve_node(p.type_, path, node, offset, object))
        return std::nullopt;
    ParamTarget t{};
    t.ty = std::make_shared<EfxType>(std::move(node));
    t.flags = p.flags;
    t.annotation_count = uint32_t(p.annotations.size());
    t.root = root;
    t.offset = offset;
    t.object = object;
    return t;
}

const ParamTarget *effect_target(const D3dxEffect &effect, uint32_t handle) {
    auto &recent = effect.recent_targets[handle & 63u];
    if (recent.second && recent.first == handle)
        return recent.second;
    if (const auto it = effect.targets.find(handle); it != effect.targets.end()) {
        recent = {handle, &it->second};
        return &it->second;
    }
    auto resolved = effect_resolve_target(effect, handle);
    if (!resolved.has_value())
        return nullptr;
    if (effect.targets.size() >= 4096u) {
        effect.targets.clear();
        effect.recent_targets.fill({});
    }
    auto [it, _] = effect.targets.emplace(handle, std::move(*resolved));
    return &it->second;
}

std::optional<size_t> effect_find_param_index(const D3dxEffect &effect,
                                              const std::vector<uint8_t> &name) {
    const auto it = effect.param_names.find(name);
    if (it == effect.param_names.end())
        return std::nullopt;
    return it->second;
}

std::optional<size_t> effect_referenced_index(const D3dxEffect &effect, const EfxState &state) {
    if (!state.ref_param_init) {
        state.ref_param_init = true;
        if (state.referenced.has_value())
            state.referenced_param = effect_find_param_index(effect, *state.referenced);
    }
    return state.referenced_param;
}

bool effect_shared(const D3dxEffect &effect, size_t index) {
    return index < effect.params.size() && (effect.params[index].flags & kFxParamShared) != 0;
}

void effect_set_version(D3dxEffect &effect, size_t index, uint64_t version) {
    if (effect.versions.size() != effect.params.size())
        effect.versions.resize(effect.params.size());
    effect.params[index].version = effect.versions[index] = version;
}

uint64_t effect_param_version(const D3dxEffect &effect, size_t index) {
    if (!effect.pool)
        return index < effect.versions.size() ? effect.versions[index] : 0;
    const auto &p = effect.params[index];
    if (p.pool_version)
        return std::max(p.version, p.pool_version->load(std::memory_order_acquire));
    return p.version;
}

bool effect_pool_current(const D3dxEffect &effect, size_t index) {
    const auto &p = effect.params[index];
    return p.pool_version && p.pool_version->load(std::memory_order_acquire) == p.version;
}

template <typename F> bool effect_with_numeric(const D3dxEffect &effect, size_t index, F &&fn) {
    if (index >= effect.params.size())
        return false;
    const auto &p = effect.params[index];
    if (effect_pool_current(effect, index) && p.value.kind == EfxValue::Kind::Numeric) {
        fn(p.value.numeric.data(), p.value.numeric.size());
        return true;
    }
    if (effect_shared(effect, index) && p.pool_slot.has_value() && effect.pool) {
        std::lock_guard<std::mutex> lock(effect.pool->mutex);
        if (const PoolEntry *e = effect.pool->state.slot(*p.pool_slot)) {
            fn(e->value.data(), e->value.size());
            return true;
        }
    }
    if (p.value.kind == EfxValue::Kind::Numeric) {
        fn(p.value.numeric.data(), p.value.numeric.size());
        return true;
    }
    return false;
}

bool effect_pool_value(const D3dxEffect &effect, size_t index, std::vector<uint8_t> &out) {
    return effect_with_numeric(
        effect, index, [&](const uint8_t *data, size_t len) { out.assign(data, data + len); });
}

std::vector<uint32_t> effect_pool_objects(const D3dxEffect &effect, size_t index) {
    if (index >= effect.params.size())
        return {};
    const auto &p = effect.params[index];
    if (effect_shared(effect, index) && p.pool_slot.has_value() && effect.pool) {
        std::lock_guard<std::mutex> lock(effect.pool->mutex);
        if (const PoolEntry *e = effect.pool->state.slot(*p.pool_slot))
            return e->objects;
    }
    if (p.value.kind == EfxValue::Kind::Object)
        return p.value.objects;
    return {};
}

uint32_t effect_pool_object(const D3dxEffect &effect, size_t index, size_t slot_idx) {
    if (index >= effect.params.size())
        return 0;
    const auto &p = effect.params[index];
    if (effect_shared(effect, index) && p.pool_slot.has_value() && effect.pool) {
        std::lock_guard<std::mutex> lock(effect.pool->mutex);
        if (const PoolEntry *e = effect.pool->state.slot(*p.pool_slot))
            return slot_idx < e->objects.size() ? e->objects[slot_idx] : 0u;
    }
    if (p.value.kind == EfxValue::Kind::Object)
        return slot_idx < p.value.objects.size() ? p.value.objects[slot_idx] : 0u;
    return 0u;
}

void effect_sync_shared(D3dxEffect &effect, std::optional<size_t> root) {
    if (!root.has_value() || !effect_shared(effect, *root) || !effect.pool)
        return;
    const size_t index = *root;
    auto &param = effect.params[index];
    if (param.value.kind == EfxValue::Kind::Numeric) {
        if (!param.pool_slot.has_value())
            return;
        if (param.version != 0 && param.pool_version &&
            param.pool_version->load(std::memory_order_acquire) == param.version)
            return;
        std::lock_guard<std::mutex> lock(effect.pool->mutex);
        const PoolEntry *e = effect.pool->state.slot(*param.pool_slot);
        if (!e)
            return;
        const uint64_t ver = e->version->load(std::memory_order_relaxed);
        if (param.version != 0 && ver == param.version)
            return;
        param.value.numeric = e->value;
        effect_set_version(effect, index, std::max(param.version, ver));
    } else if (param.value.kind == EfxValue::Kind::Object) {
        param.value.objects = effect_pool_objects(effect, index);
    }
}

void effect_publish_shared(D3dxEffect &effect, std::optional<size_t> root) {
    if (!root.has_value() || !effect_shared(effect, *root) || !effect.pool)
        return;
    const size_t index = *root;
    const auto &param = effect.params[index];
    if (!param.pool_slot.has_value())
        return;
    std::lock_guard<std::mutex> lock(effect.pool->mutex);
    if (PoolEntry *e = effect.pool->state.slot_mut(*param.pool_slot)) {
        if (param.value.kind == EfxValue::Kind::Numeric) {
            const size_t copy = std::min(e->value.size(), param.value.numeric.size());
            if (copy > 0)
                std::memcpy(e->value.data(), param.value.numeric.data(), copy);
        } else if (param.value.kind == EfxValue::Kind::Object) {
            e->objects = param.value.objects;
        }
        const uint64_t prev = e->version->load(std::memory_order_relaxed);
        e->version->store(std::max(prev, param.version), std::memory_order_release);
        return;
    }
    std::vector<uint8_t> val;
    std::vector<uint32_t> objs;
    if (param.value.kind == EfxValue::Kind::Numeric)
        val = param.value.numeric;
    else if (param.value.kind == EfxValue::Kind::Object)
        objs = param.value.objects;
    effect.pool->state.insert(param.type_, std::move(val), std::move(objs), effect.id,
                              param.version);
}

void effect_touch(D3dxEffect &effect, std::optional<size_t> root) {
    if (root.has_value())
        effect_set_version(effect, *root, next_version());
    effect_publish_shared(effect, root);
}

bool effect_target_numeric(const D3dxEffect &effect, const ParamTarget &target,
                           std::vector<uint8_t> &out) {
    std::vector<uint8_t> src;
    if (target.annot.has_value()) {
        const auto &v = effect.annotations[*target.annot].value;
        if (v.kind != EfxValue::Kind::Numeric)
            return false;
        src = v.numeric;
    } else if (target.root.has_value()) {
        if (effect.params[*target.root].value.kind != EfxValue::Kind::Numeric)
            return false;
        if (!effect_pool_value(effect, *target.root, src))
            return false;
    } else {
        return false;
    }
    const size_t len = target.ty->bytes;
    if (target.offset > src.size() || len > src.size() - target.offset)
        return false;
    out.assign(src.begin() + target.offset, src.begin() + target.offset + len);
    return true;
}

uint32_t effect_target_object(const D3dxEffect &effect, const ParamTarget &target) {
    if (target.annot.has_value()) {
        const auto &v = effect.annotations[*target.annot].value;
        return (v.kind == EfxValue::Kind::Object && !v.objects.empty()) ? v.objects[0] : 0u;
    }
    if (!target.root.has_value())
        return 0u;
    return effect_pool_object(effect, *target.root, target.object.value_or(0u));
}

std::optional<uint32_t> state_shader_object(const D3dxEffect &effect, const EfxState &state) {
    if (state.referenced.has_value()) {
        const auto idx = effect_referenced_index(effect, state);
        if (!idx.has_value())
            return std::nullopt;
        const auto &v = effect.params[*idx].value;
        if (v.kind == EfxValue::Kind::Object && !v.objects.empty())
            return v.objects[0];
        return std::nullopt;
    }
    if (state.value.kind == EfxValue::Kind::Object && !state.value.objects.empty())
        return state.value.objects[0];
    return std::nullopt;
}

const std::vector<uint32_t> *referenced_array_ids(const D3dxEffect &effect, const EfxState &state) {
    const auto idx = effect_referenced_index(effect, state);
    if (!idx.has_value())
        return nullptr;
    const auto &v = effect.params[*idx].value;
    if (v.kind != EfxValue::Kind::Object)
        return nullptr;
    return &v.objects;
}

uint8_t *target_numeric_mut(D3dxEffect &effect, const ParamTarget &target, size_t &len_out) {
    const size_t len = target.ty->bytes;
    if (target.annot.has_value()) {
        auto &v = effect.annotations[*target.annot].value;
        if (v.kind == EfxValue::Kind::Numeric && len <= v.numeric.size()) {
            len_out = len;
            return v.numeric.data();
        }
        return nullptr;
    }
    if (!target.root.has_value())
        return nullptr;
    auto &v = effect.params[*target.root].value;
    if (v.kind == EfxValue::Kind::Numeric && target.offset <= v.numeric.size() &&
        len <= v.numeric.size() - target.offset) {
        len_out = len;
        return v.numeric.data() + target.offset;
    }
    return nullptr;
}

bool set_float_fast(D3dxEffect &effect, uint32_t handle, uint32_t setter,
                    rust::Slice<const uint8_t> data) {
    size_t words = 0;
    if (setter == kSetMatrix || setter == kSetMatrixTranspose)
        words = 16u;
    else if (setter == kSetVector)
        words = 4u;
    else if (setter == kSetFloat)
        words = 1u;
    else
        return false;
    if (data.size() != words * 4u)
        return false;

    const ParamTarget *known = effect_target(effect, handle);
    if (!known)
        return false;
    const ParamTarget &target = *known;
    const EfxType &ty = *target.ty;
    bool class_ok = false;
    if (setter == kSetVector)
        class_ok = ty.class_ == kFxcScalar || ty.class_ == kFxcVector;
    else if (setter == kSetFloat)
        class_ok = ty.class_ == kFxcScalar;
    else
        class_ok = ty.class_ == kFxcScalar || ty.class_ == kFxcVector ||
                   ty.class_ == kFxcMatrixRows || ty.class_ == kFxcMatrixColumns;
    if (!target.root.has_value() || target.annot.has_value() || !class_ok ||
        ty.type_ != kFxtFloat || ty.count() != 1u || ty.rows < 1u || ty.rows > 4u || ty.cols < 1u ||
        ty.cols > 4u || ty.bytes < ty.rows * ty.cols * 4u)
        return false;

    const size_t root = *target.root;
    const size_t offset = target.offset;
    const size_t len = ty.bytes;
    const size_t rows = ty.rows;
    const size_t cols = ty.cols;

    if (effect.params[root].value.kind != EfxValue::Kind::Numeric)
        return false;
    const auto &cur = effect.params[root].value.numeric;
    if (offset > cur.size() || len > cur.size() - offset)
        return false;
    const bool whole = offset == 0 && len == cur.size();
    const size_t written = setter == kSetFloat ? 1u : (setter == kSetVector ? cols : rows * cols);
    if (!(whole && written * 4u == len))
        effect_sync_shared(effect, root);

    auto &bytes = effect.params[root].value.numeric;
    uint8_t *dst = bytes.data() + offset;
    if (setter == kSetMatrix && rows == 4u && cols == 4u) {
        std::memcpy(dst, data.data(), 64u);
    } else if (setter == kSetMatrix || setter == kSetMatrixTranspose) {
        const bool transpose = setter == kSetMatrixTranspose;
        for (size_t r = 0; r < rows; ++r) {
            for (size_t c = 0; c < cols; ++c) {
                const size_t sr = transpose ? c : r;
                const size_t sc = transpose ? r : c;
                std::memcpy(dst + (r * cols + c) * 4u, data.data() + (sr * 4u + sc) * 4u, 4u);
            }
        }
    } else {
        const size_t n = std::min(written, len / 4u) * 4u;
        std::memcpy(dst, data.data(), n);
    }
    effect_touch(effect, root);
    return true;
}

// ============================================================================
// Parameter Lookup & Path Parsing
// ============================================================================

struct PathSegment {
    bool is_element = false;
    std::vector<uint8_t> member;
    uint32_t index = 0;
};

bool split_path(const uint8_t *name, size_t len, std::vector<PathSegment> &out) {
    out.clear();
    size_t at = 0;
    while (at < len) {
        if (name[at] == '.' || name[at] == '[')
            return false;
        size_t end = at;
        while (end < len && name[end] != '.' && name[end] != '[')
            ++end;
        PathSegment seg{};
        seg.is_element = false;
        seg.member.assign(name + at, name + end);
        out.push_back(std::move(seg));
        at = end;
        while (at < len && name[at] == '[') {
            size_t close = at + 1u;
            while (close < len && name[close] != ']')
                ++close;
            if (close >= len || close == at + 1u)
                return false;
            uint32_t idx = 0;
            for (size_t i = at + 1u; i < close; ++i) {
                if (name[i] < '0' || name[i] > '9')
                    return false;
                const uint64_t next = uint64_t(idx) * 10u + uint64_t(name[i] - '0');
                if (next > UINT32_MAX)
                    return false;
                idx = uint32_t(next);
            }
            PathSegment es{};
            es.is_element = true;
            es.index = idx;
            out.push_back(es);
            at = close + 1u;
        }
        if (at < len) {
            if (name[at] != '.')
                return false;
            ++at;
        }
    }
    return !out.empty();
}

uint32_t find_param_path(const D3dxEffect &effect, uint32_t parent, const uint8_t *name, size_t len,
                         uint32_t) {
    std::vector<PathSegment> segs;
    if (!split_path(name, len, segs))
        return 0;
    uint32_t current = parent;
    bool first = true;
    for (const auto &seg : segs) {
        if (!seg.is_element) {
            if (first && parent == 0) {
                const auto idx = effect_find_param_index(effect, seg.member);
                if (!idx.has_value())
                    return 0;
                current = kHParam | uint32_t(*idx);
            } else {
                size_t root = 0;
                std::vector<uint32_t> path;
                if (!effect_resolve_handle(effect, current, root, path))
                    return 0;
                EfxType node{};
                size_t off = 0;
                std::optional<size_t> obj;
                if (!resolve_node(effect.params[root].type_, path, node, off, obj))
                    return 0;
                if (node.class_ != kFxcStruct)
                    return 0;
                std::optional<uint32_t> step;
                for (size_t i = 0; i < node.members.size(); ++i) {
                    if (node.members[i].name == seg.member) {
                        step = uint32_t(i);
                        break;
                    }
                }
                if (!step.has_value())
                    return 0;
                current = effect_child_handle(effect, current, *step);
            }
        } else {
            size_t root = 0;
            std::vector<uint32_t> path;
            if (!effect_resolve_handle(effect, current, root, path))
                return 0;
            EfxType node{};
            size_t off = 0;
            std::optional<size_t> obj;
            if (!resolve_node(effect.params[root].type_, path, node, off, obj))
                return 0;
            if (node.elements <= 1u || seg.index >= node.elements)
                return 0;
            current = effect_child_handle(effect, current, seg.index);
        }
        first = false;
    }
    return current;
}

// ============================================================================
// Validation, Preshader Compilation, State Application, and Effect Capture
// ============================================================================

bool sampler_state_parameter(const D3dxEffect &effect, const EfxState &state, size_t &idx_out,
                             FxError &err) {
    const std::vector<uint8_t> *name = nullptr;
    if (state.referenced.has_value()) {
        name = &*state.referenced;
    } else {
        if (state.value.kind != EfxValue::Kind::Object || state.value.objects.empty()) {
            err = invalid_data("set sampler state has no object id");
            return false;
        }
        const auto it = effect.objects.find(state.value.objects[0]);
        if (it == effect.objects.end()) {
            err = invalid_data("set sampler object is missing");
            return false;
        }
        name = &it->second.param;
    }
    const auto idx = effect_find_param_index(effect, *name);
    if (!idx.has_value()) {
        err = invalid_data("set sampler parameter is missing");
        return false;
    }
    if (effect.params[*idx].value.kind != EfxValue::Kind::Sampler) {
        err = invalid_data("set sampler parameter is not a sampler");
        return false;
    }
    idx_out = *idx;
    return true;
}

const std::vector<EfxState> *sampler_param_states(const D3dxEffect &effect, size_t index) {
    if (index >= effect.params.size() || effect.params[index].value.kind != EfxValue::Kind::Sampler)
        return nullptr;
    return &effect.params[index].value.sampler;
}

bool validate_state_references(const D3dxEffect &effect, const EfxState &state, FxError &err) {
    if (state.op == kFxsVertexShader || state.op == kFxsPixelShader) {
        if (state.selector.has_value()) {
            const auto *ids = referenced_array_ids(effect, state);
            if (!ids || ids->empty()) {
                err = invalid_data("array selector references a missing or empty shader array");
                return false;
            }
            for (uint32_t id : *ids) {
                const auto it = effect.objects.find(id);
                if (it == effect.objects.end() || it->second.data.empty()) {
                    err = invalid_data("array selector shader object is missing or empty");
                    return false;
                }
            }
        } else if (const auto id = state_shader_object(effect, state); id.has_value()) {
            const auto it = effect.objects.find(*id);
            if (it == effect.objects.end() || it->second.data.empty()) {
                err = invalid_data("pass shader object is missing or empty");
                return false;
            }
        }
        return true;
    }
    if (state.op == kFxsSamplerTexture) {
        if (state.referenced.has_value() &&
            !effect_find_param_index(effect, *state.referenced).has_value()) {
            err = invalid_data("texture parameter is missing");
            return false;
        }
        return true;
    }
    if (state.op == kFxsSetSampler) {
        size_t idx = 0;
        return sampler_state_parameter(effect, state, idx, err);
    }
    return true;
}

bool technique_supported(const D3dxEffect &effect, const EfxTechnique &tech, FxError &err) {
    for (const auto &pass : tech.passes) {
        if (!pass.states)
            continue;
        for (const auto &state : *pass.states) {
            if (state.op <= 102u) {
                if (state.op >= kRenderStates.size()) {
                    err = unsupported("ValidateTechnique", "render state operation is unsupported");
                    return false;
                }
                continue;
            }
            if (state.op >= 103u && state.op <= 120u) {
                if (state.op - 103u >= kStageStates.size() || state.index >= 8u) {
                    err =
                        unsupported("ValidateTechnique", "texture stage operation is unsupported");
                    return false;
                }
                continue;
            }
            if (state.op == 126u) {
                if (state.index >= 8u) {
                    err = unsupported("ValidateTechnique", "texture transform index out of range");
                    return false;
                }
                continue;
            }
            if (state.op == kFxsSamplerTexture) {
                if (state.index >= 16u) {
                    err = unsupported("ValidateTechnique", "texture stage is out of range");
                    return false;
                }
                if (!validate_state_references(effect, state, err))
                    return false;
                continue;
            }
            if (state.op == kFxsSetSampler ||
                (state.op >= kFxsSamplerFirst && state.op <= kFxsSamplerLast)) {
                if (state.index >= 16u) {
                    err = unsupported("ValidateTechnique", "sampler stage is out of range");
                    return false;
                }
                if (!validate_state_references(effect, state, err))
                    return false;
                continue;
            }
            if (state.op == kFxsVertexShader || state.op == kFxsPixelShader) {
                if (!validate_state_references(effect, state, err))
                    return false;
                continue;
            }
            if (state.op == kFxsFvf)
                continue;
            err =
                unsupported("ValidateTechnique", "effect state operation " +
                                                     std::to_string(state.op) + " is unsupported");
            return false;
        }
    }
    return true;
}

bool sampler_uses_name(const D3dxEffect &effect, size_t index, const std::vector<uint8_t> &name);

bool ctab_uses_name(const D3dxEffect &effect, const uint8_t *code, size_t len,
                    const std::vector<uint8_t> &name) {
    const auto [it, inserted] = effect.ctab_names.try_emplace(code);
    CtabNames &names = it->second;
    if (inserted) {
        FxError err{};
        names.valid = parse_ctab(code, len, names.constants, err);
        names.preshader_valid =
            names.valid && preshader::shader_preshader(code, len, names.preshader, err);
    }
    if (!names.valid)
        return true;
    for (const auto &c : names.constants) {
        if (c.name == name)
            return true;
        if (c.register_set == kD3dxrsSampler) {
            if (const auto idx = effect_find_param_index(effect, c.name);
                idx.has_value() && sampler_uses_name(effect, *idx, name))
                return true;
        }
    }
    if (!names.preshader_valid)
        return true;
    if (names.preshader.has_value())
        return ctab_uses_name(effect, names.preshader->first, names.preshader->second, name);
    return false;
}

bool state_uses_name(const D3dxEffect &effect, const EfxState &state,
                     const std::vector<uint8_t> &name) {
    if (state.referenced.has_value() && *state.referenced == name)
        return true;
    if (state.op == kFxsSetSampler) {
        size_t idx = 0;
        FxError err{};
        if (sampler_state_parameter(effect, state, idx, err)) {
            if (effect.params[idx].type_.name == name || sampler_uses_name(effect, idx, name))
                return true;
        }
    }
    if (state.op == kFxsVertexShader || state.op == kFxsPixelShader) {
        std::vector<uint32_t> ids;
        if (state.selector.has_value()) {
            if (const auto *list = referenced_array_ids(effect, state))
                ids = *list;
        } else if (const auto id = state_shader_object(effect, state); id.has_value()) {
            ids.push_back(*id);
        }
        for (uint32_t id : ids) {
            if (const auto it = effect.objects.find(id); it != effect.objects.end()) {
                if (ctab_uses_name(effect, it->second.data.data(), it->second.data.size(), name))
                    return true;
            }
        }
    }
    if (state.preshader.has_value()) {
        if (ctab_uses_name(effect, state.preshader->data(), state.preshader->size(), name))
            return true;
    }
    return false;
}

bool sampler_uses_name(const D3dxEffect &effect, size_t index, const std::vector<uint8_t> &name) {
    const auto *states = sampler_param_states(effect, index);
    if (!states)
        return false;
    for (const auto &st : *states)
        if (state_uses_name(effect, st, name))
            return true;
    return false;
}

RegisterLayout build_register_layout(const EfxParam &param, const CtabConstInfo &constant) {
    RegisterLayout layout{};
    const uint32_t rows = std::max(param.type_.rows, 1u);
    const uint32_t cols = std::max(param.type_.cols, 1u);
    const size_t count = constant.register_count;
    uint32_t stride = 0;
    if (constant.class_ == kFxcMatrixColumns)
        stride = constant.columns;
    else if (constant.class_ == kFxcMatrixRows)
        stride = constant.rows;
    else if (constant.class_ == kFxcScalar || constant.class_ == kFxcVector)
        stride = 1u;
    else {
        layout.shape = RegisterShape::InvalidClass;
        return layout;
    }
    if (stride == 0 || count > 256u || count > size_t(stride) * std::max(constant.elements, 1u)) {
        layout.shape = RegisterShape::InvalidSpan;
        return layout;
    }
    const bool columns = constant.class_ == kFxcMatrixColumns;
    const size_t lanes = columns ? std::min<size_t>({size_t(constant.rows), rows, size_t(4u)})
                                 : std::min<size_t>({size_t(constant.columns), cols, size_t(4u)});
    const size_t valid = columns ? cols : rows;
    if (lanes > 0 && valid > 0 && param.type_.type_ != kFxtFloat && param.type_.type_ != kFxtInt &&
        param.type_.type_ != kFxtBool) {
        layout.shape = RegisterShape::InvalidType;
        return layout;
    }
    const bool is_float = param.type_.type_ == kFxtFloat;
    RegisterShape shape = RegisterShape::General;
    if (is_float && lanes == 4u && stride == valid) {
        if (!columns && cols == 4u)
            shape = RegisterShape::Copy;
        else if (columns && rows == 4u && cols == 4u)
            shape = RegisterShape::Transpose4x4;
    }
    if (is_float && !columns && count == 1u && lanes > 0 && lanes < 4u)
        shape = RegisterShape::Vector;
    layout.rows = rows;
    layout.cols = cols;
    layout.stride = stride;
    layout.columns = columns;
    layout.lanes = uint8_t(lanes);
    layout.param_type = param.type_.type_;
    layout.shape = shape;
    if (lanes > 0) {
        for (size_t r = count; r-- > 0;) {
            if ((r % stride) < valid) {
                layout.needed = (layout.index(r / stride, r % stride, lanes - 1u) + 1u) * 4u;
                break;
            }
        }
    }
    return layout;
}

void build_ctab_layouts(const D3dxEffect &effect, const std::vector<CtabConstInfo> &ctab,
                        const std::vector<size_t> &params, std::vector<RegisterLayout> &out,
                        std::vector<ShaderBinding> &bindings) {
    bindings.reserve(ctab.size());
    out.reserve(ctab.size());
    for (size_t i = 0; i < ctab.size(); ++i) {
        const auto &c = ctab[i];
        bindings.push_back(
            {uint32_t(params[i]), c.register_set, c.register_index, c.register_count});
        out.push_back(build_register_layout(effect.params[params[i]], c));
    }
}

bool ctab_params(const D3dxEffect &effect, const std::vector<CtabConstInfo> &ctab, const char *what,
                 std::vector<size_t> &out, FxError &err) {
    out.clear();
    out.reserve(ctab.size());
    for (const auto &c : ctab) {
        const auto idx = effect_find_param_index(effect, c.name);
        if (!idx.has_value()) {
            err = invalid_data(std::string(what) + " parameter is missing");
            return false;
        }
        out.push_back(*idx);
    }
    return true;
}

bool constant_registers_into(const D3dxEffect &effect, size_t index, const RegisterLayout &entry,
                             float *out, size_t out_floats, FxError &err) {
    if (entry.shape >= RegisterShape::InvalidClass) {
        if (entry.shape == RegisterShape::InvalidClass)
            err = unsupported("BeginPass", "shader constant class is unsupported");
        else if (entry.shape == RegisterShape::InvalidSpan)
            err = invalid_data("shader constant register span is invalid");
        else
            err = unsupported("BeginPass", "shader constant type is unsupported");
        return false;
    }
    bool found = false;
    bool ok = false;
    found = effect_with_numeric(effect, index, [&](const uint8_t *data, size_t len) {
        ok = entry.write(data, len, out, out_floats, err);
    });
    if (!found) {
        err = invalid_data("shader constant parameter has no numeric value");
        return false;
    }
    return ok;
}

std::shared_ptr<CompiledPreshader> compile_preshader(const D3dxEffect &effect, const uint8_t *code,
                                                     size_t len, FxError &err) {
    auto compiled = std::make_shared<CompiledPreshader>();
    std::vector<CtabConstInfo> constants;
    if (!preshader::parse(code, len, compiled->program, err) ||
        !parse_ctab(code, len, constants, err) ||
        !ctab_params(effect, constants, "preshader input", compiled->params, err))
        return nullptr;
    build_ctab_layouts(effect, constants, compiled->params, compiled->layouts, compiled->constants);
    compiled->outputs = compiled->program.output_registers();
    return compiled;
}

bool ctab_inputs_with(const D3dxEffect &effect, CompiledPreshader &compiled, FxError &err) {
    float *flat = &compiled.inputs[0][0];
    const size_t flat_len = compiled.inputs.size() * 4u;
    for (size_t i = 0; i < compiled.constants.size(); ++i) {
        const auto &c = compiled.constants[i];
        if (c.register_set != kD3dxrsFloat4) {
            err = unsupported("Preshader", "input register set is unsupported");
            return false;
        }
        const size_t start = size_t(c.register_index) * 4u;
        const size_t count_f = size_t(c.register_count) * 4u;
        if (start > flat_len || count_f > flat_len - start) {
            err = invalid_data("preshader input register range is out of bounds");
            return false;
        }
        if (!constant_registers_into(effect, compiled.params[i], compiled.layouts[i], flat + start,
                                     count_f, err))
            return false;
    }
    return true;
}

bool evaluate_preshader(const D3dxEffect &effect, CompiledPreshader &compiled,
                        const std::vector<float> *&values_out, FxError &err) {
    if (compiled.has_cached && compiled.cached_effect_id == effect.id) {
        bool fresh = true;
        for (size_t idx : compiled.params) {
            if (effect_param_version(effect, idx) >= compiled.cached_stamp) {
                fresh = false;
                break;
            }
        }
        if (fresh) {
            values_out = &compiled.cached_values;
            return true;
        }
    }
    const uint64_t stamp = next_version();
    if (!ctab_inputs_with(effect, compiled, err))
        return false;
    compiled.has_cached = false;
    if (!preshader::evaluate(compiled.program, compiled.inputs, compiled.cached_values, err))
        return false;
    compiled.cached_effect_id = effect.id;
    compiled.cached_stamp = stamp;
    compiled.has_cached = true;
    values_out = &compiled.cached_values;
    return true;
}

bool run_state_preshader(const D3dxEffect &effect, bool &init,
                         std::shared_ptr<CompiledPreshader> &slot, FxError &cached_err,
                         const uint8_t *code, size_t len, const std::vector<float> *&values_out,
                         FxError &err) {
    if (!init) {
        init = true;
        FxError e{};
        slot = compile_preshader(effect, code, len, e);
        if (!slot)
            cached_err = std::move(e);
    }
    if (!slot) {
        err = cached_err;
        return false;
    }
    return evaluate_preshader(effect, *slot, values_out, err);
}

D3dxEffectCommand make_cmd(D3dxEffectCommandKind kind, uint32_t index, uint32_t state,
                           uint32_t value) {
    return {kind, index, state, value, 0u, 0u};
}

struct StateSink {
    bool is_commands = false;
    D3d9Device *device = nullptr;
    rust::Vec<D3dxEffectCommand> *commands = nullptr;
    rust::Vec<float> *values = nullptr;

    bool render_state(uint32_t state, uint32_t value, FxError &err) {
        if (!is_commands) {
            if (!device->native.state().set_render_state(state, value)) {
                err = invalid_data("render state is out of bounds");
                return false;
            }
            return true;
        }
        commands->push_back(make_cmd(D3dxEffectCommandKind::SetRenderState, 0, state, value));
        return true;
    }

    bool texture_stage_state(uint32_t stage, uint32_t state, uint32_t value, FxError &err) {
        if (!is_commands) {
            if (!device->native.state().set_texture_stage_state(stage, state, value)) {
                err = invalid_data("texture stage state is out of bounds");
                return false;
            }
            return true;
        }
        commands->push_back(
            make_cmd(D3dxEffectCommandKind::SetTextureStageState, stage, state, value));
        return true;
    }

    bool sampler_state(uint32_t sampler, uint32_t state, uint32_t value, FxError &err) {
        if (!is_commands) {
            if (!device->native.state().set_sampler_state(sampler, state, value)) {
                err = invalid_data("sampler state is out of bounds");
                return false;
            }
            return true;
        }
        commands->push_back(
            make_cmd(D3dxEffectCommandKind::SetSamplerState, sampler, state, value));
        return true;
    }

    bool fvf(uint32_t format, FxError &err) {
        if (!is_commands) {
            if (format == 0)
                return true;
            const auto decl = d3d9_create_fvf_declaration(*device, format);
            if (decl.status.code != StatusCode::Ok) {
                err = invalid_data(decl.status.message.c_str());
                return false;
            }
            const auto st = d3d9_set_fvf_binding(*device, decl.value, format);
            if (st.code != StatusCode::Ok) {
                err = invalid_data(st.message.c_str());
                return false;
            }
            return true;
        }
        commands->push_back(make_cmd(D3dxEffectCommandKind::SetFVF, 0, 0, format));
        return true;
    }

    bool transform(uint32_t state, const std::array<float, 16> &matrix, FxError &err) {
        if (!is_commands) {
            if (!device->native.state().set_transform(state, matrix.data(), 16u)) {
                err = invalid_data("texture transform is out of bounds");
                return false;
            }
            return true;
        }
        auto cmd = make_cmd(D3dxEffectCommandKind::SetTransform, 0, state, 0);
        cmd.offset = uint32_t(values->size());
        cmd.count = 16u;
        values->insert(values->end(), matrix.begin(), matrix.end());
        commands->push_back(cmd);
        return true;
    }

    bool texture(uint32_t stage, uint32_t id, FxError &err) {
        if (!is_commands) {
            if (!device->native.state().set_texture(stage, id)) {
                err = invalid_data("texture stage is out of bounds");
                return false;
            }
            return true;
        }
        commands->push_back(make_cmd(D3dxEffectCommandKind::SetTexture, stage, 0, id));
        return true;
    }

    bool shader(bool pixel, uint32_t handle, FxError &) {
        if (!is_commands) {
            device->native.state().bind_shader(pixel, handle);
            return true;
        }
        commands->push_back(make_cmd(pixel ? D3dxEffectCommandKind::SetPixelShader
                                           : D3dxEffectCommandKind::SetVertexShader,
                                     0, 0, handle));
        return true;
    }

    bool shader_constants(bool pixel, uint32_t start, const float *vals, size_t float_count,
                          FxError &err) {
        if (!is_commands) {
            if (!device->native.state().set_float_constants(pixel, start, vals, float_count / 4u)) {
                err = invalid_data("shader constant range is out of bounds");
                return false;
            }
            return true;
        }
        auto cmd = make_cmd(pixel ? D3dxEffectCommandKind::SetPixelShaderConstantF
                                  : D3dxEffectCommandKind::SetVertexShaderConstantF,
                            start, 0, 0);
        cmd.offset = uint32_t(values->size());
        cmd.count = uint32_t(float_count);
        values->insert(values->end(), vals, vals + float_count);
        commands->push_back(cmd);
        return true;
    }

    template <typename Fill>
    bool shader_registers(bool pixel, uint32_t start, uint32_t count, Fill &&fill, FxError &err) {
        const size_t len = size_t(count) * 4u;
        if (!is_commands) {
            if (values->size() < len)
                values->resize(len, 0.f);
            if (!fill(values->data(), len))
                return false;
            if (!device->native.state().set_float_constants(pixel, start, values->data(), count)) {
                err = invalid_data("shader constant range is out of bounds");
                return false;
            }
            return true;
        }
        const size_t offset = values->size();
        values->resize(offset + len, 0.f);
        if (!fill(values->data() + offset, len)) {
            values->resize(offset);
            return false;
        }
        auto cmd = make_cmd(pixel ? D3dxEffectCommandKind::SetPixelShaderConstantF
                                  : D3dxEffectCommandKind::SetVertexShaderConstantF,
                            start, 0, 0);
        cmd.offset = uint32_t(offset);
        cmd.count = uint32_t(len);
        commands->push_back(cmd);
        return true;
    }
};

struct ApplyCtx {
    std::optional<uint64_t> since;
    uint64_t now = 0;
    bool commit = false;

    ApplyCtx all() const {
        return {std::nullopt, now, commit};
    }
};

std::optional<std::pair<const uint8_t *, size_t>> selector_code(const EfxState &state) {
    if (!state.selector.has_value())
        return std::nullopt;
    const auto &blob = *state.selector;
    if (blob.size() < 4u)
        return std::nullopt;
    uint32_t name_size = 0;
    std::memcpy(&name_size, blob.data(), 4u);
    const size_t start = 4u + size_t(name_size);
    if (start >= blob.size())
        return std::nullopt;
    return std::make_pair(blob.data() + start, blob.size() - start);
}

const std::vector<size_t> *state_deps(const D3dxEffect &effect, const EfxState &state) {
    if (!state.deps_init) {
        state.deps_init = true;
        std::vector<size_t> deps;
        bool ok = true;
        if (state.referenced.has_value()) {
            const auto idx = effect_find_param_index(effect, *state.referenced);
            if (!idx.has_value())
                ok = false;
            else
                deps.push_back(*idx);
        }
        const auto sel = selector_code(state);
        if (ok && state.selector.has_value() && !sel.has_value())
            ok = false;
        auto add_code = [&](const uint8_t *code, size_t len) {
            if (!ok)
                return;
            std::vector<CtabConstInfo> ctab;
            FxError e{};
            if (!parse_ctab(code, len, ctab, e)) {
                ok = false;
                return;
            }
            std::vector<size_t> p;
            if (!ctab_params(effect, ctab, "state", p, e)) {
                ok = false;
                return;
            }
            deps.insert(deps.end(), p.begin(), p.end());
        };
        if (state.preshader.has_value())
            add_code(state.preshader->data(), state.preshader->size());
        if (sel.has_value())
            add_code(sel->first, sel->second);
        if (ok)
            state.deps = std::move(deps);
    }
    return state.deps.has_value() ? &*state.deps : nullptr;
}

bool state_dirty(const D3dxEffect &effect, const EfxState &state, std::optional<uint64_t> since) {
    if (!since.has_value())
        return true;
    const auto *deps = state_deps(effect, state);
    if (!deps)
        return true;
    for (size_t idx : *deps)
        if (effect_param_version(effect, idx) > *since)
            return true;
    return false;
}

const EfxPlan &state_plan(const D3dxEffect &effect, const std::vector<EfxState> &states,
                          EfxPlan &plan) {
    if (plan.ready)
        return plan;
    plan.all.reserve(states.size());
    for (size_t n = 0; n < states.size(); ++n) {
        const auto &state = states[n];
        EfxStep step{EfxStep::Kind::Evaluate, uint32_t(n)};
        const bool shader = state.op == kFxsVertexShader || state.op == kFxsPixelShader ||
                            state.op == kFxsSetSampler;
        if (!shader && !state.preshader && !state.referenced && !state.selector &&
            state.value.kind == EfxValue::Kind::Numeric && state.value.numeric.size() >= 4u) {
            std::memcpy(&step.value, state.value.numeric.data(), 4u);
            if (state.op <= 102u) {
                step.kind = EfxStep::Kind::Render;
                step.state = kRenderStates[state.op];
            } else if (state.op >= 103u && state.op <= 120u) {
                step.kind = EfxStep::Kind::Stage;
                step.index = state.index;
                step.state = kStageStates[state.op - 103u];
            } else if (state.op >= kFxsSamplerFirst && state.op <= kFxsSamplerLast) {
                step.kind = EfxStep::Kind::Sampler;
                step.index = state.index;
                step.state = state.op - kFxsSamplerFirst + 1u;
            }
        }
        plan.all.push_back(step);
        const auto *deps = shader ? nullptr : state_deps(effect, state);
        if (!deps || !deps->empty())
            plan.varying.push_back(uint32_t(n));
    }
    plan.ready = true;
    return plan;
}

bool numeric_value(const D3dxEffect &effect, const EfxState &state, uint32_t &out, FxError &err) {
    if (state.preshader.has_value()) {
        const std::vector<float> *vals = nullptr;
        if (!run_state_preshader(effect, state.preshader_init, state.preshader_program,
                                 state.preshader_error, state.preshader->data(),
                                 state.preshader->size(), vals, err))
            return false;
        const float value = (!vals || vals->empty()) ? 0.f : (*vals)[0];
        if (state.type_.type_ == kFxtFloat) {
            std::memcpy(&out, &value, 4u);
        } else if (state.type_.type_ == kFxtBool) {
            out = value != 0.f ? 1u : 0u;
        } else {
            out = static_cast<uint32_t>(static_cast<int32_t>(value));
        }
        return true;
    }
    if (state.referenced.has_value()) {
        const auto idx = effect_referenced_index(effect, state);
        if (!idx.has_value()) {
            err = invalid_data("referenced state parameter is missing");
            return false;
        }
        uint32_t word = 0;
        bool has_word = false;
        const bool found = effect_with_numeric(effect, *idx, [&](const uint8_t *bytes, size_t len) {
            if (len >= 4u) {
                std::memcpy(&word, bytes, 4u);
                has_word = true;
            }
        });
        if (!found) {
            err = invalid_data("referenced state parameter has no numeric value");
            return false;
        }
        if (!has_word) {
            err = invalid_data("referenced state parameter is too short");
            return false;
        }
        out = convert_word(effect.params[*idx].type_.type_, word, state.type_.type_);
        return true;
    }
    if (state.value.kind == EfxValue::Kind::Numeric && state.value.numeric.size() >= 4u) {
        std::memcpy(&out, state.value.numeric.data(), 4u);
        return true;
    }
    err = invalid_data("numeric state has no value");
    return false;
}

std::vector<uint8_t> get_matrix_bytes(const std::vector<uint32_t> &words, size_t rows, size_t cols,
                                      size_t elements, uint32_t type_, bool transpose) {
    std::vector<uint8_t> out(elements * 64u, 0u);
    for (size_t el = 0; el < elements; ++el) {
        for (size_t i = 0; i < 4u; ++i) {
            for (size_t k = 0; k < 4u; ++k) {
                uint32_t bits = 0u;
                if (i < rows && k < cols) {
                    const size_t idx = el * rows * cols + i * cols + k;
                    if (idx < words.size())
                        bits = convert_word(type_, words[idx], kFxtFloat);
                }
                const size_t row = transpose ? k : i;
                const size_t col = transpose ? i : k;
                const size_t at = (el * 16u + row * 4u + col) * 4u;
                std::memcpy(out.data() + at, &bits, 4u);
            }
        }
    }
    return out;
}

bool transform_value(const D3dxEffect &effect, const EfxState &state, std::array<float, 16> &out,
                     FxError &err) {
    std::vector<uint32_t> words;
    const EfxType *type_ = &state.type_;
    if (state.preshader.has_value()) {
        const std::vector<float> *vals = nullptr;
        if (!run_state_preshader(effect, state.preshader_init, state.preshader_program,
                                 state.preshader_error, state.preshader->data(),
                                 state.preshader->size(), vals, err))
            return false;
        words.resize(vals->size());
        if (!vals->empty())
            std::memcpy(words.data(), vals->data(), vals->size() * 4u);
    } else {
        std::vector<uint8_t> bytes;
        if (state.referenced.has_value()) {
            const auto idx = effect_referenced_index(effect, state);
            if (!idx.has_value()) {
                err = invalid_data("referenced transform parameter is missing");
                return false;
            }
            if (!effect_pool_value(effect, *idx, bytes)) {
                err = invalid_data("referenced transform parameter has no value");
                return false;
            }
            type_ = &effect.params[*idx].type_;
        } else {
            if (state.value.kind != EfxValue::Kind::Numeric) {
                err = invalid_data("transform state has no numeric matrix");
                return false;
            }
            bytes = state.value.numeric;
        }
        words.resize(bytes.size() / 4u);
        if (!words.empty())
            std::memcpy(words.data(), bytes.data(), words.size() * 4u);
    }
    const size_t rows = type_->rows;
    const size_t cols = type_->cols;
    if ((type_->class_ != kFxcMatrixRows && type_->class_ != kFxcMatrixColumns) ||
        type_->count() != 1u || rows == 0 || cols == 0 || rows > 4u || cols > 4u ||
        words.size() < rows * cols) {
        err = invalid_data("transform state did not provide a numeric matrix");
        return false;
    }
    out.fill(0.f);
    if (state.preshader.has_value()) {
        for (size_t r = 0; r < rows; ++r) {
            for (size_t c = 0; c < cols; ++c) {
                const size_t idx = c * 4u + r;
                if (idx >= words.size()) {
                    err = invalid_data("transform preshader matrix register span is too short");
                    return false;
                }
                std::memcpy(&out[r * 4u + c], &words[idx], 4u);
            }
        }
        return true;
    }
    const auto mat_bytes = get_matrix_bytes(words, rows, cols, 1u, type_->type_, false);
    std::memcpy(out.data(), mat_bytes.data(), 64u);
    return true;
}

bool selector_index(const D3dxEffect &effect, const EfxState &state, size_t &idx_out,
                    FxError &err) {
    if (!state.selector.has_value()) {
        err = invalid_data("array selector resource is missing");
        return false;
    }
    const auto code = selector_code(state);
    if (!code.has_value()) {
        err = invalid_data("array selector preshader is missing");
        return false;
    }
    const std::vector<float> *vals = nullptr;
    if (!run_state_preshader(effect, state.selector_init, state.selector_program,
                             state.selector_error, code->first, code->second, vals, err))
        return false;
    if (!vals || vals->empty()) {
        err = invalid_data("array selector has no output");
        return false;
    }
    const float value = (*vals)[0];
    if (!std::isfinite(value)) {
        err = invalid_arg("array selector index is not finite");
        return false;
    }
    int64_t idx = static_cast<int64_t>(value);
    if (idx == -1)
        idx = 0;
    const auto *ids = referenced_array_ids(effect, state);
    if (!ids) {
        err = invalid_data("array selector parameter is missing");
        return false;
    }
    if (idx < 0 || size_t(idx) >= ids->size()) {
        err = invalid_arg("array selector index is out of range");
        return false;
    }
    idx_out = size_t(idx);
    return true;
}

// D3DX binds vertex shader sampler registers to D3DVERTEXTEXTURESAMPLER0 + n.
bool shader_sampler_stage(bool pixel, uint32_t register_index, uint32_t &stage, FxError &err) {
    if (pixel) {
        if (register_index >= 16u) {
            err = invalid_data("pixel shader sampler register is out of range");
            return false;
        }
        stage = register_index;
        return true;
    }
    if (register_index >= d3d9_gl::native_vertex_sampler_count) {
        err = invalid_data("vertex shader sampler register is out of range");
        return false;
    }
    stage = d3d9_gl::native_vertex_sampler_stage + register_index;
    return true;
}

bool apply_sampler_state(const D3dxEffect &effect, StateSink &sink, const EfxState &state,
                         uint32_t stage, std::optional<uint64_t> since, FxError &err) {
    if (!state_dirty(effect, state, since))
        return true;
    if (state.op == kFxsSamplerTexture) {
        uint32_t id = 0;
        if (state.referenced.has_value()) {
            const auto idx = effect_referenced_index(effect, state);
            if (!idx.has_value()) {
                err = invalid_data("sampler texture parameter is missing");
                return false;
            }
            id = effect_pool_object(effect, *idx, 0u);
        }
        return sink.texture(stage, id, err);
    }
    if (state.op >= kFxsSamplerFirst && state.op <= kFxsSamplerLast) {
        const uint32_t samp = state.op - kFxsSamplerFirst + 1u;
        uint32_t val = 0;
        if (!numeric_value(effect, state, val, err))
            return false;
        return sink.sampler_state(stage, samp, val, err);
    }
    err = unsupported("BeginPass", "unsupported sampler state");
    return false;
}

bool apply_shader_constants(const D3dxEffect &effect, StateSink &sink, bool pixel,
                            const EfxObject &object, ApplyCtx ctx, std::optional<uint64_t> changed,
                            FxError &err) {
    if (!object.ctab_params_init) {
        const auto *ctab = object_ctab(object, err);
        if (!ctab)
            return false;
        std::vector<size_t> params;
        if (ctab_params(effect, *ctab, "shader constant", params, object.ctab_params_error)) {
            build_ctab_layouts(effect, *ctab, params, object.layouts, object.bindings);
            object.sampler_plans.resize(ctab->size());
        }
        object.ctab_params_init = true;
    }
    if (object.ctab_params_error) {
        err = object.ctab_params_error;
        return false;
    }

    bool samplers_settled = false;
    if (changed.has_value() && ctx.since.has_value() && object.dependencies_known) {
        const auto newer = [&](size_t idx, uint64_t since) {
            return effect_param_version(effect, idx) > since;
        };
        const bool constants_dirty =
            std::any_of(object.constant_dependencies.begin(), object.constant_dependencies.end(),
                        [&](size_t idx) { return newer(idx, *changed); });
        const bool samplers_dirty =
            std::any_of(object.sampler_dependencies.begin(), object.sampler_dependencies.end(),
                        [&](size_t idx) { return newer(idx, *ctx.since); });
        if (!constants_dirty && !samplers_dirty) {
            object.const_version = ctx.now;
            return true;
        }
        samplers_settled = !samplers_dirty;
    }

    auto stale = [&](size_t idx) {
        return !changed.has_value() || effect_param_version(effect, idx) > *changed;
    };

    for (size_t i = 0; i < object.bindings.size(); ++i) {
        const auto &c = object.bindings[i];
        const size_t idx = c.param;
        if (c.register_set == kD3dxrsFloat4) {
            if (stale(idx)) {
                if (!sink.shader_registers(
                        pixel, c.register_index, c.register_count,
                        [&](float *out, size_t n) {
                            return constant_registers_into(effect, idx, object.layouts[i], out, n,
                                                           err);
                        },
                        err))
                    return false;
            }
        } else if (c.register_set == kD3dxrsSampler) {
            if (samplers_settled)
                continue;
            if (c.register_count != 1u) {
                err = unsupported("BeginPass", "shader sampler arrays are unsupported");
                return false;
            }
            const auto *states = sampler_param_states(effect, idx);
            if (!states) {
                err = invalid_data("shader sampler parameter is missing");
                return false;
            }
            const auto since = changed.has_value() ? ctx.since : std::nullopt;
            uint32_t stage = 0;
            if (!shader_sampler_stage(pixel, c.register_index, stage, err))
                return false;
            const auto &plan = state_plan(effect, *states, object.sampler_plans[i]);
            if (since.has_value()) {
                for (const uint32_t n : plan.varying)
                    if (!apply_sampler_state(effect, sink, (*states)[n], stage, since, err))
                        return false;
                continue;
            }
            for (size_t n = 0; n < plan.all.size(); ++n) {
                const auto &step = plan.all[n];
                if (!(step.kind == EfxStep::Kind::Sampler
                          ? sink.sampler_state(stage, step.state, step.value, err)
                          : apply_sampler_state(effect, sink, (*states)[n], stage, since, err)))
                    return false;
            }
        } else if (c.register_set == kD3dxrsBool || c.register_set == kD3dxrsInt4) {
            err = unsupported("BeginPass",
                              "boolean and integer shader constants are not implemented");
            return false;
        } else {
            err = unsupported("BeginPass", "shader register set is unsupported");
            return false;
        }
    }

    if (!object.preshader_init) {
        object.preshader_init = true;
        FxError e{};
        std::optional<std::pair<const uint8_t *, size_t>> code;
        if (!preshader::shader_preshader(object.data.data(), object.data.size(), code, e)) {
            object.preshader_error = std::move(e);
        } else if (code.has_value()) {
            object.preshader = compile_preshader(effect, code->first, code->second, e);
            if (!object.preshader)
                object.preshader_error = std::move(e);
        }
    }
    if (object.preshader_error) {
        err = object.preshader_error;
        return false;
    }
    if (object.preshader) {
        bool need = !changed.has_value();
        if (!need) {
            for (size_t idx : object.preshader->params) {
                if (stale(idx)) {
                    need = true;
                    break;
                }
            }
        }
        if (need) {
            const std::vector<float> *vals = nullptr;
            if (!evaluate_preshader(effect, *object.preshader, vals, err))
                return false;
            for (uint32_t reg : object.preshader->outputs) {
                const size_t start = size_t(reg) * 4u;
                if (start + 4u > vals->size()) {
                    err = invalid_data("preshader output register is out of bounds");
                    return false;
                }
                if (!sink.shader_constants(pixel, reg, vals->data() + start, 4u, err))
                    return false;
            }
        }
    }
    if (!object.dependencies_initialized) {
        object.dependencies_initialized = true;
        object.dependencies_known = true;
        auto &constants = object.constant_dependencies;
        auto &samplers = object.sampler_dependencies;
        for (const auto &binding : object.bindings) {
            const size_t idx = binding.param;
            if (binding.register_set == kD3dxrsFloat4) {
                constants.push_back(idx);
            } else if (binding.register_set == kD3dxrsSampler) {
                const auto *states = sampler_param_states(effect, idx);
                if (!states) {
                    object.dependencies_known = false;
                    continue;
                }
                for (const auto &state : *states) {
                    const auto *deps = state_deps(effect, state);
                    if (!deps) {
                        object.dependencies_known = false;
                        continue;
                    }
                    samplers.insert(samplers.end(), deps->begin(), deps->end());
                }
            }
        }
        if (object.preshader)
            constants.insert(constants.end(), object.preshader->params.begin(),
                             object.preshader->params.end());
        const auto unique = [](std::vector<size_t> &deps) {
            std::sort(deps.begin(), deps.end());
            deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        };
        unique(constants);
        unique(samplers);
    }
    object.const_version = ctx.now;
    return true;
}

bool apply_shader_state(const D3dxEffect &effect, StateSink &sink, const EfxState &state,
                        bool pixel, ApplyCtx ctx, FxError &err) {
    std::optional<uint32_t> id;
    if (state.selector.has_value()) {
        size_t idx = 0;
        FxError sel_err{};
        if (!selector_index(effect, state, idx, sel_err)) {
            if (ctx.commit && sel_err.code == StatusCode::InvalidArgument)
                return true;
            err = std::move(sel_err);
            return false;
        }
        if (const auto *ids = referenced_array_ids(effect, state); ids && idx < ids->size())
            id = (*ids)[idx];
    } else if (state.referenced.has_value()) {
        const auto idx = effect_referenced_index(effect, state);
        if (!idx.has_value()) {
            err = invalid_data("referenced shader parameter is missing");
            return false;
        }
        const auto &v = effect.params[*idx].value;
        if (v.kind != EfxValue::Kind::Object) {
            err = invalid_data("referenced shader parameter is not a shader object");
            return false;
        }
        if (!v.objects.empty())
            id = v.objects[0];
    } else {
        if (state.value.kind == EfxValue::Kind::Object) {
            if (!state.value.objects.empty())
                id = state.value.objects[0];
        } else if (state.value.kind == EfxValue::Kind::Numeric && state.type_.type_ == kFxtInt &&
                   state.type_.bytes == 4u) {
            uint32_t v = 0;
            if (!numeric_value(effect, state, v, err))
                return false;
            if (v == 0)
                id = 0u;
            else {
                err = invalid_data("shader state has a non-object value");
                return false;
            }
        } else {
            err = invalid_data("shader state has a non-object value");
            return false;
        }
    }

    uint32_t handle = 0;
    if (id.has_value() && *id != 0) {
        const auto it = effect.shaders.find(*id);
        if (it == effect.shaders.end()) {
            err = invalid_data("pass shader was not prepared");
            return false;
        }
        handle = it->second.second;
    }

    const bool changed = state_dirty(effect, state, ctx.since);
    if (changed) {
        if (!sink.shader(pixel, handle, err))
            return false;
    }
    if (handle != 0 && id.has_value()) {
        if (const auto it = effect.objects.find(*id);
            it != effect.objects.end() && !it->second.data.empty()) {
            const std::optional<uint64_t> since =
                changed ? std::nullopt : std::make_optional(it->second.const_version);
            if (!apply_shader_constants(effect, sink, pixel, it->second, ctx, since, err))
                return false;
        }
    }
    return true;
}

bool apply_state(const D3dxEffect &effect, StateSink &sink, const EfxState &state, ApplyCtx ctx,
                 FxError &err) {
    if (state.op == kFxsVertexShader)
        return apply_shader_state(effect, sink, state, false, ctx, err);
    if (state.op == kFxsPixelShader)
        return apply_shader_state(effect, sink, state, true, ctx, err);
    if (state.op == kFxsSetSampler) {
        size_t idx = 0;
        if (!sampler_state_parameter(effect, state, idx, err))
            return false;
        const auto *states = sampler_param_states(effect, idx);
        if (!states) {
            err = invalid_data("set sampler parameter is not a sampler");
            return false;
        }
        const ApplyCtx child = state_dirty(effect, state, ctx.since) ? ctx.all() : ctx;
        for (const auto &st : *states)
            if (!apply_sampler_state(effect, sink, st, state.index, child.since, err))
                return false;
        return true;
    }
    if (!state_dirty(effect, state, ctx.since))
        return true;
    if (state.op <= 102u) {
        uint32_t val = 0;
        if (!numeric_value(effect, state, val, err))
            return false;
        return sink.render_state(kRenderStates[state.op], val, err);
    }
    if (state.op >= 103u && state.op <= 120u) {
        uint32_t val = 0;
        if (!numeric_value(effect, state, val, err))
            return false;
        return sink.texture_stage_state(state.index, kStageStates[state.op - 103u], val, err);
    }
    if (state.op == kFxsFvf) {
        uint32_t val = 0;
        if (!numeric_value(effect, state, val, err))
            return false;
        return sink.fvf(val, err);
    }
    if (state.op == 126u) {
        std::array<float, 16> m{};
        if (!transform_value(effect, state, m, err))
            return false;
        return sink.transform(kD3dtsTexture0 + state.index, m, err);
    }
    if (state.op == kFxsSamplerTexture) {
        uint32_t id = 0;
        if (state.referenced.has_value()) {
            const auto idx = effect_referenced_index(effect, state);
            if (!idx.has_value()) {
                err = invalid_data("texture parameter is missing");
                return false;
            }
            id = effect_pool_object(effect, *idx, 0u);
        }
        return sink.texture(state.index, id, err);
    }
    if (state.op >= kFxsSamplerFirst && state.op <= kFxsSamplerLast) {
        const uint32_t samp = state.op - kFxsSamplerFirst + 1u;
        uint32_t val = 0;
        if (!numeric_value(effect, state, val, err))
            return false;
        return sink.sampler_state(state.index, samp, val, err);
    }
    err = unsupported("BeginPass",
                      "effect state operation " + std::to_string(state.op) + " is unsupported");
    return false;
}

bool apply_states(const D3dxEffect &effect, StateSink &sink, const EfxPass &pass, ApplyCtx ctx,
                  FxError &err) {
    if (!pass.states)
        return true;
    const auto &states = *pass.states;
    const auto &plan = state_plan(effect, states, pass.plan);
    if (ctx.since.has_value()) {
        for (const uint32_t n : plan.varying)
            if (!apply_state(effect, sink, states[n], ctx, err))
                return false;
        return true;
    }
    for (size_t n = 0; n < plan.all.size(); ++n) {
        const auto &step = plan.all[n];
        bool applied = false;
        switch (step.kind) {
        case EfxStep::Kind::Render:
            applied = sink.render_state(step.state, step.value, err);
            break;
        case EfxStep::Kind::Stage:
            applied = sink.texture_stage_state(step.index, step.state, step.value, err);
            break;
        case EfxStep::Kind::Sampler:
            applied = sink.sampler_state(step.index, step.state, step.value, err);
            break;
        case EfxStep::Kind::Evaluate:
            applied = apply_state(effect, sink, states[n], ctx, err);
            break;
        }
        if (!applied)
            return false;
    }
    return true;
}

bool sampler_state_keys(EffectKeys &keys, uint32_t stage, const std::vector<EfxState> &states,
                        FxError &err) {
    for (const auto &st : states) {
        if (st.op == kFxsSamplerTexture) {
            keys.textures.push_back(stage);
        } else if (st.op >= kFxsSamplerFirst && st.op <= kFxsSamplerLast) {
            keys.sampler.emplace_back(stage, st.op - kFxsSamplerFirst + 1u);
        } else {
            err = unsupported("Begin", "sampler state operation is unsupported");
            return false;
        }
    }
    return true;
}

bool shader_constant_keys(const D3dxEffect &effect, EffectKeys &keys, bool pixel,
                          const EfxObject &object, bool save_shader, FxError &err) {
    if (save_shader) {
        if (!object.saved_outputs_init) {
            object.saved_outputs_init = true;
            FxError e{};
            std::optional<std::pair<const uint8_t *, size_t>> code;
            if (!preshader::shader_preshader(object.data.data(), object.data.size(), code, e)) {
                object.saved_outputs_error = std::move(e);
            } else if (code.has_value()) {
                preshader::Preshader ps{};
                if (!preshader::parse(code->first, code->second, ps, e))
                    object.saved_outputs_error = std::move(e);
                else
                    object.saved_outputs = ps.output_registers();
            }
        }
        if (object.saved_outputs_error) {
            err = object.saved_outputs_error;
            return false;
        }
        for (uint32_t reg : object.saved_outputs) {
            if (pixel)
                keys.ps_const_f.emplace_back(reg, 1u);
            else
                keys.vs_const_f.emplace_back(reg, 1u);
        }
    }
    const auto *ctab = object_ctab(object, err);
    if (!ctab)
        return false;
    for (const auto &c : *ctab) {
        if (c.register_set == kD3dxrsFloat4) {
            if (!save_shader)
                continue;
            if (pixel)
                keys.ps_const_f.emplace_back(c.register_index, c.register_count);
            else
                keys.vs_const_f.emplace_back(c.register_index, c.register_count);
        } else if (c.register_set == kD3dxrsSampler) {
            if (const auto idx = effect_find_param_index(effect, c.name); idx.has_value()) {
                if (const auto *states = sampler_param_states(effect, *idx)) {
                    uint32_t stage = 0;
                    if (!shader_sampler_stage(pixel, c.register_index, stage, err) ||
                        !sampler_state_keys(keys, stage, *states, err))
                        return false;
                }
            }
        }
    }
    return true;
}

bool shader_state_keys(const D3dxEffect &effect, EffectKeys &keys, bool pixel,
                       const EfxState &state, bool save_shader, FxError &err) {
    if (save_shader) {
        if (pixel)
            keys.pixel_shader = true;
        else
            keys.vertex_shader = true;
    }
    if (state.selector.has_value()) {
        const auto *ids = referenced_array_ids(effect, state);
        if (!ids) {
            err = invalid_data("array selector references a missing shader array");
            return false;
        }
        for (uint32_t id : *ids) {
            const auto it = effect.objects.find(id);
            if (it == effect.objects.end()) {
                err = invalid_data("array selector shader object is missing");
                return false;
            }
            if (!it->second.data.empty() &&
                !shader_constant_keys(effect, keys, pixel, it->second, save_shader, err))
                return false;
        }
        return true;
    }
    if (const auto id = state_shader_object(effect, state); id.has_value()) {
        if (const auto it = effect.objects.find(*id);
            it != effect.objects.end() && !it->second.data.empty()) {
            if (!shader_constant_keys(effect, keys, pixel, it->second, save_shader, err))
                return false;
        }
    }
    return true;
}

bool touched_keys(const D3dxEffect &effect, bool skip_shader, EffectKeys &keys, FxError &err) {
    keys = {};
    if (effect.technique >= effect.techniques.size())
        return true;
    const auto &tech = effect.techniques[effect.technique];
    for (const auto &pass : tech.passes) {
        if (!pass.states)
            continue;
        for (const auto &state : *pass.states) {
            if (state.op <= 102u) {
                keys.render.push_back(kRenderStates[state.op]);
                continue;
            }
            if (state.op >= 103u && state.op <= 120u) {
                keys.tss.emplace_back(state.index, kStageStates[state.op - 103u]);
                continue;
            }
            if (state.op == 126u) {
                keys.transform.push_back(kD3dtsTexture0 + state.index);
            } else if (state.op == kFxsFvf) {
                keys.fvf = true;
            } else if (state.op == kFxsVertexShader) {
                if (!shader_state_keys(effect, keys, false, state, !skip_shader, err))
                    return false;
            } else if (state.op == kFxsPixelShader) {
                if (!shader_state_keys(effect, keys, true, state, !skip_shader, err))
                    return false;
            } else if (state.op == kFxsSamplerTexture) {
                keys.textures.push_back(state.index);
            } else if (state.op == kFxsSetSampler) {
                size_t idx = 0;
                if (!sampler_state_parameter(effect, state, idx, err))
                    return false;
                const auto *states = sampler_param_states(effect, idx);
                if (!states) {
                    err = invalid_data("set sampler parameter is not a sampler");
                    return false;
                }
                if (!sampler_state_keys(keys, state.index, *states, err))
                    return false;
            } else if (state.op >= kFxsSamplerFirst && state.op <= kFxsSamplerLast) {
                keys.sampler.emplace_back(state.index, state.op - kFxsSamplerFirst + 1u);
            } else {
                err = unsupported("Begin", "effect state operation is unsupported");
                return false;
            }
        }
    }
    return true;
}

bool capture_effect_snapshot(const D3d9Device &device, const EffectKeys &keys,
                             d3d9_gl::NativeStateBlock &block, FxError &err) {
    block.type = 1u;
    const auto &st = device.native.state();
    for (uint32_t rs : keys.render) {
        uint32_t tmp = 0;
        if (rs >= 256u || !st.get_render_state(rs, tmp)) {
            err = invalid_arg("render state is not supported for effect capture");
            return false;
        }
        block.values.render_state_valid.set(rs);
    }
    for (const auto &[stage, tss] : keys.tss) {
        uint32_t tmp = 0;
        if (stage >= 8u || tss >= 33u || !st.get_texture_stage_state(stage, tss, tmp)) {
            err = invalid_arg("texture stage state is out of range for effect capture");
            return false;
        }
        block.values.texture_stage_state_valid[stage].set(tss);
    }
    for (const auto &[sampler, s] : keys.sampler) {
        uint32_t tmp = 0, slot = 0;
        if (!d3d9_gl::native_sampler_slot(sampler, slot) || s >= 14u ||
            !st.get_sampler_state(sampler, s, tmp)) {
            err = invalid_arg("sampler state is out of range for effect capture");
            return false;
        }
        block.values.sampler_state_valid[slot].set(s);
    }
    for (uint32_t stage : keys.textures) {
        uint32_t slot = 0;
        if (!d3d9_gl::native_sampler_slot(stage, slot)) {
            err = invalid_arg("texture stage is out of range for effect capture");
            return false;
        }
        block.textures.set(slot);
    }
    for (uint32_t tr : keys.transform) {
        std::array<float, 16> tmp{};
        if (!st.get_transform(tr, tmp)) {
            err = invalid_arg("transform is out of range for effect capture");
            return false;
        }
        block.values.transforms.emplace(tr, std::array<float, 16>{});
    }
    block.vertex_shader = keys.vertex_shader;
    block.pixel_shader = keys.pixel_shader;
    if (keys.fvf) {
        block.fvf = true;
        block.declaration = true;
    }
    for (const auto &[start, count] : keys.vs_const_f) {
        if (start > 512u || count > 512u - start) {
            err = invalid_arg("vertex shader constant range is out of bounds for effect capture");
            return false;
        }
        for (uint32_t i = start; i < start + count; ++i)
            block.vertex_float_constants.set(i);
    }
    for (const auto &[start, count] : keys.ps_const_f) {
        if (start > 224u || count > 224u - start) {
            err = invalid_arg("pixel shader constant range is out of bounds for effect capture");
            return false;
        }
        for (uint32_t i = start; i < start + count; ++i)
            block.pixel_float_constants.set(i);
    }
    if (!st.capture_state_block(block)) {
        err = invalid_arg("effect state capture failed");
        return false;
    }
    return true;
}

bool object_shader_handle(D3dxEffect &effect, D3d9Device &device, uint32_t id, uint32_t &handle_out,
                          FxError &err) {
    if (const auto it = effect.shaders.find(id); it != effect.shaders.end()) {
        handle_out = it->second.second;
        return true;
    }
    const auto it = effect.objects.find(id);
    if (it == effect.objects.end()) {
        err = invalid_data("pass shader object is missing");
        return false;
    }
    const auto &data = it->second.data;
    if (data.size() < 4u || (data.size() % 4u) != 0) {
        err = invalid_data("pass shader bytecode is not DWORD aligned");
        return false;
    }
    std::optional<std::pair<const uint8_t *, size_t>> ps_code;
    if (!preshader::shader_preshader(data.data(), data.size(), ps_code, err))
        return false;
    if (ps_code.has_value()) {
        preshader::Preshader ps{};
        if (!preshader::parse(ps_code->first, ps_code->second, ps, err))
            return false;
    }
    uint32_t version = 0;
    std::memcpy(&version, data.data(), 4u);
    const bool pixel = (version >> 16) == 0xffffu;
    std::vector<uint32_t> words(data.size() / 4u);
    std::memcpy(words.data(), data.data(), data.size());
    const auto created = d3d9_create_shader(device, pixel, {words.data(), words.size()});
    if (created.status.code != StatusCode::Ok) {
        err = {created.status.code, created.status.message.c_str()};
        return false;
    }
    effect.shaders[id] = {pixel, created.value};
    handle_out = created.value;
    return true;
}

D3dxEffectRunResult run_error(Status status) {
    D3dxEffectRunResult res{};
    res.status = std::move(status);
    res.reserved = false;
    res.bindings_changed = true;
    return res;
}

D3dxEffectRunResult prepare_pass(D3dxEffect &effect, D3d9Device &device, const EfxPass &pass,
                                 uint32_t index, bool commit) {
    const char *label = commit ? "ID3DXEffect::CommitChanges" : "ID3DXEffect::BeginPass";
    rust::Vec<D3dxEffectCommand> commands = std::move(effect.spare_commands);
    rust::Vec<float> values = std::move(effect.spare_values);
    commands.clear();
    const ApplyCtx ctx{commit ? std::make_optional(effect.pass_version) : std::nullopt,
                       next_version(), commit};
    FxError err{};
    if (effect.manager_mode) {
        values.clear();
        StateSink sink{true, nullptr, &commands, &values};
        if (!apply_states(effect, sink, pass, ctx, err))
            return run_error(failed(label, err));
        effect.pass_version = ctx.now;
        effect.batch = {commit ? EffectBatchKind::Commit : EffectBatchKind::BeginPass, index};
        D3dxEffectRunResult out{};
        out.status = ok_status();
        out.commands = std::move(commands);
        out.values = std::move(values);
        out.reserved = true;
        out.bindings_changed = false;
        return out;
    }
    const auto revision = device.native.state().revision();
    const bool recording = device.native.state().recording_state_block();
    const auto &state = device.native.state().snapshot();
    const auto bindings = [&state] {
        return std::array<uint64_t, 6>{state.texture_binding_revision,
                                       state.stream_binding_revision,
                                       state.indices,
                                       state.declaration,
                                       state.vertex_shader,
                                       state.pixel_shader};
    };
    const auto before = bindings();
    StateSink sink{false, &device, nullptr, &values};
    if (!apply_states(effect, sink, pass, ctx, err)) {
        effect.spare_values = std::move(values);
        return run_error(failed(label, err));
    }
    effect.spare_values = std::move(values);
    effect.pass_version = ctx.now;
    effect.pass = int32_t(index);
    D3dxEffectRunResult out{};
    out.status = ok_status();
    out.commands = std::move(commands);
    out.reserved = false;
    out.bindings_changed = false;
    out.bindings_changed = recording || device.native.state().recording_state_block() ||
                           (revision != device.native.state().revision() && before != bindings());
    effect.pass_device = &device;
    effect.pass_textures = state.texture_binding_revision;
    return out;
}

std::vector<uint8_t> pass_shader_bytes(const D3dxEffect &effect, const EfxPass &pass, bool pixel) {
    if ((effect.creation_flags & (1u << 11)) != 0 || !pass.states)
        return {};
    const uint32_t op = pixel ? kFxsPixelShader : kFxsVertexShader;
    for (const auto &st : *pass.states) {
        if (st.op != op)
            continue;
        if (st.shader.has_value())
            return *st.shader;
        if (const auto id = state_shader_object(effect, st); id.has_value()) {
            if (const auto it = effect.objects.find(*id); it != effect.objects.end())
                return it->second.data;
        }
    }
    return {};
}

void clear_lost_textures(D3dxEffect &effect, const D3d9Device &device) {
    for (size_t n = 0; n < effect.params.size(); ++n) {
        auto &param = effect.params[n];
        if (!param.type_.texture() || param.value.kind != EfxValue::Kind::Object)
            continue;
        for (uint32_t &id : param.value.objects) {
            if (id != 0 && device_resource_pool(device, id) == kD3dPoolDefault) {
                id = 0;
                effect_set_version(effect, n, next_version());
            }
        }
    }
    if (effect.pool) {
        std::lock_guard<std::mutex> lock(effect.pool->mutex);
        for (auto &slot : effect.pool->state.entries) {
            if (!slot.has_value())
                continue;
            for (uint32_t &id : slot->objects) {
                if (id != 0 && device_resource_pool(device, id) == kD3dPoolDefault) {
                    id = 0;
                    slot->version->store(next_version(), std::memory_order_release);
                }
            }
        }
    }
}

} // namespace

// ============================================================================
// Public Bridge Entry Points
// ============================================================================

rust::Box<D3dxEffect> new_d3dx_effect() {
    return rust::Box<D3dxEffect>(new D3dxEffect());
}

rust::Box<D3dxEffectPool> new_d3dx_effect_pool() {
    return rust::Box<D3dxEffectPool>(new D3dxEffectPool());
}

uint32_t d3dx_effect_pool_id(const D3dxEffectPool &pool) {
    return pool.id;
}

D3dxEffectCreateResult d3dx_effect_create(D3dxEffect &effect, D3d9Device &,
                                          rust::Slice<const uint8_t> bytes, uint32_t flags) {
    D3dxEffect parsed{};
    FxError err{};
    if (!parse_effect(bytes.data(), bytes.size(), parsed, err))
        return {failed("D3DXCreateEffect", err), 0u, 0u};
    const uint32_t id = effect.id;
    effect = std::move(parsed);
    effect.id = id;
    effect.creation_flags = flags;
    return {ok_status(), uint32_t(effect.params.size()), uint32_t(effect.techniques.size())};
}

Status d3dx_effect_join_pool(D3dxEffect &effect, const D3dxEffectPool &pool, uint32_t device_id) {
    {
        std::lock_guard<std::mutex> lock(pool.state->mutex);
        if (pool.state->state.device_id.has_value()) {
            if (*pool.state->state.device_id != device_id)
                return err_status(StatusCode::InvalidArgument,
                                  "shared effect pools must belong to the same device");
        } else {
            pool.state->state.device_id = device_id;
        }
    }
    effect.device_id = device_id;
    effect.pool_id = pool.id;
    effect.pool = pool.state;
    std::lock_guard<std::mutex> lock(pool.state->mutex);
    auto &st = pool.state->state;
    for (size_t i = 0; i < effect.params.size(); ++i) {
        if (!effect_shared(effect, i))
            continue;
        auto &param = effect.params[i];
        if (param.type_.class_ == kFxcObject && !param.type_.texture())
            return failed(
                "D3DXCreateEffect",
                unsupported("Pool",
                            "shared sampler, string and shader parameters are unsupported"));
        size_t slot = 0;
        if (const auto existing = st.find_slot(param.type_); existing.has_value()) {
            slot = *existing;
            PoolEntry *e = st.slot_mut(slot);
            if (param.value.kind == EfxValue::Kind::Numeric) {
                const size_t copy = std::min(e->value.size(), param.value.numeric.size());
                if (copy > 0)
                    std::memcpy(param.value.numeric.data(), e->value.data(), copy);
            } else if (param.value.kind == EfxValue::Kind::Object) {
                param.value.objects = e->objects;
            }
            e->members.insert(effect.id);
        } else {
            std::vector<uint8_t> val;
            std::vector<uint32_t> objs;
            if (param.value.kind == EfxValue::Kind::Numeric)
                val = param.value.numeric;
            else if (param.value.kind == EfxValue::Kind::Object)
                objs = param.value.objects;
            slot = st.insert(param.type_, std::move(val), std::move(objs), effect.id, 0u);
        }
        param.pool_slot = slot;
        param.pool_version = st.slot(slot)->version;
    }
    return ok_status();
}

void d3dx_effect_release(D3dxEffect &effect) {
    if (!effect.pool)
        return;
    std::lock_guard<std::mutex> lock(effect.pool->mutex);
    effect.pool->state.remove_member(effect.id);
    effect.pool.reset();
}

rust::Vec<uint32_t> d3dx_effect_texture_refs(const D3dxEffect &effect) {
    std::set<uint32_t> refs;
    for (size_t i = 0; i < effect.params.size(); ++i) {
        const auto &p = effect.params[i];
        if ((effect_shared(effect, i) && effect.pool) || !p.type_.texture())
            continue;
        if (p.value.kind == EfxValue::Kind::Object) {
            for (uint32_t id : p.value.objects)
                if (id != 0)
                    refs.insert(id);
        }
    }
    return rust::Vec<uint32_t>(refs.begin(), refs.end());
}

rust::Vec<uint32_t> d3dx_effect_pool_texture_refs(const D3dxEffectPool &pool) {
    std::lock_guard<std::mutex> lock(pool.state->mutex);
    std::set<uint32_t> refs;
    for (const auto &slot : pool.state->state.entries) {
        if (!slot.has_value() || slot->members.empty() || !texture_type(slot->shape.type_))
            continue;
        for (uint32_t id : slot->objects)
            if (id != 0)
                refs.insert(id);
    }
    return rust::Vec<uint32_t>(refs.begin(), refs.end());
}

D3d9BindingsResult d3dx_effect_saved_bindings(const D3dxEffect &effect) {
    D3d9BindingsResult out{};
    out.status = ok_status();
    if (effect.saved)
        out.live = bindings_from_state_block(*effect.saved);
    return out;
}

Status d3dx_effect_set(D3dxEffect &effect, uint32_t handle, uint32_t setter,
                       rust::Slice<const uint8_t> data) {
    if (set_float_fast(effect, handle, setter, data))
        return ok_status();
    if (setter > kSetLast)
        return invalid_call("ID3DXEffect::SetValue");
    const ParamTarget *target_ptr = effect_target(effect, handle);
    if (!target_ptr)
        return invalid_call("ID3DXEffect::SetValue");
    const ParamTarget &target = *target_ptr;
    if (target.ty->class_ == kFxcObject || target.ty->class_ == kFxcStruct)
        return invalid_call("ID3DXEffect::SetValue");
    effect_sync_shared(effect, target.root);

    if ((data.size() % 4u) != 0)
        return invalid_call("ID3DXEffect::SetValue");
    const size_t word_count = data.size() / 4u;
    uint32_t inline_words[1024]; // room for an array of 64 matrices
    std::vector<uint32_t> large_words;
    uint32_t *words = inline_words;
    if (word_count > std::size(inline_words)) {
        large_words.resize(word_count);
        words = large_words.data();
    }
    if (word_count > 0)
        std::memcpy(words, data.data(), word_count * 4u);

    size_t dst_len = 0;
    uint8_t *dst = target_numeric_mut(effect, target, dst_len);
    if (!dst)
        return invalid_call("ID3DXEffect::SetValue");

    if (setter == kSetValue) {
        if (word_count * 4u > target.ty->bytes)
            return invalid_call("ID3DXEffect::SetValue");
        if (word_count > 0)
            std::memcpy(dst, words, word_count * 4u);
        effect_touch(effect, target.root);
        return ok_status();
    }

    if (!setter_applies(setter, target.ty->class_) || target.ty->type_ == kFxtString)
        return invalid_call("ID3DXEffect::SetValue");
    const auto elem_words = setter_element_words(setter);
    if (!elem_words.has_value() || word_count == 0 || (word_count % *elem_words) != 0)
        return invalid_call("ID3DXEffect::SetValue");

    const size_t supplied = word_count / *elem_words;
    const uint32_t input = setter_input_type(setter);
    const size_t rows = std::max(target.ty->rows, 1u);
    const size_t cols = std::max(target.ty->cols, 1u);
    const size_t elements = target.ty->count();

    switch (setter) {
    case kSetMatrix:
    case kSetMatrixTranspose:
        if (elements != 1u)
            return invalid_call("ID3DXEffect::SetValue");
        write_matrix(dst, dst_len, rows, cols, words, matrix_transpose(setter), kFxtFloat,
                     target.ty->type_);
        break;
    case kSetMatrixArray:
    case kSetMatrixPointerArray:
    case kSetMatrixTransposeArray:
    case kSetMatrixTransposePointerArray: {
        const size_t count = std::min(supplied, elements);
        for (size_t el = 0; el < count; ++el) {
            const size_t base = el * rows * cols;
            if (base + rows * cols > dst_len / 4u)
                break;
            write_matrix(dst + base * 4u, rows * cols * 4u, rows, cols, words + el * 16u,
                         matrix_transpose(setter), kFxtFloat, target.ty->type_);
        }
        break;
    }
    case kSetVector:
    case kSetVectorArray: {
        if (elements != 1u && setter == kSetVector)
            return invalid_call("ID3DXEffect::SetValue");
        const size_t count = setter == kSetVector ? 1u : std::min(supplied, elements);
        for (size_t el = 0; el < count; ++el) {
            const size_t base = el * rows * cols;
            for (size_t lane = 0; lane < cols; ++lane) {
                if (base + lane >= dst_len / 4u)
                    break;
                const size_t wi = el * 4u + lane;
                const uint32_t src_w = wi < word_count ? words[wi] : 0u;
                const uint32_t w = convert_word(input, src_w, target.ty->type_);
                std::memcpy(dst + (base + lane) * 4u, &w, 4u);
            }
        }
        break;
    }
    case kSetBool:
    case kSetInt:
    case kSetFloat: {
        if (elements != 1u || dst_len < 4u)
            return invalid_call("ID3DXEffect::SetValue");
        const uint32_t w = convert_word(input, words[0], target.ty->type_);
        std::memcpy(dst, &w, 4u);
        break;
    }
    case kSetBoolArray:
    case kSetIntArray:
    case kSetFloatArray: {
        const size_t n = std::min(supplied, dst_len / 4u);
        for (size_t i = 0; i < n; ++i) {
            const uint32_t w = convert_word(input, words[i], target.ty->type_);
            std::memcpy(dst + i * 4u, &w, 4u);
        }
        break;
    }
    default:
        return invalid_call("ID3DXEffect::SetValue");
    }

    effect_touch(effect, target.root);
    return ok_status();
}

Status d3dx_effect_set_raw(D3dxEffect &effect, uint32_t handle, uint32_t offset,
                           rust::Slice<const uint8_t> data) {
    const ParamTarget *target_ptr = effect_target(effect, handle);
    if (!target_ptr)
        return invalid_call("ID3DXEffect::SetRawValue");
    const ParamTarget &target = *target_ptr;
    if (target.ty->class_ == kFxcObject || target.ty->class_ == kFxcStruct)
        return invalid_call("ID3DXEffect::SetRawValue");
    effect_sync_shared(effect, target.root);
    size_t dst_len = 0;
    uint8_t *dst = target_numeric_mut(effect, target, dst_len);
    if (!dst || offset > dst_len || data.size() > dst_len - offset)
        return invalid_call("ID3DXEffect::SetRawValue");
    if (!data.empty())
        std::memcpy(dst + offset, data.data(), data.size());
    effect_touch(effect, target.root);
    return ok_status();
}

D3dxBytesResult d3dx_effect_get(const D3dxEffect &effect, uint32_t handle, uint32_t kind) {
    const ParamTarget *target = effect_target(effect, handle);
    if (!target)
        return {invalid_call("ID3DXEffect::GetValue"), {}};
    if (kind == kReadString) {
        const uint32_t id = effect_target_object(effect, *target);
        const auto it = effect.objects.find(id);
        if (it == effect.objects.end())
            return {invalid_call("ID3DXEffect::GetString"), {}};
        return {ok_status(), trim_nul(it->second.data.data(), it->second.data.size())};
    }
    if (target->ty->class_ == kFxcObject || target->ty->class_ == kFxcStruct)
        return {invalid_call("ID3DXEffect::GetValue"), {}};
    std::vector<uint8_t> bytes;
    if (!effect_target_numeric(effect, *target, bytes))
        return {invalid_call("ID3DXEffect::GetValue"), {}};
    std::vector<uint32_t> words(bytes.size() / 4u);
    if (!words.empty())
        std::memcpy(words.data(), bytes.data(), words.size() * 4u);
    const size_t rows = std::max(target->ty->rows, 1u);
    const size_t cols = std::max(target->ty->cols, 1u);
    const size_t elements = target->ty->count();
    const uint32_t type_ = target->ty->type_;

    auto convert_slice = [&](uint32_t out_type, size_t count) {
        const size_t n = std::min(count, words.size());
        std::vector<uint8_t> out(n * 4u);
        for (size_t i = 0; i < n; ++i) {
            const uint32_t w = convert_word(type_, words[i], out_type);
            std::memcpy(out.data() + i * 4u, &w, 4u);
        }
        return out;
    };

    switch (kind) {
    case kReadFloat:
        return {ok_status(), convert_slice(kFxtFloat, 1u)};
    case kReadInt:
        return {ok_status(), convert_slice(kFxtInt, 1u)};
    case kReadBool:
        return {ok_status(), convert_slice(kFxtBool, 1u)};
    case kReadVector:
    case kReadVectorArray: {
        std::vector<uint8_t> out(elements * 16u, 0u);
        for (size_t el = 0; el < elements; ++el) {
            for (size_t lane = 0; lane < 4u; ++lane) {
                uint32_t bits = 0u;
                if (lane < cols) {
                    const size_t idx = el * rows * cols + lane;
                    if (idx < words.size())
                        bits = convert_word(type_, words[idx], kFxtFloat);
                }
                std::memcpy(out.data() + (el * 4u + lane) * 4u, &bits, 4u);
            }
        }
        return {ok_status(), std::move(out)};
    }
    case kReadMatrix:
    case kReadMatrixArray:
        return {ok_status(), get_matrix_bytes(words, rows, cols, elements, type_, false)};
    case kReadMatrixTranspose:
    case kReadMatrixTransposeArray:
        return {ok_status(), get_matrix_bytes(words, rows, cols, elements, type_, true)};
    case kReadFloatArray:
        return {ok_status(), convert_slice(kFxtFloat, words.size())};
    case kReadIntArray:
        return {ok_status(), convert_slice(kFxtInt, words.size())};
    case kReadBoolArray:
        return {ok_status(), convert_slice(kFxtBool, words.size())};
    case kReadValue:
        return {ok_status(), std::move(bytes)};
    case kReadTexture:
    default:
        return {invalid_call("ID3DXEffect::GetValue"), {}};
    }
}

D3dxEffectTextureSetResult d3dx_effect_set_texture(D3dxEffect &effect, uint32_t handle,
                                                   uint32_t id) {
    const ParamTarget *target_ptr = effect_target(effect, handle);
    if (!target_ptr || !target_ptr->ty->texture() || !target_ptr->root.has_value())
        return {invalid_call("ID3DXEffect::SetTexture"), 0u, false};
    const ParamTarget &target = *target_ptr;
    const size_t root = *target.root;
    effect_sync_shared(effect, root);
    const uint32_t previous = effect_target_object(effect, target);
    auto &v = effect.params[root].value;
    if (v.kind != EfxValue::Kind::Object)
        return {invalid_call("ID3DXEffect::SetTexture"), 0u, false};
    if (previous == id && !v.objects.empty() && !effect.manager_mode &&
        (effect.pass < 0 ||
         (effect.pass_device &&
          effect.pass_device->native.state().snapshot().texture_binding_revision ==
              effect.pass_textures)))
        return {ok_status(), previous, false};
    if (target.object.has_value()) {
        if (*target.object < v.objects.size())
            v.objects[*target.object] = id;
        else
            v.objects.push_back(id);
    } else {
        if (v.objects.empty())
            v.objects.push_back(id);
        else
            v.objects[0] = id;
    }
    effect_touch(effect, root);
    return {ok_status(), previous, effect_shared(effect, root)};
}

ValueResult d3dx_effect_texture(const D3dxEffect &effect, uint32_t handle) {
    const ParamTarget *target = effect_target(effect, handle);
    if (!target || !target->ty->texture())
        return {invalid_call("ID3DXEffect::GetTexture"), 0u};
    return {ok_status(), effect_target_object(effect, *target)};
}

D3dxTextureRefCounts d3dx_effect_texture_ref_counts(const D3dxEffect &effect, uint32_t first,
                                                    uint32_t second) {
    if (!effect.texture_params_init) {
        effect.texture_params_init = true;
        for (size_t i = 0; i < effect.params.size(); ++i)
            if (effect.params[i].type_.texture())
                effect.texture_params.push_back(i);
    }
    D3dxTextureRefCounts counts{};
    const bool pooled = bool(effect.pool);
    for (size_t idx : effect.texture_params) {
        if (effect_shared(effect, idx) && pooled)
            continue;
        const auto &v = effect.params[idx].value;
        if (v.kind != EfxValue::Kind::Object)
            continue;
        for (uint32_t id : v.objects) {
            if (id != 0 && id == first)
                ++counts.first;
            if (id != 0 && id == second)
                ++counts.second;
        }
    }
    return counts;
}

D3dxTextureRefCounts d3dx_effect_pool_texture_ref_counts(const D3dxEffectPool &pool, uint32_t first,
                                                         uint32_t second) {
    std::lock_guard<std::mutex> lock(pool.state->mutex);
    D3dxTextureRefCounts counts{};
    for (const auto &slot : pool.state->state.entries) {
        if (!slot.has_value() || !texture_type(slot->shape.type_))
            continue;
        for (uint32_t id : slot->objects) {
            if (id != 0 && id == first)
                ++counts.first;
            if (id != 0 && id == second)
                ++counts.second;
        }
    }
    return counts;
}

D3dxEffectDescResult d3dx_effect_desc(const D3dxEffect &effect) {
    return {ok_status(), {uint32_t(effect.params.size()), uint32_t(effect.techniques.size()), 0u}};
}

D3dxEffectParamDescResult d3dx_effect_param_desc(const D3dxEffect &effect, uint32_t handle) {
    const ParamTarget *target = effect_target(effect, handle);
    if (!target)
        return {invalid_call("ID3DXEffect::GetParameterDesc"), {}, {}, {}};
    const auto &ty = *target->ty;
    return {ok_status(),
            {ty.class_, ty.type_, ty.rows, ty.cols, ty.elements, target->annotation_count,
             uint32_t(ty.members.size()), target->flags, ty.bytes},
            ty.name,
            ty.semantic};
}

D3dxBytesResult d3dx_effect_param_name(const D3dxEffect &effect, uint32_t handle) {
    if (const ParamTarget *t = effect_target(effect, handle))
        return {ok_status(), t->ty->name};
    if (const EfxTechnique *tech = effect_technique(effect, handle))
        return {ok_status(), tech->name};
    if (const EfxPass *pass = effect_pass(effect, handle))
        return {ok_status(), pass->name};
    return {ok_status(), {}};
}

D3dxBytesResult d3dx_effect_param_semantic(const D3dxEffect &effect, uint32_t handle) {
    if (const ParamTarget *t = effect_target(effect, handle))
        return {ok_status(), t->ty->semantic};
    return {ok_status(), {}};
}

D3dxEffectTechniqueDescResult d3dx_effect_technique_desc(const D3dxEffect &effect,
                                                         uint32_t handle) {
    const EfxTechnique *tech = effect_technique(effect, handle);
    if (!tech)
        return {invalid_call("ID3DXEffect::GetTechniqueDesc"), {}, {}};
    return {ok_status(),
            {uint32_t(tech->passes.size()), uint32_t(tech->annotations.size())},
            tech->name};
}

D3dxEffectPassDescResult d3dx_effect_pass_desc(const D3dxEffect &effect, uint32_t handle) {
    const EfxPass *pass = effect_pass(effect, handle);
    if (!pass)
        return {invalid_call("ID3DXEffect::GetPassDesc"), {}, {}};
    return {ok_status(),
            {uint32_t(pass->annotations.size()), pass_shader_bytes(effect, *pass, false),
             pass_shader_bytes(effect, *pass, true)},
            pass->name};
}

D3dxBytesResult d3dx_effect_pass_shader(const D3dxEffect &effect, uint32_t handle, bool pixel) {
    const EfxPass *pass = effect_pass(effect, handle);
    if (!pass)
        return {invalid_call("ID3DXEffect::GetPassDesc"), {}};
    return {ok_status(), pass_shader_bytes(effect, *pass, pixel)};
}

uint32_t d3dx_effect_find(const D3dxEffect &effect, uint32_t parent,
                          rust::Slice<const uint8_t> name, uint32_t kind) {
    if (name.empty())
        return (parent != 0 && kind == kKParam) ? parent : 0u;
    auto eq = [&](const std::vector<uint8_t> &v) {
        return v.size() == name.size() && std::memcmp(v.data(), name.data(), name.size()) == 0;
    };
    if (kind == kKTech) {
        for (size_t i = 0; i < effect.techniques.size(); ++i)
            if (eq(effect.techniques[i].name))
                return kHTech | uint32_t(i);
        return 0u;
    }
    if (kind == kKPass) {
        for (size_t ti = 0; ti < effect.techniques.size(); ++ti)
            for (size_t pi = 0; pi < effect.techniques[ti].passes.size(); ++pi)
                if (eq(effect.techniques[ti].passes[pi].name))
                    return pass_handle(uint32_t(ti), uint32_t(pi));
        return 0u;
    }
    if (kind == kKAnnot) {
        const std::vector<uint32_t> *list = nullptr;
        if (parent != 0) {
            if (const auto *p = effect_param(effect, parent))
                list = &p->annotations;
            else if (const auto *ps = effect_pass(effect, parent))
                list = &ps->annotations;
            else if (const auto *t = effect_technique(effect, parent))
                list = &t->annotations;
        }
        if (list) {
            for (uint32_t idx : *list)
                if (eq(effect.annotations[idx].type_.name))
                    return kHAnnot | idx;
        }
        return 0u;
    }
    if (kind == kKParam || kind == kKElem)
        return find_param_path(effect, parent, name.data(), name.size(), kind);
    return 0u;
}

uint32_t d3dx_effect_enum(const D3dxEffect &effect, uint32_t parent, uint32_t index,
                          uint32_t kind) {
    if (kind == kKParam) {
        if (parent == 0)
            return index < effect.params.size() ? (kHParam | index) : 0u;
        size_t root = 0;
        std::vector<uint32_t> path;
        if (!effect_resolve_handle(effect, parent, root, path))
            return 0u;
        EfxType node{};
        size_t off = 0;
        std::optional<size_t> obj;
        if (!resolve_node(effect.params[root].type_, path, node, off, obj))
            return 0u;
        if (node.elements > 1u || node.class_ != kFxcStruct || index >= node.members.size())
            return 0u;
        return effect_child_handle(effect, parent, index);
    }
    if (kind == kKElem) {
        if (parent == 0)
            return index < effect.params.size() ? (kHParam | index) : 0u;
        size_t root = 0;
        std::vector<uint32_t> path;
        if (!effect_resolve_handle(effect, parent, root, path))
            return 0u;
        EfxType node{};
        size_t off = 0;
        std::optional<size_t> obj;
        if (!resolve_node(effect.params[root].type_, path, node, off, obj))
            return 0u;
        if (node.elements <= 1u || index >= node.elements)
            return 0u;
        return effect_child_handle(effect, parent, index);
    }
    if (kind == kKTech)
        return index < effect.techniques.size() ? (kHTech | index) : 0u;
    if (kind == kKPass) {
        const auto tech = handle_index(parent, kHTech);
        if (!tech.has_value() || *tech >= effect.techniques.size())
            return 0u;
        return index < effect.techniques[*tech].passes.size() ? pass_handle(*tech, index) : 0u;
    }
    if (kind == kKAnnot) {
        const std::vector<uint32_t> *list = nullptr;
        if (parent != 0) {
            if (const auto *p = effect_param(effect, parent))
                list = &p->annotations;
            else if (const auto *ps = effect_pass(effect, parent))
                list = &ps->annotations;
            else if (const auto *t = effect_technique(effect, parent))
                list = &t->annotations;
        }
        return (list && index < list->size()) ? (kHAnnot | (*list)[index]) : 0u;
    }
    return 0u;
}

Status d3dx_effect_set_technique(D3dxEffect &effect, uint32_t handle) {
    if (effect.batch.active())
        return invalid_call("ID3DXEffect::SetTechnique");
    if (handle == 0) {
        effect.technique = UINT32_MAX;
        return ok_status();
    }
    const auto idx = handle_index(handle, kHTech);
    if (!idx.has_value() || *idx >= effect.techniques.size())
        return invalid_call("ID3DXEffect::SetTechnique");
    effect.technique = *idx;
    return ok_status();
}

uint32_t d3dx_effect_current_technique(const D3dxEffect &effect) {
    return effect.technique == UINT32_MAX ? 0u : (kHTech | effect.technique);
}

Status d3dx_effect_validate_technique(const D3dxEffect &effect, uint32_t handle) {
    const EfxTechnique *tech = effect_technique(effect, handle);
    if (!tech)
        return invalid_call("ID3DXEffect::ValidateTechnique");
    FxError err{};
    if (!technique_supported(effect, *tech, err))
        return failed("ID3DXEffect::ValidateTechnique", err);
    return ok_status();
}

uint32_t d3dx_effect_find_next_valid(const D3dxEffect &effect, uint32_t handle) {
    uint32_t from = 0;
    if (handle != 0) {
        const auto idx = handle_index(handle, kHTech);
        if (!idx.has_value() || *idx >= effect.techniques.size())
            return 0u;
        from = *idx + 1u;
    }
    for (uint32_t i = from; i < effect.techniques.size(); ++i) {
        FxError err{};
        if (technique_supported(effect, effect.techniques[i], err))
            return kHTech | i;
    }
    return 0u;
}

bool d3dx_effect_is_parameter_used(const D3dxEffect &effect, uint32_t param, uint32_t tech_handle) {
    size_t root = 0;
    std::vector<uint32_t> path;
    if (!effect_resolve_handle(effect, param, root, path))
        return false;
    EfxType node{};
    size_t off = 0;
    std::optional<size_t> obj;
    if (!resolve_node(effect.params[root].type_, path, node, off, obj))
        return false;
    const EfxTechnique *tech = effect_technique(effect, tech_handle);
    if (!tech)
        return false;
    for (const auto &pass : tech->passes) {
        if (!pass.states)
            continue;
        for (const auto &st : *pass.states)
            if (state_uses_name(effect, st, node.name))
                return true;
    }
    return false;
}

uint32_t d3dx_effect_flags(const D3dxEffect &effect, uint32_t handle) {
    const ParamTarget *t = effect_target(effect, handle);
    return t ? t->flags : 0u;
}

uint32_t d3dx_effect_pool_id_of(const D3dxEffect &effect) {
    return effect.pool_id;
}

D3dxEffectShadersResult d3dx_effect_prepare_shaders(D3dxEffect &effect, D3d9Device &device) {
    std::set<uint32_t> ids;
    for (const auto &tech : effect.techniques) {
        for (const auto &pass : tech.passes) {
            if (!pass.states)
                continue;
            for (const auto &st : *pass.states) {
                if (st.op != kFxsVertexShader && st.op != kFxsPixelShader)
                    continue;
                if (st.selector.has_value()) {
                    if (const auto *list = referenced_array_ids(effect, st))
                        ids.insert(list->begin(), list->end());
                } else if (const auto id = state_shader_object(effect, st); id.has_value()) {
                    ids.insert(*id);
                }
            }
        }
    }

    rust::Vec<uint32_t> vertex;
    rust::Vec<uint32_t> pixel;
    struct Created {
        uint32_t id;
        bool is_pixel;
        uint32_t handle;
    };
    std::vector<Created> created;
    for (uint32_t id : ids) {
        const bool existed = effect.shaders.find(id) != effect.shaders.end();
        uint32_t handle = 0;
        FxError err{};
        if (!object_shader_handle(effect, device, id, handle, err)) {
            for (auto it = created.rbegin(); it != created.rend(); ++it) {
                effect.shaders.erase(it->id);
                d3d9_destroy_shader(device, it->is_pixel, it->handle);
            }
            return {failed("ID3DXEffect::Begin", err), {}, {}};
        }
        const bool is_pixel = effect.shaders[id].first;
        if (!existed)
            created.push_back({id, is_pixel, handle});
        if (is_pixel)
            pixel.push_back(handle);
        else
            vertex.push_back(handle);
    }
    std::sort(vertex.begin(), vertex.end());
    vertex.erase(std::unique(vertex.begin(), vertex.end()), vertex.end());
    std::sort(pixel.begin(), pixel.end());
    pixel.erase(std::unique(pixel.begin(), pixel.end()), pixel.end());
    return {ok_status(), std::move(vertex), std::move(pixel)};
}

ValueResult d3dx_effect_begin(D3dxEffect &effect, D3d9Device &device, uint32_t flags) {
    if (effect.lost || effect.started || effect.batch.active() ||
        effect.technique >= effect.techniques.size())
        return {invalid_call("ID3DXEffect::Begin"), 0u};
    FxError err{};
    const auto &tech = effect.techniques[effect.technique];
    if (!technique_supported(effect, tech, err))
        return {failed("ID3DXEffect::Begin", err), 0u};

    const uint32_t passes = uint32_t(tech.passes.size());
    const bool skip_state = (flags & 1u) != 0;
    const bool skip_shader = (flags & 2u) != 0;
    if (!skip_state && !effect.manager_mode) {
        const auto key = std::make_pair(effect.technique, skip_shader);
        auto it = effect.saved_keys.find(key);
        if (it == effect.saved_keys.end()) {
            CachedKeys ck{};
            FxError kerr{};
            ck.ok = touched_keys(effect, skip_shader, ck.keys, kerr);
            if (!ck.ok)
                ck.error = std::move(kerr);
            it = effect.saved_keys.emplace(key, std::move(ck)).first;
        }
        if (!it->second.ok)
            return {failed("ID3DXEffect::Begin", it->second.error), 0u};
        auto &block = it->second.block;
        if (block) {
            if (!device.native.state().capture_state_block(*block))
                return {failed("ID3DXEffect::Begin", invalid_arg("effect state capture failed")),
                        0u};
        } else {
            auto created = std::make_unique<d3d9_gl::NativeStateBlock>();
            if (!capture_effect_snapshot(device, it->second.keys, *created, err))
                return {failed("ID3DXEffect::Begin", err), 0u};
            block = std::move(created);
        }
        effect.saved = block.get();
    }
    effect.begin_flags = flags;
    effect.started = true;
    effect.pass = -1;
    return {ok_status(), passes};
}

D3dxEffectRunResult d3dx_effect_begin_pass(D3dxEffect &effect, D3d9Device &device, uint32_t index) {
    if (effect.lost || effect.batch.active() || !effect.started || effect.pass >= 0 ||
        effect.technique >= effect.techniques.size())
        return run_error(invalid_call("ID3DXEffect::BeginPass"));
    const auto &tech = effect.techniques[effect.technique];
    if (index >= tech.passes.size())
        return run_error(invalid_call("ID3DXEffect::BeginPass"));
    return prepare_pass(effect, device, tech.passes[index], index, false);
}

D3dxEffectRunResult d3dx_effect_commit(D3dxEffect &effect, D3d9Device &device) {
    if (effect.lost || effect.batch.active() || !effect.started)
        return run_error(invalid_call("ID3DXEffect::CommitChanges"));
    if (effect.pass < 0)
        return run_error(ok_status());
    const uint32_t index = uint32_t(effect.pass);
    if (effect.technique >= effect.techniques.size() ||
        index >= effect.techniques[effect.technique].passes.size())
        return run_error(invalid_call("ID3DXEffect::CommitChanges"));
    return prepare_pass(effect, device, effect.techniques[effect.technique].passes[index], index,
                        true);
}

void d3dx_effect_recycle(D3dxEffect &effect, rust::Vec<D3dxEffectCommand> commands,
                         rust::Vec<float> values) {
    if (commands.capacity() > effect.spare_commands.capacity())
        effect.spare_commands = std::move(commands);
    if (values.capacity() > effect.spare_values.capacity())
        effect.spare_values = std::move(values);
}

Status d3dx_effect_batch_finish(D3dxEffect &effect, bool success) {
    const auto b = effect.batch;
    effect.batch = {};
    if (b.kind == EffectBatchKind::BeginPass) {
        if (success)
            effect.pass = int32_t(b.pass_index);
        return ok_status();
    }
    if (b.kind == EffectBatchKind::Commit || b.kind == EffectBatchKind::ManagerChange)
        return ok_status();
    return invalid_call("ID3DXEffect::BatchFinish");
}

bool d3dx_effect_batch_active(const D3dxEffect &effect) {
    return effect.batch.active();
}

Status d3dx_effect_set_state_manager(D3dxEffect &effect, bool active) {
    if (effect.batch.active())
        return invalid_call("ID3DXEffect::SetStateManager");
    effect.manager_mode = active;
    effect.batch = {EffectBatchKind::ManagerChange, 0u};
    if (active)
        effect.saved = nullptr;
    return ok_status();
}

Status d3dx_effect_end_pass(D3dxEffect &effect) {
    if (effect.batch.active() || !effect.started || effect.pass < 0)
        return invalid_call("ID3DXEffect::EndPass");
    effect.pass = -1;
    return ok_status();
}

Status d3dx_effect_end(D3dxEffect &effect, D3d9Device &device) {
    if (effect.batch.active())
        return invalid_call("ID3DXEffect::End");
    if (!effect.started)
        return ok_status();
    if (!effect.manager_mode && (effect.begin_flags & 1u) == 0 && effect.saved)
        device.native.state().apply_state_block(*effect.saved);
    effect.saved = nullptr;
    effect.started = false;
    effect.pass = -1;
    return ok_status();
}

Status d3dx_effect_on_lost(D3dxEffect &effect, D3d9Device &device) {
    if (effect.batch.active())
        return invalid_call("ID3DXEffect::OnLostDevice");
    effect.saved = nullptr;
    effect.started = false;
    effect.pass = -1;
    effect.lost = true;
    clear_lost_textures(effect, device);
    return ok_status();
}

Status d3dx_effect_on_reset(D3dxEffect &effect, D3d9Device &) {
    if (effect.batch.active())
        return invalid_call("ID3DXEffect::OnResetDevice");
    effect.saved = nullptr;
    effect.started = false;
    effect.pass = -1;
    effect.lost = false;
    return ok_status();
}

void d3dx_effect_shutdown(D3dxEffect &effect, D3d9Device &) {
    effect.saved = nullptr;
    effect.started = false;
    effect.pass = -1;
    effect.batch = {};
}

} // namespace recomp::d3d

namespace rust {
template <> void box_delete<recomp::d3d::D3dxEffect>(recomp::d3d::D3dxEffect *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::D3dxEffectPool>(recomp::d3d::D3dxEffectPool *p) noexcept {
    delete p;
}
} // namespace rust
