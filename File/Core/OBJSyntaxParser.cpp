#include "OBJSyntaxParser.h"
#include "WavefrontText.h"

#include <limits>

namespace Phantom::File {
namespace {
int readIndex(std::string_view token, size_t count, bool resolveRelative)
{
    int value;
    if (!WavefrontText::parseNumber(token, value) || value == 0) return 0;
    if (value > 0 || !resolveRelative) return value;

    const auto distance = static_cast<uint64_t>(-static_cast<int64_t>(value));
    if (distance > count || count - distance >= static_cast<size_t>(std::numeric_limits<int>::max())) return 0;
    return static_cast<int>(count - distance + 1);
}
}

std::optional<OBJFace> OBJSyntaxParser::parseFace(std::span<const std::string_view> tokens, const OBJFile* references)
{
    if (tokens.size() < 4) return std::nullopt;
    OBJFace face;
    const size_t positionCount = references ? references->positions.size() : 0;
    const size_t uvCount = references ? references->texCoords.size() : 0;
    const size_t normalCount = references ? references->normals.size() : 0;
    for (auto corner : tokens.subspan(1)) {
        const auto slash = corner.find('/');
        const auto position = readIndex(corner.substr(0, slash), positionCount, references != nullptr);
        if (position == 0) return std::nullopt;

        int uv = 0, normal = 0;
        if (slash != corner.npos) {
            corner.remove_prefix(slash + 1);
            const auto next = corner.find('/');
            uv = readIndex(corner.substr(0, next), uvCount, references != nullptr);
            if (next != corner.npos) {
                corner.remove_prefix(next + 1);
                normal = readIndex(corner.substr(0, corner.find('/')), normalCount, references != nullptr);
            }
        }
        face.positionIndices.push_back(static_cast<unsigned int>(position));
        face.texCoordIndices.push_back(uv == 0 ? -1 : uv);
        face.normalIndices.push_back(normal == 0 ? -1 : normal);
    }
    return face;
}

std::optional<OBJFace> OBJSyntaxParser::parseFaceLine(const std::string& line)
{
    WavefrontText::Tokens tokens;
    WavefrontText::tokenize(line, tokens);
    if (tokens.empty() || tokens.front() != "f") return std::nullopt;
    return parseFace(tokens, nullptr);
}
}
