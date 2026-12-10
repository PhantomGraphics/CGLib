#include <gtest/gtest.h>
#include "../Core/SurfaceMeshBuilder.h"
#include "../Core/PrimitiveMesh.h"
#include "../../Math/Core/BezierSurface3d.h"
#include <limits>

using namespace Phantom::Math;
using namespace Phantom::Graphics;

TEST(SurfaceMeshBuilderTest, PlaneCountsAttributesAndWinding) {
    BezierSurface3dd s;
    MeshData mesh;
    ASSERT_TRUE(SurfaceMeshBuilder::build(s,{3,2},mesh));
    ASSERT_EQ(mesh.vertices.size(),12u);
    EXPECT_EQ(mesh.indices.size(),36u);
    const auto& v=mesh.vertices.back();
    EXPECT_FLOAT_EQ(v.pos[0],1);
    EXPECT_FLOAT_EQ(v.pos[1],1);
    EXPECT_FLOAT_EQ(v.nrm[2],1);
    EXPECT_FLOAT_EQ(v.uv[0],1);
    EXPECT_FLOAT_EQ(v.normalUV[1],1);
    EXPECT_FLOAT_EQ(v.tangent[0],1);
    EXPECT_FLOAT_EQ(v.tangent[3],1);
    EXPECT_EQ(validate(mesh).inconsistentTriangles,0);
}

TEST(SurfaceMeshBuilderTest, CurvedFloatPatchUsesAnalyticNormals) {
    BezierSurface3df s;
    ASSERT_TRUE(s.setControlPoint(1,1,Vector3df(1.f/3,1.f/3,1)));
    MeshData mesh;
    ASSERT_TRUE(SurfaceMeshBuilder::build(s,{8,8},mesh));
    const auto& v=mesh.vertices[3*9+2];
    const auto n=glm::normalize(glm::cross(s.getDerivativeU(.25f,.375f),s.getDerivativeV(.25f,.375f)));
    for(int k=0;k<3;++k) EXPECT_NEAR(v.nrm[k],n[k],1e-6);
    EXPECT_EQ(validate(mesh).inconsistentTriangles,0);
}

TEST(SurfaceMeshBuilderTest, FailuresPreserveOutput) {
    BezierSurface3dd s;
    MeshData mesh=buildBox();
    const auto indices=mesh.indices;
    EXPECT_FALSE(SurfaceMeshBuilder::build(s,{0,8},mesh));
    EXPECT_FALSE(SurfaceMeshBuilder::build(s,{8,0},mesh));
    EXPECT_FALSE(SurfaceMeshBuilder::build(s,{8,8,80},mesh));
    EXPECT_FALSE(SurfaceMeshBuilder::build(s,{UINT32_MAX,UINT32_MAX},mesh));
    auto points=s.getControlPoints();
    points.fill(Vector3dd(0));
    ASSERT_TRUE(s.setControlPoints(points));
    EXPECT_FALSE(SurfaceMeshBuilder::build(s,{},mesh));
    EXPECT_EQ(mesh.indices,indices);
    EXPECT_EQ(mesh.vertices.size(),24u);
}

namespace {
class InvalidSurface : public IDifferentiableSurface3dd {
public:
    Vector3dd getPosition(double, double) const override { return Vector3dd(std::numeric_limits<double>::infinity()); }
    Vector3dd getDerivativeU(double, double) const override { return Vector3dd(1,0,0); }
    Vector3dd getDerivativeV(double, double) const override { return Vector3dd(0,1,0); }
};
}
TEST(SurfaceMeshBuilderTest, RejectsNonFiniteAndFloatCollapse) {
    MeshData mesh;
    EXPECT_FALSE(SurfaceMeshBuilder::build(InvalidSurface{}, {},mesh));
    BezierSurface3dd s;
    auto points=s.getControlPoints();
    for(auto& p:points) p+=Vector3dd(1e15);
    ASSERT_TRUE(s.setControlPoints(points));
    EXPECT_FALSE(SurfaceMeshBuilder::build(s,{},mesh));
    EXPECT_TRUE(mesh.vertices.empty());
}

TEST(SurfaceMeshBuilderTest, ScaleIndependentNormalsAndFloatRange) {
    BezierSurface3dd s;
    auto points=s.getControlPoints();
    for(auto& p:points) p*=1e-15;
    ASSERT_TRUE(s.setControlPoints(points));
    MeshData mesh;
    ASSERT_TRUE(SurfaceMeshBuilder::build(s,{1,1},mesh));
    EXPECT_FLOAT_EQ(mesh.vertices[0].nrm[2],1);
    points=BezierSurface3dd{}.getControlPoints();
    for(auto& p:points) p=p*1e40+Vector3dd(1e40,0,0);
    ASSERT_TRUE(s.setControlPoints(points));
    EXPECT_FALSE(SurfaceMeshBuilder::build(s,{},mesh));
    EXPECT_EQ(mesh.vertices.size(),4u);
}
