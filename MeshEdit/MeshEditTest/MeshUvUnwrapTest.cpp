#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

#include "../Core/MeshEditOperations.h"
#include "../Core/MeshUvUnwrap.h"

using namespace Phantom::MeshEdit;

namespace {

constexpr float kPi = 3.14159265f;

std::vector<uint32_t> faceIds(const EditableMesh& m) { return allElementIds(m, ElementKind::Face); }

EditableCorner corner(uint32_t vertex) { EditableCorner c; c.vertex = vertex; return c; }

void seam(EditableMesh& m, uint32_t a, uint32_t b) {
	m.seams.emplace_back(std::min(a, b), std::max(a, b));
	std::sort(m.seams.begin(), m.seams.end());
}

// A cylinder of radius 0.5 and height 1; vertex ids are the returned ring indices.
struct Cylinder {
	EditableMesh mesh;
	std::vector<uint32_t> bottom, top;
};

Cylinder makeCylinder(int n, bool caps) {
	Cylinder c;
	for (int i = 0; i < n; ++i) {
		const float a = 2.f * kPi * float(i) / float(n);
		c.bottom.push_back(c.mesh.addVertex(0.5f * std::cos(a), -0.5f, -0.5f * std::sin(a)));
		c.top.push_back(c.mesh.addVertex(0.5f * std::cos(a), 0.5f, -0.5f * std::sin(a)));
	}
	for (int i = 0; i < n; ++i) {
		const int j = (i + 1) % n;
		c.mesh.addFace({ corner(c.bottom[i]), corner(c.bottom[j]), corner(c.top[j]), corner(c.top[i]) });
	}
	if (caps) {
		const uint32_t down = c.mesh.addVertex(0.f, -0.5f, 0.f), up = c.mesh.addVertex(0.f, 0.5f, 0.f);
		for (int i = 0; i < n; ++i) {
			const int j = (i + 1) % n;
			c.mesh.addFace({ corner(up), corner(c.top[i]), corner(c.top[j]) });
			c.mesh.addFace({ corner(down), corner(c.bottom[j]), corner(c.bottom[i]) });
		}
	}
	c.mesh.rebuildEdges();
	return c;
}

struct Box2 { float lo[2]{ 1e9f, 1e9f }, hi[2]{ -1e9f, -1e9f }; };

Box2 uvBounds(const EditableMesh& m, const std::vector<uint32_t>& faces) {
	Box2 b;
	for (uint32_t id : faces)
		for (const auto& c : m.findFace(id)->loop)
			for (int k = 0; k < 2; ++k) { b.lo[k] = std::min(b.lo[k], c.uv[k]); b.hi[k] = std::max(b.hi[k], c.uv[k]); }
	return b;
}

// UV area / surface area of the faces.
double density(const EditableMesh& m, const std::vector<uint32_t>& faces) {
	double uv = 0, surface = 0;
	for (uint32_t id : faces) {
		const EditableFace* f = m.findFace(id);
		float n[3];
		surface += 0.5 * newellNormal(m, *f, n);
		double a = 0;
		for (size_t i = 0; i < f->loop.size(); ++i) {
			const float* p = f->loop[i].uv;
			const float* q = f->loop[(i + 1) % f->loop.size()].uv;
			a += double(p[0]) * q[1] - double(q[0]) * p[1];
		}
		uv += 0.5 * std::fabs(a);
	}
	return uv / surface;
}

void expectPacked(const EditableMesh& m) {
	std::vector<std::vector<uint32_t>> islands;
	std::set<uint32_t> done;
	for (uint32_t id : faceIds(m)) {
		if (done.count(id)) continue;
		std::vector<uint32_t> island;
		ASSERT_TRUE(uvIslandFaces(m, { id }, island));
		done.insert(island.begin(), island.end());
		islands.push_back(island);
	}
	for (size_t i = 0; i < islands.size(); ++i) {
		const Box2 a = uvBounds(m, islands[i]);
		for (int k = 0; k < 2; ++k) { EXPECT_GE(a.lo[k], -1e-5f); EXPECT_LE(a.hi[k], 1.f + 1e-5f); }
		EXPECT_NEAR(density(m, islands[0]), density(m, islands[i]), 0.01 * density(m, islands[0]));
		for (size_t j = i + 1; j < islands.size(); ++j) {
			const Box2 b = uvBounds(m, islands[j]);
			const bool apart = a.hi[0] <= b.lo[0] + 1e-5f || b.hi[0] <= a.lo[0] + 1e-5f || a.hi[1] <= b.lo[1] + 1e-5f || b.hi[1] <= a.lo[1] + 1e-5f;
			EXPECT_TRUE(apart) << "islands " << i << " and " << j << " overlap";
		}
	}
}

}

TEST(MeshUvUnwrap, ACylinderSideCutLengthwiseOpensIntoAnUprightRectangle) {
	Cylinder c = makeCylinder(24, false);
	seam(c.mesh, c.bottom[0], c.top[0]);
	EditableMesh out;
	std::string error;
	size_t charts = 0;
	ASSERT_TRUE(unwrapFacesConformal(c.mesh, faceIds(c.mesh), 180.f, 0.02f, out, &error, &charts)) << error;
	EXPECT_EQ(1u, charts);
	UvMetrics m;
	ASSERT_TRUE(measureUv(out, faceIds(out), m));
	EXPECT_EQ(0u, m.flipped);
	EXPECT_LT(m.angleErrorMax, 0.01);
	EXPECT_NEAR(1.0, m.areaStretchMin, 1e-3);
	EXPECT_NEAR(1.0, m.areaStretchMax, 1e-3);
	const Box2 b = uvBounds(out, faceIds(out));
	const float circumference = 24.f * std::sin(kPi / 24.f);      // of the 24-gon of radius 0.5
	EXPECT_NEAR(circumference / 1.f, (b.hi[0] - b.lo[0]) / (b.hi[1] - b.lo[1]), 1e-3f);
	for (const auto& f : out.faces) EXPECT_GT(f.loop[3].uv[1], f.loop[0].uv[1]);   // world up is UV up
	EXPECT_EQ(c.mesh.seams, out.seams);
	EXPECT_NE(c.mesh.revision, out.revision);
}

TEST(MeshUvUnwrap, ACappedCylinderWithRimAndSideSeamsMakesThreeEvenIslands) {
	Cylinder c = makeCylinder(16, true);
	seam(c.mesh, c.bottom[0], c.top[0]);
	for (int i = 0; i < 16; ++i) { seam(c.mesh, c.top[i], c.top[(i + 1) % 16]); seam(c.mesh, c.bottom[i], c.bottom[(i + 1) % 16]); }
	EditableMesh out, again;
	std::string error;
	size_t charts = 0;
	ASSERT_TRUE(unwrapFacesConformal(c.mesh, faceIds(c.mesh), 180.f, 0.02f, out, &error, &charts)) << error;
	EXPECT_EQ(3u, charts);
	UvMetrics m;
	ASSERT_TRUE(measureUv(out, faceIds(out), m));
	EXPECT_EQ(3u, m.charts);
	EXPECT_EQ(0u, m.flipped);
	EXPECT_LT(m.angleErrorMax, 0.01);
	expectPacked(out);
	ASSERT_TRUE(unwrapFacesConformal(c.mesh, faceIds(c.mesh), 180.f, 0.02f, again, &error));
	for (size_t f = 0; f < out.faces.size(); ++f)
		for (size_t i = 0; i < out.faces[f].loop.size(); ++i) {
			EXPECT_EQ(out.faces[f].loop[i].uv[0], again.faces[f].loop[i].uv[0]);
			EXPECT_EQ(out.faces[f].loop[i].uv[1], again.faces[f].loop[i].uv[1]);
		}
}

TEST(MeshUvUnwrap, ACubeCutIntoACrossIsOneUndistortedIsland) {
	EditableMesh box = makeEditableBox(0.5f);
	auto faceToward = [&](int axis, float sign) {
		for (const auto& f : box.faces) {
			float n[3];
			newellNormal(box, f, n);
			if (n[axis] * sign > 0.5f) return f.id;
		}
		return ~0u;
	};
	const uint32_t front = faceToward(2, 1), back = faceToward(2, -1), right = faceToward(0, 1);
	const std::set<std::pair<uint32_t, uint32_t>> joined = {
		std::minmax(front, faceToward(1, 1)), std::minmax(front, faceToward(1, -1)), std::minmax(front, faceToward(0, -1)),
		std::minmax(front, right), std::minmax(right, back) };
	for (const auto& e : box.edges) {
		std::vector<uint32_t> uses;
		for (const auto& f : box.faces) {
			int hits = 0;
			for (const auto& c : f.loop) hits += c.vertex == e.a || c.vertex == e.b;
			if (hits == 2) uses.push_back(f.id);
		}
		ASSERT_EQ(2u, uses.size());
		if (!joined.count(std::minmax(uses[0], uses[1]))) seam(box, e.a, e.b);
	}
	ASSERT_EQ(7u, box.seams.size());
	EditableMesh out;
	std::string error;
	ASSERT_TRUE(unwrapFacesConformal(box, faceIds(box), 180.f, 0.02f, out, &error)) << error;
	UvMetrics m;
	ASSERT_TRUE(measureUv(out, faceIds(out), m));
	EXPECT_EQ(1u, m.charts);
	EXPECT_EQ(0u, m.flipped);
	EXPECT_LT(m.angleErrorMax, 0.01);
	EXPECT_NEAR(1.0, m.areaStretchMax, 1e-3);
}

TEST(MeshUvUnwrap, ClosedAndRingShapedChartsAreRejectedAndTheOutputIsUntouched) {
	EditableMesh out;
	out.revision = 12345;
	std::string error;
	const EditableMesh box = makeEditableBox();
	EXPECT_FALSE(unwrapFacesConformal(box, faceIds(box), 180.f, 0.02f, out, &error));
	EXPECT_NE(std::string::npos, error.find("seams")) << error;
	const Cylinder c = makeCylinder(12, false);
	EXPECT_FALSE(unwrapFacesConformal(c.mesh, faceIds(c.mesh), 180.f, 0.02f, out, &error));
	EXPECT_FALSE(unwrapFacesConformal(box, {}, 180.f, 0.02f, out, &error));
	EXPECT_FALSE(unwrapFacesConformal(box, { 999u }, 180.f, 0.02f, out, &error));
	EXPECT_FALSE(unwrapFacesConformal(box, faceIds(box), 180.f, 0.5f, out, &error));
	EXPECT_EQ(12345u, out.revision);
	EXPECT_TRUE(out.faces.empty());
}

TEST(MeshUvUnwrap, AnAngleLimitSplitsChartsSoACubeNeedsNoSeams) {
	const EditableMesh box = makeEditableBox();
	EditableMesh out;
	std::string error;
	size_t charts = 0;
	ASSERT_TRUE(unwrapFacesConformal(box, faceIds(box), 45.f, 0.02f, out, &error, &charts)) << error;
	EXPECT_EQ(6u, charts);
	expectPacked(out);
}

TEST(MeshUvPack, RepacksIslandsWithOneDensityAndKeepsTheirShapes) {
	const EditableMesh box = makeEditableBox();
	EditableMesh split, scaled, out;
	std::string error;
	ASSERT_TRUE(unwrapFaces(box, faceIds(box), 45.f, 0.02f, split, &error)) << error;
	ASSERT_TRUE(transformFaceUvs(split, { faceIds(split)[0] }, UvTransform::Scale, 3.f, 3.f, scaled, &error)) << error;
	ASSERT_TRUE(transformFaceUvs(scaled, { faceIds(split)[1] }, UvTransform::Rotate, 30.f, 0.f, scaled, &error)) << error;
	size_t islands = 0;
	ASSERT_TRUE(packUvIslands(scaled, 0.02f, true, out, &error, &islands)) << error;
	EXPECT_EQ(6u, islands);
	expectPacked(out);
	UvMetrics m;
	ASSERT_TRUE(measureUv(out, faceIds(out), m));
	EXPECT_LT(m.angleErrorMax, 0.01);
	const Box2 turned = uvBounds(out, { faceIds(out)[1] });
	EXPECT_NEAR(turned.hi[0] - turned.lo[0], turned.hi[1] - turned.lo[1], 1e-4f);
	EXPECT_NEAR(density(out, { faceIds(out)[1] }), double(turned.hi[0] - turned.lo[0]) * (turned.hi[0] - turned.lo[0]), 1e-4);   // square again
}

TEST(MeshUvPack, IslandsWithoutAnAreaAreRefused) {
	EditableMesh box = makeEditableBox();
	for (auto& c : box.faces[0].loop) c.uv[0] = c.uv[1] = 0.f;
	EditableMesh out;
	std::string error;
	EXPECT_FALSE(packUvIslands(box, 0.02f, true, out, &error));
	EXPECT_NE(std::string::npos, error.find("unwrap")) << error;
	EXPECT_TRUE(out.faces.empty());
}

TEST(MeshUvIslands, ASelectionGrowsToItsWholeIsland) {
	Cylinder c = makeCylinder(12, true);
	seam(c.mesh, c.bottom[0], c.top[0]);
	for (int i = 0; i < 12; ++i) { seam(c.mesh, c.top[i], c.top[(i + 1) % 12]); seam(c.mesh, c.bottom[i], c.bottom[(i + 1) % 12]); }
	EditableMesh out;
	std::string error;
	ASSERT_TRUE(unwrapFacesConformal(c.mesh, faceIds(c.mesh), 180.f, 0.02f, out, &error)) << error;
	std::vector<uint32_t> island;
	ASSERT_TRUE(uvIslandFaces(out, { out.faces[3].id }, island, &error)) << error;
	EXPECT_EQ(12u, island.size());                       // the side, not the caps
	EXPECT_FALSE(uvIslandFaces(out, {}, island, &error));
}

// A chart that grows by its running average used to wrap far enough round a curved surface to project faces back to front,
// which made the islands overlap (and `mesh bake` refuse the mesh).
TEST(MeshUvUnwrap, ProjectingACurvedSurfaceNeverFoldsAFaceBackwards) {
	const int around = 160, along = 101;
	EditableMesh m;
	std::vector<uint32_t> v;
	for (int j = 0; j < along; ++j) {
		const float t = kPi * (float(j) + 0.5f) / float(along + 1);
		for (int i = 0; i < around; ++i) {
			const float a = 2.f * kPi * float(i) / float(around);
			v.push_back(m.addVertex(6.f * std::cos(t), 1.6f * std::sin(t) * std::cos(a), 1.2f * std::sin(t) * std::sin(a)));
		}
	}
	const auto at = [&](int i, int j) { return v[size_t(j) * around + size_t(i % around)]; };
	for (int j = 0; j + 1 < along; ++j)
		for (int i = 0; i < around; ++i)
			m.addFace({ corner(at(i, j)), corner(at(i, j + 1)), corner(at(i + 1, j + 1)), corner(at(i + 1, j)) });

	m.rebuildEdges();
	for (float angle : { 40.f, 66.f }) {
		EditableMesh out;
		std::string error;
		size_t charts = 0;
		ASSERT_TRUE(unwrapFaces(m, faceIds(m), angle, 0.01f, out, &error, &charts)) << error;
		int folded = 0;
		for (const auto& f : out.faces) {
			double area = 0;
			for (size_t i = 0; i < f.loop.size(); ++i) {
				const auto& a = f.loop[i].uv;
				const auto& b = f.loop[(i + 1) % f.loop.size()].uv;
				area += double(a[0]) * b[1] - double(b[0]) * a[1];
			}
			if (area < 0) ++folded;
		}
		EXPECT_EQ(folded, 0) << "angle " << angle << ", charts " << charts;
	}
}

// Two sheets over one another, joined at one side: every face looks the same way, yet one projection covers itself.
TEST(MeshUvUnwrap, ASurfacePassingOverItselfIsSplitSoThatItDoesNotOverlap) {
	// A strip that rises along a helix for one and a quarter turns: its end lies over its start.
	const int around = 40;
	EditableMesh m;
	std::vector<uint32_t> inner, outer;
	for (int i = 0; i <= around; ++i) {
		const float a = 2.5f * kPi * float(i) / float(around), y = 0.02f * a;
		inner.push_back(m.addVertex(std::cos(a), y, -std::sin(a)));
		outer.push_back(m.addVertex(2.f * std::cos(a), y, -2.f * std::sin(a)));
	}
	for (int i = 0; i < around; ++i)
		m.addFace({ corner(inner[i]), corner(outer[i]), corner(outer[i + 1]), corner(inner[i + 1]) });
	m.rebuildEdges();
	EditableMesh out;
	std::string error;
	size_t charts = 0;
	ASSERT_TRUE(unwrapFaces(m, faceIds(m), 66.f, 0.01f, out, &error, &charts)) << error;
	EXPECT_EQ(charts, 2u);
}
