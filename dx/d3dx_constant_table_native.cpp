#include "d3d_bridge_native_internal.h"

#include "../graphics/d3d9-gl/shader_ir.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace recomp::d3d {

namespace {

constexpr uint32_t kD3dxpcScalar = 0u;
constexpr uint32_t kD3dxpcVector = 1u;
constexpr uint32_t kD3dxpcMatrixRows = 2u;
constexpr uint32_t kD3dxpcMatrixColumns = 3u;
constexpr uint32_t kD3dxpcObject = 4u;
constexpr uint32_t kD3dxpcStruct = 5u;

constexpr uint32_t kD3dxptVoid = 0u;
constexpr uint32_t kD3dxptBool = 1u;
constexpr uint32_t kD3dxptInt = 2u;
constexpr uint32_t kD3dxptFloat = 3u;
constexpr uint32_t kD3dxptUnsupported = 19u;

constexpr uint32_t kD3dxrsBool = 0u;
constexpr uint32_t kD3dxrsInt4 = 1u;
constexpr uint32_t kD3dxrsFloat4 = 2u;
constexpr uint32_t kD3dxrsSampler = 3u;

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

constexpr uint32_t kCtabFourcc = 0x42415443u;
constexpr uint32_t kOpComment = 0xfffeu;
constexpr uint32_t kOpEnd = 0xffffu;
constexpr uint32_t kOpDef = 81u;
constexpr uint32_t kOpDefb = 47u;
constexpr uint32_t kOpDefi = 48u;
constexpr uint32_t kNoDefault = 0xffffffffu;

constexpr uint32_t kMaxTypeDepth = 32u;
constexpr uint32_t kMaxNodeCount = 4096u;

constexpr size_t kVsConstF = 512u;
constexpr size_t kPsConstF = 224u;
constexpr size_t kVsConstI = 16u;
constexpr size_t kPsConstI = 16u;
constexpr size_t kVsConstB = 16u;
constexpr size_t kPsConstB = 16u;

struct Error {
    StatusCode code = StatusCode::Ok;
    std::string message;
    explicit operator bool() const {
        return code != StatusCode::Ok;
    }
};

Error make_error(StatusCode code, const std::string &msg) {
    return {code, "D3DXConstantTable: " + msg};
}

Status to_status(const Error &e) {
    return err_status(e.code, e.message);
}

D3dxConstantTableResult empty_table_result(bool invalid_bytecode) {
    D3dxConstantTableResult out{};
    out.status = ok_status();
    out.invalid_bytecode = invalid_bytecode;
    return out;
}

D3dxConstantDesc empty_desc() {
    D3dxConstantDesc d{};
    d.default_offset = kNoDefault;
    return d;
}

struct Node {
    std::vector<uint8_t> name;
    uint32_t name_offset = 0;
    uint32_t register_set = 0;
    uint32_t register_index = 0;
    uint32_t register_count = 0;
    uint32_t class_ = 0;
    uint32_t type_ = 0;
    uint32_t rows = 0;
    uint32_t columns = 0;
    uint32_t elements = 0;
    uint32_t struct_members = 0;
    uint32_t bytes = 0;
    uint32_t default_offset = kNoDefault;
    std::vector<uint32_t> children;
};

struct ParsedNode {
    std::vector<uint8_t> name;
    uint32_t name_offset = 0;
    uint32_t register_set = 0;
    uint32_t register_index = 0;
    uint32_t register_count = 0;
    uint32_t class_ = 0;
    uint32_t type_ = 0;
    uint32_t rows = 0;
    uint32_t columns = 0;
    uint32_t elements = 0;
    uint32_t struct_members = 0;
    uint32_t bytes = 0;
    uint32_t default_offset = kNoDefault;
    uint32_t default_bytes = 0;
    std::vector<ParsedNode> children;
};

struct Chunk {
    enum class Kind : uint8_t { F, I, B };
    Kind kind = Kind::F;
    uint32_t start = 0;
    std::vector<float> fvalues;
    std::vector<int32_t> ivalues;
    std::vector<uint32_t> bvalues;

    size_t count() const {
        if (kind == Kind::F)
            return fvalues.size() / 4u;
        if (kind == Kind::I)
            return ivalues.size() / 4u;
        return bvalues.size();
    }

    size_t limit(bool pixel) const {
        if (kind == Kind::F)
            return pixel ? kPsConstF : kVsConstF;
        if (kind == Kind::I)
            return pixel ? kPsConstI : kVsConstI;
        return pixel ? kPsConstB : kVsConstB;
    }
};

bool rd_u32(const uint8_t *data, size_t len, size_t offset, uint32_t &out, Error &err) {
    if (offset > len || len - offset < 4u) {
        err = make_error(StatusCode::InvalidData, "CTAB offset is outside the payload");
        return false;
    }
    std::memcpy(&out, data + offset, 4u);
    return true;
}

bool rd_u16(const uint8_t *data, size_t len, size_t offset, uint16_t &out, Error &err) {
    if (offset > len || len - offset < 2u) {
        err = make_error(StatusCode::InvalidData, "CTAB offset is outside the payload");
        return false;
    }
    std::memcpy(&out, data + offset, 2u);
    return true;
}

bool rd_name(const uint8_t *data, size_t len, size_t offset, std::vector<uint8_t> &out,
             Error &err) {
    if (offset >= len) {
        err = make_error(StatusCode::InvalidData, "CTAB string offset is outside the payload");
        return false;
    }
    size_t end = offset;
    while (end < len && data[end] != 0)
        ++end;
    if (end >= len) {
        err = make_error(StatusCode::InvalidData, "CTAB string is not NUL-terminated");
        return false;
    }
    out.assign(data + offset, data + end);
    return true;
}

bool validate_name(const uint8_t *data, size_t len, uint32_t offset, Error &err) {
    if (offset == 0)
        return true;
    std::vector<uint8_t> tmp;
    return rd_name(data, len, offset, tmp, err);
}

uint32_t clamp_count(uint32_t max_index, uint32_t index, uint32_t size) {
    const uint32_t avail = max_index > index ? (max_index - index) : 0u;
    return std::min(size, avail);
}

bool checked_add_u32(uint32_t a, uint32_t b, uint32_t &out) {
    if (a > UINT32_MAX - b)
        return false;
    out = a + b;
    return true;
}

bool checked_mul_u32(uint32_t a, uint32_t b, uint32_t &out) {
    const uint64_t p = uint64_t(a) * uint64_t(b);
    if (p > UINT32_MAX)
        return false;
    out = uint32_t(p);
    return true;
}

bool sum_default_bytes(const std::vector<ParsedNode> &children, uint32_t &out, Error &err) {
    uint32_t total = 0;
    for (const auto &child : children) {
        if (!checked_add_u32(total, child.default_bytes, total)) {
            err = make_error(StatusCode::InvalidData, "CTAB default value size overflows");
            return false;
        }
    }
    out = total;
    return true;
}

bool parse_type(const uint8_t *data, size_t len, uint32_t type_offset, bool is_element,
                uint32_t index, uint32_t max_index, std::optional<uint32_t> &def,
                uint32_t name_offset, uint32_t register_set, uint32_t depth, uint32_t &budget,
                ParsedNode &out, Error &err) {
    if (depth > kMaxTypeDepth) {
        err = make_error(StatusCode::InvalidData, "CTAB type nesting is too deep");
        return false;
    }
    if (budget == 0) {
        err = make_error(StatusCode::InvalidData, "CTAB constant tree is too large");
        return false;
    }
    --budget;
    if (register_set > kD3dxrsSampler) {
        err = make_error(StatusCode::Unsupported,
                         "constant register set is not in the published enumeration");
        return false;
    }
    uint16_t class16 = 0, type16 = 0, rows16 = 0, cols16 = 0, elems16 = 0, members16 = 0;
    uint32_t member_info = 0;
    const size_t base = type_offset;
    if (!rd_u16(data, len, base, class16, err) || !rd_u16(data, len, base + 2, type16, err) ||
        !rd_u16(data, len, base + 4, rows16, err) || !rd_u16(data, len, base + 6, cols16, err) ||
        !rd_u16(data, len, base + 8, elems16, err) ||
        !rd_u16(data, len, base + 10, members16, err) ||
        !rd_u32(data, len, base + 12, member_info, err))
        return false;

    const uint32_t cls = class16;
    const uint32_t ptype = type16;
    const uint32_t rows = rows16;
    const uint32_t cols = cols16;
    const uint32_t elements = elems16;
    const uint32_t struct_members = members16;

    if (cls > kD3dxpcStruct) {
        err = make_error(StatusCode::Unsupported,
                         "constant class is not in the published enumeration");
        return false;
    }
    if (ptype > kD3dxptUnsupported) {
        err = make_error(StatusCode::InvalidData,
                         "CTAB constant parameter type is not in the published enumeration");
        return false;
    }
    if (rows == 0 || cols == 0 || elements == 0) {
        err = make_error(StatusCode::InvalidData, "CTAB constant has an empty shape");
        return false;
    }
    if (cls != kD3dxpcStruct && (rows > 4 || cols > 4)) {
        err =
            make_error(StatusCode::InvalidData, "CTAB constant dimensions exceed four components");
        return false;
    }
    if (cls == kD3dxpcStruct && struct_members == 0) {
        err = make_error(StatusCode::InvalidData, "CTAB struct constant has no members");
        return false;
    }
    if (cls != kD3dxpcStruct && register_set != kD3dxrsSampler && ptype != kD3dxptVoid &&
        ptype != kD3dxptBool && ptype != kD3dxptInt && ptype != kD3dxptFloat) {
        err = make_error(StatusCode::Unsupported,
                         "non-numeric types in numeric register sets are not implemented");
        return false;
    }

    std::vector<uint8_t> name;
    if (!rd_name(data, len, name_offset, name, err))
        return false;

    const uint32_t default_offset = def.value_or(kNoDefault);
    const uint32_t byte_elements = is_element ? 1u : elements;
    uint32_t bytes = 0;
    if (!checked_mul_u32(4u, byte_elements, bytes) || !checked_mul_u32(bytes, rows, bytes) ||
        !checked_mul_u32(bytes, cols, bytes)) {
        err = make_error(StatusCode::InvalidData, "CTAB constant byte size overflows");
        return false;
    }

    std::vector<ParsedNode> children;
    uint32_t register_count = 0;
    uint32_t default_bytes = 0;

    if (elements > 1 && !is_element) {
        uint32_t size = 0;
        for (uint32_t i = 0; i < elements; ++i) {
            uint32_t next_idx = 0;
            if (!checked_add_u32(index, size, next_idx)) {
                err = make_error(StatusCode::InvalidData, "CTAB register index overflows");
                return false;
            }
            ParsedNode child{};
            if (!parse_type(data, len, type_offset, true, next_idx, max_index, def, name_offset,
                            register_set, depth + 1, budget, child, err))
                return false;
            if (!checked_add_u32(size, child.register_count, size)) {
                err = make_error(StatusCode::InvalidData, "CTAB register count overflows");
                return false;
            }
            children.push_back(std::move(child));
        }
        register_count = clamp_count(max_index, index, size);
        if (!sum_default_bytes(children, default_bytes, err))
            return false;
    } else if (cls == kD3dxpcStruct) {
        uint32_t size = 0;
        for (uint32_t m = 0; m < struct_members; ++m) {
            const uint64_t moff = uint64_t(member_info) + uint64_t(m) * 8u;
            if (moff > len) {
                err = make_error(StatusCode::InvalidData, "CTAB struct member offset overflows");
                return false;
            }
            uint32_t mname = 0, mtype = 0;
            if (!rd_u32(data, len, size_t(moff), mname, err) ||
                !rd_u32(data, len, size_t(moff + 4u), mtype, err) ||
                !validate_name(data, len, mname, err))
                return false;
            uint32_t next_idx = 0;
            if (!checked_add_u32(index, size, next_idx)) {
                err = make_error(StatusCode::InvalidData, "CTAB register index overflows");
                return false;
            }
            ParsedNode child{};
            if (!parse_type(data, len, mtype, false, next_idx, max_index, def, mname, register_set,
                            depth + 1, budget, child, err))
                return false;
            if (!checked_add_u32(size, child.register_count, size)) {
                err = make_error(StatusCode::InvalidData, "CTAB register count overflows");
                return false;
            }
            children.push_back(std::move(child));
        }
        register_count = clamp_count(max_index, index, size);
        if (!sum_default_bytes(children, default_bytes, err))
            return false;
    } else {
        uint32_t offset_diff = 0;
        uint32_t size = 0;
        if (!checked_mul_u32(cols, rows, offset_diff))
            offset_diff = UINT32_MAX;
        size = offset_diff;
        bool fail = false;
        switch (register_set) {
        case kD3dxrsBool:
            fail = !(cls == kD3dxpcScalar || cls == kD3dxpcVector || cls == kD3dxpcMatrixRows ||
                     cls == kD3dxpcMatrixColumns);
            break;
        case kD3dxrsFloat4:
        case kD3dxrsInt4:
            switch (cls) {
            case kD3dxpcVector:
                size = 1u;
                offset_diff = rows <= UINT32_MAX / 4u ? rows * 4u : UINT32_MAX;
                break;
            case kD3dxpcScalar:
                offset_diff = rows <= UINT32_MAX / 4u ? rows * 4u : UINT32_MAX;
                break;
            case kD3dxpcMatrixRows:
                offset_diff = rows <= UINT32_MAX / 4u ? rows * 4u : UINT32_MAX;
                size = rows;
                break;
            case kD3dxpcMatrixColumns:
                offset_diff = cols <= UINT32_MAX / 4u ? cols * 4u : UINT32_MAX;
                size = cols;
                break;
            default:
                fail = true;
                break;
            }
            break;
        case kD3dxrsSampler:
            size = 1u;
            fail = cls != kD3dxpcObject;
            break;
        default:
            fail = true;
            break;
        }
        if (fail) {
            err = make_error(StatusCode::Unsupported, "constant class " + std::to_string(cls) +
                                                          " is not valid for register set " +
                                                          std::to_string(register_set));
            return false;
        }
        if (!checked_mul_u32(offset_diff, 4u, default_bytes)) {
            err = make_error(StatusCode::InvalidData, "CTAB default value size overflows");
            return false;
        }
        if (def.has_value()) {
            uint32_t next_def = 0;
            if (!checked_add_u32(*def, default_bytes, next_def)) {
                err = make_error(StatusCode::InvalidData, "CTAB default value offset overflows");
                return false;
            }
            *def = next_def;
        }
        register_count = clamp_count(max_index, index, size);
    }

    if (default_offset != kNoDefault) {
        if (uint64_t(default_offset) + uint64_t(default_bytes) > len) {
            err = make_error(StatusCode::InvalidData,
                             "CTAB default value range is outside the payload");
            return false;
        }
    }

    out.name = std::move(name);
    out.name_offset = name_offset;
    out.register_set = register_set;
    out.register_index = index;
    out.register_count = register_count;
    out.class_ = cls;
    out.type_ = ptype;
    out.rows = rows;
    out.columns = cols;
    out.elements = is_element ? 1u : elements;
    out.struct_members = struct_members;
    out.bytes = bytes;
    out.default_offset = default_offset;
    out.default_bytes = default_bytes;
    out.children = std::move(children);
    return true;
}

uint32_t flatten(ParsedNode &&node, std::vector<Node> &nodes) {
    const uint32_t index = uint32_t(nodes.size());
    Node n{};
    n.name = std::move(node.name);
    n.name_offset = node.name_offset;
    n.register_set = node.register_set;
    n.register_index = node.register_index;
    n.register_count = node.register_count;
    n.class_ = node.class_;
    n.type_ = node.type_;
    n.rows = node.rows;
    n.columns = node.columns;
    n.elements = node.elements;
    n.struct_members = node.struct_members;
    n.bytes = node.bytes;
    n.default_offset = node.default_offset;
    nodes.push_back(std::move(n));
    std::vector<uint32_t> children;
    children.reserve(node.children.size());
    for (auto &child : node.children)
        children.push_back(flatten(std::move(child), nodes));
    nodes[index].children = std::move(children);
    return index;
}

bool instruction_length(const uint32_t *words, size_t count, size_t at, uint32_t major,
                        size_t &length, Error &err) {
    if (at >= count) {
        err = make_error(StatusCode::InvalidData, "shader instruction is outside the bytecode");
        return false;
    }
    const uint32_t token = words[at];
    const uint32_t opcode = token & 0xffffu;
    if (opcode == kOpComment) {
        length = (token >> 16) & 0x7fffu;
        return true;
    }
    if (major > 1u) {
        length = (token >> 24) & 0xfu;
        return true;
    }
    if (opcode == kOpEnd) {
        err =
            make_error(StatusCode::InvalidData, "shader bytecode contains an unexpected END token");
        return false;
    }
    if (opcode == kOpDef || opcode == kOpDefi) {
        length = 5u;
        return true;
    }
    if (opcode == kOpDefb) {
        length = 2u;
        return true;
    }
    size_t cursor = at + 1u;
    size_t n = 0;
    while (true) {
        if (cursor >= count) {
            err = make_error(StatusCode::InvalidData, "shader operands extend past the bytecode");
            return false;
        }
        if ((words[cursor] & 0x80000000u) == 0)
            break;
        ++cursor;
        ++n;
    }
    length = n;
    return true;
}

bool find_ctab_payload(const uint32_t *words, size_t count,
                       std::optional<std::vector<uint8_t>> &out, Error &err) {
    out.reset();
    if (count == 0)
        return true;
    const uint32_t major = (words[0] >> 8) & 0xffu;
    size_t at = 1u;
    while (at < count) {
        const uint32_t token = words[at];
        const uint32_t opcode = token & 0xffffu;
        if (opcode == kOpEnd)
            return true;
        if (opcode == kOpComment) {
            const size_t length = (token >> 16) & 0x7fffu;
            if (length == 0) {
                err = make_error(StatusCode::InvalidData, "shader comment has no payload");
                return false;
            }
            const size_t payload = at + 1u;
            if (payload > count || length > count - payload) {
                err =
                    make_error(StatusCode::InvalidData, "shader comment extends past the bytecode");
                return false;
            }
            if (words[payload] == kCtabFourcc) {
                std::vector<uint8_t> bytes((length - 1u) * 4u);
                if (length > 1u)
                    std::memcpy(bytes.data(), words + payload + 1u, bytes.size());
                out = std::move(bytes);
                return true;
            }
            at = payload + length;
            continue;
        }
        size_t length = 0;
        if (!instruction_length(words, count, at, major, length, err))
            return false;
        if (length + 1u > count - at) {
            at = count;
            break;
        }
        at += 1u + length;
    }
    return true;
}

bool parse_ctab(const uint8_t *data, size_t len, uint32_t &creator, uint32_t &version,
                uint32_t &constants, std::vector<ParsedNode> &roots, Error &err) {
    if (len < 28u) {
        err = make_error(StatusCode::InvalidData, "CTAB payload is shorter than its header");
        return false;
    }
    uint32_t hdr_size = 0, constant_info = 0;
    if (!rd_u32(data, len, 0, hdr_size, err))
        return false;
    if (hdr_size != 28u) {
        err = make_error(StatusCode::InvalidData, "CTAB header size is not the published size");
        return false;
    }
    if (!rd_u32(data, len, 4, creator, err) || !validate_name(data, len, creator, err) ||
        !rd_u32(data, len, 8, version, err) || !rd_u32(data, len, 12, constants, err) ||
        !rd_u32(data, len, 16, constant_info, err))
        return false;
    const uint64_t entries = uint64_t(constants) * 20u;
    if (uint64_t(constant_info) + entries > len) {
        err = make_error(StatusCode::InvalidData, "CTAB constant table extends past the payload");
        return false;
    }
    uint32_t budget = kMaxNodeCount;
    roots.clear();
    roots.reserve(constants);
    for (uint32_t i = 0; i < constants; ++i) {
        const size_t entry = size_t(constant_info) + size_t(i) * 20u;
        uint32_t name = 0, type_info = 0, default_raw = 0;
        uint16_t reg_set = 0, reg_index = 0, reg_count = 0;
        if (!rd_u32(data, len, entry, name, err) || !rd_u16(data, len, entry + 4, reg_set, err) ||
            !rd_u16(data, len, entry + 6, reg_index, err) ||
            !rd_u16(data, len, entry + 8, reg_count, err) ||
            !rd_u32(data, len, entry + 12, type_info, err) ||
            !rd_u32(data, len, entry + 16, default_raw, err))
            return false;
        const uint32_t max_index = uint32_t(reg_index) + uint32_t(reg_count);
        std::optional<uint32_t> def;
        if (default_raw != 0)
            def = default_raw;
        ParsedNode node{};
        if (!parse_type(data, len, type_info, false, reg_index, max_index, def, name, reg_set, 0,
                        budget, node, err))
            return false;
        if (reg_set == kD3dxrsInt4) {
            node.register_count = reg_count;
            if (node.default_offset != kNoDefault) {
                if (uint64_t(node.default_offset) + uint64_t(reg_count) * 16u > len) {
                    err = make_error(StatusCode::InvalidData,
                                     "CTAB integer defaults extend past the payload");
                    return false;
                }
            }
        }
        roots.push_back(std::move(node));
    }
    return true;
}

float get_float(uint32_t intype, uint32_t word) {
    if (intype == kD3dxptFloat || intype == kD3dxptVoid) {
        float f = 0.0f;
        std::memcpy(&f, &word, 4u);
        return f;
    }
    if (intype == kD3dxptInt)
        return float(static_cast<int32_t>(word));
    if (intype == kD3dxptBool)
        return word != 0 ? 1.0f : 0.0f;
    return 0.0f;
}

int32_t get_int(uint32_t intype, uint32_t word) {
    if (intype == kD3dxptFloat) {
        float value = 0.0f;
        std::memcpy(&value, &word, 4u);
        if (value >= float(INT32_MIN) && value < 2147483648.0f)
            return static_cast<int32_t>(value);
        return INT32_MIN;
    }
    if (intype == kD3dxptInt || intype == kD3dxptVoid)
        return static_cast<int32_t>(word);
    if (intype == kD3dxptBool)
        return word != 0 ? 1 : 0;
    return 0;
}

uint32_t get_bool(uint32_t intype, uint32_t word) {
    if (intype == kD3dxptFloat || intype == kD3dxptInt || intype == kD3dxptBool)
        return word != 0 ? 1u : 0u;
    if (intype == kD3dxptVoid)
        return word;
    return 0u;
}

uint32_t convert_word(uint32_t intype, uint32_t word, uint32_t outtype) {
    if (intype == outtype)
        return word;
    if (outtype == kD3dxptFloat) {
        const float f = get_float(intype, word);
        uint32_t bits = 0;
        std::memcpy(&bits, &f, 4u);
        return bits;
    }
    if (outtype == kD3dxptInt)
        return static_cast<uint32_t>(get_int(intype, word));
    if (outtype == kD3dxptBool)
        return get_bool(intype, word);
    return 0u;
}

bool setter_applies(uint32_t setter, uint32_t cls) {
    switch (setter) {
    case kSetBool:
    case kSetInt:
    case kSetFloat:
        return cls == kD3dxpcScalar;
    case kSetVector:
        return cls != kD3dxpcMatrixRows && cls != kD3dxpcMatrixColumns;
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

} // namespace

struct D3dxConstantTable {
    std::vector<uint8_t> buffer;
    uint32_t creator_offset = 0;
    uint32_t version = 0;
    uint32_t constants = 0;
    std::vector<Node> nodes;
    std::vector<uint32_t> roots;

    bool set_node(uint32_t node_index, const std::vector<uint32_t> &source, uint32_t intype,
                  size_t &size, uint32_t incol, uint32_t inclass, size_t index,
                  std::vector<Chunk> &out, uint32_t &ret_out, Error &err) const {
        const Node &node = nodes[node_index];
        const uint32_t rows = node.rows;
        const uint32_t cols = node.columns;
        if (size < size_t(rows) * size_t(cols)) {
            size = 0;
            ret_out = 0;
            return true;
        }
        if (node.class_ == kD3dxpcStruct) {
            err = make_error(StatusCode::Unsupported,
                             "struct constant conversion is not implemented for setters");
            return false;
        }
        if (node.elements > 1u) {
            uint32_t last = 0;
            uint32_t element = 0;
            while (element < node.elements && size > 0) {
                uint32_t step = 0;
                if (!set_node(node.children[element], source, intype, size, incol, inclass,
                              index + last, out, step, err))
                    return false;
                last = (last <= UINT32_MAX - step) ? (last + step) : UINT32_MAX;
                if (inclass == kD3dxpcMatrixRows && node.class_ == kD3dxpcVector &&
                    (element % 4u) == 3u) {
                    last = (last <= UINT32_MAX - 12u) ? (last + 12u) : UINT32_MAX;
                    size = size < 12u ? 0u : (size - 12u);
                }
                ++element;
            }
            ret_out = last;
            return true;
        }

        uint32_t regcount = 0;
        uint32_t regsize = 0;
        uint32_t cin = 1u;
        uint32_t rin = 1u;
        switch (node.class_) {
        case kD3dxpcScalar:
        case kD3dxpcVector:
        case kD3dxpcMatrixRows:
            regcount = std::min(node.register_count, rows);
            if (inclass == kD3dxpcMatrixRows)
                cin = incol;
            else
                rin = incol;
            regsize = cols;
            break;
        case kD3dxpcMatrixColumns:
            regcount = std::min(node.register_count, cols);
            if (inclass == kD3dxpcMatrixRows)
                rin = incol;
            else
                cin = incol;
            regsize = rows;
            break;
        default:
            err = make_error(StatusCode::Unsupported,
                             "constant class is not valid for numeric setters");
            return false;
        }
        if (regsize == 0) {
            err = make_error(StatusCode::InvalidArgument, "constant has a zero register size");
            return false;
        }

        uint32_t ret = 0;
        size_t subtract = 0;
        switch (inclass) {
        case kD3dxpcScalar:
            ret = cols * rows;
            subtract = size_t(ret);
            break;
        case kD3dxpcVector:
            switch (node.class_) {
            case kD3dxpcMatrixRows: {
                const size_t need = size_t(regcount) * 4u;
                if (size < need) {
                    size = 0;
                    ret_out = 0;
                    return true;
                }
                ret = regcount * 4u;
                subtract = need;
                break;
            }
            case kD3dxpcMatrixColumns:
                ret = regsize * 4u;
                subtract = size_t(regcount) * 4u;
                break;
            case kD3dxpcScalar:
                ret = 1u;
                subtract = 1u;
                break;
            case kD3dxpcVector:
                ret = 4u;
                subtract = 4u;
                break;
            default:
                err = make_error(StatusCode::Unsupported,
                                 "constant class is not valid for this setter");
                return false;
            }
            break;
        case kD3dxpcMatrixRows:
            switch (node.class_) {
            case kD3dxpcMatrixRows:
            case kD3dxpcMatrixColumns:
                if (size < 16u) {
                    size = 0;
                    ret_out = 0;
                    return true;
                }
                ret = 16u;
                subtract = 16u;
                break;
            case kD3dxpcScalar:
                ret = 4u;
                subtract = 4u;
                break;
            case kD3dxpcVector:
                ret = 1u;
                subtract = 1u;
                break;
            default:
                err = make_error(StatusCode::Unsupported,
                                 "constant class is not valid for this setter");
                return false;
            }
            break;
        case kD3dxpcMatrixColumns:
            switch (node.class_) {
            case kD3dxpcMatrixRows:
            case kD3dxpcMatrixColumns:
                if (size < 16u) {
                    size = 0;
                    ret_out = 0;
                    return true;
                }
                ret = 16u;
                subtract = 16u;
                break;
            case kD3dxpcScalar:
                ret = 1u;
                subtract = 1u;
                break;
            case kD3dxpcVector:
                ret = 4u;
                subtract = 4u;
                break;
            default:
                err = make_error(StatusCode::Unsupported,
                                 "constant class is not valid for this setter");
                return false;
            }
            break;
        default:
            err = make_error(StatusCode::Unsupported, "source class is not valid for this setter");
            return false;
        }
        size = size > subtract ? (size - subtract) : 0u;

        auto read_word = [&](size_t pos, uint32_t &word) -> bool {
            if (pos >= source.size()) {
                err = make_error(
                    StatusCode::Unsupported,
                    "partial setter layout requires source words outside the supplied input");
                return false;
            }
            word = source[pos];
            return true;
        };

        switch (node.register_set) {
        case kD3dxrsBool: {
            regcount = std::min(node.register_count, cols * rows);
            Chunk c{};
            c.kind = Chunk::Kind::B;
            c.start = node.register_index;
            c.bvalues.reserve(regcount);
            uint32_t lane = 0;
            for (uint32_t r = 0; r < regcount; ++r) {
                const size_t pos = index + size_t(r / regsize) * rin + size_t(lane) * cin;
                uint32_t raw = 0;
                if (!read_word(pos, raw))
                    return false;
                const uint32_t val =
                    convert_word(node.type_, convert_word(intype, raw, node.type_), kD3dxptBool);
                c.bvalues.push_back(val);
                ++lane;
                if (lane >= regsize)
                    lane = 0;
            }
            out.push_back(std::move(c));
            break;
        }
        case kD3dxrsInt4: {
            Chunk c{};
            c.kind = Chunk::Kind::I;
            c.start = node.register_index;
            c.ivalues.reserve(size_t(regcount) * 4u);
            for (uint32_t r = 0; r < regcount; ++r) {
                int32_t vec[4] = {0, 0, 1, 0};
                for (uint32_t lane = 0; lane < regsize; ++lane) {
                    const size_t pos = index + size_t(r) * rin + size_t(lane) * cin;
                    uint32_t raw = 0;
                    if (!read_word(pos, raw))
                        return false;
                    if (lane < 4u) {
                        const uint32_t val = convert_word(
                            node.type_, convert_word(intype, raw, node.type_), kD3dxptInt);
                        vec[lane] = static_cast<int32_t>(val);
                    }
                }
                c.ivalues.insert(c.ivalues.end(), vec, vec + 4);
            }
            out.push_back(std::move(c));
            break;
        }
        case kD3dxrsFloat4: {
            Chunk c{};
            c.kind = Chunk::Kind::F;
            c.start = node.register_index;
            c.fvalues.reserve(size_t(regcount) * 4u);
            for (uint32_t r = 0; r < regcount; ++r) {
                float vec[4] = {0.f, 0.f, 0.f, 0.f};
                for (uint32_t lane = 0; lane < regsize; ++lane) {
                    const size_t pos = index + size_t(r) * rin + size_t(lane) * cin;
                    uint32_t raw = 0;
                    if (!read_word(pos, raw))
                        return false;
                    if (lane < 4u) {
                        const uint32_t val = convert_word(
                            node.type_, convert_word(intype, raw, node.type_), kD3dxptFloat);
                        std::memcpy(&vec[lane], &val, 4u);
                    }
                }
                c.fvalues.insert(c.fvalues.end(), vec, vec + 4);
            }
            out.push_back(std::move(c));
            break;
        }
        default:
            err = make_error(StatusCode::Unsupported,
                             "constant register set is not valid for numeric setters");
            return false;
        }
        ret_out = ret;
        return true;
    }

    Status apply_chunks(D3d9Device &device, const std::vector<Chunk> &chunks) const {
        const bool pixel = (version & 0xffff0000u) != 0xfffe0000u;
        for (const auto &c : chunks) {
            const size_t lim = c.limit(pixel);
            if (size_t(c.start) > lim || c.count() > lim - size_t(c.start))
                return err_status(StatusCode::InvalidArgument,
                                  "shader constant register range is out of bounds");
        }
        for (const auto &c : chunks) {
            bool ok = false;
            if (c.kind == Chunk::Kind::F)
                ok = device.native.state().set_float_constants(pixel, c.start, c.fvalues.data(),
                                                               c.fvalues.size() / 4u);
            else if (c.kind == Chunk::Kind::I)
                ok = device.native.state().set_int_constants(pixel, c.start, c.ivalues.data(),
                                                             c.ivalues.size() / 4u);
            else
                ok = device.native.state().set_bool_constants(pixel, c.start, c.bvalues.data(),
                                                              c.bvalues.size());
            if (!ok)
                return err_status(StatusCode::InvalidArgument,
                                  "shader constant register range is out of bounds");
        }
        return ok_status();
    }
};

namespace {

std::optional<uint32_t> resolve_element(const D3dxConstantTable &table, uint32_t node,
                                        const uint8_t *name, size_t len);

std::optional<uint32_t> resolve_name(const D3dxConstantTable &table, std::optional<uint32_t> parent,
                                     const uint8_t *name, size_t len) {
    if (len == 0)
        return std::nullopt;
    size_t split = 0;
    while (split < len && name[split] != '.' && name[split] != '[')
        ++split;
    std::vector<uint32_t> candidates;
    if (!parent.has_value()) {
        candidates = table.roots;
    } else {
        if (*parent >= table.nodes.size())
            return std::nullopt;
        const Node &p = table.nodes[*parent];
        const size_t n = std::min<size_t>(p.struct_members, p.children.size());
        candidates.assign(p.children.begin(), p.children.begin() + n);
    }
    for (uint32_t cand : candidates) {
        const auto &cname = table.nodes[cand].name;
        if (cname.size() != split || (split > 0 && std::memcmp(cname.data(), name, split) != 0))
            continue;
        if (split == len)
            return cand;
        if (name[split] == '.')
            return resolve_name(table, cand, name + split + 1u, len - split - 1u);
        if (name[split] == '[')
            return resolve_element(table, cand, name + split, len - split);
        return std::nullopt;
    }
    return std::nullopt;
}

std::optional<uint32_t> resolve_element(const D3dxConstantTable &table, uint32_t node,
                                        const uint8_t *name, size_t len) {
    if (len == 0 || name[0] != '[')
        return std::nullopt;
    size_t close = 1u;
    while (close < len && name[close] != ']')
        ++close;
    if (close >= len || close == 1u)
        return std::nullopt;
    uint32_t index = 0;
    for (size_t i = 1u; i < close; ++i) {
        if (name[i] < '0' || name[i] > '9')
            return std::nullopt;
        const uint64_t next = uint64_t(index) * 10u + uint64_t(name[i] - '0');
        if (next > UINT32_MAX)
            return std::nullopt;
        index = uint32_t(next);
    }
    const Node &cur = table.nodes[node];
    uint32_t element = node;
    if (cur.elements > 1u) {
        if (index >= cur.elements || index >= cur.children.size())
            return std::nullopt;
        element = cur.children[index];
    } else {
        if (index != 0)
            return std::nullopt;
        element = cur.children.empty() ? node : cur.children[0];
    }
    const size_t after = close + 1u;
    if (after == len)
        return element;
    if (name[after] == '.')
        return resolve_name(table, element, name + after + 1u, len - after - 1u);
    if (name[after] == '[')
        return resolve_element(table, element, name + after, len - after);
    return std::nullopt;
}

} // namespace

bool ctab_constants(const uint8_t *code, size_t size, std::vector<CtabConstInfo> &out,
                    StatusCode &err_code, std::string &err) {
    out.clear();
    if (size < 4u || (size % 4u) != 0) {
        err_code = StatusCode::InvalidData;
        err = "CTAB source is not DWORD aligned";
        return false;
    }
    const size_t words = size / 4u;
    size_t at = 1u;
    Error e{};
    while (at < words) {
        uint32_t token = 0;
        if (!rd_u32(code, size, at * 4u, token, e)) {
            err_code = e.code;
            err = e.message;
            return false;
        }
        if ((token & 0xffffu) != kOpComment)
            break;
        const size_t length = (token >> 16) & 0x7fffu;
        if (length == 0 || length > words - (at + 1u)) {
            err_code = StatusCode::InvalidData;
            err = "CTAB comment runs past the bytecode";
            return false;
        }
        uint32_t fourcc = 0;
        if (!rd_u32(code, size, (at + 1u) * 4u, fourcc, e)) {
            err_code = e.code;
            err = e.message;
            return false;
        }
        if (fourcc == kCtabFourcc) {
            const uint8_t *payload = code + (at + 2u) * 4u;
            const size_t payload_len = (length - 1u) * 4u;
            uint32_t creator = 0, version = 0, constants = 0;
            std::vector<ParsedNode> nodes;
            if (!parse_ctab(payload, payload_len, creator, version, constants, nodes, e)) {
                err_code = e.code;
                err = e.message;
                return false;
            }
            out.reserve(nodes.size());
            for (auto &n : nodes) {
                out.push_back({std::move(n.name), n.register_set, n.register_index,
                               n.register_count, n.class_, n.rows, n.columns, n.elements});
            }
            return true;
        }
        at += 1u + length;
    }
    return true;
}

rust::Box<D3dxConstantTable> new_d3dx_constant_table() {
    return rust::Box<D3dxConstantTable>(new D3dxConstantTable());
}

D3dxConstantTableDesc d3dx_constant_table_info(const D3dxConstantTable &table) {
    return {table.creator_offset, table.version, table.constants};
}

D3dxConstantTableResult d3dx_constant_table_create(D3dxConstantTable &table,
                                                   rust::Slice<const uint32_t> code) {
    if (code.empty())
        return empty_table_result(true);
    const uint32_t high = code[0] >> 16;
    if (high != 0xfffeu && high != 0xffffu)
        return empty_table_result(true);
    const bool pixel = high == 0xffffu;
    d3d9_gl::shader_ir::Program decoded;
    std::string decode_err;
    if (!d3d9_gl::shader_ir::decode(code.data(), code.size(), pixel, &decoded, &decode_err)) {
        D3dxConstantTableResult res = empty_table_result(false);
        res.status = err_status(StatusCode::InvalidData, decode_err);
        return res;
    }
    const size_t count = decoded.word_count > 0 && decoded.word_count <= code.size()
                             ? decoded.word_count
                             : code.size();
    std::optional<std::vector<uint8_t>> payload;
    Error e{};
    if (!find_ctab_payload(code.data(), count, payload, e)) {
        D3dxConstantTableResult res = empty_table_result(false);
        res.status = to_status(e);
        return res;
    }
    if (!payload.has_value()) {
        D3dxConstantTableResult res = empty_table_result(false);
        res.status = err_status(StatusCode::InvalidData, "shader bytecode has no CTAB comment");
        return res;
    }
    uint32_t creator = 0, version = 0, constants = 0;
    std::vector<ParsedNode> parsed_roots;
    if (!parse_ctab(payload->data(), payload->size(), creator, version, constants, parsed_roots,
                    e)) {
        D3dxConstantTableResult res = empty_table_result(false);
        res.status = to_status(e);
        return res;
    }
    std::vector<Node> nodes;
    std::vector<uint32_t> roots;
    roots.reserve(parsed_roots.size());
    for (auto &r : parsed_roots)
        roots.push_back(flatten(std::move(r), nodes));
    table.buffer = std::move(*payload);
    table.creator_offset = creator;
    table.version = version;
    table.constants = constants;
    table.nodes = std::move(nodes);
    table.roots = std::move(roots);

    D3dxConstantTableResult res{};
    res.status = ok_status();
    res.buffer = table.buffer;
    res.desc = {creator, version, constants};
    res.node_count = uint32_t(table.nodes.size());
    res.invalid_bytecode = false;
    return res;
}

D3dxConstantDescResult d3dx_constant_table_desc(const D3dxConstantTable &table, uint32_t node) {
    if (node >= table.nodes.size())
        return {err_status(StatusCode::InvalidArgument, "constant table node is out of range"),
                empty_desc()};
    const Node &entry = table.nodes[node];
    return {ok_status(),
            {entry.name_offset, entry.register_set, entry.register_index, entry.register_count,
             entry.class_, entry.type_, entry.rows, entry.columns, entry.elements,
             entry.struct_members, entry.bytes, entry.default_offset}};
}

int32_t d3dx_constant_table_constant(const D3dxConstantTable &table, uint32_t parent,
                                     uint32_t index) {
    if (parent == UINT32_MAX)
        return index < table.roots.size() ? int32_t(table.roots[index]) : -1;
    if (parent >= table.nodes.size())
        return -1;
    const Node &node = table.nodes[parent];
    if (index >= node.struct_members || index >= node.children.size())
        return -1;
    return int32_t(node.children[index]);
}

int32_t d3dx_constant_table_element(const D3dxConstantTable &table, uint32_t node, uint32_t index) {
    if (node >= table.nodes.size())
        return -1;
    const Node &entry = table.nodes[node];
    if (index >= entry.elements)
        return -1;
    if (entry.elements > 1u)
        return index < entry.children.size() ? int32_t(entry.children[index]) : -1;
    return int32_t(node);
}

uint32_t d3dx_constant_table_sampler(const D3dxConstantTable &table, uint32_t node) {
    if (node < table.nodes.size() && table.nodes[node].register_set == kD3dxrsSampler)
        return table.nodes[node].register_index;
    return UINT32_MAX;
}

int32_t d3dx_constant_table_find(const D3dxConstantTable &table, uint32_t parent,
                                 rust::Slice<const uint8_t> name) {
    if (name.empty())
        return -1;
    std::optional<uint32_t> p;
    if (parent != UINT32_MAX) {
        if (parent >= table.nodes.size())
            return -1;
        p = parent;
    }
    const auto found = resolve_name(table, p, name.data(), name.size());
    return found.has_value() ? int32_t(*found) : -1;
}

uint64_t d3dx_constant_table_input_size(const D3dxConstantTable &table, uint32_t node,
                                        uint32_t setter, uint64_t requested_bytes) {
    if (node >= table.nodes.size() || setter > kSetMatrixTransposePointerArray)
        return 0;
    const Node &entry = table.nodes[node];
    if (entry.register_set == kD3dxrsSampler || entry.class_ == kD3dxpcObject)
        return 0;
    const uint64_t cap = std::max<uint64_t>(uint64_t(entry.bytes) * 16u, 64u);
    return std::min(requested_bytes, cap);
}

Status d3dx_constant_table_apply(D3d9Device &device, const D3dxConstantTable &table, uint32_t node,
                                 uint32_t setter, rust::Slice<const uint8_t> data) {
    if (node >= table.nodes.size())
        return err_status(StatusCode::InvalidArgument, "constant table handle is not valid");
    const Node &entry = table.nodes[node];
    if (entry.register_set == kD3dxrsSampler || entry.class_ == kD3dxpcObject)
        return err_status(StatusCode::InvalidArgument,
                          "sampler and object constants are not numeric shader constants");
    const bool pointer_array =
        setter == kSetMatrixPointerArray || setter == kSetMatrixTransposePointerArray;
    if (pointer_array && entry.class_ != kD3dxpcMatrixRows && entry.class_ != kD3dxpcMatrixColumns)
        return err_status(
            StatusCode::Unsupported,
            "pointer array setters for scalar or vector constants are not implemented");

    uint32_t intype = 0, inclass = 0, incol = 0;
    switch (setter) {
    case kSetValue:
        intype = entry.type_;
        inclass = kD3dxpcScalar;
        incol = entry.columns;
        break;
    case kSetBool:
    case kSetBoolArray:
        intype = kD3dxptBool;
        inclass = kD3dxpcScalar;
        incol = entry.columns;
        break;
    case kSetInt:
    case kSetIntArray:
        intype = kD3dxptInt;
        inclass = kD3dxpcScalar;
        incol = entry.columns;
        break;
    case kSetFloat:
    case kSetFloatArray:
        intype = kD3dxptFloat;
        inclass = kD3dxpcScalar;
        incol = entry.columns;
        break;
    case kSetVector:
    case kSetVectorArray:
        intype = kD3dxptFloat;
        inclass = kD3dxpcVector;
        incol = 4u;
        break;
    case kSetMatrix:
    case kSetMatrixArray:
    case kSetMatrixPointerArray:
        intype = kD3dxptFloat;
        inclass = kD3dxpcMatrixColumns;
        incol = 4u;
        break;
    case kSetMatrixTranspose:
    case kSetMatrixTransposeArray:
    case kSetMatrixTransposePointerArray:
        intype = kD3dxptFloat;
        inclass = kD3dxpcMatrixRows;
        incol = 4u;
        break;
    default:
        return err_status(StatusCode::Unsupported, "unknown constant setter");
    }

    if (!setter_applies(setter, entry.class_))
        return ok_status();

    const size_t word_count = data.size() / 4u;
    std::vector<uint32_t> source(word_count);
    if (word_count > 0)
        std::memcpy(source.data(), data.data(), word_count * 4u);
    size_t size = source.size();
    std::vector<Chunk> chunks;
    uint32_t ret = 0;
    Error e{};
    if (!table.set_node(node, source, intype, size, incol, inclass, 0, chunks, ret, e))
        return to_status(e);
    return table.apply_chunks(device, chunks);
}

Status d3dx_constant_table_defaults(D3d9Device &device, const D3dxConstantTable &table) {
    std::vector<Chunk> chunks;
    Error e{};
    for (uint32_t root : table.roots) {
        const Node &node = table.nodes[root];
        if (node.default_offset == kNoDefault || node.register_set == kD3dxrsSampler)
            continue;
        const size_t count = node.register_count;
        const size_t base = node.default_offset;
        if (node.register_set == kD3dxrsFloat4) {
            Chunk c{};
            c.kind = Chunk::Kind::F;
            c.start = node.register_index;
            c.fvalues.resize(count * 4u);
            for (size_t w = 0; w < count * 4u; ++w) {
                uint32_t bits = 0;
                if (!rd_u32(table.buffer.data(), table.buffer.size(), base + w * 4u, bits, e))
                    return to_status(e);
                std::memcpy(&c.fvalues[w], &bits, 4u);
            }
            chunks.push_back(std::move(c));
        } else if (node.register_set == kD3dxrsInt4) {
            Chunk c{};
            c.kind = Chunk::Kind::I;
            c.start = node.register_index;
            c.ivalues.resize(count * 4u);
            for (size_t w = 0; w < count * 4u; ++w) {
                uint32_t bits = 0;
                if (!rd_u32(table.buffer.data(), table.buffer.size(), base + w * 4u, bits, e))
                    return to_status(e);
                c.ivalues[w] = static_cast<int32_t>(bits);
            }
            chunks.push_back(std::move(c));
        } else if (node.register_set == kD3dxrsBool) {
            Chunk c{};
            c.kind = Chunk::Kind::B;
            c.start = node.register_index;
            c.bvalues.resize(count);
            for (size_t w = 0; w < count; ++w) {
                uint32_t bits = 0;
                if (!rd_u32(table.buffer.data(), table.buffer.size(), base + w * 4u, bits, e))
                    return to_status(e);
                c.bvalues[w] = bits;
            }
            chunks.push_back(std::move(c));
        } else {
            return err_status(StatusCode::Unsupported,
                              "default value register set is not supported");
        }
    }
    return table.apply_chunks(device, chunks);
}

} // namespace recomp::d3d

namespace rust {
template <>
void box_delete<recomp::d3d::D3dxConstantTable>(recomp::d3d::D3dxConstantTable *p) noexcept {
    delete p;
}
} // namespace rust
