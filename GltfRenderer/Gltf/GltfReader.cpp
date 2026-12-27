#include "GltfReader.h"
#include "GltfAccessorBuilder.h"
#include "../../File/Core/GltfFileReader.h"

#include "../../Graphics/Core/ImageCodec.h"
#include "../../Graphics/Core/MeshTangents.h"
#include "GltfAccessorView.h"

#include <glm/gtc/type_ptr.hpp>

#include <array>
#include <fstream>
#include <map>
#include <cstdio>
#include <cstring>

using namespace Phantom::Gltf;

namespace {

std::optional<std::vector<uint8_t>> readFile(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) {
        std::fprintf(stderr, "[GltfReader] Cannot open: %s\n", p.string().c_str());
        return std::nullopt;
    }
    auto sz = f.tellg();
    f.seekg(0);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    f.read(reinterpret_cast<char*>(buf.data()), sz);
    return buf;
}

// glTF 2.0: a primitive without NORMAL is flat shaded and its tangents are ignored, so each triangle takes its face normal.
// Vertices keep their order; one is duplicated at the end, with every other attribute, only where the faces that share it
// disagree. Strips and fans come out as a triangle list. A primitive that cannot be processed is returned unchanged.
Phantom::File::GLTFPrimitive flatShaded(const Phantom::File::GLTFPrimitive& source)
{
    using Mode = Phantom::File::GLTFPrimitiveMode;
    const size_t count = source.positions.size();
    std::vector<unsigned int> list = source.indices;
    if (list.empty()) {
        list.resize(count);
        for (size_t i = 0; i < count; ++i) list[i] = static_cast<unsigned int>(i);
    }
    if (source.mode != Mode::Triangles) {
        std::vector<unsigned int> triangles;
        for (size_t i = 0; i + 2 < list.size(); ++i) {
            const bool strip = source.mode == Mode::TriangleStrip;
            const unsigned int a = strip ? list[i] : list[i + 1];
            const unsigned int b = strip ? list[i + 1 + i % 2] : list[i + 2];
            const unsigned int c = strip ? list[i + 2 - i % 2] : list[0];
            if (a != b && b != c && a != c) triangles.insert(triangles.end(), { a, b, c });
        }
        list = std::move(triangles);
    }
    list.resize(list.size() / 3 * 3);
    for (const auto index : list)
        if (index >= count) return source;

    auto flat = source;
    flat.mode = Mode::Triangles;
    flat.normals.assign(count, { 0.f, 1.f, 0.f });
    flat.tangents.clear();
    for (auto& target : flat.targets) target.normalDeltas.clear();
    const auto repeat = [count](auto& values, const auto& original, unsigned int vertex) {
        if (original.size() == count) values.push_back(original[vertex]);
    };
    std::vector<bool> assigned(count);
    std::map<std::pair<unsigned int, std::array<float, 3>>, unsigned int> copies;
    for (size_t i = 0; i < list.size(); i += 3) {
        const glm::vec3 a = source.positions[list[i]];
        glm::vec3 normal = glm::cross(glm::vec3(source.positions[list[i + 1]]) - a, glm::vec3(source.positions[list[i + 2]]) - a);
        const float length = glm::length(normal);
        normal = length > 0.f && std::isfinite(length) ? normal / length : glm::vec3(0.f, 1.f, 0.f);
        for (size_t k = i; k < i + 3; ++k) {
            const unsigned int v = list[k];
            if (!assigned[v]) {
                assigned[v] = true;
                flat.normals[v] = normal;
            } else if (glm::vec3(flat.normals[v]) != normal) {
                const auto [found, added] = copies.try_emplace({ v, { normal.x, normal.y, normal.z } },
                    static_cast<unsigned int>(flat.positions.size()));
                if (added) {
                    flat.positions.push_back(source.positions[v]);
                    flat.normals.push_back(normal);
                    repeat(flat.texCoords, source.texCoords, v);
                    repeat(flat.texCoords1, source.texCoords1, v);
                    repeat(flat.joints, source.joints, v);
                    repeat(flat.weights, source.weights, v);
                    repeat(flat.colors, source.colors, v);
                    for (size_t t = 0; t < flat.targets.size(); ++t)
                        repeat(flat.targets[t].positionDeltas, source.targets[t].positionDeltas, v);
                }
                list[k] = found->second;
            }
        }
    }
    flat.indices = std::move(list);
    return flat;
}

// glTF asks the client to compute tangents when a normal-mapped primitive has no TANGENT. They follow the UVs the normal
// map is sampled with (its UV set and KHR_texture_transform). A primitive without normals or those UVs is left alone.
void addMissingTangents(GltfDocument& doc) {
    for (auto& mesh : doc.meshes)
        for (auto& prim : mesh.primitives) {
            if (prim.tangentAccessor >= 0 || prim.positionAccessor < 0 || prim.normalAccessor < 0
                || prim.materialIndex < 0 || prim.materialIndex >= static_cast<int>(doc.materials.size())) continue;
            const GltfTextureInfo& map = doc.materials[prim.materialIndex].normalTexture;
            const int uvAccessor = map.texCoord == 1 ? prim.texCoord1Accessor : prim.texCoord0Accessor;
            if (map.index < 0 || uvAccessor < 0) continue;

            const GltfAccessorView positions(doc, prim.positionAccessor), normals(doc, prim.normalAccessor), uvs(doc, uvAccessor);
            const size_t count = positions.count();
            if (normals.count() != count || uvs.count() != count) continue;
            std::vector<glm::vec3> p(count), n(count);
            std::vector<glm::vec2> uv(count);
            const float c = std::cos(map.transformRotation), s = std::sin(map.transformRotation);
            for (size_t i = 0; i < count; ++i) {
                p[i] = positions.get<glm::vec3>(i);
                n[i] = normals.get<glm::vec3>(i);
                uv[i] = uvs.get<glm::vec2>(i);
                if (map.hasTransform) {   // the shader's applyTextureTransform; the offset does not change tangents
                    const glm::vec2 scaled = uv[i] * glm::vec2(map.transformScaleX, map.transformScaleY);
                    uv[i] = { scaled.x * c - scaled.y * s, scaled.x * s + scaled.y * c };
                }
            }

            std::vector<uint32_t> indices;
            bool inRange = true;
            if (prim.indicesAccessor >= 0) {
                const GltfAccessorView view(doc, prim.indicesAccessor);
                indices.resize(view.count());
                for (size_t i = 0; i < indices.size(); ++i) {
                    indices[i] = readIndexValue(view, doc.accessors[prim.indicesAccessor], i);
                    inRange = inRange && indices[i] < count;
                }
            } else {
                indices.resize(count);
                for (size_t i = 0; i < count; ++i) indices[i] = static_cast<uint32_t>(i);
            }
            if (!inRange) continue;

            const auto tangents = Phantom::Graphics::meshTangents(p, n, uv, indices.data(), static_cast<uint32_t>(indices.size()));
            prim.tangentAccessor = appendAccessor(doc, tangents, GltfComponentType::Float, GltfAccessorType::Vec4);
        }
}

std::vector<uint8_t> decodeBase64(const std::string& s) {
    static const std::string table =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<uint8_t> out;
    int val = 0, bits = -8;
    for (unsigned char c : s) {
        auto pos = table.find(c);
        if (pos == std::string::npos) continue;
        val = (val << 6) + static_cast<int>(pos);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<uint8_t>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

bool startsWith(const std::string& text, const char* prefix) {
    return text.rfind(prefix, 0) == 0;
}

bool decodeImage(GltfImage& img, std::span<const uint8_t> data) {
    auto image = Phantom::Graphics::decodeRgba8(data);
    if (!image) {
        std::fprintf(stderr, "[GltfReader] failed to decode image\n");
        return false;
    }
    img.width = image->width;
    img.height = image->height;
    img.channels = 4;
    img.pixels = std::move(image->pixels);
    return true;
}

void tryDecodeImageFromUri(GltfImage& img, const std::filesystem::path& baseDir) {
    if (img.uri.empty()) return;

    if (startsWith(img.uri, "data:")) {
        const auto comma = img.uri.find(',');
        if (comma == std::string::npos) return;
        auto raw = decodeBase64(img.uri.substr(comma + 1));
        if (!raw.empty()) decodeImage(img, raw);
        return;
    }

    auto raw = readFile(baseDir / img.uri);
    if (raw && !raw->empty()) decodeImage(img, *raw);
}

} // namespace

std::optional<GltfDocument> GltfReader::load(const std::filesystem::path& path) {
    Phantom::File::GltfFileReader reader;
    if (!reader.read(path)) {
        std::fprintf(stderr, "[GltfReader] Failed to load glTF via Phantom::File: %s\n", path.string().c_str());
        return std::nullopt;
    }

    return load(reader.getGLTF(), path.parent_path());
}

GltfDocument GltfReader::load(const Phantom::File::GltfFile& src, const std::filesystem::path& baseDir) {
    GltfDocument doc;

    for (const auto& s : src.samplers) {
        GltfSampler samp;
        samp.magFilter = s.magFilter;
        samp.minFilter = s.minFilter;
        samp.wrapS     = s.wrapS;
        samp.wrapT     = s.wrapT;
        doc.samplers.push_back(samp);
    }

    for (const auto& t : src.textures) {
        GltfTexture tex;
        // -1 (no sampler node in the source) falls through to GltfGpuMaterial::uploadTexture()'s
        // own LINEAR/REPEAT fallback, which is the glTF spec's implied default -- so this is not a
        // "missing data" case needing a substitute index the way an absent image/material is.
        tex.samplerIndex = t.samplerIndex;
        tex.imageIndex   = t.imageIndex;
        doc.textures.push_back(tex);
    }

    // Copies a File-layer KHR_texture_transform into the matching Gltf-layer GltfTextureInfo.
    auto copyTransform = [](GltfTextureInfo& info, const Phantom::File::GLTFTextureTransform& t) {
        info.hasTransform      = t.present;
        info.transformOffsetX  = t.offsetX;
        info.transformOffsetY  = t.offsetY;
        info.transformScaleX   = t.scaleX;
        info.transformScaleY   = t.scaleY;
        info.transformRotation = t.rotation;
    };

    for (const auto& m : src.materials) {
        GltfMaterial mat;
        mat.name        = m.name;
        mat.doubleSided = m.doubleSided;
        mat.pbrMetallicRoughness.baseColorFactor = glm::vec4(
            m.pbrMetallicRoughness.baseColorFactor[0],
            m.pbrMetallicRoughness.baseColorFactor[1],
            m.pbrMetallicRoughness.baseColorFactor[2],
            m.pbrMetallicRoughness.baseColorFactor[3]);
        mat.pbrMetallicRoughness.metallicFactor  = m.pbrMetallicRoughness.metallicFactor;
        mat.pbrMetallicRoughness.roughnessFactor = m.pbrMetallicRoughness.roughnessFactor;
        mat.pbrMetallicRoughness.baseColorTexture.index          = m.pbrMetallicRoughness.baseColorTextureIndex;
        mat.pbrMetallicRoughness.baseColorTexture.texCoord       = m.pbrMetallicRoughness.baseColorTexCoord;
        copyTransform(mat.pbrMetallicRoughness.baseColorTexture, m.pbrMetallicRoughness.baseColorTransform);
        mat.pbrMetallicRoughness.metallicRoughnessTexture.index  = m.pbrMetallicRoughness.metallicRoughnessTextureIndex;
        mat.pbrMetallicRoughness.metallicRoughnessTexture.texCoord = m.pbrMetallicRoughness.metallicRoughnessTexCoord;
        copyTransform(mat.pbrMetallicRoughness.metallicRoughnessTexture, m.pbrMetallicRoughness.metallicRoughnessTransform);
        mat.normalTexture.index      = m.normalTextureIndex;
        mat.normalTexture.texCoord   = m.normalTexCoord;
        mat.normalTexture.scale      = m.normalTextureScale;
        copyTransform(mat.normalTexture, m.normalTransform);
        mat.occlusionTexture.index    = m.occlusionTextureIndex;
        mat.occlusionTexture.texCoord = m.occlusionTexCoord;
        mat.occlusionTexture.strength = m.occlusionTextureStrength;
        copyTransform(mat.occlusionTexture, m.occlusionTransform);
        mat.emissiveTexture.index    = m.emissiveTextureIndex;
        mat.emissiveTexture.texCoord = m.emissiveTexCoord;
        copyTransform(mat.emissiveTexture, m.emissiveTransform);
        // KHR_materials_emissive_strength is a plain multiplier on emissiveFactor (defaults to 1
        // when the extension is absent) -- pre-multiply here rather than add a shader/UBO field.
        mat.emissiveFactor = glm::vec3(m.emissiveFactor[0], m.emissiveFactor[1], m.emissiveFactor[2])
                            * m.emissiveStrength;
        switch (m.alphaMode) {
        case Phantom::File::GLTFAlphaMode::Mask:  mat.alphaMode = GltfAlphaMode::Mask;  break;
        case Phantom::File::GLTFAlphaMode::Blend: mat.alphaMode = GltfAlphaMode::Blend; break;
        default:                                  mat.alphaMode = GltfAlphaMode::Opaque; break;
        }
        mat.alphaCutoff = m.alphaCutoff;
        doc.materials.push_back(std::move(mat));
    }

    for (const auto& s : src.images) {
        GltfImage img;
        img.uri      = s.uri;
        img.mimeType = s.mimeType;
        if (!s.data.empty()) {
            decodeImage(img, s.data);
        } else {
            tryDecodeImageFromUri(img, baseDir);
        }
        doc.images.push_back(std::move(img));
    }

    for (const auto& sm : src.meshes) {
        GltfMesh mesh;
        mesh.name = sm.name;
        for (const auto& original : sm.primitives) {
            const bool needsNormals = original.normals.size() < original.positions.size()
                && (original.mode == Phantom::File::GLTFPrimitiveMode::Triangles
                    || original.mode == Phantom::File::GLTFPrimitiveMode::TriangleStrip
                    || original.mode == Phantom::File::GLTFPrimitiveMode::TriangleFan);
            const auto generated = needsNormals ? flatShaded(original) : Phantom::File::GLTFPrimitive{};
            const auto& sp = needsNormals ? generated : original;
            GltfPrimitive prim;
            prim.materialIndex    = sp.materialIndex;
            prim.positionAccessor = appendAccessor(doc, sp.positions, GltfComponentType::Float, GltfAccessorType::Vec3);
            prim.normalAccessor   = appendAccessor(doc, sp.normals,   GltfComponentType::Float, GltfAccessorType::Vec3);
            prim.texCoord0Accessor = appendAccessor(doc, sp.texCoords, GltfComponentType::Float, GltfAccessorType::Vec2);
            prim.texCoord1Accessor = appendAccessor(doc, sp.texCoords1, GltfComponentType::Float, GltfAccessorType::Vec2);
            prim.tangentAccessor  = appendAccessor(doc, sp.tangents,  GltfComponentType::Float, GltfAccessorType::Vec4);
            prim.jointsAccessor   = appendAccessor(doc, sp.joints,    GltfComponentType::UnsignedInt, GltfAccessorType::Vec4);
            prim.weightsAccessor  = appendAccessor(doc, sp.weights,  GltfComponentType::Float, GltfAccessorType::Vec4);
            prim.colorAccessor    = appendAccessor(doc, sp.colors,    GltfComponentType::Float, GltfAccessorType::Vec4);
            prim.indicesAccessor  = appendAccessor(doc, sp.indices,   GltfComponentType::UnsignedInt, GltfAccessorType::Scalar);
            for (const auto& tgt : sp.targets) {
                GltfMorphTarget target;
                target.positionAccessor = appendAccessor(doc, tgt.positionDeltas, GltfComponentType::Float, GltfAccessorType::Vec3);
                if (!tgt.normalDeltas.empty())
                    target.normalAccessor = appendAccessor(doc, tgt.normalDeltas, GltfComponentType::Float, GltfAccessorType::Vec3);
                prim.targets.push_back(target);
            }
            mesh.primitives.push_back(prim);
        }
        mesh.weights = sm.morphWeights;
        doc.meshes.push_back(std::move(mesh));
    }

    for (const auto& sn : src.nodes) {
        GltfNode node;
        node.name      = sn.name;
        node.meshIndex = sn.meshIndex;
        node.cameraIndex = sn.cameraIndex;
        node.lightIndex = sn.lightIndex;
        node.skin      = sn.skin;
        node.children  = sn.children;
        node.hasMatrix = sn.hasMatrix;
        if (sn.hasMatrix) {
            node.matrix = glm::make_mat4(sn.matrix.data());
        }
        node.translation = glm::vec3(sn.translation[0], sn.translation[1], sn.translation[2]);
        node.rotation    = glm::vec4(sn.rotation[0],    sn.rotation[1],    sn.rotation[2],    sn.rotation[3]);
        node.scale       = glm::vec3(sn.scale[0],       sn.scale[1],       sn.scale[2]);
        node.weights     = sn.morphWeights;
        doc.nodes.push_back(std::move(node));
    }

    for (const auto& camera : src.cameras) {
        GltfCamera c;
        c.name        = camera.name;
        c.type        = camera.type;
        c.yfov        = camera.yfov;
        c.aspectRatio = camera.aspectRatio;
        c.xmag        = camera.xmag;
        c.ymag        = camera.ymag;
        c.znear       = camera.znear;
        c.zfar        = camera.zfar;
        doc.cameras.push_back(c);
    }
    for (const auto& light : src.lights) {
        GltfLight l;
        l.name            = light.name;
        l.type            = light.type;
        l.color           = glm::vec3(light.color[0], light.color[1], light.color[2]);
        l.intensity       = light.intensity;
        l.range           = light.range;
        l.innerConeAngle  = light.innerConeAngle;
        l.outerConeAngle  = light.outerConeAngle;
        doc.lights.push_back(l);
    }

    for (const auto& sk : src.skins) {
        GltfSkin skin;
        skin.name         = sk.name;
        skin.joints       = sk.joints;
        skin.skeletonRoot = sk.skeletonRoot;
        skin.inverseBindMatrices.reserve(sk.inverseBindMatrices.size());
        for (const auto& m : sk.inverseBindMatrices) {
            skin.inverseBindMatrices.push_back(glm::make_mat4(m.data()));
        }
        doc.skins.push_back(std::move(skin));
    }

    for (const auto& sa : src.animations) {
        GltfAnimation anim;
        anim.name = sa.name;

        anim.samplers.reserve(sa.samplers.size());
        for (const auto& ss : sa.samplers) {
            GltfAnimationSampler samp;
            switch (ss.interpolation) {
            case Phantom::File::GLTFInterpolation::Step:        samp.interpolation = GltfInterpolation::Step;        break;
            case Phantom::File::GLTFInterpolation::CubicSpline: samp.interpolation = GltfInterpolation::CubicSpline; break;
            default:                                            samp.interpolation = GltfInterpolation::Linear;      break;
            }

            samp.input = appendAccessor(doc, ss.times, GltfComponentType::Float, GltfAccessorType::Scalar);

            // Repack the flat value floats into the accessor element type the evaluator reads
            // (Vec3 for translation/scale, Vec4 xyzw for rotation, Scalar for weights). For
            // CUBICSPLINE the flat array is already 3x (inTangent/value/outTangent per keyframe)
            // and stays that way -- the evaluator indexes 3k+1 for the value.
            const int comp = ss.components > 0 ? ss.components : 3;
            if (comp == 4) {
                std::vector<glm::vec4> v(ss.values.size() / 4);
                for (size_t i = 0; i < v.size(); ++i)
                    v[i] = glm::vec4(ss.values[i*4+0], ss.values[i*4+1], ss.values[i*4+2], ss.values[i*4+3]);
                samp.output = appendAccessor(doc, v, GltfComponentType::Float, GltfAccessorType::Vec4);
            } else if (comp == 3) {
                std::vector<glm::vec3> v(ss.values.size() / 3);
                for (size_t i = 0; i < v.size(); ++i)
                    v[i] = glm::vec3(ss.values[i*3+0], ss.values[i*3+1], ss.values[i*3+2]);
                samp.output = appendAccessor(doc, v, GltfComponentType::Float, GltfAccessorType::Vec3);
            } else {
                samp.output = appendAccessor(doc, ss.values, GltfComponentType::Float, GltfAccessorType::Scalar);
            }

            anim.samplers.push_back(samp);
        }

        anim.channels.reserve(sa.channels.size());
        for (const auto& sc : sa.channels) {
            GltfAnimationChannel chan;
            chan.samplerIndex = sc.sampler;
            chan.target.node  = sc.targetNode;
            switch (sc.path) {
            case Phantom::File::GLTFAnimationPath::Rotation: chan.target.path = GltfAnimationPath::Rotation;    break;
            case Phantom::File::GLTFAnimationPath::Scale:    chan.target.path = GltfAnimationPath::Scale;       break;
            case Phantom::File::GLTFAnimationPath::Weights:  chan.target.path = GltfAnimationPath::Weights;     break;
            default:                                        chan.target.path = GltfAnimationPath::Translation; break;
            }
            anim.channels.push_back(chan);
        }

        doc.animations.push_back(std::move(anim));
    }

    for (const auto& ss : src.scenes) {
        GltfScene scene;
        scene.name  = ss.name;
        scene.nodes = ss.nodes;
        doc.scenes.push_back(std::move(scene));
    }

    doc.defaultScene = src.defaultScene;
    addMissingTangents(doc);
    return doc;
}
