#pragma once

#define GLM_FORCE_RADIANS
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>

namespace Phantom::Gltf
{

constexpr uint32_t kMaxGltfBones = 256;

// set=0 binding 5: per-frame joint matrix UBO (vert only). Index i corresponds to position i
// within the GltfSkin::joints array a skinned primitive's JOINTS_0 values index into, not a
// node index. Written each frame from GltfSceneRenderer::updateSkinMatrices(); bones beyond
// what was supplied (or the whole array, if it was never called) default to identity, which is
// what every unskinned Vertex (jointIndices=(0,0,0,0), jointWeights=(1,0,0,0)) resolves to.
struct BoneUBO {
    glm::mat4 bones[kMaxGltfBones];
}; // 16384 bytes, std140 OK

// set=0 binding 0: per-frame global UBO (vert + frag)
struct GlobalUBO {
    glm::mat4 model;          // identity unless overridden via GltfSceneRenderer::setModelMatrix()
                               // (node transforms within a document are still baked at build time)
    glm::mat4 view;
    glm::mat4 proj;
    glm::mat4 lightVP;        // shadow-casting light's view-projection (Phase C); unused when shadowEnabled=0
    glm::vec4 camPos;         // w unused
    glm::vec4 lightPos;       // w=0: directional, w=1: point
    glm::vec4 lightColor;     // w=intensity
    int       useIBL;
    int       shadowEnabled;  // Phase C: set via GltfSceneRenderer::setShadowMap()/clearShadowMap()
    float     shadowBias;
    float     shadowStrength; // 0 = no shadow attenuation, 1 = full attenuation
    // Phase 4B (tone mapping/exposure): multiplies color before the fragment shader's Reinhard
    // tonemap, so brighter/darker scenes can be dialed in without touching light intensities.
    // Appended at the end so every other GlobalUBO consumer (CGStudio/FluidStudio/PhysicsView/
    // RayTracer/GltfViewer/AnimationView, each with its own gltf.vert/.frag copy that doesn't
    // declare this field) keeps reading the same byte offsets as before -- see
    // GltfSceneRenderer::setExposure()'s comment. Default 1.0 = old behavior exactly.
    float     exposure = 1.0f;
    // Debug display (GltfSceneRenderer::setDisplayMode): 0 shaded, 1 solid, 2 depth, 3 winding, 4 checker.
    // Reuses the first padding word after `exposure`, so the layout does not change.
    int       displayMode = 0;
    float     _pad[2]  = {};
    // Volume (participating medium) shadow, e.g. a PBVR cloud's opacity shadow map (binding 7):
    // layered accumulated particle density towards a directional light. The direct light is
    // multiplied by exp(-sigma * density), the expected transmittance of the stochastic particle
    // medium. Appended at the end for the same reason as `exposure`; enabled=0 by default.
    glm::mat4 volumeShadowVP = glm::mat4(1.0f);
    glm::vec4 volumeShadowParams = glm::vec4(0.0f); // x = sigma, y = layer count, z = enabled
    glm::vec4 clipPlane = glm::vec4(0); // world-space plane; zero disables clipping
};  // 432 bytes, std140 OK
static_assert(sizeof(GlobalUBO)==432 && offsetof(GlobalUBO,clipPlane)==416);

// std140 block at set 0 binding 11: the extra shadow maps of GltfSceneRenderer::setShadowMaps (gltf.frag).
struct ShadowBlockGpu {
    static constexpr int kLights = 8, kLayers = 16;
    glm::ivec4 lightInfo[kLights]; // x = first array layer, y = layer count (0 = no map), z = kind, w unused
    glm::vec4  lightData[kLights]; // projected: x = texel world size per unit distance, y = constant texel world size
    glm::mat4  matrices[kLayers];  // light view-projection of each array layer
};
static_assert(sizeof(ShadowBlockGpu) == 8 * 16 + 8 * 16 + 16 * 64);

// set=1 binding 0: per-material UBO (frag)
struct MaterialUBO {
    glm::vec4 baseColorFactor;
    float     metallicFactor;
    float     roughnessFactor;
    float     normalScale;
    float     occlusionStrength;
    glm::vec3 emissiveFactor;
    int       hasBaseColorTex;
    int       hasMetallicRoughnessTex;
    int       hasNormalTex;
    int       hasOcclusionTex;
    int       hasEmissiveTex;
    int       alphaMode;    // 0=Opaque, 1=Mask, 2=Blend (Phantom::Gltf::GltfAlphaMode)
    float     alphaCutoff;  // meaningful only when alphaMode == 1 (Mask)
    // Which UV set (0 or 1) each texture slot samples -- glTF's per-textureInfo texCoord, mirrored
    // from GltfTextureInfo::texCoord (GltfGpuMaterial.cpp). Meaningless when the matching hasXTex is 0.
    int       baseColorTexCoord;
    int       metallicRoughnessTexCoord;
    int       normalTexCoord;
    int       occlusionTexCoord;
    int       emissiveTexCoord;
    // KHR_texture_transform per texture slot: hasXTransform gates whether the shader applies the
    // UV offset/scale/rotation at all (identity when 0, matching a reference without the
    // extension). All scalars (no vec2/vec3 here) so std140 layout needs no manual padding --
    // deliberately verbose/flat rather than an array-of-struct, to avoid getting std140's
    // array-stride rounding wrong between here and gltf.frag's mirror.
    int       hasBaseColorTransform;
    float     baseColorOffsetX, baseColorOffsetY;
    float     baseColorScaleX,  baseColorScaleY;
    float     baseColorRotation;
    int       hasMetallicRoughnessTransform;
    float     metallicRoughnessOffsetX, metallicRoughnessOffsetY;
    float     metallicRoughnessScaleX,  metallicRoughnessScaleY;
    float     metallicRoughnessRotation;
    int       hasNormalTransform;
    float     normalOffsetX, normalOffsetY;
    float     normalTransformScaleX, normalTransformScaleY;
    float     normalRotation;
    int       hasOcclusionTransform;
    float     occlusionOffsetX, occlusionOffsetY;
    float     occlusionScaleX,  occlusionScaleY;
    float     occlusionRotation;
    int       hasEmissiveTransform;
    float     emissiveOffsetX, emissiveOffsetY;
    float     emissiveScaleX,  emissiveScaleY;
    float     emissiveRotation;
    alignas(16) glm::vec4 transmission = glm::vec4(1,1,1,0);
    glm::vec4 thicknessUv = glm::vec4(0,0,1,1);
    glm::vec4 thicknessInfo = glm::vec4(0); // rotation, has texture, UV set, unused
    glm::vec4 glass = glm::vec4(1.5f, 0.f, 0.f, 0.f);   // ior, attenuation distance, refractive flag, unused
    glm::vec4 attenuation = glm::vec4(1.f);              // rgb: colour left after one attenuation distance
};

}
