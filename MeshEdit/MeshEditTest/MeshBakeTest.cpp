#include "CGLib/MeshEdit/Core/MeshBake.h"
#include "CGLib/Graphics/Core/MeshTangents.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>

using namespace Phantom::MeshEdit;

namespace {

struct Mesh {
	std::vector<float> vertices;
	std::vector<uint32_t> indices;
	BakeSurface surface() const { return { vertices, indices }; }
	void add(const glm::vec3& p, const glm::vec3& n, const glm::vec2& uv) {
		vertices.insert(vertices.end(), { p.x, p.y, p.z, n.x, n.y, n.z, uv.x, uv.y });
	}
	// Four corners, counter-clockwise seen from the side the normal points to.
	void quad(const glm::vec3 (&p)[4], const glm::vec3& n, const glm::vec2 (&uv)[4]) {
		const uint32_t base = static_cast<uint32_t>(vertices.size() / 8);
		for (int k = 0; k < 4; ++k) add(p[k], n, uv[k]);
		for (uint32_t i : { 0u, 1u, 2u, 0u, 2u, 3u }) indices.push_back(base + i);
	}
};

// A 2x2 plane in XZ facing +Y whose height is slopeX * x + slopeZ * z. UVs cover 0.1..0.9, optionally mirrored in U.
Mesh plane(float slopeX = 0.f, float slopeZ = 0.f, bool mirrorU = false) {
	const float x[4] = { -1, -1, 1, 1 }, z[4] = { -1, 1, 1, -1 };
	glm::vec3 p[4];
	glm::vec2 uv[4];
	for (int k = 0; k < 4; ++k) {
		p[k] = { x[k], slopeX * x[k] + slopeZ * z[k], z[k] };
		const float u = (x[k] + 1) * 0.4f + 0.1f;
		uv[k] = { mirrorU ? 1.f - u : u, (z[k] + 1) * 0.4f + 0.1f };
	}
	Mesh m;
	m.quad(p, glm::normalize(glm::vec3(-slopeX, 1, -slopeZ)), uv);
	return m;
}

struct Baked {
	std::vector<uint8_t> normal, occlusion;
	uint64_t covered = 0, missed = 0;
};

Baked bake(const Mesh& low, const Mesh& high, BakeSettings settings, int rowsPerStep = 1000) {
	MeshBaker baker;
	std::string error;
	Baked out;
	EXPECT_TRUE(baker.setLow(low.surface(), &error)) << error;
	EXPECT_TRUE(baker.addHigh(high.surface(), &error)) << error;
	EXPECT_TRUE(baker.prepare(settings, &error)) << error;
	for (int y = 0; y < settings.size; y += rowsPerStep)
		EXPECT_TRUE(baker.bakeRows(y, std::min(rowsPerStep, settings.size - y), &error)) << error;
	EXPECT_TRUE(baker.resolve(out.normal, out.occlusion, &error)) << error;
	out.covered = baker.coveredPixels();
	out.missed = baker.missedPixels();
	return out;
}

BakeSettings small() {
	BakeSettings s;
	s.size = 32;
	s.samples = 64;
	s.margin = 2;
	return s;
}

// What the viewport shader makes of the map at the image centre.
glm::vec3 decodeCentre(const Mesh& low, const Baked& baked, int size) {
	std::vector<glm::vec3> p, n;
	std::vector<glm::vec2> uv;
	for (size_t i = 0; i < low.vertices.size(); i += 8) {
		const float* v = &low.vertices[i];
		p.push_back({ v[0], v[1], v[2] });
		n.push_back({ v[3], v[4], v[5] });
		uv.push_back({ v[6], v[7] });
	}
	const auto t = Phantom::Graphics::meshTangents(p, n, uv, low.indices.data(), static_cast<uint32_t>(low.indices.size()));
	const glm::vec3 tangent(t[0]), bitangent = glm::cross(n[0], tangent) * t[0].w;
	const size_t i = (static_cast<size_t>(size / 2) * size + size / 2) * 4;
	const glm::vec3 map = glm::vec3(baked.normal[i], baked.normal[i + 1], baked.normal[i + 2]) / 255.f * 2.f - 1.f;
	return glm::normalize(glm::mat3(tangent, bitangent, n[0]) * map);
}

float degreesBetween(const glm::vec3& a, const glm::vec3& b) {
	return glm::degrees(std::acos(std::clamp(glm::dot(a, b), -1.f, 1.f)));
}

} // namespace

TEST(MeshBakerTest, SameSurfaceGivesAFlatMapAndNoOcclusion) {
	const Baked baked = bake(plane(), plane(), small());
	EXPECT_EQ(baked.missed, 0u);
	EXPECT_GT(baked.covered, 600u);
	const size_t centre = (16 * 32 + 16) * 4;
	EXPECT_NEAR(baked.normal[centre], 128, 1);
	EXPECT_NEAR(baked.normal[centre + 1], 128, 1);
	EXPECT_EQ(baked.normal[centre + 2], 255);
	EXPECT_EQ(baked.occlusion[centre], 255);
}

TEST(MeshBakerTest, TiltedSurfaceDecodesToItsNormal) {
	BakeSettings settings = small();
	settings.front = settings.back = 1.f;
	for (bool mirrored : { false, true }) {
		const Mesh low = plane(0, 0, mirrored);
		const Baked baked = bake(low, plane(0.3f, -0.5f), settings);
		EXPECT_EQ(baked.missed, 0u);
		EXPECT_LT(degreesBetween(decodeCentre(low, baked, 32), glm::normalize(glm::vec3(-0.3f, 1, 0.5f))), 2.f) << mirrored;
	}
}

TEST(MeshBakerTest, AWallDarkensTheFloorNextToIt) {
	Mesh high = plane();
	const glm::vec3 wall[4] = { { 1.001f, 0, -1 }, { 1.001f, 0, 1 }, { 1.001f, 2, 1 }, { 1.001f, 2, -1 } };
	const glm::vec2 uv[4] = { { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 } };
	high.quad(wall, { -1, 0, 0 }, uv);
	BakeSettings settings = small();
	settings.aoDistance = 3.f;
	const Baked baked = bake(plane(), high, settings);
	const auto at = [&](int x) { return static_cast<int>(baked.occlusion[(16 * 32 + x) * 4]); };
	EXPECT_LT(at(28), at(5) - 40);
}

TEST(MeshBakerTest, RowSplitDoesNotChangeTheResult) {
	Mesh high = plane(0.1f, 0.2f);
	BakeSettings settings = small();
	settings.front = settings.back = 1.f;
	const Baked whole = bake(plane(), high, settings), split = bake(plane(), high, settings, 5);
	EXPECT_EQ(whole.normal, split.normal);
	EXPECT_EQ(whole.occlusion, split.occlusion);
}

TEST(MeshBakerTest, RaysThatFindNothingAreCountedAndFlat) {
	Mesh high = plane();
	for (size_t i = 1; i < high.vertices.size(); i += 8) high.vertices[i] = 100.f;
	const Baked baked = bake(plane(), high, small());
	EXPECT_EQ(baked.missed, baked.covered);
	const size_t centre = (16 * 32 + 16) * 4;
	EXPECT_NEAR(baked.normal[centre], 128, 1);
	EXPECT_EQ(baked.occlusion[centre], 255);
}

TEST(MeshBakerTest, RefusesUnusableInput) {
	std::string error;
	auto prepare = [&](Mesh low) {
		MeshBaker baker;
		EXPECT_TRUE(baker.setLow(low.surface(), &error)) << error;
		EXPECT_TRUE(baker.addHigh(plane().surface(), &error)) << error;
		error.clear();
		return baker.prepare(small(), &error);
	};
	Mesh overlapping = plane();
	const Mesh again = plane();
	overlapping.vertices.insert(overlapping.vertices.end(), again.vertices.begin(), again.vertices.end());
	for (uint32_t i : again.indices) overlapping.indices.push_back(i + 4);
	EXPECT_FALSE(prepare(overlapping));
	EXPECT_NE(error.find("overlapping"), std::string::npos);

	Mesh outside = plane();
	outside.vertices[6] = 1.5f;
	EXPECT_FALSE(prepare(outside));
	EXPECT_NE(error.find("outside"), std::string::npos);

	Mesh none = plane();
	for (size_t i = 0; i < none.vertices.size(); i += 8) none.vertices[i + 6] = none.vertices[i + 7] = 0.f;
	EXPECT_FALSE(prepare(none));
	EXPECT_NE(error.find("no UVs"), std::string::npos);

	MeshBaker noHigh;
	EXPECT_TRUE(noHigh.setLow(plane().surface(), &error));
	EXPECT_FALSE(noHigh.prepare(small(), &error));
}

// The glTF convention: +Y of a normal map points to the top of the image, that is toward decreasing V.
TEST(MeshTangentsTest, BitangentPointsTowardDecreasingV) {
	// A triangle in the XY plane whose V grows toward -Y (image upright when seen from +Z), then its mirror image.
	const std::vector<glm::vec3> p{ {0, 0, 0}, {1, 0, 0}, {0, 1, 0} }, n(3, glm::vec3(0, 0, 1));
	const std::vector<uint32_t> indices{ 0, 1, 2 };
	for (const float flip : { 1.f, -1.f }) {
		const std::vector<glm::vec2> uv{ {0, flip}, {1, flip}, {0, 0} };
		const auto t = Phantom::Graphics::meshTangents(p, n, uv, indices.data(), 3);
		const glm::vec3 bitangent = glm::cross(n[0], glm::vec3(t[0])) * t[0].w;
		EXPECT_NEAR(bitangent.y, flip, 1e-5f);
	}
}

TEST(MeshBake, BakesThePositionOfTheLowAndTheNormalOfTheHighSurface) {
	const Mesh low = plane(), high = plane(0.1f, 0.f);
	BakeSettings settings = small();
	settings.normal = settings.ambientOcclusion = false;
	settings.position = settings.objectNormal = true;
	MeshBaker baker;
	std::string error;
	ASSERT_TRUE(baker.setLow(low.surface(), &error)) << error;
	ASSERT_TRUE(baker.addHigh(high.surface(), &error)) << error;
	ASSERT_TRUE(baker.prepare(settings, &error)) << error;
	ASSERT_TRUE(baker.bakeRows(0, settings.size, &error)) << error;
	std::vector<uint16_t> position, normal;
	ASSERT_TRUE(baker.resolve16(position, normal, &error)) << error;
	EXPECT_EQ(baker.positionRange(), 1.f);
	// Pixel (16, 16): u = v = 16.5/32, so x = z = (u - 0.1) / 0.4 - 1.
	const size_t at = (16 * 32 + 16) * 4;
	const float expected = (16.5f / 32 - 0.1f) / 0.4f - 1;
	auto value = [](uint16_t v) { return v / 65535.f * 2 - 1; };
	EXPECT_NEAR(value(position[at]), expected, 1e-3f);
	EXPECT_NEAR(value(position[at + 1]), 0.f, 1e-3f);
	EXPECT_NEAR(value(position[at + 2]), expected, 1e-3f);
	const glm::vec3 tilted = glm::normalize(glm::vec3(-0.1f, 1, 0));
	EXPECT_NEAR(value(normal[at]), tilted.x, 1e-3f);
	EXPECT_NEAR(value(normal[at + 1]), tilted.y, 1e-3f);

	settings.positionRange = 0.5f;
	EXPECT_FALSE(baker.prepare(settings, &error));
	EXPECT_NE(error.find("position range"), std::string::npos) << error;
}
