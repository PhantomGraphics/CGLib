#include "gtest/gtest.h"
#include "CGLib/Volume/Core/SdfModel.h"

#include <cmath>
#include <map>
#include <utility>

using namespace Phantom;
using namespace Phantom::Volume;

namespace {

SdfModel apply(const SdfModel& model, const SdfEdit& edit, SdfEditResult* out = nullptr)
{
    SdfModel next;
    SdfEditResult result;
    std::string error;
    EXPECT_TRUE(editSdf(model, edit, next, result, error)) << error;
    if (out) *out = result;
    return next;
}

SdfEdit addEllipsoid(std::array<float, 3> center, std::array<float, 3> radii, SdfOp op = SdfOp::Add)
{
    SdfEdit e;
    e.part.center = center;
    e.part.radii = radii;
    e.part.op = op;
    return e;
}

SdfEdit addTube(std::initializer_list<SdfSection> sections)
{
    SdfEdit e;
    e.part.kind = SdfKind::Tube;
    e.part.sections = sections;
    return e;
}

SdfSection round_(float x, float y, float z, float r) { return { 0, { x, y, z }, r, r, r }; }

float distance(const SdfModel& m, std::array<float, 3> p)
{
    float d = 0.f;
    std::string error;
    EXPECT_TRUE(sampleSdf(m, p.data(), 1, &d, error)) << error;
    return d;
}

// Every edge of a closed, consistently wound mesh is used once in each direction.
bool closedManifold(const Graphics::MeshData& mesh)
{
    std::map<std::pair<uint32_t, uint32_t>, int> edges;
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
        for (int e = 0; e < 3; ++e) ++edges[{ mesh.indices[t + e], mesh.indices[t + (e + 1) % 3] }];
    for (const auto& [edge, count] : edges) {
        const auto back = edges.find({ edge.second, edge.first });
        if (count != 1 || back == edges.end() || back->second != 1) return false;
    }
    return !edges.empty();
}

float signedVolume(const Graphics::MeshData& mesh)
{
    float volume = 0.f;
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const float* a = mesh.vertices[mesh.indices[t]].pos;
        const float* b = mesh.vertices[mesh.indices[t + 1]].pos;
        const float* c = mesh.vertices[mesh.indices[t + 2]].pos;
        volume += (a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0])) / 6.f;
    }
    return volume;
}

Graphics::MeshData surface(const SdfModel& m, int resolution = 0)
{
    Graphics::MeshData mesh;
    std::string error;
    EXPECT_TRUE(buildSdfSurface(m, mesh, error, resolution)) << error;
    return mesh;
}

}

TEST(SdfModelTest, EllipsoidDistanceAndSurface)
{
    const SdfModel m = apply({}, addEllipsoid({ 1.f, 0.f, 0.f }, { 1.f, 0.5f, 0.25f }));
    EXPECT_NEAR(distance(m, { 2.f, 0.f, 0.f }), 0.f, 1.0e-5f);
    EXPECT_NEAR(distance(m, { 1.f, 0.5f, 0.f }), 0.f, 1.0e-5f);
    EXPECT_LT(distance(m, { 1.f, 0.f, 0.f }), 0.f);

    const auto mesh = surface(m, 64);
    EXPECT_TRUE(closedManifold(mesh));
    EXPECT_NEAR(signedVolume(mesh), 4.f / 3.f * 3.14159265f * 0.125f, 0.03f);
}

TEST(SdfModelTest, RotationFollowsStudioEulerOrder)
{
    SdfEdit e = addEllipsoid({ 0.f, 0.f, 0.f }, { 2.f, 0.2f, 0.2f });
    e.part.rotation = { 0.f, 0.f, 90.f };
    const SdfModel m = apply({}, e);
    EXPECT_NEAR(distance(m, { 0.f, 2.f, 0.f }), 0.f, 1.0e-4f);
    EXPECT_GT(distance(m, { 2.f, 0.f, 0.f }), 1.f);
}

TEST(SdfModelTest, TubeKeepsItsSectionRadii)
{
    // Along x: top is +y, side is z.
    const SdfModel m = apply({}, addTube({ { 0, { 0.f, 0.f, 0.f }, 0.5f, 0.3f, 0.4f }, { 0, { 2.f, 0.f, 0.f }, 0.5f, 0.3f, 0.4f } }));
    EXPECT_NEAR(distance(m, { 1.f, 0.5f, 0.f }), 0.f, 1.0e-3f);
    EXPECT_NEAR(distance(m, { 1.f, -0.3f, 0.f }), 0.f, 1.0e-3f);
    EXPECT_NEAR(distance(m, { 1.f, 0.f, 0.4f }), 0.f, 1.0e-3f);
    EXPECT_TRUE(closedManifold(surface(m, 64)));
}

TEST(SdfModelTest, BentTubeIsSmooth)
{
    const SdfModel m = apply({}, addTube({ round_(0.f, 0.f, 0.f, 0.2f), round_(1.f, 0.8f, 0.f, 0.2f), round_(2.f, 0.f, 0.f, 0.2f) }));
    EXPECT_NEAR(distance(m, { 1.f, 1.0f, 0.f }), 0.f, 0.02f);
    EXPECT_TRUE(closedManifold(surface(m, 96)));
}

TEST(SdfModelTest, PartsAreAppliedInListOrder)
{
    SdfModel m = apply({}, addEllipsoid({ 0.f, 0.f, 0.f }, { 1.f, 1.f, 1.f }));
    m = apply(m, addEllipsoid({ 0.f, 0.f, 0.f }, { 0.5f, 0.5f, 0.5f }, SdfOp::Subtract));
    SdfEditResult added;
    m = apply(m, addEllipsoid({ 0.f, 0.f, 0.f }, { 0.2f, 0.2f, 0.2f }), &added);
    EXPECT_LT(distance(m, { 0.f, 0.f, 0.f }), 0.f) << "a part added after a cut is not carved";

    SdfEdit move;
    move.op = SdfEditOp::MovePart;
    move.partId = added.partId;
    move.index = 1;
    const SdfModel moved = apply(m, move);
    EXPECT_GT(distance(moved, { 0.f, 0.f, 0.f }), 0.f) << "the cut now comes after it";
}

TEST(SdfModelTest, MirrorIsSymmetric)
{
    SdfEdit e = addEllipsoid({ 0.f, 0.f, 1.f }, { 0.3f, 0.3f, 0.3f });
    e.part.mirror = SdfMirror::Z;
    const SdfModel m = apply({}, e);
    EXPECT_FLOAT_EQ(distance(m, { 0.1f, 0.2f, 1.1f }), distance(m, { 0.1f, 0.2f, -1.1f }));
    EXPECT_LT(distance(m, { 0.f, 0.f, -1.f }), 0.f);
}

TEST(SdfModelTest, EditsReturnNewModelsAndRejectBadInput)
{
    SdfEditResult added;
    const SdfModel one = apply({}, addTube({ round_(0.f, 0.f, 0.f, 0.2f), round_(1.f, 0.f, 0.f, 0.2f) }), &added);
    EXPECT_EQ(added.partId, 1);
    EXPECT_EQ(added.sectionId, 1);

    SdfEdit set;
    set.op = SdfEditOp::SetSection;
    set.partId = 1;
    set.sectionId = 2;
    set.fields = SdfFieldTop;
    set.section.top = 0.4f;
    SdfEditResult result;
    const SdfModel two = apply(one, set, &result);
    EXPECT_TRUE(result.changed);
    EXPECT_EQ(one.parts[0].sections[1].top, 0.2f);
    EXPECT_EQ(two.parts[0].sections[1].top, 0.4f);
    apply(two, set, &result);
    EXPECT_FALSE(result.changed);

    SdfModel untouched;
    std::string error;
    bool notFound = false;
    SdfEdit remove;
    remove.op = SdfEditOp::RemoveSection;
    remove.partId = 1;
    remove.sectionId = 1;
    EXPECT_FALSE(editSdf(one, remove, untouched, result, error, &notFound)) << "a tube keeps two sections";
    EXPECT_FALSE(notFound);
    remove.partId = 9;
    EXPECT_FALSE(editSdf(one, remove, untouched, result, error, &notFound));
    EXPECT_TRUE(notFound);
    EXPECT_TRUE(untouched.parts.empty());

    EXPECT_FALSE(editSdf(one, addEllipsoid({ 0.f, 0.f, 0.f }, { 0.f, 1.f, 1.f }), untouched, result, error));
}

TEST(SdfModelTest, PickReturnsPartAndSection)
{
    SdfModel m = apply({}, addEllipsoid({ 0.f, 0.f, 0.f }, { 1.f, 1.f, 1.f }));
    m = apply(m, addTube({ round_(3.f, 0.f, 0.f, 0.5f), round_(4.f, 0.f, 0.f, 0.5f) }));
    int part = 0, section = 0;
    pickSdf(m, { 0.f, 0.f, 10.f }, { 0.f, 0.f, -1.f }, part, section);
    EXPECT_EQ(part, 1);
    EXPECT_EQ(section, 0);
    pickSdf(m, { 4.f, 0.f, 10.f }, { 0.f, 0.f, -1.f }, part, section);
    EXPECT_EQ(part, 2);
    EXPECT_EQ(section, 2);
    pickSdf(m, { 9.f, 9.f, 10.f }, { 0.f, 0.f, -1.f }, part, section);
    EXPECT_EQ(part, 0);
}

TEST(SdfModelTest, EmptyAndCancelledBuilds)
{
    EXPECT_TRUE(surface({}).indices.empty());
    const SdfModel m = apply({}, addEllipsoid({ 0.f, 0.f, 0.f }, { 1.f, 1.f, 1.f }));
    Graphics::MeshData mesh;
    std::string error;
    EXPECT_FALSE(buildSdfSurface(m, mesh, error, 32, [] { return true; }));
    EXPECT_EQ(error, "cancelled");
    EXPECT_TRUE(mesh.indices.empty());
    EXPECT_FALSE(buildSdfSurface(m, mesh, error, 513));
}

// Sharp creases and thin walls: every triangle keeps the table's orientation, so the surface stays closed.
TEST(SdfModelTest, CreasesAndThinWallsStayManifold)
{
    SdfModel m = apply({}, addTube({ round_(0.f, 0.f, 0.f, 0.4f), round_(2.f, 0.2f, 0.f, 0.3f) }));
    SdfEdit cut = addEllipsoid({ 1.f, -0.35f, 0.f }, { 1.6f, 0.4f, 1.f }, SdfOp::Subtract);
    cut.part.blend = 0.01f;
    m = apply(m, cut);
    m = apply(m, addEllipsoid({ 1.f, 0.21f, 0.f }, { 0.9f, 0.015f, 0.6f }));
    for (const int resolution : { 37, 96, 211 }) {
        const auto mesh = surface(m, resolution);
        EXPECT_TRUE(closedManifold(mesh)) << resolution;
        EXPECT_GT(signedVolume(mesh), 0.f) << resolution;
    }
}
