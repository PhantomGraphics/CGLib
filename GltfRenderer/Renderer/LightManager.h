#pragma once

#define GLM_FORCE_RADIANS
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>
#include "LightEntry.h"

#include "../../../CGLib/VulkanGraphics/VulkanBuffer.h"

#include <vector>

namespace Phantom::Gltf {

// Manages up to kMaxLights LightEntry values and packs them into a fixed-size,
// std140-compatible GPU buffer on demand.
class LightManager {
public:
    static constexpr int kMaxLights = 8;

    // std140 layout (16-byte aligned members throughout).
    struct LightGpu {
        glm::vec4 positionType;         // xyz = position, w = Type (as float)
        glm::vec4 directionRange;       // xyz = direction, w = range
        glm::vec4 colorIntensity;       // rgb = color, w = intensity
        glm::vec4 spotAngleShadowPad;   // x = outer spotAngle(rad), y = castShadow(0/1), z = inner spotAngle(rad), w unused. Area: x = width, z = height, w = roll (rad)
    };
    struct LightBufferGpu {
        LightGpu   lights[kMaxLights];
        glm::ivec4 countPad; // x = active light count, y = 1 when z holds an ambient factor (float bits), w = 1: no lights means unlit
        glm::vec4  extras;   // x = depth display near, y = far (<= 0: smooth falloff), z/w unused
        // Distance fog, appended so shaders that declare the block without it keep working. rgb = linear colour, a = extinction
        // per world unit at height 0 (0 = off).
        glm::vec4  fog;
        glm::vec4  fogParams; // x = how fast the fog thins with height (per world unit, 0 = uniform)
    };
    static_assert(sizeof(LightGpu) == 64, "LightGpu layout changed -- keep in sync with any consuming shader");
    static_assert(sizeof(LightBufferGpu) == kMaxLights * 64 + 64, "LightBufferGpu layout changed");

    // Returns the new light's id, or -1 if already at kMaxLights capacity.
    int  addLight(const LightEntry& entry);
    void removeLight(int id);
    void setLight(int id, const LightEntry& entry);

    // Entries in insertion order (ids are not exposed here; callers that need to address a
    // specific light again should keep the id returned by addLight()).
    std::vector<LightEntry> lights() const;
    int count() const { return static_cast<int>(entries_.size()); }

    // Lighting extras carried in LightBufferGpu::countPad: an ambient factor (ambient * albedo; unset = the shader's 0.03) and
    // "no lights" (with zero lights, shade with the ambient/IBL only instead of the renderer's single default light).
    void setAmbient(float value) { ambientSet_ = true; ambient_ = value; }
    void setUnlit(bool unlit) { unlit_ = unlit; }
    // Depth display range (extras.x = near, extras.y = far); far <= 0 keeps the shader's smooth falloff.
    void setDepthRange(float nearDistance, float farDistance) { depthNear_ = nearDistance; depthFar_ = farDistance; }
    // Studio viewport shading (extras.z): Lambert diffuse only with a flat ambient, output encoded with an extra pow(1/2.2).
    void setStudioShading(bool on) { studioShading_ = on; }
    // extras.w: 1 while the glass pass runs, i.e. binding 9 holds the opaque scene colour; otherwise refractive materials shade as plain surfaces.
    void setRefractionActive(bool on) { refractionActive_ = on; }

    void setFog(const glm::vec3& color, float density, float heightFalloff) { fog_ = glm::vec4(color, density); fogHeightFalloff_ = heightFalloff; }

    LightBufferGpu buildGpuBuffer() const;

    // Writes buildGpuBuffer() into a mapped UBO (created via
    // VulkanBuffer::createMapped(ctx, sizeof(LightBufferGpu), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)).
    void uploadUBO(Phantom::VKG::VulkanBuffer& ubo) const;

private:
    struct Entry { int id; LightEntry data; };
    std::vector<Entry> entries_;
    int nextId_ = 0;
    bool ambientSet_ = false;
    float ambient_ = 0.f;
    bool unlit_ = false;
    float depthNear_ = 0.f, depthFar_ = 0.f;
    bool studioShading_ = false;
    bool refractionActive_ = false;
    glm::vec4 fog_{ 0.f };
    float fogHeightFalloff_ = 0.f;
};

} // namespace Phantom::Gltf
