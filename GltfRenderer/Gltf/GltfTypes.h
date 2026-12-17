#pragma once

#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace Phantom::Gltf
{

    // glTF 2.0 data structure definitions

    enum class GltfComponentType : uint32_t {
        Byte = 5120,
        UnsignedByte = 5121,
        Short = 5122,
        UnsignedShort = 5123,
        UnsignedInt = 5125,
        Float = 5126,
    };

    enum class GltfAccessorType {
        Scalar, Vec2, Vec3, Vec4, Mat2, Mat3, Mat4
    };

    // Returns the number of components for a given accessor type
    inline int componentCount(GltfAccessorType t) {
        switch (t) {
        case GltfAccessorType::Scalar: return 1;
        case GltfAccessorType::Vec2:   return 2;
        case GltfAccessorType::Vec3:   return 3;
        case GltfAccessorType::Vec4:   return 4;
        case GltfAccessorType::Mat2:   return 4;
        case GltfAccessorType::Mat3:   return 9;
        case GltfAccessorType::Mat4:   return 16;
        default: return 0;
        }
    }

    // Returns the byte size of a single component
    inline int componentByteSize(GltfComponentType ct) {
        switch (ct) {
        case GltfComponentType::Byte:
        case GltfComponentType::UnsignedByte:  return 1;
        case GltfComponentType::Short:
        case GltfComponentType::UnsignedShort: return 2;
        case GltfComponentType::UnsignedInt:
        case GltfComponentType::Float:         return 4;
        default: return 0;
        }
    }

    struct GltfBuffer {
        std::vector<uint8_t> data;
    };

    struct GltfBufferView {
        int    bufferIndex = -1;
        size_t byteOffset = 0;
        size_t byteLength = 0;
        int    byteStride = 0; // 0 = tightly packed
        int    target = 0; // 34962=ARRAY_BUFFER, 34963=ELEMENT_ARRAY_BUFFER
    };

    struct GltfAccessor {
        int               bufferViewIndex = -1;
        size_t            byteOffset = 0;
        GltfComponentType componentType = GltfComponentType::Float;
        GltfAccessorType  type = GltfAccessorType::Scalar;
        size_t            count = 0;
        bool              normalized = false;
    };

    struct GltfImage {
        std::string uri;            // external file or data URI
        int         bufferViewIndex = -1;
        std::string mimeType;
        // Decoded pixel data (filled by GltfReader)
        std::vector<uint8_t> pixels;
        int width = 0;
        int height = 0;
        int channels = 4;
    };

    struct GltfSampler {
        int magFilter = 9729; // LINEAR
        int minFilter = 9729;
        int wrapS = 10497; // REPEAT
        int wrapT = 10497;
    };

    struct GltfTexture {
        int samplerIndex = -1;
        int imageIndex = -1;
    };

    struct GltfTextureInfo {
        int   index = -1;
        int   texCoord = 0;
        float scale = 1.0f; // for normal map
        float strength = 1.0f; // for occlusion
        // KHR_texture_transform (UV offset/scale/rotation) for this texture reference specifically
        // -- default is the identity transform, matching a reference without the extension.
        // texCoord above already reflects the extension's own texCoord override, if any (see
        // GltfReader.cpp / GltfFileReader.cpp's resolveTexCoord()).
        bool  hasTransform = false;
        float transformOffsetX = 0.0f, transformOffsetY = 0.0f;
        float transformScaleX = 1.0f, transformScaleY = 1.0f;
        float transformRotation = 0.0f;
    };

    struct GltfPbrMetallicRoughness {
        glm::vec4        baseColorFactor = { 1.f, 1.f, 1.f, 1.f };
        GltfTextureInfo  baseColorTexture;
        float            metallicFactor = 1.0f;
        float            roughnessFactor = 1.0f;
        GltfTextureInfo  metallicRoughnessTexture;
    };

    enum class GltfAlphaMode { Opaque, Mask, Blend };

    struct GltfMaterial {
        std::string             name;
        GltfPbrMetallicRoughness pbrMetallicRoughness;
        GltfTextureInfo         normalTexture;
        GltfTextureInfo         occlusionTexture;
        GltfTextureInfo         emissiveTexture;
        glm::vec3               emissiveFactor = { 0.f, 0.f, 0.f }; // KHR_materials_emissive_strength is
                                                                     // pre-multiplied in here by GltfReader
        GltfAlphaMode           alphaMode = GltfAlphaMode::Opaque;
        float                   alphaCutoff = 0.5f; // meaningful only when alphaMode == Mask
        bool                    doubleSided = false;
        GltfTextureInfo         thicknessTexture; // linear R, white reduces thin transmission
        glm::vec4               transmission = glm::vec4(1,1,1,0); // thin diffuse transmission: linear RGB tint, strength
        // Solid glass (viewport): refractive=true draws the primitive after the opaque scene through GltfSceneRenderer's glass pass.
        // glass = (ior, attenuation distance, 1 when refractive, unused); attenuation.rgb = colour left after one attenuation distance.
        glm::vec4               glass = glm::vec4(1.5f, 0.f, 0.f, 0.f);
        glm::vec4               attenuation = glm::vec4(1.f);
        bool refractive() const { return glass.z > 0.5f; }
    };

    // A morph target displaces POSITION (and optionally NORMAL) by a per-vertex offset, blended by
    // the owning mesh/node's weight for that target index. MMD-derived documents only ever set
    // positionAccessor; a real .gltf/.glb with exported NORMAL morph deltas also sets normalAccessor
    // (TANGENT morph is still not modeled -- no tangent-morph render path).
    struct GltfMorphTarget {
        int positionAccessor = -1; // POSITION displacement (Vec3), one element per base vertex
        int normalAccessor   = -1; // NORMAL displacement (Vec3), -1 if the source had none
    };

    struct GltfPrimitive {
        // Attribute accessors (index into GltfDocument::accessors, -1 = absent)
        int positionAccessor = -1;
        int normalAccessor = -1;
        int texCoord0Accessor = -1;
        int texCoord1Accessor = -1; // TEXCOORD_1 (secondary UV set); a material's GltfTextureInfo::texCoord
                                     // selects which of texCoord0Accessor/texCoord1Accessor it samples
        int tangentAccessor = -1;
        int jointsAccessor = -1;  // JOINTS_0, read as glm::ivec4 (widened to UnsignedInt regardless of source type)
        int weightsAccessor = -1; // WEIGHTS_0, read as glm::vec4
        int colorAccessor = -1;   // COLOR_0 (Vec4 RGBA), modulates baseColor in the fragment shader
        int indicesAccessor = -1;
        int materialIndex = -1;
        std::vector<GltfMorphTarget> targets; // empty = no morph targets
    };

    struct GltfMesh {
        std::string                name;
        std::vector<GltfPrimitive> primitives;
        std::vector<float>         weights; // default morph weights, one per target index (usually all 0)
    };

    struct GltfNode {
        std::string       name;
        int               meshIndex = -1;
        int               cameraIndex = -1;
        int               lightIndex = -1;
        int               skin = -1; // index into GltfDocument::skins, -1 = not skinned
        std::vector<int>  children;
        // Transform (either matrix or TRS)
        bool      hasMatrix = false;
        glm::mat4 matrix = glm::mat4(1.f);
        glm::vec3 translation = { 0.f, 0.f, 0.f };
        glm::vec4 rotation = { 0.f, 0.f, 0.f, 1.f }; // quaternion xyzw
        glm::vec3 scale = { 1.f, 1.f, 1.f };
        std::vector<float> weights; // overrides GltfMesh::weights when non-empty
    };

    // type is "Perspective" | "Orthographic" | "Unknown". Mirrors Phantom::File::GLTFCamera --
    // only the fields for the matching type are meaningful.
    struct GltfCamera {
        std::string name;
        std::string type;
        float yfov = 0.8f;
        float aspectRatio = 0.0f;
        float xmag = 1.0f, ymag = 1.0f;
        float znear = 0.1f;
        float zfar = 0.0f;
    };

    // type is "Directional" | "Point" | "Spot" | "Unknown". Mirrors Phantom::File::GLTFLight --
    // intensity stays in the source's photometric units (lux/candela); a consumer normalizing it
    // into its own shading model's units does so on its own side (see Universe's LightEntry
    // construction, which divides by the luminous-efficacy constant 683 lm/W).
    struct GltfLight {
        std::string name;
        std::string type;
        glm::vec3 color{ 1.f, 1.f, 1.f };
        float intensity = 1.0f;
        float range = 0.0f;
        float innerConeAngle = 0.0f;
        float outerConeAngle = 0.7853981634f;
    };

    // A skin binds a mesh to a set of joint nodes for GPU skinning. joints[i]'s
    // inverseBindMatrices[i] transforms a vertex from bind-pose mesh space into joint i's local
    // space; the renderer combines it with that joint's current global transform each frame.
    // Position within `joints` (not the node index itself) is what JOINTS_0 vertex values refer to.
    struct GltfSkin {
        std::string             name;
        std::vector<int>        joints;               // node indices
        std::vector<glm::mat4>  inverseBindMatrices;   // one per joints[i]; identity-filled if the source omitted them
        int                     skeletonRoot = -1;     // node index, informational only
    };

    struct GltfScene {
        std::string      name;
        std::vector<int> nodes;
    };

    enum class GltfInterpolation { Linear, Step, CubicSpline };
    enum class GltfAnimationPath { Translation, Rotation, Scale, Weights };

    struct GltfAnimationSampler {
        int input  = -1; // accessor: keyframe times (Scalar, Float, seconds)
        int output = -1; // accessor: values (Translation/Scale=Vec3, Rotation=Vec4 xyzw, Weights=flattened Scalar array)
        GltfInterpolation interpolation = GltfInterpolation::Linear;
    };

    struct GltfAnimationChannelTarget {
        int node = -1;
        GltfAnimationPath path = GltfAnimationPath::Translation;
    };

    struct GltfAnimationChannel {
        int samplerIndex = -1;
        GltfAnimationChannelTarget target;
    };

    struct GltfAnimation {
        std::string                       name;
        std::vector<GltfAnimationSampler> samplers;
        std::vector<GltfAnimationChannel> channels;
    };

}
