#include "MeshBake.h"
#include "../../Graphics/Core/MeshTangents.h"
#include "TriangleBvh.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace Phantom::MeshEdit {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kUvSlack = 1e-4f;       // how far outside 0..1 a UV may be
constexpr float kInside = 1e-4f;        // barycentric depth above which a pixel centre is strictly inside a triangle

bool refuse(std::string* error, const std::string& message) {
	if (error) *error = message;
	return false;
}

struct Surface {
	std::vector<glm::vec3> position, normal;   // world space
	std::vector<glm::vec2> uv;
	std::vector<uint32_t> indices;
	// Low surface only: the basis the renderer builds.
	std::vector<glm::vec3> tangent, bitangent, rayNormal;
};

bool load(const BakeSurface& in, Surface& out, std::vector<glm::vec3>* localPosition, std::vector<glm::vec3>* localNormal,
	glm::mat3* normalMatrix, std::string* error) {
	if (in.vertices.empty() || in.vertices.size() % 8 != 0 || in.indices.empty() || in.indices.size() % 3 != 0)
		return refuse(error, "a surface needs vertices and triangles");
	for (float f : in.vertices) if (!std::isfinite(f)) return refuse(error, "a vertex is not finite");
	for (float f : in.toWorld) if (!std::isfinite(f)) return refuse(error, "the transform is not finite");
	const auto& a = in.toWorld;
	const glm::mat4 toWorld(a[0], a[4], a[8], 0.f, a[1], a[5], a[9], 0.f, a[2], a[6], a[10], 0.f, a[3], a[7], a[11], 1.f);
	const glm::mat3 linear(toWorld);
	if (std::fabs(glm::determinant(linear)) < 1e-18f) return refuse(error, "the transform is singular (a zero scale)");
	const glm::mat3 normals = glm::transpose(glm::inverse(linear));
	const size_t count = in.vertices.size() / 8;
	const uint32_t base = static_cast<uint32_t>(out.position.size());
	for (uint32_t i : in.indices) {
		if (i >= count) return refuse(error, "an index is out of range");
		out.indices.push_back(base + i);
	}
	for (size_t i = 0; i < count; ++i) {
		const float* v = in.vertices.data() + i * 8;
		const glm::vec3 p(v[0], v[1], v[2]), n(v[3], v[4], v[5]);
		out.position.push_back(glm::vec3(toWorld * glm::vec4(p, 1.f)));
		const glm::vec3 wn = normals * n;
		out.normal.push_back(glm::dot(wn, wn) > 0.f ? glm::normalize(wn) : glm::vec3(0, 1, 0));
		out.uv.push_back({ v[6], v[7] });
		if (localPosition) localPosition->push_back(p);
		if (localNormal) localNormal->push_back(glm::dot(n, n) > 0.f ? n : glm::vec3(0, 1, 0));
	}
	if (normalMatrix) *normalMatrix = normals;
	return true;
}

// Barycentric coordinates of p in the UV triangle; false for a triangle without UV area.
bool barycentricUv(const glm::vec2& p, const glm::vec2& a, const glm::vec2& b, const glm::vec2& c, glm::vec3& out) {
	const glm::vec2 e1 = b - a, e2 = c - a, d = p - a;
	const float det = e1.x * e2.y - e2.x * e1.y;
	if (std::fabs(det) < 1e-12f) return false;
	const float u = (d.x * e2.y - e2.x * d.y) / det, v = (e1.x * d.y - d.x * e1.y) / det;
	out = { 1.f - u - v, u, v };
	return true;
}

glm::vec3 barycentricPoint(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
	const glm::vec3 e1 = b - a, e2 = c - a, d = p - a;
	const float d11 = glm::dot(e1, e1), d12 = glm::dot(e1, e2), d22 = glm::dot(e2, e2);
	const float det = d11 * d22 - d12 * d12;
	if (!(det > 0.f)) return { 1.f, 0.f, 0.f };
	const float u = (d22 * glm::dot(d, e1) - d12 * glm::dot(d, e2)) / det;
	const float v = (d11 * glm::dot(d, e2) - d12 * glm::dot(d, e1)) / det;
	return { 1.f - u - v, u, v };
}

float radicalInverse(uint32_t i) {
	i = (i << 16) | (i >> 16);
	i = ((i & 0x55555555u) << 1) | ((i & 0xAAAAAAAAu) >> 1);
	i = ((i & 0x33333333u) << 2) | ((i & 0xCCCCCCCCu) >> 2);
	i = ((i & 0x0F0F0F0Fu) << 4) | ((i & 0xF0F0F0F0u) >> 4);
	i = ((i & 0x00FF00FFu) << 8) | ((i & 0xFF00FF00u) >> 8);
	return static_cast<float>(i) * 2.3283064365386963e-10f;
}

// A fixed rotation per pixel, so neighbouring pixels do not share their sampling pattern (no banding, still repeatable).
float pixelRotation(uint32_t x, uint32_t y) {
	uint32_t h = x * 0x8da6b343u ^ y * 0xd8163841u;
	h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
	return static_cast<float>(h) * 2.3283064365386963e-10f;
}

uint8_t unit8(float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.f, 1.f) * 255.f)); }

// Grows the covered pixels outwards so that texture filtering at an island border does not pick up the background.
template <class Channel>
void dilate(std::vector<Channel>& rgba, std::vector<uint8_t> covered, int size, int margin) {
	std::vector<int> frontier;
	for (int step = 0; step < margin; ++step) {
		frontier.clear();
		std::vector<uint8_t> next = covered;
		for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
			const size_t i = static_cast<size_t>(y) * size + x;
			if (covered[i]) continue;
			int sum[3] = { 0, 0, 0 }, n = 0;
			for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
				const int xx = x + dx, yy = y + dy;
				if (xx < 0 || yy < 0 || xx >= size || yy >= size) continue;
				const size_t j = static_cast<size_t>(yy) * size + xx;
				if (!covered[j]) continue;
				for (int k = 0; k < 3; ++k) sum[k] += rgba[j * 4 + k];
				++n;
			}
			if (n == 0) continue;
			for (int k = 0; k < 3; ++k) rgba[i * 4 + k] = static_cast<Channel>((sum[k] + n / 2) / n);
			next[i] = 1;
			frontier.push_back(static_cast<int>(i));
		}
		if (frontier.empty()) break;
		covered = std::move(next);
	}
}

} // namespace

struct MeshBaker::State {
	Surface low, high;
	BakeSettings settings;
	bool hasLow = false, ready = false;

	struct Pixel { uint32_t triangle = UINT32_MAX; glm::vec3 weight{ 0.f }; };
	std::vector<Pixel> pixels;
	std::vector<detail::WorldTriangle> triangles; // high; face = triangle number
	detail::TriBvh bvh;
	std::vector<glm::vec3> normalOut;             // tangent-space normal per pixel
	std::vector<float> occlusionOut;
	std::vector<glm::vec3> positionOut, objectNormalOut;
	std::vector<uint8_t> rowDone, missed;
	uint64_t covered = 0;
	float front = 0.f, back = 0.f, aoDistance = 0.f, epsilon = 0.f;
	std::atomic<uint64_t> missedCount{ 0 };

	void pixel(int x, int y);
};

MeshBaker::MeshBaker() : state_(std::make_unique<State>()) {}
MeshBaker::~MeshBaker() = default;

bool MeshBaker::setLow(const BakeSurface& in, std::string* error) {
	Surface low;
	std::vector<glm::vec3> localPosition, localNormal;
	glm::mat3 normalMatrix(1.f);
	if (!load(in, low, &localPosition, &localNormal, &normalMatrix, error)) return false;

	// The renderer computes tangents from the local data and carries them (and the bitangent) through the normal matrix.
	const auto tangents = Phantom::Graphics::meshTangents(localPosition, localNormal, low.uv, low.indices.data(), static_cast<uint32_t>(low.indices.size()));
	for (size_t i = 0; i < tangents.size(); ++i) {
		const glm::vec3 t = glm::normalize(normalMatrix * glm::vec3(tangents[i]));
		low.tangent.push_back(t);
		low.bitangent.push_back(glm::cross(low.normal[i], t) * tangents[i].w);
	}

	// Rays follow the normal averaged over all vertices at one position: along the split normals of a hard edge they
	// would diverge and leave a gap in the baked surface.
	glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
	for (const auto& p : low.position) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
	const float cell = std::max(glm::length(hi - lo) * 1e-5f, 1e-12f);
	auto key = [cell](const glm::vec3& p) {
		return std::array<long long, 3>{ std::llround(p.x / cell), std::llround(p.y / cell), std::llround(p.z / cell) };
	};
	std::map<std::array<long long, 3>, glm::vec3> sums;
	for (size_t i = 0; i < low.position.size(); ++i) {
		auto [it, added] = sums.try_emplace(key(low.position[i]), low.normal[i]);
		if (!added) it->second += low.normal[i];
	}
	for (size_t i = 0; i < low.position.size(); ++i) {
		const glm::vec3 s = sums.at(key(low.position[i]));
		low.rayNormal.push_back(glm::dot(s, s) > 1e-12f ? glm::normalize(s) : low.normal[i]);
	}

	state_->low = std::move(low);
	state_->hasLow = true;
	state_->ready = false;
	return true;
}

bool MeshBaker::addHigh(const BakeSurface& in, std::string* error) {
	Surface high = state_->high;
	if (!load(in, high, nullptr, nullptr, nullptr, error)) return false;
	state_->high = std::move(high);
	state_->ready = false;
	return true;
}

bool MeshBaker::prepare(const BakeSettings& settings, std::string* error) {
	State& s = *state_;
	s.ready = false;
	if (!s.hasLow) return refuse(error, "there is no low surface");
	if (s.high.indices.empty()) return refuse(error, "there is no high surface");
	if (settings.size < 16 || settings.size > 8192) return refuse(error, "the size must be 16..8192");
	if (!settings.normal && !settings.ambientOcclusion && !settings.position && !settings.objectNormal) return refuse(error, "no map was requested");
	if (settings.margin < 0 || settings.margin > 256) return refuse(error, "the margin must be 0..256");
	if (settings.samples < 1 || settings.samples > 1024) return refuse(error, "the samples must be 1..1024");
	for (float f : { settings.front, settings.back, settings.aoDistance, settings.positionRange })
		if (!std::isfinite(f) || f < 0.f) return refuse(error, "the distances must be finite and not negative");

	const Surface& low = s.low;
	for (const auto& uv : low.uv)
		if (uv.x < -kUvSlack || uv.y < -kUvSlack || uv.x > 1.f + kUvSlack || uv.y > 1.f + kUvSlack)
			return refuse(error, "the low mesh has UVs outside 0..1 (run mesh uv pack)");

	s.settings = settings;
	const int size = settings.size;
	s.pixels.assign(static_cast<size_t>(size) * size, {});
	std::vector<uint8_t> strict(s.pixels.size(), 0);
	s.covered = 0;
	for (size_t t = 0; t + 2 < low.indices.size(); t += 3) {
		const glm::vec2 a = low.uv[low.indices[t]], b = low.uv[low.indices[t + 1]], c = low.uv[low.indices[t + 2]];
		const glm::vec2 lo = glm::min(a, glm::min(b, c)), hi = glm::max(a, glm::max(b, c));
		const int x0 = std::max(0, static_cast<int>(std::floor(lo.x * size - 0.5f))), x1 = std::min(size - 1, static_cast<int>(std::ceil(hi.x * size - 0.5f)));
		const int y0 = std::max(0, static_cast<int>(std::floor(lo.y * size - 0.5f))), y1 = std::min(size - 1, static_cast<int>(std::ceil(hi.y * size - 0.5f)));
		for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) {
			glm::vec3 w;
			if (!barycentricUv({ (x + 0.5f) / size, (y + 0.5f) / size }, a, b, c, w)) continue;
			const float depth = std::min({ w.x, w.y, w.z });
			if (depth < -kInside) continue;
			const size_t i = static_cast<size_t>(y) * size + x;
			if (depth > kInside) {
				if (strict[i]) return refuse(error, "the low mesh has overlapping UVs (run mesh unwrap or mesh uv pack)");
				strict[i] = 1;
			}
			if (s.pixels[i].triangle == UINT32_MAX) {
				++s.covered;
				s.pixels[i] = { static_cast<uint32_t>(t / 3), w };
			} else if (depth > kInside) {
				s.pixels[i] = { static_cast<uint32_t>(t / 3), w };
			}
		}
	}
	if (s.covered == 0) return refuse(error, "the low mesh has no UVs (run mesh unwrap)");

	glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
	for (const auto& p : low.position) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
	const float diagonal = glm::length(hi - lo);
	if (settings.position) {
		const glm::vec3 reach = glm::max(glm::abs(lo), glm::abs(hi));
		const float needed = std::max({ reach.x, reach.y, reach.z });
		if (settings.positionRange > 0.f && needed > settings.positionRange)
			return refuse(error, "the low mesh reaches " + std::to_string(needed) + " from the origin, beyond the position range");
		if (settings.positionRange <= 0.f) s.settings.positionRange = std::max(1.f, std::ceil(needed));
	}
	s.front = settings.front > 0.f ? settings.front : diagonal * 0.05f;
	s.back = settings.back > 0.f ? settings.back : diagonal * 0.05f;
	s.aoDistance = settings.aoDistance > 0.f ? settings.aoDistance : diagonal * 0.25f;
	s.epsilon = std::max(diagonal * 1e-5f, 1e-7f);

	s.triangles.clear();
	s.triangles.reserve(s.high.indices.size() / 3);
	for (size_t t = 0; t + 2 < s.high.indices.size(); t += 3)
		s.triangles.push_back({ s.high.position[s.high.indices[t]], s.high.position[s.high.indices[t + 1]], s.high.position[s.high.indices[t + 2]],
			static_cast<uint32_t>(t / 3) });
	s.bvh.build(s.triangles);

	s.normalOut.assign(s.pixels.size(), glm::vec3(0.f, 0.f, 1.f));
	s.occlusionOut.assign(s.pixels.size(), 1.f);
	s.positionOut.assign(settings.position ? s.pixels.size() : 0, glm::vec3(0.f));
	s.objectNormalOut.assign(settings.objectNormal ? s.pixels.size() : 0, glm::vec3(0.f, 1.f, 0.f));
	s.rowDone.assign(size, 0);
	s.missed.assign(s.pixels.size(), 0);
	s.missedCount = 0;
	s.ready = true;
	return true;
}

void MeshBaker::State::pixel(int x, int y) {
	const size_t i = static_cast<size_t>(y) * settings.size + x;
	const Pixel& px = pixels[i];
	if (px.triangle == UINT32_MAX) return;
	const uint32_t* ix = low.indices.data() + static_cast<size_t>(px.triangle) * 3;
	auto mix = [&](const std::vector<glm::vec3>& v) {
		return v[ix[0]] * px.weight.x + v[ix[1]] * px.weight.y + v[ix[2]] * px.weight.z;
	};
	const glm::vec3 position = mix(low.position);
	if (settings.position) positionOut[i] = position;
	if (settings.objectNormal) objectNormalOut[i] = glm::normalize(mix(low.normal)); // kept where the ray misses
	if (!settings.normal && !settings.ambientOcclusion && !settings.objectNormal) return;
	const glm::vec3 direction = glm::normalize(mix(low.rayNormal));

	float distance = 0.f;
	uint32_t face = 0;
	const glm::vec3 origin = position + direction * front;
	if (!bvh.closest(origin, -direction, 0.f, front + back, distance, face, false)) {
		missed[i] = 1;
		missedCount.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	const glm::vec3 hit = origin - direction * distance;
	const auto& triangle = triangles[face];
	const glm::vec3 w = barycentricPoint(hit, triangle.a, triangle.b, triangle.c);
	const uint32_t* h = high.indices.data() + static_cast<size_t>(face) * 3;
	glm::vec3 normal = glm::normalize(high.normal[h[0]] * w.x + high.normal[h[1]] * w.y + high.normal[h[2]] * w.z);
	if (settings.objectNormal) objectNormalOut[i] = normal;

	if (settings.normal) {
		// The shader does normalize(mat3(T, B, N) * map); solve that for the map.
		const glm::mat3 basis(glm::normalize(mix(low.tangent)), glm::normalize(mix(low.bitangent)), glm::normalize(mix(low.normal)));
		if (std::fabs(glm::determinant(basis)) > 1e-6f) {
			const glm::vec3 local = glm::inverse(basis) * normal;
			if (glm::dot(local, local) > 1e-12f) normalOut[i] = glm::normalize(local);
		}
	}

	if (!settings.ambientOcclusion) return;
	glm::vec3 geometric = glm::cross(triangle.b - triangle.a, triangle.c - triangle.a);
	if (glm::dot(geometric, geometric) > 0.f) geometric = glm::normalize(geometric);
	else geometric = normal;
	if (glm::dot(geometric, normal) < 0.f) geometric = -geometric;
	const glm::vec3 side = std::fabs(normal.y) < .99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
	const glm::vec3 u = glm::normalize(glm::cross(side, normal)), v = glm::cross(normal, u);
	const glm::vec3 start = hit + geometric * epsilon;
	const float rotation = pixelRotation(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
	int blocked = 0;
	for (int k = 0; k < settings.samples; ++k) {
		// Cosine-weighted directions on a Hammersley set.
		const float r2 = (k + 0.5f) / settings.samples;
		float angle = radicalInverse(static_cast<uint32_t>(k)) + rotation;
		angle = (angle - std::floor(angle)) * 2.f * kPi;
		const float r = std::sqrt(r2);
		glm::vec3 d = u * (r * std::cos(angle)) + v * (r * std::sin(angle)) + normal * std::sqrt(std::max(0.f, 1.f - r2));
		// A smooth normal can put a direction under the facet it starts on; mirror it back above.
		const float below = glm::dot(d, geometric);
		if (below < 0.f) d -= geometric * (2.f * below);
		float t = 0.f;
		uint32_t other = 0;
		if (bvh.closest(start, d, 0.f, aoDistance, t, other, true)) ++blocked;
	}
	occlusionOut[i] = 1.f - static_cast<float>(blocked) / settings.samples;
}

bool MeshBaker::bakeRows(int first, int count, std::string* error) {
	State& s = *state_;
	if (!s.ready) return refuse(error, "the bake is not prepared");
	const int size = s.settings.size;
	if (first < 0 || count < 0 || first > size || count > size - first) return refuse(error, "the rows are outside the image");
#ifdef _OPENMP
#pragma omp parallel for schedule(dynamic, 1)
#endif
	for (int y = first; y < first + count; ++y) {
		if (s.rowDone[y]) continue;
		for (int x = 0; x < size; ++x) s.pixel(x, y);
		s.rowDone[y] = 1;
	}
	return true;
}

bool MeshBaker::resolve16(std::vector<uint16_t>& positionRgba, std::vector<uint16_t>& objectNormalRgba, std::string* error) const {
	const State& s = *state_;
	if (!s.ready) return refuse(error, "the bake is not prepared");
	for (uint8_t done : s.rowDone) if (!done) return refuse(error, "the bake is not finished");
	const size_t count = s.pixels.size();
	std::vector<uint8_t> covered(count);
	for (size_t i = 0; i < count; ++i) covered[i] = s.pixels[i].triangle != UINT32_MAX;
	auto pack = [&](const std::vector<glm::vec3>& values, float scale) {
		std::vector<uint16_t> out;
		if (values.empty()) return out;
		out.assign(count * 4, 65535);
		for (size_t i = 0; i < count; ++i)
			for (int k = 0; k < 3; ++k)
				out[i * 4 + k] = static_cast<uint16_t>(std::lround(std::clamp(values[i][k] * scale + 0.5f, 0.f, 1.f) * 65535.f));
		dilate(out, covered, s.settings.size, s.settings.margin);
		return out;
	};
	positionRgba = pack(s.positionOut, s.settings.position ? 0.5f / s.settings.positionRange : 0.f);
	objectNormalRgba = pack(s.objectNormalOut, 0.5f);
	return true;
}

float MeshBaker::positionRange() const { return state_->ready && state_->settings.position ? state_->settings.positionRange : 0.f; }

uint64_t MeshBaker::coveredPixels() const { return state_->ready ? state_->covered : 0; }
uint64_t MeshBaker::missedPixels() const { return state_->missedCount; }

bool MeshBaker::resolve(std::vector<uint8_t>& normalRgba, std::vector<uint8_t>& occlusionRgba, std::string* error) const {
	const State& s = *state_;
	if (!s.ready) return refuse(error, "the bake is not prepared");
	for (uint8_t done : s.rowDone) if (!done) return refuse(error, "the bake is not finished");
	const size_t count = s.pixels.size();
	std::vector<uint8_t> covered(count);
	for (size_t i = 0; i < count; ++i) covered[i] = s.pixels[i].triangle != UINT32_MAX;
	std::vector<uint8_t> normals, occlusion;
	if (s.settings.normal) {
		normals.assign(count * 4, 255);
		for (size_t i = 0; i < count; ++i) {
			for (int k = 0; k < 3; ++k) normals[i * 4 + k] = unit8(s.normalOut[i][k] * 0.5f + 0.5f);
		}
		dilate(normals, covered, s.settings.size, s.settings.margin);
	}
	if (s.settings.ambientOcclusion) {
		occlusion.assign(count * 4, 255);
		for (size_t i = 0; i < count; ++i)
			for (int k = 0; k < 3; ++k) occlusion[i * 4 + k] = unit8(s.occlusionOut[i]);
		dilate(occlusion, covered, s.settings.size, s.settings.margin);
	}
	normalRgba = std::move(normals);
	occlusionRgba = std::move(occlusion);
	return true;
}

} // namespace Phantom::MeshEdit
