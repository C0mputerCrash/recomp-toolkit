#pragma once
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

struct EffectShaderCompile {
    std::string command;
    size_t profile_start;
    size_t profile_size;
    size_t end;
};

inline std::string normalize_effect_compile(std::string_view line, size_t begin, size_t end) {
    std::string normalized;
    bool pending_space = false;
    for (size_t i = begin; i < end; ++i) {
        const unsigned char c = static_cast<unsigned char>(line[i]);
        if (std::isspace(c)) {
            pending_space = !normalized.empty();
        } else {
            if (pending_space)
                normalized.push_back(' ');
            normalized.push_back(char(c));
            pending_space = false;
        }
    }
    return normalized;
}

inline bool next_effect_shader_compile(std::string_view line, size_t from,
                                       EffectShaderCompile &compile) {
    constexpr std::string_view keyword = "compile";
    while ((from = line.find(keyword, from)) != std::string_view::npos) {
        const size_t start = from;
        from += keyword.size();
        const auto word_char = [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
        };
        if ((start && word_char(line[start - 1])) || (from < line.size() && word_char(line[from])))
            continue;
        size_t profile_start = from;
        while (profile_start < line.size() &&
               std::isspace(static_cast<unsigned char>(line[profile_start])))
            ++profile_start;
        size_t profile_end = profile_start;
        while (profile_end < line.size() &&
               !std::isspace(static_cast<unsigned char>(line[profile_end])) &&
               line[profile_end] != ';')
            ++profile_end;
        if (line.substr(profile_start, profile_end - profile_start) != "ps_2_0")
            continue;
        const size_t semicolon = line.find(';', profile_end);
        if (semicolon == std::string_view::npos ||
            line.substr(start, semicolon - start).find('\x01') != std::string_view::npos)
            continue;
        compile = {normalize_effect_compile(line, start, semicolon), profile_start,
                   profile_end - profile_start, semicolon + 1};
        return true;
    }
    return false;
}

inline std::string_view effect_source_line(const std::string &source, unsigned target) {
    if (!target)
        return {};
    size_t offset = 0;
    for (unsigned line_number = 1; offset <= source.size(); ++line_number) {
        const size_t line_end = source.find('\n', offset);
        if (line_number == target) {
            const size_t length =
                (line_end == std::string::npos ? source.size() : line_end) - offset;
            return std::string_view(source).substr(offset, length);
        }
        if (line_end == std::string::npos)
            break;
        offset = line_end + 1;
    }
    return {};
}

inline std::string mask_effect_noncode(std::string_view source) {
    std::string masked(source);
    enum class State { Code, LineComment, BlockComment, String, Character };
    State state = State::Code;
    for (size_t i = 0; i < source.size(); ++i) {
        const char ch = source[i];
        const char next = i + 1 < source.size() ? source[i + 1] : '\0';
        if (state == State::Code) {
            if (ch == '/' && (next == '/' || next == '*')) {
                state = next == '/' ? State::LineComment : State::BlockComment;
                masked[i] = masked[i + 1] = ' ';
                ++i;
            } else if (ch == '"' || ch == '\'') {
                state = ch == '"' ? State::String : State::Character;
                masked[i] = '\x01';
            }
        } else if (state == State::LineComment) {
            if (ch == '\n')
                state = State::Code;
            else
                masked[i] = ' ';
        } else if (state == State::BlockComment) {
            if (ch == '*' && next == '/') {
                masked[i] = masked[i + 1] = ' ';
                ++i;
                state = State::Code;
            } else if (ch != '\n')
                masked[i] = ' ';
        } else {
            if (ch != '\n')
                masked[i] = '\x01';
            if (ch == '\\' && i + 1 < source.size()) {
                ++i;
                if (source[i] != '\n')
                    masked[i] = '\x01';
            } else if ((state == State::String && ch == '"') ||
                       (state == State::Character && ch == '\''))
                state = State::Code;
        }
    }
    return masked;
}

inline unsigned promote_over_budget_effect_shader(std::string &source,
                                                  const std::string &diagnostics,
                                                  std::string &command) {
    if (diagnostics.find("X5608") == std::string::npos)
        return 0;

    const std::string masked = mask_effect_noncode(source);
    bool over_budget = false;
    std::string failed_command;
    size_t diagnostic_offset = 0;
    while (diagnostic_offset < diagnostics.size()) {
        const size_t end = diagnostics.find('\n', diagnostic_offset);
        const size_t length =
            (end == std::string::npos ? diagnostics.size() : end) - diagnostic_offset;
        const std::string line = diagnostics.substr(diagnostic_offset, length);
        if (line.find("error X") != std::string::npos) {
            if (line.find("error X5608: Compiled shader code uses too many arithmetic instruction "
                          "slots") == std::string::npos ||
                line.find("target (ps_2_0)") == std::string::npos)
                return 0;
            over_budget = true;
        }
        const size_t position = line.find("memory(");
        if (line.find("There was an error compiling expression") != std::string::npos) {
            if (!over_budget || position == std::string::npos)
                return 0;
            const char *begin = line.c_str() + position + 7;
            char *number_end = nullptr;
            const unsigned long target = std::strtoul(begin, &number_end, 10);
            if (number_end == begin || *number_end != ',' || !target || target > UINT32_MAX)
                return 0;
            const auto code = effect_source_line(masked, unsigned(target));
            EffectShaderCompile compile{}, another{};
            if (!next_effect_shader_compile(code, 0, compile) ||
                next_effect_shader_compile(code, compile.end, another))
                return 0;
            if (!failed_command.empty() && failed_command != compile.command)
                return 0;
            failed_command = std::move(compile.command);
        }
        if (end == std::string::npos)
            break;
        diagnostic_offset = end + 1;
    }
    if (!over_budget || failed_command.empty())
        return 0;

    std::string rewritten = source;
    unsigned replacements = 0;
    size_t offset = 0;
    while (offset <= masked.size()) {
        const size_t line_end = masked.find('\n', offset);
        const size_t length = (line_end == std::string::npos ? masked.size() : line_end) - offset;
        const std::string_view line(masked.data() + offset, length);
        size_t search = 0;
        EffectShaderCompile compile{};
        while (next_effect_shader_compile(line, search, compile)) {
            if (compile.command == failed_command) {
                rewritten.replace(offset + compile.profile_start, compile.profile_size, "ps_3_0");
                ++replacements;
            }
            search = compile.end;
        }
        if (line_end == std::string::npos)
            break;
        offset = line_end + 1;
    }
    if (replacements) {
        source = std::move(rewritten);
        command = std::move(failed_command);
    }
    return replacements;
}
