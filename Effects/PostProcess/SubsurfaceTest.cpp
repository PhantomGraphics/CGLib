#include "SubsurfaceScattering.h"
#include <gtest/gtest.h>
#include <cmath>
#include <limits>

using namespace Phantom::Effects::PostProcess;
using Phantom::Math::Vector3df;
namespace {
std::vector<SubsurfacePixel> surface(size_t count) {
    std::vector<SubsurfacePixel> result(count);
    for (auto& pixel : result) { pixel.mask = 1.f; pixel.region = 1; }
    return result;
}
SubsurfaceParams wide() { SubsurfaceParams p; p.radius = Vector3df(0.25f); return p; }
}
TEST(SubsurfaceTest, DiffusesRgbAtDifferentDistancesWithoutBlurringSpecular) {
    auto pixels = surface(17*17);
    pixels[8*17+8].diffuse = Vector3df(1.f);
    pixels[4*17+4].specular = {4,5,6};
    SubsurfaceParams p; p.radius = {0.3f,0.15f,0.f};
    std::vector<Vector3df> output;
    ASSERT_TRUE(scatterSubsurface(output,pixels,17,17,p));
    auto tail = output[8*17+12];
    EXPECT_GT(tail.x,tail.y); EXPECT_GT(tail.y,0.f); EXPECT_EQ(tail.z,0.f);
    EXPECT_EQ(output[8*17+8].z,1.f);
    auto noSpecular = pixels; noSpecular[4*17+4].specular = Vector3df(0.f);
    std::vector<Vector3df> diffuse;
    ASSERT_TRUE(scatterSubsurface(diffuse,noSpecular,17,17,p));
    for (size_t i = 0; i < output.size(); ++i)
        EXPECT_LT(glm::length(output[i]-diffuse[i]-pixels[i].specular),1.e-6f);
}
TEST(SubsurfaceTest, ConstantHdrAndBordersRemainNormalized) {
    auto pixels = surface(13*9);
    for (auto& pixel : pixels) { pixel.diffuse = {3,2,1}; pixel.specular = {.1f,.2f,.3f}; }
    std::vector<Vector3df> output;
    ASSERT_TRUE(scatterSubsurface(output,pixels,13,9,wide()));
    for (const auto& pixel : output) EXPECT_LT(glm::length(pixel-Vector3df(3.1f,2.2f,1.3f)),2.e-6f);
}
TEST(SubsurfaceTest, DepthNormalsMaskAndRegionProtectBoundaries) {
    for (int kind = 0; kind < 4; ++kind) {
        auto pixels = surface(17*9);
        for (size_t y = 0; y < 9; ++y) for (size_t x = 0; x < 17; ++x) {
            auto& pixel = pixels[y*17+x];
            pixel.diffuse = Vector3df(x < 8 ? 1.f : 0.f);
            if (x >= 8) {
                if (kind == 0) pixel.depth = 2.f;
                if (kind == 1) pixel.normal = {0,0,-1};
                if (kind == 2) pixel.mask = 0.f;
                if (kind == 3) pixel.region = 2;
            }
        }
        std::vector<Vector3df> output;
        ASSERT_TRUE(scatterSubsurface(output,pixels,17,9,wide()));
        for (size_t i = 0; i < output.size(); ++i)
            EXPECT_LT(glm::length(output[i]-pixels[i].diffuse),1.e-6f) << kind << " " << i;
    }
}
TEST(SubsurfaceTest, DisabledScatteringPreservesPbrAndMaskIsAppliedOnce) {
    auto pixels = surface(17);
    pixels[8].diffuse = {1,2,3}; pixels[8].specular = {4,5,6};
    auto p = wide();
    std::vector<Vector3df> full, half, output;
    ASSERT_TRUE(scatterSubsurface(full,pixels,17,1,p));
    p.strength = .5f;
    ASSERT_TRUE(scatterSubsurface(half,pixels,17,1,p));
    EXPECT_LT(glm::length(half[8]-glm::mix(pixels[8].diffuse,full[8]-pixels[8].specular,.5f)-pixels[8].specular),1.e-6f);
    for (int kind = 0; kind < 4; ++kind) {
        auto input = pixels; p = wide();
        if (kind == 0) p.strength = 0.f;
        if (kind == 1) p.radius = Vector3df(0.f);
        if (kind == 2) for (auto& pixel : input) pixel.mask = 0.f;
        if (kind == 3) for (auto& pixel : input) pixel.region = 0;
        ASSERT_TRUE(scatterSubsurface(output,input,17,1,p));
        for (size_t i = 0; i < output.size(); ++i) EXPECT_EQ(output[i],input[i].diffuse+input[i].specular);
    }
}
TEST(SubsurfaceTest, ProjectionUsesWorldDistanceDepthAndResolution) {
    auto spread = [](uint32_t width,float depth,bool ortho) {
        auto pixels = surface(width); for (auto& v : pixels) v.depth = depth;
        pixels[width/2].diffuse = Vector3df(1.f);
        auto p = wide(); p.radius = Vector3df(.03f);
        std::vector<Vector3df> output;
        SubsurfaceProjection projection; projection.orthographic = ortho;
        if (!scatterSubsurface(output,pixels,width,1,p,projection)) return -1.f;
        float weight = 0.f, moment = 0.f;
        for (uint32_t x = 0; x < width; ++x) {
            float delta = float(x)-float(width/2);
            weight += output[x].x; moment += delta*delta*output[x].x;
        }
        return std::sqrt(moment/weight);
    };
    float near = spread(129,1.f,false), far = spread(129,2.f,false), twice = spread(257,1.f,false);
    EXPECT_NEAR(near/far,2.f,.03f);
    EXPECT_NEAR(twice/near,257.f/129.f,.03f);
    EXPECT_NEAR(spread(129,1.f,true),spread(129,2.f,true),1.e-6f);
}
TEST(SubsurfaceTest, InvalidInputsPreserveOutputAndLargeRadiiAreBounded) {
    auto pixels = surface(3);
    std::vector<Vector3df> output{{7,8,9}};
    auto p = wide(); p.radius.x = -1;
    EXPECT_FALSE(scatterSubsurface(output,pixels,3,1,p));
    p = wide(); p.strength = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(scatterSubsurface(output,pixels,3,1,p));
    EXPECT_FALSE(scatterSubsurface(output,pixels,2,1));
    pixels[0].depth = 0.f;
    EXPECT_FALSE(scatterSubsurface(output,pixels,3,1));
    EXPECT_EQ(output.size(),1u); EXPECT_EQ(output[0],Vector3df(7,8,9));
    pixels[0].depth = 1.f; p = wide(); p.radius = Vector3df(std::numeric_limits<float>::max());
    EXPECT_TRUE(scatterSubsurface(output,pixels,3,1,p));
}
