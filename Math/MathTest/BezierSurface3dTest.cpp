#include <gtest/gtest.h>
#include "../Core/BezierSurface3d.h"
#include <limits>

using namespace Phantom::Math;

TEST(BezierSurface3dTest, UnitPlaneAndCorners) {
    BezierSurface3dd s;
    EXPECT_LT(glm::length(s.getPosition(.2,.7)-Vector3dd(.2,.7,0)), 1e-14);
    EXPECT_LT(glm::length(s.getDerivativeU(0,1)-Vector3dd(1,0,0)), 1e-14);
    EXPECT_LT(glm::length(s.getDerivativeV(1,0)-Vector3dd(0,1,0)), 1e-14);
    ASSERT_TRUE(s.setControlPoint(3,3,Vector3dd(2,3,4)));
    EXPECT_EQ(s.getPosition(1,1), Vector3dd(2,3,4));
    EXPECT_EQ(s.getPosition(0,0), Vector3dd(0));
}

TEST(BezierSurface3dTest, CurvatureAndAnalyticDerivatives) {
    BezierSurface3dd s;
    ASSERT_TRUE(s.setControlPoint(1,1,Vector3dd(1.0/3,1.0/3,2)));
    // Only B_1(.5)*B_1(.5)*2 contributes to Z.
    EXPECT_DOUBLE_EQ(s.getPosition(.5,.5).z, .28125);
    const double u=.27, v=.63, h=1e-6;
    EXPECT_LT(glm::length(s.getDerivativeU(u,v)-(s.getPosition(u+h,v)-s.getPosition(u-h,v))/(2*h)),1e-8);
    EXPECT_LT(glm::length(s.getDerivativeV(u,v)-(s.getPosition(u,v+h)-s.getPosition(u,v-h))/(2*h)),1e-8);
    auto copy=s;
    ASSERT_TRUE(copy.setControlPoint(1,1,Vector3dd(0)));
    EXPECT_DOUBLE_EQ(s.getPosition(.5,.5).z,.28125);
}

TEST(BezierSurface3dTest, InvalidEditsAreAtomic) {
    BezierSurface3df s;
    const auto before=s.getControlPoints();
    EXPECT_FALSE(s.setControlPoint(4,0,Vector3df(0)));
    EXPECT_FALSE(s.getControlPoint(0,4).has_value());
    auto points=before;
    points[0]=Vector3df(9);
    points[15].z=std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(s.setControlPoints(points));
    EXPECT_FALSE(s.setControlPoint(0,0,points[15]));
    EXPECT_EQ(s.getControlPoints(),before);
    EXPECT_NEAR(s.getPosition(.3f,.7f).x,.3f,1e-6f);
}
