#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include "CGLib/MeshEdit/Core/MeshSculpt.h"

using namespace Phantom::MeshEdit;
using Phantom::Math::Vector3df;

TEST(SculptSurface, DrawRefitsRaycast)
{
    const auto mesh = makeEditablePlane(1.f, 4);
    SculptSurface surface(mesh);
    SculptDab dab;
    dab.radius = 0.25f;
    dab.strength = 0.5f;
    std::vector<uint32_t> changed;
    const auto before = surface.raycast({0.f, 2.f, 0.f}, {0.f, -2.f, 0.f});
    ASSERT_TRUE(before);
    EXPECT_NEAR(before->distance, 2.f, 1e-6f);

    ASSERT_TRUE(surface.dab(dab, {}, changed));
    ASSERT_EQ(changed.size(), 1u);
    EXPECT_EQ(surface.positions()[changed.front()], Vector3df(0.f, 0.5f, 0.f));
    EXPECT_GT(glm::length(surface.normals()[changed.front() - 1] - Vector3df(0.f, 1.f, 0.f)), 0.1f);
    const auto after = surface.raycast({0.f, 2.f, 0.f}, {0.f, -2.f, 0.f});
    ASSERT_TRUE(after);
    EXPECT_NEAR(after->distance, 1.5f, 1e-6f);
    EXPECT_FALSE(surface.raycast({0.f, 2.f, 0.f}, {0.f, 1.f, 0.f}));
}

TEST(SculptSurface, GrabUsesStartAndUpdatesGridOnEnd)
{
    SculptSurface surface(makeEditablePlane(1.f, 4));
    SculptDab dab;
    dab.brush = SculptBrush::Grab;
    dab.radius = 0.25f;
    dab.displacement = {0.f, 4.f, 0.f};
    std::vector<uint32_t> changed;

    EXPECT_FALSE(surface.dab(dab, {}, changed));
    surface.beginGrab();
    ASSERT_TRUE(surface.dab(dab, {}, changed));
    ASSERT_EQ(changed.size(), 1u);
    const auto index = changed.front();
    ASSERT_TRUE(surface.dab(dab, {}, changed));
    EXPECT_TRUE(changed.empty());
    dab.displacement.y = 2.f;
    ASSERT_TRUE(surface.dab(dab, {}, changed));
    EXPECT_FLOAT_EQ(surface.positions()[index].y, 2.f);

    dab.displacement.y = 0.f;
    ASSERT_TRUE(surface.dab(dab, {}, changed));
    EXPECT_EQ(surface.positions()[index], Vector3df(0.f));
    dab.displacement.y = 2.f;
    ASSERT_TRUE(surface.dab(dab, {}, changed));
    surface.endGrab();

    dab.brush = SculptBrush::Smooth;
    dab.center = {0.f, 2.f, 0.f};
    ASSERT_TRUE(surface.dab(dab, {}, changed));
    ASSERT_EQ(changed, std::vector<uint32_t>{index});
    EXPECT_EQ(surface.positions()[index], Vector3df(0.f));
}

TEST(SculptSurface, MirrorAndMask)
{
    SculptSurface surface(makeEditablePlane(1.f, 2));
    SculptDab dab;
    dab.brush = SculptBrush::Grab;
    dab.center = {1.f, 0.f, 0.f};
    dab.radius = 0.2f;
    dab.displacement = {0.25f, 0.5f, 0.f};
    dab.mirrorPlane.emplace(Vector3df(1.f, 0.f, 0.f), 0.f);

    std::vector<uint32_t> changed;
    std::vector<float> mask(surface.positions().size(), 0.f);
    const auto positions = surface.positions();
    const auto right = std::find(positions.begin(), positions.end(), Vector3df(1.f, 0.f, 0.f));
    ASSERT_NE(right, positions.end());
    mask[right - positions.begin()] = 1.f;

    surface.beginGrab();
    ASSERT_TRUE(surface.dab(dab, mask, changed));
    ASSERT_EQ(changed.size(), 1u);
    EXPECT_EQ(positions[changed.front()], Vector3df(-1.25f, 0.5f, 0.f));
    EXPECT_EQ(*right, dab.center);
    ASSERT_TRUE(surface.dab(dab, {}, changed));
    ASSERT_EQ(changed.size(), 1u);
    EXPECT_EQ(*right, Vector3df(1.25f, 0.5f, 0.f));

    dab.center = Vector3df(0.f);
    ASSERT_TRUE(surface.dab(dab, {}, changed));
    ASSERT_EQ(changed.size(), 3u);
    EXPECT_EQ(*right, Vector3df(1.f, 0.f, 0.f));
    EXPECT_NE(std::find(positions.begin(), positions.end(), Vector3df(0.f, 0.5f, 0.f)), positions.end());
}

TEST(SculptSurface, WithPositionsPreservesMeshAttributes)
{
    auto source = makeEditablePlane();
    source.vertices[0].id = source.nextVertexId++;
    for (auto& corner : source.faces[0].loop) {
        if (corner.vertex == 0) corner.vertex = source.vertices[0].id;
        corner.hasNormal = true;
        corner.normal[1] = 1.f;
    }
    std::rotate(source.vertices.begin(), source.vertices.begin() + 1, source.vertices.end());
    source.rebuildEdges();
    source.seams.emplace_back(source.edges.front().a, source.edges.front().b);
    source.faces[0].material = 3;
    ASSERT_TRUE(source.validate());

    const SculptSurface surface(source);
    std::vector<Vector3df> positions(surface.positions().begin(), surface.positions().end());
    for (auto& p : positions) p.y = p.x;
    EditableMesh result;
    ASSERT_TRUE(withPositions(source, positions, result));
    EXPECT_NE(result.revision, source.revision);
    EXPECT_EQ(result.nextVertexId, source.nextVertexId);
    EXPECT_EQ(result.nextFaceId, source.nextFaceId);
    EXPECT_EQ(result.nextEdgeId, source.nextEdgeId);
    EXPECT_EQ(result.seams, source.seams);
    ASSERT_EQ(result.edges.size(), source.edges.size());
    for (size_t i = 0; i < result.edges.size(); ++i) {
        EXPECT_EQ(result.edges[i].id, source.edges[i].id);
        EXPECT_EQ(result.edges[i].a, source.edges[i].a);
        EXPECT_EQ(result.edges[i].b, source.edges[i].b);
    }
    for (size_t i = 0; i < result.vertices.size(); ++i)
        EXPECT_EQ(result.vertices[i].id, source.vertices[i].id);
    const auto& face = result.faces[0];
    EXPECT_EQ(face.id, source.faces[0].id);
    EXPECT_EQ(face.material, 3u);
    for (size_t i = 0; i < face.loop.size(); ++i) {
        EXPECT_EQ(face.loop[i].vertex, source.faces[0].loop[i].vertex);
        EXPECT_FLOAT_EQ(face.loop[i].uv[0], source.faces[0].loop[i].uv[0]);
        EXPECT_FLOAT_EQ(face.loop[i].uv[1], source.faces[0].loop[i].uv[1]);
        EXPECT_TRUE(face.loop[i].hasNormal);
        EXPECT_NEAR(face.loop[i].normal[0], -std::sqrt(0.5f), 1e-6f);
        EXPECT_NEAR(face.loop[i].normal[1], std::sqrt(0.5f), 1e-6f);
    }

    const auto revision = result.revision;
    std::fill(positions.begin(), positions.end(), Vector3df(0.f));
    EXPECT_FALSE(withPositions(source, positions, result));
    EXPECT_EQ(result.revision, revision);
}
