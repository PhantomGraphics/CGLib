#include <gtest/gtest.h>
#include "CGLib/MeshEdit/Core/MeshEditOperations.h"
#include <cmath>

using namespace Phantom::MeshEdit;

namespace {

const std::array<float, 12> kIdentity = { 1,0,0,0, 0,1,0,0, 0,0,1,0 };

// A thin plate in XY, 1 x 1 x 0.1, centred at z = 3.
EditableMesh plate() {
	EditableMesh out;
	EXPECT_TRUE(transformMeshAffine(makeEditableBox(), { 1,0,0,0, 0,1,0,0, 0,0,0.1f,3 }, out));
	return out;
}

float width(const EditableMesh& m) {
	float lo = 1e9f, hi = -1e9f;
	for (const auto& v : m.vertices) { lo = std::min(lo, v.pos[0]); hi = std::max(hi, v.pos[0]); }
	return hi - lo;
}

// A box scaled to 4 x 4 x 2: its +z face is the plane z = hi.
EditableMesh slab(float& top) {
	EditableMesh out;
	EXPECT_TRUE(transformMeshAffine(makeEditableBox(), { 4,0,0,0, 0,4,0,0, 0,0,2,0 }, out));
	top = -1e9f;
	for (const auto& v : out.vertices) top = std::max(top, v.pos[2]);
	return out;
}

}

TEST(MeshSurfaceProject, KeepsOffsetAndThickness) {
	float top = 0.f;
	const EditableMesh target = slab(top);
	const EditableMesh part = plate();
	EditableMesh out;
	std::string error;
	ASSERT_TRUE(projectOntoSurface(part, target, kIdentity, kIdentity, 5, 0.02f, 0, out, &error)) << error;
	float lo = 1e9f, hi = -1e9f;
	for (const auto& v : out.vertices) { lo = std::min(lo, v.pos[2]); hi = std::max(hi, v.pos[2]); }
	float partLo = 1e9f, partHi = -1e9f;
	for (const auto& v : part.vertices) { partLo = std::min(partLo, v.pos[2]); partHi = std::max(partHi, v.pos[2]); }
	EXPECT_NEAR(lo, top + 0.02f, 1e-4f);
	EXPECT_NEAR(hi - lo, partHi - partLo, 1e-4f);
}

TEST(MeshSurfaceProject, CutsDoNotSmoothTheOutlineAndKeepMaterial) {
	float top = 0.f;
	const EditableMesh target = slab(top);
	EditableMesh part = plate();
	for (auto& f : part.faces) f.material = 3;
	EditableMesh out;
	ASSERT_TRUE(projectOntoSurface(part, target, kIdentity, kIdentity, 5, 0.f, 2, out));
	EXPECT_NEAR(width(out), width(part), 1e-5f);
	EXPECT_EQ(out.faces.size(), part.faces.size() * 16);
	for (const auto& f : out.faces) EXPECT_EQ(f.material, 3u);
}

TEST(MeshSurfaceProject, FollowsTheTargetPlacement) {
	float top = 0.f;
	const EditableMesh target = slab(top);
	EditableMesh near, far;
	ASSERT_TRUE(projectOntoSurface(plate(), target, kIdentity, kIdentity, 5, 0.f, 0, near));
	ASSERT_TRUE(projectOntoSurface(plate(), target, kIdentity, { 1,0,0,0, 0,1,0,0, 0,0,1,0.5f }, 5, 0.f, 0, far));
	EXPECT_NEAR(far.vertices[0].pos[2] - near.vertices[0].pos[2], 0.5f, 1e-4f);
}

TEST(MeshSurfaceProject, AMissRefusesAndLeavesOutputUntouched) {
	float top = 0.f;
	const EditableMesh target = slab(top);
	EditableMesh out;
	std::string error;
	EXPECT_FALSE(projectOntoSurface(plate(), target, { 1,0,0,50, 0,1,0,0, 0,0,1,0 }, kIdentity, 5, 0.f, 0, out, &error));
	EXPECT_NE(error.find("miss the target"), std::string::npos);
	EXPECT_TRUE(out.vertices.empty());
}
