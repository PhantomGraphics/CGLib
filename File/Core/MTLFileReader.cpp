#include "MTLFileReader.h"
#include "WavefrontText.h"

namespace Phantom::File {
namespace {
using namespace WavefrontText;

bool readColor(const Tokens& tokens, Graphics::ColorRGBAf& color)
{
    glm::vec3 value;
    if (!readVector(tokens, value)) return false;
    color = Graphics::ColorRGBAf(value.x, value.y, value.z, 0.f);
    return true;
}

bool readScalar(const Tokens& tokens, float& value)
{
    float parsed;
    if (tokens.size() < 2 || !parseNumber(tokens[1], parsed) || !std::isfinite(parsed)) return false;
    value = parsed;
    return true;
}

std::string texturePath(const Tokens& tokens)
{
    if (tokens.size() < 2) return {};
    if (tokens[1].starts_with('-')) return std::string(tokens.back());
    return joinArguments(tokens);
}
}

bool MTLFileReader::read(const std::filesystem::path& filePath)
{
    std::ifstream stream(filePath);
    return stream && read(stream);
}

bool MTLFileReader::read(std::istream& stream)
{
    MTLFile next;
    std::string line;
    Tokens tokens;
    bool first = true;
    while (std::getline(stream, line)) {
        if (first) skipBom(line);
        first = false;
        if (line.find('\0') != line.npos) return false;
        tokenize(line, tokens);
        if (tokens.empty()) continue;
        const auto key = tokens[0];
        if (key == "newmtl") {
            next.materials.emplace_back().name = joinArguments(tokens);
            continue;
        }
        if (next.materials.empty()) continue;
        auto& material = next.materials.back();
        if (key == "Ka") readColor(tokens, material.ambient);
        else if (key == "Kd") {
            if (readColor(tokens, material.diffuse)) material.hasDiffuse = true;
        } else if (key == "Ks") readColor(tokens, material.specular);
        else if (key == "Ns") {
            if (readScalar(tokens, material.specularExponent)) material.hasSpecularExponent = true;
        } else if (key == "d" || key == "Tr") readScalar(tokens, material.transparent);
        else if (key == "Ni") readScalar(tokens, material.opticalDensity);
        else if (key == "map_Ka") material.ambientTexture = texturePath(tokens);
        else if (key == "map_Kd") material.diffuseTexture = texturePath(tokens);
        else if (key == "map_Ks") material.shininessTexture = texturePath(tokens);
        else if (key == "map_bump" || key == "bump") material.bumpTexture = texturePath(tokens);
        else if (key == "illum" && tokens.size() > 1) {
            int model;
            if (parseNumber(tokens[1], model)) material.illumination = static_cast<MTL::Illumination>(model);
        }
    }
    if (!stream.eof() || stream.bad()) return false;
    mtl = std::move(next);
    return true;
}
}
