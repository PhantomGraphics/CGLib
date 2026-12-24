#pragma once
// Bakes the detail of high-resolution surfaces onto the UV layout of a low-resolution one: a tangent-space normal map
// (in the basis of MeshTangents.h, i.e. the one the viewport renders with) and an ambient occlusion map. It can also
// bake where each pixel is in space (the low surface) and the world-space normal there (the high surface), as 16-bit
// maps for texturing by position.
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Phantom::MeshEdit {

struct BakeSettings {
	int size = 1024;          // square image, 16..8192
	bool normal = true;
	bool ambientOcclusion = true;
	float front = 0.f;        // search distance outside the low surface, world units; 0 = 5% of the low bounds diagonal
	float back = 0.f;         // search distance inside it
	int margin = 8;           // pixels grown around every UV island
	int samples = 32;         // occlusion rays per pixel, 1..1024
	float aoDistance = 0.f;   // occluders farther than this do not count; 0 = 25% of the diagonal
	bool position = false;    // RGB = world position / (2 * positionRange) + 0.5
	bool objectNormal = false; // RGB = world normal * 0.5 + 0.5
	float positionRange = 0.f; // 0 = the smallest whole number that holds every low coordinate
};

// One surface as the renderer takes it: 8 floats per vertex (position, normal, uv), a triangle list and the placement
// (row-major 3x4, world = M * (p, 1)).
struct BakeSurface {
	std::span<const float> vertices;
	std::span<const uint32_t> indices;
	std::array<float, 12> toWorld{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
};

// setLow, addHigh (one or more), prepare, then bakeRows until every row is done, then resolve.
// The input arrays are copied. Results do not depend on the thread count or on how the rows are split.
class MeshBaker {
public:
	MeshBaker();
	~MeshBaker();
	MeshBaker(const MeshBaker&) = delete;
	MeshBaker& operator=(const MeshBaker&) = delete;

	bool setLow(const BakeSurface& low, std::string* error);
	bool addHigh(const BakeSurface& high, std::string* error);
	// Validates the settings and the UV layout (inside 0..1, not overlapping) and builds the ray structure.
	bool prepare(const BakeSettings& settings, std::string* error);
	// Rows [first, first + count). Different row ranges may run at the same time.
	bool bakeRows(int first, int count, std::string* error);

	uint64_t coveredPixels() const;
	uint64_t missedPixels() const; // covered pixels whose ray found no high surface (in the rows baked so far)

	// RGBA8, size x size, row 0 = v 0. An unrequested map comes back empty. Fails until every row is baked.
	bool resolve(std::vector<uint8_t>& normalRgba, std::vector<uint8_t>& occlusionRgba, std::string* error) const;
	// The same for the 16-bit maps.
	bool resolve16(std::vector<uint16_t>& positionRgba, std::vector<uint16_t>& objectNormalRgba, std::string* error) const;
	float positionRange() const; // the range used by the position map, after prepare

private:
	struct State;
	std::unique_ptr<State> state_;
};

} // namespace Phantom::MeshEdit
