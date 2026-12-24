#pragma once
// Tangent basis of a triangle mesh with UVs. The renderers, the glTF reader (for files without TANGENT) and the normal-map
// baker (MeshEdit/Core/MeshBake.h) must use the same one, or a normal map does not decode to the intended surface.
// Header only (no library dependency).
#include <glm/glm.hpp>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Phantom::Graphics {

// Per-vertex tangents from the UVs (accumulated per triangle, Gram-Schmidt against the normal); w is the bitangent sign:
// cross(normal, tangent) * w points along DECREASING V. Texture row 0 is v = 0 (the top of the image), so this is the
// direction of +Y (green) in a glTF normal map.
inline std::vector<glm::vec4> meshTangents(const std::vector<glm::vec3>& p, const std::vector<glm::vec3>& n, const std::vector<glm::vec2>& uv,
	const uint32_t* indices, uint32_t indexCount) {
	std::vector<glm::vec3> tan(p.size(), glm::vec3(0.f)), bit(p.size(), glm::vec3(0.f));
	for (uint32_t t = 0; t + 2 < indexCount; t += 3) {
		uint32_t a = indices[t], b = indices[t + 1], c = indices[t + 2];
		glm::vec3 e1 = p[b] - p[a], e2 = p[c] - p[a];
		glm::vec2 d1 = uv[b] - uv[a], d2 = uv[c] - uv[a];
		float det = d1.x * d2.y - d2.x * d1.y;
		if (std::abs(det) < 1e-12f) continue;
		float r = 1.f / det;
		glm::vec3 t3 = (e1 * d2.y - e2 * d1.y) * r, b3 = (e2 * d1.x - e1 * d2.x) * r;
		for (uint32_t v : {a, b, c}) { tan[v] += t3; bit[v] += b3; }
	}
	std::vector<glm::vec4> out(p.size());
	for (size_t i = 0; i < p.size(); ++i) {
		glm::vec3 nn = glm::dot(n[i], n[i]) > 1e-20f ? glm::normalize(n[i]) : glm::vec3(0, 0, 1);
		glm::vec3 t = tan[i] - nn * glm::dot(nn, tan[i]);
		if (glm::dot(t, t) < 1e-12f) { t = std::abs(nn.y) < .99f ? glm::cross(glm::vec3(0, 1, 0), nn) : glm::vec3(1, 0, 0); }
		t = glm::normalize(t);
		float sign = glm::dot(glm::cross(nn, t), bit[i]) > 0.f ? -1.f : 1.f;
		out[i] = glm::vec4(t, sign);
	}
	return out;
}

} // namespace Phantom::Graphics
