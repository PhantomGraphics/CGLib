#include "ObjToGltfConverter.h"
#include "GltfAccessorBuilder.h"
#include "CGLib/File/Core/OBJTriangulation.h"

using namespace Phantom::Gltf;
using namespace Phantom::File;

namespace {

void appendFace(const OBJFile& obj, const OBJFace& face,
                 std::vector<glm::vec3>& positions,
                 std::vector<glm::vec3>& normals,
                 std::vector<glm::vec2>& texCoords)
{
    glm::vec3 fallback(0.f, 1.f, 0.f);
    bool firstTriangle = true;
    forEachOBJTriangle(obj, face, [&](const auto& triangle) {
        if (firstTriangle) {
            firstTriangle = false;
            fallback = objFaceNormal(triangle);
        }
        for (const auto& corner : triangle) {
            positions.push_back(corner.position);
            normals.push_back(corner.normal ? *corner.normal : fallback);
            texCoords.push_back(corner.texCoord);
        }
    });
}

} // namespace

GltfDocument ObjToGltfConverter::convert(const OBJFile& obj)
{
    GltfDocument doc;
    if (obj.positions.empty()) return doc;

    GltfScene scene;

    for (const auto& group : obj.groups) {
        std::vector<glm::vec3> positions;
        std::vector<glm::vec3> normals;
        std::vector<glm::vec2> texCoords;
        for (const auto& face : group.faces)
            appendFace(obj, face, positions, normals, texCoords);
        if (positions.empty()) continue;

        std::vector<uint32_t> indices(positions.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(indices.size()); ++i) indices[i] = i;

        GltfPrimitive prim;
        prim.positionAccessor  = appendAccessor(doc, positions, GltfComponentType::Float, GltfAccessorType::Vec3);
        prim.normalAccessor    = appendAccessor(doc, normals,   GltfComponentType::Float, GltfAccessorType::Vec3);
        prim.texCoord0Accessor = appendAccessor(doc, texCoords, GltfComponentType::Float, GltfAccessorType::Vec2);
        prim.indicesAccessor   = appendAccessor(doc, indices,   GltfComponentType::UnsignedInt, GltfAccessorType::Scalar);

        GltfMesh mesh;
        mesh.name = group.name;
        mesh.primitives.push_back(prim);
        const int meshIndex = static_cast<int>(doc.meshes.size());
        doc.meshes.push_back(std::move(mesh));

        GltfNode node;
        node.name      = group.name;
        node.meshIndex = meshIndex;
        const int nodeIndex = static_cast<int>(doc.nodes.size());
        doc.nodes.push_back(std::move(node));

        scene.nodes.push_back(nodeIndex);
    }

    if (scene.nodes.empty()) return GltfDocument{};

    doc.scenes.push_back(std::move(scene));
    doc.defaultScene = 0;
    return doc;
}
