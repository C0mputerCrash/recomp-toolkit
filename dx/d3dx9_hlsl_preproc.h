#pragma once
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct HlslMacroDefinition {
    std::string name;
    std::string definition;
};

using HlslIncludeFn = std::function<bool(const std::string &filename, bool local,
                                         const char *parent, std::string &out_text,
                                         const char *&out_parent_ptr, uint32_t &out_guest_data)>;
using HlslIncludeCloseFn = std::function<void(uint32_t guest_data)>;

namespace hlsl_preproc_detail {

inline bool is_ident_start(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

inline bool is_ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

inline std::string strip_comments_and_cr(std::string_view src) {
    std::string out;
    out.reserve(src.size());
    bool in_string = false;
    bool in_line_comment = false;
    bool in_block_comment = false;
    for (size_t i = 0; i < src.size(); ++i) {
        const char c = src[i];
        if (c == '\r')
            continue;
        if (in_line_comment) {
            if (c == '\n') {
                in_line_comment = false;
                out.push_back('\n');
            }
            continue;
        }
        if (in_block_comment) {
            if (c == '*' && i + 1 < src.size() && src[i + 1] == '/') {
                in_block_comment = false;
                ++i;
            } else if (c == '\n') {
                out.push_back('\n');
            }
            continue;
        }
        if (in_string) {
            out.push_back(c);
            if (c == '\\' && i + 1 < src.size()) {
                out.push_back(src[++i]);
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
            out.push_back(c);
        } else if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
            in_line_comment = true;
            ++i;
        } else if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
            in_block_comment = true;
            ++i;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

class ExprParser {
    const char *p_;
    const std::unordered_map<std::string, std::string> &macros_;

    void skip_ws() {
        while (*p_ == ' ' || *p_ == '\t')
            ++p_;
    }

    std::string read_ident() {
        const char *start = p_;
        while (is_ident_char(*p_))
            ++p_;
        return std::string(start, p_ - start);
    }

    int64_t parse_or() {
        int64_t lhs = parse_and();
        while (true) {
            skip_ws();
            if (p_[0] == '|' && p_[1] == '|') {
                p_ += 2;
                int64_t rhs = parse_and();
                lhs = (lhs || rhs) ? 1 : 0;
            } else {
                break;
            }
        }
        return lhs;
    }

    int64_t parse_and() {
        int64_t lhs = parse_eq();
        while (true) {
            skip_ws();
            if (p_[0] == '&' && p_[1] == '&') {
                p_ += 2;
                int64_t rhs = parse_eq();
                lhs = (lhs && rhs) ? 1 : 0;
            } else {
                break;
            }
        }
        return lhs;
    }

    int64_t parse_eq() {
        int64_t lhs = parse_rel();
        while (true) {
            skip_ws();
            if (p_[0] == '=' && p_[1] == '=') {
                p_ += 2;
                lhs = (lhs == parse_rel()) ? 1 : 0;
            } else if (p_[0] == '!' && p_[1] == '=') {
                p_ += 2;
                lhs = (lhs != parse_rel()) ? 1 : 0;
            } else {
                break;
            }
        }
        return lhs;
    }

    int64_t parse_rel() {
        int64_t lhs = parse_add();
        while (true) {
            skip_ws();
            if (p_[0] == '<' && p_[1] == '=') {
                p_ += 2;
                lhs = (lhs <= parse_add()) ? 1 : 0;
            } else if (p_[0] == '>' && p_[1] == '=') {
                p_ += 2;
                lhs = (lhs >= parse_add()) ? 1 : 0;
            } else if (p_[0] == '<' && p_[1] != '<') {
                ++p_;
                lhs = (lhs < parse_add()) ? 1 : 0;
            } else if (p_[0] == '>' && p_[1] != '>') {
                ++p_;
                lhs = (lhs > parse_add()) ? 1 : 0;
            } else {
                break;
            }
        }
        return lhs;
    }

    int64_t parse_add() {
        int64_t lhs = parse_mul();
        while (true) {
            skip_ws();
            if (*p_ == '+') {
                ++p_;
                lhs += parse_mul();
            } else if (*p_ == '-') {
                ++p_;
                lhs -= parse_mul();
            } else {
                break;
            }
        }
        return lhs;
    }

    int64_t parse_mul() {
        int64_t lhs = parse_unary();
        while (true) {
            skip_ws();
            if (*p_ == '*') {
                ++p_;
                lhs *= parse_unary();
            } else if (*p_ == '/') {
                ++p_;
                int64_t rhs = parse_unary();
                lhs = rhs ? (lhs / rhs) : 0;
            } else {
                break;
            }
        }
        return lhs;
    }

    int64_t parse_unary() {
        skip_ws();
        if (*p_ == '!') {
            ++p_;
            return parse_unary() ? 0 : 1;
        }
        if (*p_ == '-') {
            ++p_;
            return -parse_unary();
        }
        if (*p_ == '+') {
            ++p_;
            return parse_unary();
        }
        if (*p_ == '(') {
            ++p_;
            int64_t val = parse_or();
            skip_ws();
            if (*p_ == ')')
                ++p_;
            return val;
        }
        if (std::isdigit(static_cast<unsigned char>(*p_))) {
            char *end = nullptr;
            int64_t val = std::strtoll(p_, &end, 0);
            p_ = end;
            while (*p_ == 'u' || *p_ == 'U' || *p_ == 'l' || *p_ == 'L')
                ++p_;
            return val;
        }
        if (is_ident_start(*p_)) {
            std::string id = read_ident();
            if (id == "defined") {
                skip_ws();
                bool parens = (*p_ == '(');
                if (parens) {
                    ++p_;
                    skip_ws();
                }
                std::string target = is_ident_start(*p_) ? read_ident() : std::string();
                if (parens) {
                    skip_ws();
                    if (*p_ == ')')
                        ++p_;
                }
                return macros_.count(target) ? 1 : 0;
            }
            auto it = macros_.find(id);
            if (it == macros_.end() || it->second.empty())
                return 0;
            ExprParser sub(it->second.c_str(), macros_);
            return sub.eval();
        }
        return 0;
    }

  public:
    ExprParser(const char *p, const std::unordered_map<std::string, std::string> &macros)
        : p_(p), macros_(macros) {}

    int64_t eval() {
        return parse_or();
    }
};

struct CondFrame {
    bool parent_active;
    bool self_active;
    bool branch_taken;
};

inline bool process_unit(std::string_view src, const char *parent_ptr,
                         std::unordered_map<std::string, std::string> &macros,
                         const HlslIncludeFn &open_inc, const HlslIncludeCloseFn &close_inc,
                         unsigned depth, std::string &out, std::string &err) {
    if (depth > 32) {
        err = "D3DXCreateEffectCompiler: include depth exceeded";
        return false;
    }
    const std::string clean = strip_comments_and_cr(src);
    std::vector<CondFrame> conds;
    auto is_active = [&]() { return conds.empty() || conds.back().self_active; };

    size_t pos = 0;
    while (pos < clean.size()) {
        size_t nl = clean.find('\n', pos);
        if (nl == std::string::npos)
            nl = clean.size();
        std::string line(clean.substr(pos, nl - pos));
        pos = nl < clean.size() ? nl + 1 : nl;

        while (!line.empty() && line.back() == '\\' && pos < clean.size()) {
            line.pop_back();
            size_t nl2 = clean.find('\n', pos);
            if (nl2 == std::string::npos)
                nl2 = clean.size();
            line.append(clean.substr(pos, nl2 - pos));
            pos = nl2 < clean.size() ? nl2 + 1 : nl2;
        }

        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
            ++i;
        if (i < line.size() && line[i] == '#') {
            ++i;
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
                ++i;
            size_t dstart = i;
            while (i < line.size() && is_ident_char(line[i]))
                ++i;
            std::string_view dir(line.data() + dstart, i - dstart);
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
                ++i;
            std::string rest = line.substr(i);

            if (dir == "ifdef" || dir == "ifndef" || dir == "if") {
                bool p_act = is_active();
                bool cond = false;
                if (p_act) {
                    if (dir == "if") {
                        cond = ExprParser(rest.c_str(), macros).eval() != 0;
                    } else {
                        size_t j = 0;
                        while (j < rest.size() && is_ident_char(rest[j]))
                            ++j;
                        bool exists = macros.count(rest.substr(0, j)) != 0;
                        cond = (dir == "ifdef") ? exists : !exists;
                    }
                }
                conds.push_back({p_act, p_act && cond, cond});
                continue;
            }
            if (dir == "elif") {
                if (!conds.empty()) {
                    auto &top = conds.back();
                    bool cond = top.parent_active && !top.branch_taken &&
                                ExprParser(rest.c_str(), macros).eval() != 0;
                    top.self_active = cond;
                    if (cond)
                        top.branch_taken = true;
                }
                continue;
            }
            if (dir == "else") {
                if (!conds.empty()) {
                    auto &top = conds.back();
                    top.self_active = top.parent_active && !top.branch_taken;
                    top.branch_taken = true;
                }
                continue;
            }
            if (dir == "endif") {
                if (!conds.empty())
                    conds.pop_back();
                continue;
            }
            if (!is_active())
                continue;
            if (dir == "define") {
                size_t j = 0;
                while (j < rest.size() && is_ident_char(rest[j]))
                    ++j;
                if (j > 0) {
                    std::string name = rest.substr(0, j);
                    if (j < rest.size() && rest[j] == '(') {
                        out.append(line).push_back('\n');
                        macros.try_emplace(name, "1");
                    } else {
                        while (j < rest.size() && (rest[j] == ' ' || rest[j] == '\t'))
                            ++j;
                        std::string val = rest.substr(j);
                        while (!val.empty() && (val.back() == ' ' || val.back() == '\t'))
                            val.pop_back();
                        macros[name] = val;
                        out.append(line).push_back('\n');
                    }
                }
                continue;
            }
            if (dir == "undef") {
                size_t j = 0;
                while (j < rest.size() && is_ident_char(rest[j]))
                    ++j;
                if (j > 0)
                    macros.erase(rest.substr(0, j));
                out.append(line).push_back('\n');
                continue;
            }
            if (dir == "include") {
                if (!rest.empty() && (rest[0] == '"' || rest[0] == '<')) {
                    char close_ch = rest[0] == '"' ? '"' : '>';
                    size_t end = rest.find(close_ch, 1);
                    if (end != std::string::npos) {
                        std::string inc_file = rest.substr(1, end - 1);
                        std::string inc_text;
                        const char *inc_parent = nullptr;
                        uint32_t guest_data = 0;
                        if (!open_inc(inc_file, rest[0] == '"', parent_ptr, inc_text, inc_parent,
                                      guest_data)) {
                            err = "D3DXCreateEffectCompiler: failed to open include " + inc_file;
                            return false;
                        }
                        bool ok = process_unit(inc_text, inc_parent, macros, open_inc, close_inc,
                                               depth + 1, out, err);
                        if (guest_data)
                            close_inc(guest_data);
                        if (!ok)
                            return false;
                        continue;
                    }
                }
            }
            out.append(line).push_back('\n');
            continue;
        }
        if (is_active()) {
            out.append(line).push_back('\n');
        }
    }
    return true;
}

} // namespace hlsl_preproc_detail

inline bool preprocess_hlsl_portable(std::string_view src, const char *root_ptr,
                                     const std::vector<HlslMacroDefinition> &initial_macros,
                                     const HlslIncludeFn &open_inc,
                                     const HlslIncludeCloseFn &close_inc, std::string &out,
                                     std::string &err) {
    out.clear();
    err.clear();
    std::unordered_map<std::string, std::string> macros;
    for (const auto &m : initial_macros) {
        macros[m.name] = m.definition;
        out.append("#define ").append(m.name);
        if (!m.definition.empty())
            out.push_back(' '), out.append(m.definition);
        out.push_back('\n');
    }
    return hlsl_preproc_detail::process_unit(src, root_ptr, macros, open_inc, close_inc, 0, out,
                                             err);
}
