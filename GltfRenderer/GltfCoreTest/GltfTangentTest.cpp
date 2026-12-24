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
