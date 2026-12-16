#pragma once

#include "OBJFile.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace Phantom::File {

struct OBJCorner {
    Math::Vector3df position;
    const Math::Vector3df* normal; ///< Null when the corner has no valid normal reference.
    Math::Vector2df texCoord;
};

/// Computes the missing-normal fallback from the first triangle of an OBJ face.
inline Math::Vector3df objFaceNormal(const std::array<OBJCorner, 3>& triangle)
{
    const auto origin = triangle[0].position;
    const auto cross = glm::cross(triangle[1].position - origin, triangle[2].position - origin);
    const auto squaredLength = glm::dot(cross, cross);
    return squaredLength > 1e-12f ? cross / std::sqrt(squaredLength) : Math::Vector3df(0.f, 1.f, 0.f);
}

/// Emits a fan in source winding order. A face with fewer than three corners or an invalid
/// position reference emits no triangles. Missing UVs are zero and normals are left to the consumer.
template<class Emit>
void forEachOBJTriangle(const OBJFile& obj, const OBJFace& face, Emit&& emit)
{
    const auto& positions = face.positionIndices;
    if (positions.size() < 3 || !std::all_of(positions.begin(), positions.end(),
        [&](unsigned int index) { return index > 0 && index <= obj.positions.size(); })) return;

    const auto corner = [&](size_t i) {
        const auto normal = i < face.normalIndices.size() ? static_cast<size_t>(face.normalIndices[i]) : 0;
        const auto uv = i < face.texCoordIndices.size() ? static_cast<size_t>(face.texCoordIndices[i]) : 0;
        return OBJCorner{
            obj.positions[positions[i] - 1],
            normal > 0 && normal <= obj.normals.size() ? &obj.normals[normal - 1] : nullptr,
            uv > 0 && uv <= obj.texCoords.size() ? obj.texCoords[uv - 1] : Math::Vector2df(0.f)
        };
    };

    std::array triangle{corner(0), corner(1), corner(2)};
    emit(triangle);
    for (size_t i = 3; i < positions.size(); ++i) {
        triangle[1] = triangle[2];
        triangle[2] = corner(i);
        emit(triangle);
    }
}

}
