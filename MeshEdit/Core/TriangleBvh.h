#pragma once
// Internal: ray queries over a triangle soup, shared by picking and surface projection.
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <functional>
#include <vector>

namespace Phantom::MeshEdit::detail {

struct WorldTriangle { glm::vec3 a, b, c; uint32_t face; };

// Moeller-Trumbore, two-sided. Returns the distance along the (normalized) direction, or a negative number for a miss.
inline float rayTriangle(const glm::vec3& o, const glm::vec3& d, const WorldTriangle& t) {
	const glm::vec3 e1 = t.b - t.a, e2 = t.c - t.a;
	const glm::vec3 pv = glm::cross(d, e2);
	const float det = glm::dot(e1, pv);
	if (std::fabs(det) < 1e-12f) return -1.f;
	const float inv = 1.f / det;
	const glm::vec3 tv = o - t.a;
	const float u = glm::dot(tv, pv) * inv;
	if (u < 0.f || u > 1.f) return -1.f;
	const glm::vec3 qv = glm::cross(tv, e1);
	const float v = glm::dot(d, qv) * inv;
	if (v < 0.f || u + v > 1.f) return -1.f;
	return glm::dot(e2, qv) * inv;
}

// Bounding-volume hierarchy over the world triangles (median split on the longest centroid axis). Occlusion tests for
// every vertex of a big mesh would otherwise be O(vertices x triangles).
struct TriBvh {
	struct Node { glm::vec3 lo, hi; int left = -1, right = -1, first = 0, count = 0; };
	const std::vector<WorldTriangle>* tris = nullptr;
	std::vector<int> order;
	std::vector<Node> nodes;
	std::vector<int> parents, leaves;
	std::vector<bool> dirty;

	void build(const std::vector<WorldTriangle>& t, bool refittable = false) {
		tris = &t;
		order.resize(t.size());
		for (size_t i = 0; i < t.size(); ++i) order[i] = static_cast<int>(i);
		nodes.clear();
		if (!t.empty()) { nodes.reserve(t.size() / 2 + 1); buildNode(0, static_cast<int>(t.size())); }
		parents.clear(); leaves.clear(); dirty.clear();
		if (!refittable) return;
		parents.resize(nodes.size(), -1);
		leaves.resize(t.size());
		dirty.resize(nodes.size());
		for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
			const auto& node = nodes[i];
			if (node.left >= 0) {
				parents[node.left] = parents[node.right] = i;
			} else {
				for (int j = node.first; j < node.first + node.count; ++j)
					leaves[order[j]] = i;
			}
		}
	}
	int buildNode(int first, int count) {
		const int index = static_cast<int>(nodes.size());
		nodes.emplace_back();
		glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
		glm::vec3 clo = lo, chi = hi;
		for (int i = first; i < first + count; ++i) {
			const WorldTriangle& t = (*tris)[order[i]];
			const glm::vec3 mn = glm::min(t.a, glm::min(t.b, t.c)), mx = glm::max(t.a, glm::max(t.b, t.c));
			lo = glm::min(lo, mn); hi = glm::max(hi, mx);
			const glm::vec3 c = (t.a + t.b + t.c) / 3.f;
			clo = glm::min(clo, c); chi = glm::max(chi, c);
		}
		nodes[index].lo = lo; nodes[index].hi = hi;
		if (count <= 4) { nodes[index].first = first; nodes[index].count = count; return index; }
		const glm::vec3 ext = chi - clo;
		const int axis = ext.x >= ext.y && ext.x >= ext.z ? 0 : (ext.y >= ext.z ? 1 : 2);
		const int mid = first + count / 2;
		std::nth_element(order.begin() + first, order.begin() + mid, order.begin() + first + count, [&](int l, int r) {
			const WorldTriangle& a = (*tris)[l]; const WorldTriangle& b = (*tris)[r];
			return (a.a[axis] + a.b[axis] + a.c[axis]) < (b.a[axis] + b.b[axis] + b.c[axis]); });
		const int l = buildNode(first, mid - first);
		const int r = buildNode(mid, first + count - mid);
		nodes[index].left = l; nodes[index].right = r;
		return index;
	}
	// Triangle indices and order are unchanged; only the specified triangles moved.
	void refit(std::span<const uint32_t> changed) {
		if (leaves.empty()) return;
		std::vector<int> pending;
		for (const uint32_t triangle : changed) {
			for (int i = leaves[triangle]; i >= 0 && !dirty[i]; i = parents[i]) {
				dirty[i] = true;
				pending.push_back(i);
			}
		}
		// Build allocated parents before their children.
		std::sort(pending.begin(), pending.end(), std::greater<int>());
		for (int i : pending) {
			auto& node = nodes[i];
			dirty[i] = false;
			if (node.left >= 0) {
				node.lo = glm::min(nodes[node.left].lo, nodes[node.right].lo);
				node.hi = glm::max(nodes[node.left].hi, nodes[node.right].hi);
			} else {
				node.lo = glm::vec3(std::numeric_limits<float>::max());
				node.hi = -node.lo;
				for (int j = node.first; j < node.first + node.count; ++j) {
					const auto& t = (*tris)[order[j]];
					node.lo = glm::min(node.lo, glm::min(t.a, glm::min(t.b, t.c)));
					node.hi = glm::max(node.hi, glm::max(t.a, glm::max(t.b, t.c)));
				}
			}
		}
	}
	static bool boxHit(const Node& n, const glm::vec3& o, const glm::vec3& invDir, float tmax) {
		float t0 = 0.f, t1 = tmax;
		for (int k = 0; k < 3; ++k) {
			float a = (n.lo[k] - o[k]) * invDir[k], b = (n.hi[k] - o[k]) * invDir[k];
			if (a > b) std::swap(a, b);
			// Slightly inflated so rays grazing a flat (zero-thickness) box are not lost to rounding.
			t0 = std::max(t0, a - 1e-5f); t1 = std::min(t1, b + 1e-5f);
			if (t0 > t1) return false;
		}
		return true;
	}
	// Nearest hit with t in (tmin, tmax); returns the face id or false.
	bool closest(const glm::vec3& o, const glm::vec3& d, float tmin, float tmax, float& bestT, uint32_t& face, bool anyHit,
	             uint32_t* triangle = nullptr) const {
		if (nodes.empty()) return false;
		const glm::vec3 inv(1.f / (std::fabs(d.x) < 1e-20f ? 1e-20f : d.x), 1.f / (std::fabs(d.y) < 1e-20f ? 1e-20f : d.y), 1.f / (std::fabs(d.z) < 1e-20f ? 1e-20f : d.z));
		bestT = tmax;
		bool found = false;
		int stack[96]; int sp = 0; stack[sp++] = 0;
		while (sp > 0) {
			const Node& n = nodes[stack[--sp]];
			if (!boxHit(n, o, inv, bestT)) continue;
			if (n.left < 0) {
				for (int i = n.first; i < n.first + n.count; ++i) {
					const WorldTriangle& t = (*tris)[order[i]];
					const float h = rayTriangle(o, d, t);
					if (h > tmin && h < bestT) {
						bestT = h;
						face = t.face;
						if (triangle) *triangle = order[i];
						found = true;
						if (anyHit) return true;
					}
				}
			} else if (sp < 94) { stack[sp++] = n.left; stack[sp++] = n.right; }
		}
		return found;
	}
};

} // namespace Phantom::MeshEdit::detail
