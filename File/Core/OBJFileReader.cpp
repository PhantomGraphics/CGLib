#include "OBJFileReader.h"
#include "OBJSyntaxParser.h"
#include "MTLFileReader.h"
#include "WavefrontText.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <limits>
#endif

namespace Phantom::File {
namespace {
using namespace WavefrontText;

bool loadMaterials(const std::filesystem::path& directory, const std::string& name, MTLFile& materials)
{
#ifdef _WIN32
    if (name.size() > static_cast<size_t>(std::numeric_limits<int>::max()) ||
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
            static_cast<int>(name.size()), nullptr, 0) == 0) return false;
#endif
    MTLFileReader reader;
    if (!reader.read(directory / std::filesystem::path(std::u8string(name.begin(), name.end())))) return false;
    auto loaded = reader.getMTL();
    materials.materials.insert(materials.materials.end(),
        std::make_move_iterator(loaded.materials.begin()), std::make_move_iterator(loaded.materials.end()));
    return true;
}
}

bool OBJFileReader::read(const std::filesystem::path& filePath)
{
    std::ifstream stream(filePath);
    return stream && read(stream, filePath.parent_path());
}

bool OBJFileReader::read(std::istream& stream)
{
    return read(stream, nullptr);
}

bool OBJFileReader::read(std::istream& stream, const std::filesystem::path& directory)
{
    return read(stream, &directory);
}

bool OBJFileReader::read(std::istream& stream, const std::filesystem::path* directory)
{
    OBJFile next;
    OBJGroup group;
    std::vector<std::string> warnings;
    std::string line;
    Tokens tokens;
    size_t lineNumber = 0;
    const auto warn = [&](std::string_view message) {
        warnings.push_back("line " + std::to_string(lineNumber) + ": " + std::string(message));
    };
    const auto flushFaces = [&] {
        if (!group.faces.empty()) next.groups.push_back({group.name, group.usemtl, std::move(group.faces)});
        group.faces.clear();
    };
    while (std::getline(stream, line)) {
        if (++lineNumber == 1) {
            skipBom(line);
            if (line.starts_with("\xff\xfe") || line.starts_with("\xfe\xff")) return false;
        }
        if (line.find('\0') != line.npos) return false;
        tokenize(line, tokens);
        if (tokens.empty()) continue;
        const auto key = tokens[0];
        if (key == "v" || key == "vn" || key == "-vn") {
            Math::Vector3df value;
            if (readVector(tokens, value)) (key == "v" ? next.positions : next.normals).push_back(value);
            else warn(key == "v" ? "bad vertex" : "bad normal");
        } else if (key == "vt") {
            Math::Vector2df value;
            if (readVector(tokens, value)) next.texCoords.push_back(value);
            else warn("bad texcoord");
        } else if (key == "f") {
            if (auto face = OBJSyntaxParser::parseFace(tokens, &next)) {
                face->sourceLine = lineNumber;
                group.faces.push_back(std::move(*face));
            } else {
                warn(tokens.size() < 4 ? "face skipped (fewer than 3 corners)" : "face skipped (position index out of range)");
            }
        } else if (key == "g" || key == "o") {
            if (!group.faces.empty() || !group.name.empty()) {
                next.groups.push_back({group.name, group.usemtl, std::move(group.faces)});
                group.faces.clear();
            }
            group.name = joinArguments(tokens);
        } else if (key == "usemtl") {
            auto name = joinArguments(tokens);
            if (name != group.usemtl) flushFaces();
            group.usemtl = std::move(name);
        } else if (key == "mtllib" && tokens.size() > 1) {
            auto name = joinArguments(tokens);
            if (directory && !loadMaterials(*directory, name, next.mtl))
                warnings.push_back("cannot read material library '" + name + "'");
            next.mtllibs.push_back(std::move(name));
        }
    }
    if (!stream.eof() || stream.bad()) return false;
    if (!group.faces.empty() || !group.name.empty() || !group.usemtl.empty())
        next.groups.push_back(std::move(group));
    for (auto& meshGroup : next.groups) {
        std::erase_if(meshGroup.faces, [&](const OBJFace& face) {
            if (std::all_of(face.positionIndices.begin(), face.positionIndices.end(),
                [&](unsigned int index) { return index <= next.positions.size(); })) return false;
            warnings.push_back("line " + std::to_string(face.sourceLine) + ": face skipped (position index out of range)");
            return true;
        });
    }
    obj = std::move(next);
    diagnostics = std::move(warnings);
    return true;
}
}
