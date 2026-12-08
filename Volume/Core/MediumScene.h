#pragma once
#include "DensityMedium.h"
#include "CGLib/Math/Core/Matrix4d.h"
#include "CGLib/Math/Core/Vector4d.h"
#include <memory>
#include <span>
#include <string>
#include <functional>
#include <atomic>

namespace Phantom::Volume {
// CPU/GPU data contract. All rays use WORLD distances, including inverse-transformed rays.
struct MediumPlacement {
    Math::Matrix4df worldToGrid{1};
    Math::Vector4du dimensions{0}; // xyz dimensions; w offset in the packed density array
    Math::Vector4df optical{1, .05f, 1, .6f}; // density multiplier, extinction, albedo, HG g
};
struct MediumLight {
    Math::Vector4df positionKind{0}; // xyz position (point/spot); w: 0 directional, 1 point, 2 spot
    Math::Vector4df directionRange{0, 0, -1, 0}; // emitted direction; w: finite range, 0 unlimited
    Math::Vector4df colorIntensity{1};
    Math::Vector4df cone{.9f, .8f, 0, 0}; // inner/outer cosines; z: 1 disables opaque shadows (medium attenuation remains)
};
struct MediumTriangle { Math::Vector4df a{0}, b{0}, c{0}; };
struct MediumRay {
    Math::Vector4df originDistance{0,0,0,1000}; // w = opaque surface distance (0 stops at camera)
    Math::Vector4df direction{0,0,1,0}; // unit world direction
};
struct MediumSample {
    Math::Vector4df radianceTransmittance{0,0,0,1};
    Math::Vector4df status{0}; // x: primary steps; y: incomplete due to work cap
    Math::Vector3df composite(const Math::Vector3df& background) const {
        return Math::Vector3df(radianceTransmittance) + radianceTransmittance.w * background;
    }
};
struct MediumMarch {
    float step = .05f;
    float shadowStep = .1f;
    float ambient = 0;
    uint32_t maxSteps = 4096;
};

// Packed snapshot for CPU reference and GPU upload. add() copies immutable source data once;
// addShared() reuses its packed range; its transform maps UNIT cell coordinates to world.
// No Vulkan or format dependency. validate() must succeed before CPU/GPU evaluation.
class MediumScene {
public:
    std::vector<float> density;
    std::vector<MediumPlacement> media;
    std::vector<MediumLight> lights;
    std::vector<MediumTriangle> opaque;
    bool add(const ScalarGrid3d& grid, const Math::Matrix4df& gridToWorld,
             const Math::Vector4df& optical, std::string& error);
    bool addShared(size_t source, const Math::Matrix4df& gridToWorld,
                   const Math::Vector4df& optical, std::string& error);
    bool validate(const MediumMarch& march, std::string& error) const;
    using Occluded = std::function<bool(const Math::Vector3df&,const Math::Vector3df&,float)>;
    MediumSample integrate(const MediumRay& ray, const MediumMarch& march,
        const Occluded& occluded = {}, const std::atomic<bool>* cancel = nullptr) const;
    float transmission(const MediumRay& ray,const MediumMarch& march,bool& incomplete,
        const std::atomic<bool>* cancel = nullptr) const;
    static MediumRay rayFromDepth(const Math::Matrix4df& inverseViewProjection,
        const Math::Vector3df& eye, float u, float v, float depth);
};
}
