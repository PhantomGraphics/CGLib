#include "gtest/gtest.h"

#define GLM_FORCE_RADIANS
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <utility>

#include "../Core/HumanBody.h"

using namespace Phantom::Animation;

namespace {

HumanParams withShape(int index, float value)
{
    std::array<float, HumanShape::Count> values{};
    values[static_cast<size_t>(index)] = value;
    HumanParams p;
    p.shape = HumanShape::fromArray(values);
    return p;
}

float signedVolume(const HumanBody& b)
{
    double volume = 0.0;
    for (const auto& f : b.faces)
        for (const auto& [i, j, k] : { std::array<uint32_t, 3>{ f[0], f[1], f[2] }, std::array<uint32_t, 3>{ f[0], f[2], f[3] } })
            volume += glm::dot(b.positions[i], glm::cross(b.positions[j], b.positions[k])) / 6.0;
    return static_cast<float>(volume);
}

// Every edge is used once in each direction, so the surface is closed, manifold and consistently wound.
void expectClosed(const HumanBody& b)
{
    std::map<std::pair<uint32_t, uint32_t>, int> directed;
    for (const auto& f : b.faces)
        for (size_t c = 0; c < 4; ++c) ++directed[{ f[c], f[(c + 1) % 4] }];
    for (const auto& [edge, count] : directed) {
        ASSERT_EQ(count, 1);
        ASSERT_TRUE(directed.contains({ edge.second, edge.first }));
    }
    // One connected piece.
    std::vector<uint32_t> parent(b.positions.size());
    for (uint32_t i = 0; i < parent.size(); ++i) parent[i] = i;
    const auto find = [&](uint32_t v) { while (parent[v] != v) v = parent[v] = parent[parent[v]]; return v; };
    for (const auto& f : b.faces)
        for (size_t c = 1; c < 4; ++c) parent[find(f[c])] = find(f[0]);
    std::set<uint32_t> roots;
    for (uint32_t i = 0; i < parent.size(); ++i) roots.insert(find(i));
    EXPECT_EQ(roots.size(), 1u);
}

void expectSound(const HumanBody& b)
{
    ASSERT_TRUE(b.status) << b.status.error;
    ASSERT_EQ(b.weights.size(), b.positions.size());
    for (const glm::vec3& p : b.positions) ASSERT_TRUE(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
    for (const auto& f : b.faces) {
        const glm::vec3 n = glm::cross(b.positions[f[2]] - b.positions[f[0]], b.positions[f[3]] - b.positions[f[1]]);
        ASSERT_GT(glm::length(n), 1.0e-9f);
    }
    for (const VertexInfluence& w : b.weights) {
        float sum = 0.f;
        for (int i = 0; i < 4; ++i) {
            ASSERT_GE(w.weight[i], 0.f);
            if (w.weight[i] > 0.f) ASSERT_NE(b.rig.find(w.boneId[i]), nullptr);
            sum += w.weight[i];
        }
        ASSERT_NEAR(sum, 1.f, 1.0e-4f);
    }
}

} // namespace

TEST(HumanBodyTest, StandardBodyIsOneClosedOutwardSurface)
{
    for (int detail = 1; detail <= 2; ++detail) {
        HumanParams p;
        p.detail = detail;
        const HumanBody b = makeHumanBody(p);
        expectSound(b);
        expectClosed(b);
        EXPECT_GT(signedVolume(b), 0.02f);
        EXPECT_LT(signedVolume(b), 0.15f);
    }
}

TEST(HumanBodyTest, StandsOnTheGroundAtTheRequestedHeight)
{
    HumanParams p;
    p.height = 1.2f;
    const HumanBody b = makeHumanBody(p);
    ASSERT_TRUE(b.status);
    float low = 1e9f, high = -1e9f;
    for (const glm::vec3& v : b.positions) { low = std::min(low, v.y); high = std::max(high, v.y); }
    EXPECT_NEAR(low, 0.f, 1.0e-5f);
    EXPECT_NEAR(high, 1.2f, 1.0e-5f);
}

TEST(HumanBodyTest, IsMirrorSymmetric)
{
    const HumanBody b = makeHumanBody(HumanParams{});
    ASSERT_TRUE(b.status);
    for (const glm::vec3& v : b.positions) {
        float best = 1e9f;
        for (const glm::vec3& o : b.positions) best = std::min(best, glm::length(o - glm::vec3(-v.x, v.y, v.z)));
        ASSERT_LT(best, 1.0e-4f);
    }
}

TEST(HumanBodyTest, EveryExtremeShapeKeepsTheTopologyAndStaysSound)
{
    const HumanBody standard = makeHumanBody(HumanParams{});
    for (int i = 0; i < HumanShape::Count; ++i)
        for (const float value : { -1.f, 1.f }) {
            SCOPED_TRACE(testing::Message() << "shape " << i << " = " << value);
            const HumanBody b = makeHumanBody(withShape(i, value));
            expectSound(b);
            EXPECT_EQ(b.faces, standard.faces);
            ASSERT_EQ(b.positions.size(), standard.positions.size());
            float moved = 0.f;
            for (size_t v = 0; v < b.positions.size(); ++v) moved = std::max(moved, glm::length(b.positions[v] - standard.positions[v]));
            EXPECT_GT(moved, 0.001f) << "the value has no effect";
        }
}

TEST(HumanBodyTest, BonesMatchTheHumanoidNamesAndSidesDoNotLeak)
{
    const HumanBody b = makeHumanBody(HumanParams{});
    ASSERT_TRUE(b.status);
    EXPECT_EQ(b.rig.size(), 16u);
    for (const char* name : { "Root", "Spine", "Neck", "Head", "UpperArm.L", "LowerArm.L", "Hand.L", "UpperLeg.L", "LowerLeg.L", "Foot.L", "UpperArm.R", "Foot.R" })
        EXPECT_NE(b.rig.findByName(name), nullptr) << name;
    EXPECT_GT(b.rig.findByName("Hand.L")->head.x, 0.f);
    EXPECT_LT(b.rig.findByName("Hand.R")->head.x, 0.f);
    for (size_t v = 0; v < b.positions.size(); ++v)
        for (int i = 0; i < 4; ++i) {
            if (b.weights[v].weight[i] <= 0.01f) continue;
            const std::string& name = b.rig.find(b.weights[v].boneId[i])->name;
            if (name.ends_with(".L")) EXPECT_GT(b.positions[v].x, -0.005f) << name;
            if (name.ends_with(".R")) EXPECT_LT(b.positions[v].x, 0.005f) << name;
        }
}

TEST(HumanBodyTest, RejectsValuesOutOfRange)
{
    HumanParams p;
    p.detail = 3;
    EXPECT_FALSE(makeHumanBody(p).status);
    p = {};
    p.height = 0.f;
    EXPECT_FALSE(makeHumanBody(p).status);
    EXPECT_FALSE(makeHumanBody(withShape(0, 1.5f)).status);
}

TEST(HumanBodyTest, UvsLieInTheUnitSquareWithoutOverlap)
{
    for (int detail = 1; detail <= 2; ++detail) {
        HumanParams p;
        p.detail = detail;
        const HumanBody b = makeHumanBody(p);
        ASSERT_EQ(b.cornerUvs.size(), b.faces.size() * 4);
        // Rasterise every face into a grid of cell centres; a centre may be inside one face only.
        constexpr int Grid = 512;
        std::vector<char> used(Grid * Grid, 0);
        int overlaps = 0;
        for (size_t f = 0; f < b.faces.size(); ++f) {
            const glm::vec2* uv = &b.cornerUvs[f * 4];
            float area = 0.f;
            for (size_t c = 0; c < 4; ++c) {
                ASSERT_TRUE(uv[c].x >= 0.f && uv[c].x <= 1.f && uv[c].y >= 0.f && uv[c].y <= 1.f);
                area += uv[c].x * uv[(c + 1) % 4].y - uv[(c + 1) % 4].x * uv[c].y;
            }
            ASSERT_GT(area, 0.f) << "face " << f << " is mirrored or empty";
            glm::vec2 low = uv[0], high = uv[0];
            for (int c = 1; c < 4; ++c) { low = glm::min(low, uv[c]); high = glm::max(high, uv[c]); }
            for (int y = static_cast<int>(low.y * Grid); y <= static_cast<int>(high.y * Grid) && y < Grid; ++y)
                for (int x = static_cast<int>(low.x * Grid); x <= static_cast<int>(high.x * Grid) && x < Grid; ++x) {
                    const glm::vec2 q((static_cast<float>(x) + 0.5f) / Grid, (static_cast<float>(y) + 0.5f) / Grid);
                    bool inside = true;
                    for (size_t c = 0; c < 4; ++c) {
                        const glm::vec2 e = uv[(c + 1) % 4] - uv[c], d = q - uv[c];
                        inside = inside && e.x * d.y - e.y * d.x > 1.0e-7f;
                    }
                    if (!inside) continue;
                    overlaps += used[static_cast<size_t>(y * Grid + x)];
                    used[static_cast<size_t>(y * Grid + x)] = 1;
                }
        }
        EXPECT_EQ(overlaps, 0);
        EXPECT_EQ(makeHumanBody(withShape(0, 1.f)).cornerUvs, makeHumanBody(HumanParams{}).cornerUvs);
    }
}

TEST(HumanBodyTest, LandmarksAreOnTheFace)
{
    const HumanBody b = makeHumanBody(HumanParams{});
    const HumanLandmarks& m = b.landmarks;
    EXPECT_NEAR(m.eyeLeft.x, -m.eyeRight.x, 1.0e-4f);
    EXPECT_NEAR(m.eyeLeft.y, m.eyeRight.y, 1.0e-4f);
    EXPECT_GT(m.eyeLeft.x, 0.f);
    EXPECT_GT(m.crown.y, m.eyeLeft.y);
    EXPECT_GT(m.eyeLeft.y, m.noseTip.y);
    EXPECT_GT(m.noseTip.y, m.mouth.y);
    EXPECT_GT(m.mouth.y, m.chin.y);
    EXPECT_GT(m.eyeHalfWidth, m.eyeHalfHeight);
    EXPECT_GT(m.eyeHalfHeight, 0.002f);
    for (const glm::vec3& point : { m.eyeLeft, m.eyeRight, m.noseTip, m.mouth, m.chin }) {
        float best = 1.0e9f;
        for (const glm::vec3& v : b.positions) best = std::min(best, glm::length(v - point));
        EXPECT_LT(best, 0.01f);
        EXPECT_GT(point.z, 0.05f);
    }
}

TEST(HumanBodyTest, FingerBonesTakeTheHandWeightsOfTheirOwnFinger)
{
    HumanParams p;
    p.fingers = true;
    const HumanBody b = makeHumanBody(p);
    const HumanBody plain = makeHumanBody(HumanParams{});
    expectSound(b);
    EXPECT_EQ(b.rig.size(), 44u);
    EXPECT_EQ(b.faces, plain.faces);
    EXPECT_EQ(b.positions, plain.positions);
    for (const char* name : { "Thumb1.L", "Thumb2.L", "Index1.L", "Middle2.R", "Ring3.L", "Little3.R" })
        EXPECT_NE(b.rig.findByName(name), nullptr) << name;
    EXPECT_EQ(b.rig.findByName("Index2.L")->parent, b.rig.findByName("Index1.L")->id);
    EXPECT_EQ(b.rig.findByName("Index1.L")->parent, b.rig.findByName("Hand.L")->id);
    EXPECT_GT(b.rig.findByName("Index1.L")->head.z, b.rig.findByName("Little1.L")->head.z);

    // Each finger moves vertices of its own, and the tips of two fingers never share a vertex.
    const char* fingers[] = { "Thumb", "Index", "Middle", "Ring", "Little" };
    std::set<size_t> tips;
    for (const char* finger : fingers) {
        const std::string tip = std::string(finger) + (std::string(finger) == "Thumb" ? "2.L" : "3.L");
        const uint32_t id = b.rig.findByName(tip)->id;
        size_t held = 0;
        for (size_t v = 0; v < b.weights.size(); ++v)
            for (int i = 0; i < 4; ++i)
                if (b.weights[v].boneId[i] == id && b.weights[v].weight[i] > 0.4f) {
                    EXPECT_TRUE(tips.insert(v).second) << tip;
                    ++held;
                }
        EXPECT_GT(held, 4u) << tip;
    }
}
