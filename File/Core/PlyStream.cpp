#include "PlyStream.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <istream>
#include <string_view>

namespace Phantom::File {
namespace {
constexpr std::string_view whitespace = " \t\r\n\v\f";

std::string_view token(std::string_view& text)
{
    const auto first = text.find_first_not_of(whitespace);
    if (first == text.npos) {
        text = {};
        return {};
    }
    text.remove_prefix(first);
    const auto word = text.substr(0, text.find_first_of(whitespace));
    text.remove_prefix(word.size());
    return word;
}

template<class T>
bool number(std::string_view word, T& value)
{
    if (word.starts_with('+')) {
        word.remove_prefix(1);
        if (word.starts_with('-') || word.starts_with('+')) return false;
    }
    if (word.empty()) return false;
    const auto end = word.data() + word.size();
    const auto result = std::from_chars(word.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

std::string lowercase(std::string_view word)
{
    std::string result(word);
    for (auto& c : result)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return result;
}

std::optional<PLYType> typeOf(std::string_view word)
{
    const auto name = lowercase(word);
    if (name == "char" || name == "int8") return PLYType::CHAR;
    if (name == "uchar" || name == "uint8") return PLYType::UCHAR;
    if (name == "short" || name == "int16") return PLYType::SHORT;
    if (name == "ushort" || name == "uint16") return PLYType::USHORT;
    if (name == "int" || name == "int32") return PLYType::INT;
    if (name == "uint" || name == "uint32") return PLYType::UINT;
    if (name == "float" || name == "float32") return PLYType::FLOAT;
    if (name == "double" || name == "float64") return PLYType::DOUBLE;
    return std::nullopt;
}

size_t width(PLYType type)
{
    switch (type) {
    case PLYType::CHAR: case PLYType::UCHAR: return 1;
    case PLYType::SHORT: case PLYType::USHORT: return 2;
    case PLYType::DOUBLE: return 8;
    default: return 4;
    }
}

bool integerType(PLYType type)
{
    return type != PLYType::FLOAT && type != PLYType::DOUBLE;
}

template<class T>
bool asciiNumber(std::string_view word, double& value)
{
    T v;
    if (!number(word, v)) return false;
    value = v;
    return true;
}

bool asciiScalar(std::string_view word, PLYType type, double& value)
{
    switch (type) {
    case PLYType::CHAR: return asciiNumber<int8_t>(word, value);
    case PLYType::UCHAR: return asciiNumber<uint8_t>(word, value);
    case PLYType::SHORT: return asciiNumber<int16_t>(word, value);
    case PLYType::USHORT: return asciiNumber<uint16_t>(word, value);
    case PLYType::INT: return asciiNumber<int32_t>(word, value);
    case PLYType::UINT: return asciiNumber<uint32_t>(word, value);
    case PLYType::FLOAT: return asciiNumber<float>(word, value);
    case PLYType::DOUBLE: return asciiNumber<double>(word, value);
    }
    return false;
}

template<class T>
double binaryNumber(const char* bytes, bool swap)
{
    T v;
    if (swap && sizeof(T) > 1) {
        std::array<char, sizeof(T)> ordered;
        std::reverse_copy(bytes, bytes + sizeof(T), ordered.begin());
        std::memcpy(&v, ordered.data(), sizeof(T));
    } else {
        std::memcpy(&v, bytes, sizeof(T));
    }
    return v;
}

double binaryScalar(const char* bytes, PLYType type, bool swap)
{
    switch (type) {
    case PLYType::CHAR: return binaryNumber<int8_t>(bytes, swap);
    case PLYType::UCHAR: return binaryNumber<uint8_t>(bytes, swap);
    case PLYType::SHORT: return binaryNumber<int16_t>(bytes, swap);
    case PLYType::USHORT: return binaryNumber<uint16_t>(bytes, swap);
    case PLYType::INT: return binaryNumber<int32_t>(bytes, swap);
    case PLYType::UINT: return binaryNumber<uint32_t>(bytes, swap);
    case PLYType::FLOAT: return binaryNumber<float>(bytes, swap);
    case PLYType::DOUBLE: return binaryNumber<double>(bytes, swap);
    }
    return 0;
}

bool readFixedBinary(std::istream& stream, const PlyElement& element, bool swap, const PlyRowSink& sink)
{
    std::vector<size_t> offsets;
    size_t stride = 0;
    for (const auto& field : element.fields) {
        offsets.push_back(stride);
        stride += width(field.type);
    }
    if (stride == 0) return element.count == 0;

    const size_t capacity = std::max<size_t>(1, (1u << 20) / stride);
    std::vector<char> buffer(capacity * stride);
    PlyRow row;
    row.scalars.resize(element.fields.size());
    for (size_t remaining = element.count; remaining > 0;) {
        const auto count = std::min(remaining, capacity);
        if (!stream.read(buffer.data(), static_cast<std::streamsize>(count * stride))) return false;
        remaining -= count;
        if (!sink) continue;
        for (size_t i = 0; i < count; ++i) {
            const char* data = buffer.data() + i * stride;
            for (size_t j = 0; j < offsets.size(); ++j)
                row.scalars[j] = binaryScalar(data + offsets[j], element.fields[j].type, swap);
            if (!sink(row)) return false;
        }
    }
    return true;
}
}

bool readPlyHeader(std::istream& stream, PlyHeader& header)
{
    PlyHeader next;
    std::string line;
    if (!std::getline(stream, line)) return false;
    std::string_view magic(line);
    if (token(magic) != "ply" || !token(magic).empty()) return false;
    bool hasFormat = false;
    while (std::getline(stream, line)) {
        std::string_view text(line);
        const auto key = token(text);
        if (key == "end_header") {
            if (!hasFormat || next.elements.empty()) return false;
            header = std::move(next);
            return true;
        }
        if (key == "format") {
            const auto name = lowercase(token(text));
            if (name == "ascii") next.encoding = PlyEncoding::Ascii;
            else if (name == "binary_little_endian") next.encoding = PlyEncoding::LittleEndian;
            else if (name == "binary_big_endian") next.encoding = PlyEncoding::BigEndian;
            else return false;
            hasFormat = true;
        } else if (key == "element") {
            const auto name = token(text);
            size_t count;
            if (name.empty() || !number(token(text), count)) return false;
            next.elements.push_back({std::string(name), count, {}});
        } else if (key == "property") {
            if (next.elements.empty()) return false;
            auto typeName = token(text);
            std::optional<PLYType> countType;
            if (lowercase(typeName) == "list") {
                countType = typeOf(token(text));
                if (!countType || !integerType(*countType)) return false;
                typeName = token(text);
            }
            const auto type = typeOf(typeName);
            const auto name = token(text);
            if (!type || name.empty()) return false;
            next.elements.back().fields.push_back({std::string(name), *type, countType});
        }
    }
    return false;
}

bool readPlyRows(std::istream& stream, PlyEncoding encoding, const PlyElement& element, const PlyRowSink& sink)
{
    if (element.count == 0) return true;
    const bool ascii = encoding == PlyEncoding::Ascii;
    const bool swap = (encoding == PlyEncoding::BigEndian) != (std::endian::native == std::endian::big);
    const bool lists = std::any_of(element.fields.begin(), element.fields.end(),
        [](const PlyField& field) { return field.countType.has_value(); });
    if (!ascii && !lists) return readFixedBinary(stream, element, swap, sink);
    if (element.fields.empty()) return false;

    PlyRow row;
    row.scalars.resize(element.fields.size());
    if (lists && sink) row.lists.resize(element.fields.size());
    std::string line;
    std::string_view text;
    const auto readValue = [&](PLYType type, double& value) {
        if (ascii) return asciiScalar(token(text), type, value);
        char bytes[8];
        if (!stream.read(bytes, static_cast<std::streamsize>(width(type)))) return false;
        value = binaryScalar(bytes, type, swap);
        return true;
    };
    for (size_t i = 0; i < element.count; ++i) {
        if (ascii) {
            do {
                if (!std::getline(stream, line)) return false;
                text = std::string_view(line).substr(0, line.find('#'));
            } while (text.find_first_not_of(whitespace) == text.npos);
        }
        for (size_t j = 0; j < element.fields.size(); ++j) {
            const auto& field = element.fields[j];
            if (!field.countType) {
                if (!readValue(field.type, row.scalars[j])) return false;
                continue;
            }
            double count;
            if (!readValue(*field.countType, count) || count < 0) return false;
            if (sink) row.lists[j].clear();
            for (uint64_t k = 0; k < static_cast<uint64_t>(count); ++k) {
                double value;
                if (!readValue(field.type, value)) return false;
                if (sink) row.lists[j].push_back(value);
            }
        }
        if (sink && !sink(row)) return false;
    }
    return true;
}

}
