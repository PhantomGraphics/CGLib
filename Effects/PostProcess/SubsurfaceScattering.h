#pragma once
#include "CGLib/Math/Core/Vector3d.h"
#include <cstdint>
#include <span>
#include <vector>

namespace Phantom::Effects::PostProcess {
// A normalized separable Gaussian diffusion approximation, not a volumetric BSSRDF.
struct SubsurfaceParams {
    Math::Vector3df radius{0.0012f, 0.0006f, 0.0003f}; // Gaussian sigma in world units
    float strength = 1.f; // [0,1], multiplied by the receiving pixel's mask once
    float depthTolerance = 0.002f; // hard edge cutoff in linear view-depth units
    float minimumNormalDot = 0.8f; // [0,1]
    int maxRadiusPixels = 32; // support cap [1,128], normally three sigma
};
struct SubsurfaceProjection {
    float scaleX = 1.f, scaleY = 1.f; // abs(projection[0][0]), abs(projection[1][1])
    bool orthographic = false;
};
struct SubsurfacePixel {
    Math::Vector3df diffuse{0.f}; // linear HDR, already lit, excludes specular/emission
    Math::Vector3df specular{0.f}; // unfiltered additive contribution (may include emission)
    Math::Vector3df normal{0.f,0.f,1.f}; // same space throughout the frame
    float depth = 1.f; // positive linear view depth, NOT hardware depth
    float mask = 0.f; // [0,1], zero is ordinary PBR/background
    uint32_t region = 0; // nonzero surface/profile group; different IDs never exchange light
};
bool validateSubsurfaceParams(const SubsurfaceParams& params, const SubsurfaceProjection& projection);

// CPU reference for the GPU effect. No Vulkan dependency. Does not modify input;
// invalid input preserves output. Zero mask/strength/radius returns diffuse+specular.
bool scatterSubsurface(std::vector<Math::Vector3df>& output,
                       std::span<const SubsurfacePixel> pixels, uint32_t width, uint32_t height,
                       const SubsurfaceParams& params = {}, const SubsurfaceProjection& projection = {});
} // namespace Phantom::Effects::PostProcess
