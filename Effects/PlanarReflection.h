#pragma once

#include <glm/glm.hpp>
#include <cmath>

namespace Phantom::Effects {

struct PlanarReflectionView {
    glm::mat4 view;
    glm::mat4 projection;
    glm::vec3 eye;
    glm::vec4 clipPlane;
};

// The normal points toward the geometry retained in the reflection.
inline bool makePlanarReflectionView(const glm::vec3& point, const glm::vec3& normal,
                                     const glm::mat4& view, const glm::mat4& projection,
                                     const glm::vec3& eye, PlanarReflectionView& result)
{
    const float length = glm::length(normal);
    if (!std::isfinite(length) || length <= 1.0e-8f) return false;
    const glm::vec3 n = normal / length;
    const float d = -glm::dot(n, point);
    if (!std::isfinite(d)) return false;

    glm::mat4 reflection(1.0f);
    for (int column = 0; column < 3; ++column)
        reflection[column] -= glm::vec4(2.0f * n[column] * n, 0.0f);
    reflection[3] = glm::vec4(-2.0f * d * n, 1.0f);

    // Reverse screen X to compensate for the reflected view's winding.
    glm::mat4 flipX(1.0f);
    flipX[0][0] = -1.0f;
    result = {view * reflection, flipX * projection,
              glm::vec3(reflection * glm::vec4(eye, 1.0f)), glm::vec4(n, d)};
    return true;
}

// A mirror rectangle lies in its local XY plane and faces local +Z.
inline bool makeMirrorReflectionView(const glm::mat4& world, const glm::mat4& view,
                                     const glm::mat4& projection, const glm::vec3& eye,
                                     PlanarReflectionView& result)
{
    const glm::vec3 center(world[3]);
    glm::vec3 normal = glm::cross(glm::vec3(world[0]), glm::vec3(world[1]));
    // Preserve the front side when a parent has a negative scale.
    if (glm::dot(normal, glm::vec3(world[2])) < 0.0f) normal = -normal;
    if (!(glm::dot(eye - center, normal) > 0.0f)) return false;
    return makePlanarReflectionView(center, normal, view, projection, eye, result);
}

} // namespace Phantom::Effects
