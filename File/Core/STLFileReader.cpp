#include "STLFileReader.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <string_view>

namespace Phantom::File {
namespace {
using Math::Triangle3df;
using Math::Vector3df;

uint32_t littleEndian(const uint8_t* bytes)
{
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
        (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
}

Vector3df binaryVector(const uint8_t* bytes)
{
    return {std::bit_cast<float>(littleEndian(bytes)), std::bit_cast<float>(littleEndian(bytes + 4)),
        std::bit_cast<float>(littleEndian(bytes + 8))};
}

bool finite(Vector3df v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool emitFacet(Vector3df normal, const std::array<Vector3df, 3>& vertices,
    const STLFileReader::FacetSink& sink, bool& emitted, uint64_t index, STLFileReader::ReadReport* report)
{
    if (!std::all_of(vertices.begin(), vertices.end(), finite)) {
        if (report) report->warnings.push_back("facet " + std::to_string(index) + ": a vertex is not finite, skipped");
        return true;
    }
    if (!finite(normal) || glm::dot(normal, normal) < 1e-24f) {
        const auto geometric = glm::cross(vertices[1] - vertices[0], vertices[2] - vertices[0]);
        const float squaredLength = glm::dot(geometric, geometric);
        normal = squaredLength > 1e-24f && std::isfinite(squaredLength)
            ? geometric / std::sqrt(squaredLength) : Vector3df(0.f, 1.f, 0.f);
        if (report) report->warnings.push_back("facet " + std::to_string(index) +
            ": the normal was zero or not finite, replaced by the geometric normal");
    }
    if (!finite(normal)) return false;
    emitted = true;
    return sink(STLFace(Triangle3df(vertices), normal));
}

bool parseBinary(std::istream& stream, const STLFileReader::FacetSink& sink, std::string* header = nullptr,
    STLFileReader::ReadReport* report = nullptr)
{
    std::array<uint8_t, 84> bytes;
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) return false;
    if (header) {
        const auto end = std::find(bytes.begin(), bytes.begin() + 80, uint8_t{0});
        header->assign(bytes.begin(), end);
    }
    const auto count = littleEndian(bytes.data() + 80);
    std::array<uint8_t, 50> facet;
    bool emitted = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!stream.read(reinterpret_cast<char*>(facet.data()), facet.size())) return false;
        if (!emitFacet(binaryVector(facet.data()),
            {binaryVector(facet.data() + 12), binaryVector(facet.data() + 24), binaryVector(facet.data() + 36)},
            sink, emitted, i, report)) return false;
    }
    return true;
}

std::string_view nextToken(std::string_view& line)
{
    constexpr std::string_view whitespace = " \t\r\n\v\f";
    const auto start = line.find_first_not_of(whitespace);
    if (start == line.npos) {
        line = {};
        return {};
    }
    line.remove_prefix(start);
    const auto token = line.substr(0, line.find_first_of(whitespace));
    line.remove_prefix(token.size());
    return token;
}

bool isKeyword(std::string_view token, std::string_view expected)
{
    return std::equal(token.begin(), token.end(), expected.begin(), expected.end(), [](char a, char b) {
        return (a >= 'A' && a <= 'Z' ? a + ('a' - 'A') : a) == b;
    });
}

bool parseVector(std::string_view line, Vector3df& value)
{
    for (int i = 0; i < 3; ++i) {
        auto token = nextToken(line);
        if (token.starts_with('+')) {
            token.remove_prefix(1);
            if (token.starts_with('-')) return false;
        }
        if (token.empty()) return false;
        const auto end = token.data() + token.size();
        const auto result = std::from_chars(token.data(), end, value[i]);
        if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value[i])) return false;
    }
    return true;
}

bool parseAscii(std::istream& stream, const STLFileReader::FacetSink& sink, std::string* header = nullptr,
    STLFileReader::ReadReport* report = nullptr)
{
    std::string line;
    bool foundHeader = false, inFacet = false, sawEnd = false, emitted = false;
    uint64_t facetCount = 0;
    Vector3df normal{};
    std::array<Vector3df, 3> corners{};
    size_t cornerCount = 0;
    const Vector3df invalid(std::numeric_limits<float>::quiet_NaN());
    while (std::getline(stream, line)) {
        if (line.find('\0') != std::string::npos) return false;
        std::string_view arguments(line);
        const auto key = nextToken(arguments);
        if (key.empty()) continue;
        if (!foundHeader) {
            if (!isKeyword(key, "solid")) return false;
            if (header) {
                if (arguments.ends_with('\r')) arguments.remove_suffix(1);
                header->assign(arguments);
            }
            foundHeader = true;
            continue;
        }
        if (isKeyword(key, "facet")) {
            if (inFacet && report)
                report->warnings.push_back("facet " + std::to_string(facetCount - 1) + ": incomplete, skipped");
            inFacet = true;
            ++facetCount;
            cornerCount = 0;
            if (!isKeyword(nextToken(arguments), "normal") || !parseVector(arguments, normal)) normal = invalid;
        } else if (inFacet && isKeyword(key, "vertex")) {
            if (cornerCount < corners.size() && !parseVector(arguments, corners[cornerCount])) corners[cornerCount] = invalid;
            ++cornerCount;
        } else if (inFacet && isKeyword(key, "endfacet")) {
            if (cornerCount == corners.size()) {
                if (!emitFacet(normal, corners, sink, emitted, facetCount - 1, report)) return false;
            } else if (report) {
                report->warnings.push_back("facet " + std::to_string(facetCount - 1) + ": " +
                    std::to_string(cornerCount) + " vertices instead of 3, skipped");
            }
            inFacet = false;
        } else if (isKeyword(key, "endsolid")) {
            sawEnd = true;
        }
    }
    if (!stream.eof() || stream.bad() || !foundHeader) return false;
    if (report) {
        if (inFacet) report->warnings.push_back("facet " + std::to_string(facetCount - 1) + ": incomplete, skipped");
        if (facetCount == 0) report->warnings.push_back("the file holds no facets");
        return true;
    }
    return emitted || (facetCount == 0 && sawEnd);
}
}

bool STLFileReader::readFacets(const std::filesystem::path& path, const FacetSink& sink)
{
    std::ifstream stream(path, std::ios::binary);
    return stream && readFacets(stream, sink);
}

bool STLFileReader::readFacets(std::istream& stream, const FacetSink& sink, ReadReport* report)
{
    if (!stream || !sink) return false;
    const bool binary = isBinary(stream);
    if (report) {
        report->binary = binary;
        report->warnings.clear();
    }
    return binary ? parseBinary(stream, sink, nullptr, report) : parseAscii(stream, sink, nullptr, report);
}

bool STLFileReader::isBinary(const std::filesystem::path& filePath)
{
    std::ifstream stream(filePath, std::ios::binary);
    return stream && isBinary(stream);
}

bool STLFileReader::isBinary(std::istream& stream)
{
    stream.seekg(0, std::ios::end);
    const auto size = stream.tellg();
    stream.seekg(0);
    std::array<uint8_t, 84> header;
    const bool hasHeader = size >= static_cast<std::streamoff>(header.size()) &&
        static_cast<bool>(stream.read(reinterpret_cast<char*>(header.data()), header.size()));
    const bool binary = hasHeader && static_cast<uint64_t>(size) == 84ull + 50ull * littleEndian(header.data() + 80);
    stream.clear();
    stream.seekg(0);
    return binary;
}

bool STLFileReader::readAscii(const std::filesystem::path& filePath)
{
    std::ifstream stream(filePath);
    return stream && readAscii(stream);
}

bool STLFileReader::readAscii(std::istream& stream)
{
    STLFile next;
    if (!parseAscii(stream, [&](const STLFace& face) { next.faces.push_back(face); return true; }, &next.header))
        return false;
    next.faceCount = next.faces.size();
    stl = std::move(next);
    return true;
}

bool STLFileReader::readBinary(const std::filesystem::path& filePath)
{
    std::ifstream stream(filePath, std::ios::binary);
    return stream && readBinary(stream);
}

bool STLFileReader::readBinary(std::istream& stream)
{
    STLFile next;
    if (!parseBinary(stream, [&](const STLFace& face) { next.faces.push_back(face); return true; }, &next.header))
        return false;
    next.faceCount = next.faces.size();
    stl = std::move(next);
    return true;
}
}
