#pragma once

#include <charconv>
#include <cmath>
#include "CGLib/Math/Core/glm.h"
#include <string>
#include <string_view>
#include <vector>

namespace Phantom::File::WavefrontText {
using Tokens = std::vector<std::string_view>;

inline void tokenize(std::string_view line, Tokens& tokens)
{
    line = line.substr(0, line.find('#'));
    constexpr std::string_view whitespace = " \t\r\n\v\f";
    tokens.clear();
    for (auto begin = line.find_first_not_of(whitespace); begin != line.npos;) {
        const auto end = line.find_first_of(whitespace, begin);
        tokens.push_back(line.substr(begin, end == line.npos ? end : end - begin));
        if (end == line.npos) break;
        begin = line.find_first_not_of(whitespace, end);
    }
}

inline void skipBom(std::string& line)
{
    if (line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
}

inline std::string joinArguments(const Tokens& tokens)
{
    std::string result;
    for (size_t i = 1; i < tokens.size(); ++i) {
        if (i > 1) result += ' ';
        result += tokens[i];
    }
    return result;
}

template<class Number>
bool parseNumber(std::string_view token, Number& value)
{
    if (token.starts_with('+')) {
        token.remove_prefix(1);
        if (token.starts_with('-')) return false;
    }
    if (token.empty()) return false;
    const auto end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

template<glm::length_t N>
bool readVector(const Tokens& tokens, glm::vec<N, float>& value, size_t first = 1)
{
    if (tokens.size() < first + N) return false;
    for (glm::length_t i = 0; i < N; ++i)
        if (!parseNumber(tokens[first + i], value[i]) || !std::isfinite(value[i])) return false;
    return true;
}

}
