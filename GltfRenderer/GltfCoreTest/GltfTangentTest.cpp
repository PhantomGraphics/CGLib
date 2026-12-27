#include "GltfRenderer/Gltf/GltfReader.h"
#include "GltfRenderer/Gltf/GltfAccessorView.h"
#include "CGLib/File/Core/GltfFile.h"

#include <gtest/gtest.h>

using namespace Phantom::Gltf;

namespace {

// A square in the XY plane facing +Z whose U grows toward +X and V toward -Y (the image upright), with a normal map.
Phantom::File::GltfFile square(bool normalMap) {
    Phantom::File::GltfFile file;
    Phantom::File::GLTFPrimitive primitive;
    primitive.positions = { {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0} };
    primitive.normals = { {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1} };
    primitive.texCoords = { {0, 1}, {1, 1}, {1, 0}, {0, 0} };
    primitive.indices = { 0, 1, 2, 0, 2, 3 };
    primitive.materialIndex = 0;
    file.meshes.emplace_back();
    file.meshes.back().primitives.push_back(primitive);
    file.materials.emplace_back();
    if (normalMap) {
        file.materials.back().normalTextureIndex = 0;
        file.textures.emplace_back();
        file.images.emplace_back();
    }
    return file;
}

glm::vec4 firstTangent(const GltfDocument& doc) {
    return GltfAccessorView(doc, doc.meshes[0].primitives[0].tangentAccessor).get<glm::vec4>(0);
}

} // namespace

TEST(GltfReaderTangentTest, NormalMappedPrimitiveWithoutTangentsGetsThem) {
    const GltfDocument doc = GltfReader::load(square(true), {});
    ASSERT_GE(doc.meshes[0].primitives[0].tangentAccessor, 0);
    const glm::vec4 t = firstTangent(doc);
    EXPECT_NEAR(t.x, 1.f, 1e-5f);
    // +Y of the map points to the top of the image, which is +Y here.
    EXPECT_NEAR((glm::cross(glm::vec3(0, 0, 1), glm::vec3(t)) * t.w).y, 1.f, 1e-5f);
}

TEST(GltfReaderTangentTest, TangentsOfTheFileAreKept) {
    auto file = square(true);
    file.meshes[0].primitives[0].tangents.assign(4, { 0, 1, 0, -1 });
    const glm::vec4 t = firstTangent(GltfReader::load(file, {}));
    EXPECT_EQ(t, glm::vec4(0, 1, 0, -1));
}

TEST(GltfReaderTangentTest, NothingIsAddedWithoutANormalMap) {
    EXPECT_LT(GltfReader::load(square(false), {}).meshes[0].primitives[0].tangentAccessor, 0);
}

// glTF 2.0: no NORMAL means flat shading. Two triangles folded at 90 degrees along the edge 0-1.
TEST(GltfFlatNormalTest, SplitsOnlyTheVerticesWhoseFacesDisagree) {
    Phantom::File::GltfFile file;
    Phantom::File::GLTFPrimitive p;
    p.positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, -1 } };
    p.indices = { 0, 1, 2, 0, 3, 1 };
    p.joints = { { 0, 0, 0, 0 }, { 1, 0, 0, 0 }, { 2, 0, 0, 0 }, { 3, 0, 0, 0 } };
    p.weights = { { 1, 0, 0, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 } };
    p.tangents.assign(4, { 1, 0, 0, 1 });
    p.targets.resize(1);
    p.targets[0].positionDeltas = { { 0, 0, 1 }, { 0, 0, 2 }, { 0, 0, 3 }, { 0, 0, 4 } };
    Phantom::File::GLTFMesh mesh;
    mesh.primitives.push_back(p);
    file.meshes.push_back(mesh);

    const GltfDocument doc = GltfReader::load(file, {});
    const auto& prim = doc.meshes[0].primitives[0];
    const GltfAccessorView positions(doc, prim.positionAccessor), normals(doc, prim.normalAccessor),
        indices(doc, prim.indicesAccessor), joints(doc, prim.jointsAccessor), deltas(doc, prim.targets[0].positionAccessor);
    ASSERT_EQ(positions.count(), 6u);                        // vertices 0 and 1 are duplicated
    ASSERT_EQ(normals.count(), 6u);
    ASSERT_EQ(joints.count(), 6u);
    ASSERT_EQ(deltas.count(), 6u);
    EXPECT_LT(prim.tangentAccessor, 0);
    for (size_t i = 0; i < 6; ++i) {
        const uint32_t v = indices.get<uint32_t>(i);
        EXPECT_EQ(normals.get<glm::vec3>(v), i < 3 ? glm::vec3(0, 0, 1) : glm::vec3(0, -1, 0)) << i;
        const uint32_t original = p.indices[i];
        EXPECT_EQ(positions.get<glm::vec3>(v), glm::vec3(p.positions[original])) << i;
        EXPECT_EQ(joints.get<glm::uvec4>(v).x, original) << i;
        EXPECT_EQ(deltas.get<glm::vec3>(v).z, static_cast<float>(original + 1)) << i;
    }
}

TEST(GltfFlatNormalTest, AStripBecomesATriangleList) {
    Phantom::File::GltfFile file;
    Phantom::File::GLTFPrimitive p;
    p.positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 } };
    p.mode = Phantom::File::GLTFPrimitiveMode::TriangleStrip;
    Phantom::File::GLTFMesh mesh;
    mesh.primitives.push_back(p);
    file.meshes.push_back(mesh);

    const GltfDocument doc = GltfReader::load(file, {});
    const auto& prim = doc.meshes[0].primitives[0];
    const GltfAccessorView normals(doc, prim.normalAccessor), indices(doc, prim.indicesAccessor);
    ASSERT_EQ(indices.count(), 6u);
    ASSERT_EQ(normals.count(), 4u);                          // one plane: nothing to split
    for (size_t i = 0; i < 4; ++i) EXPECT_EQ(normals.get<glm::vec3>(i), glm::vec3(0, 0, 1)) << i;
}
