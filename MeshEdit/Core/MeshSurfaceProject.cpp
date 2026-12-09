#include "MeshEditOperations.h"
#include "TriangleBvh.h"

namespace Phantom::MeshEdit {

namespace {

bool refuse(std::string* error, const std::string& message) {
	if (error) *error = message;
	return false;
}

glm::mat4 toMatrix(const std::array<float, 12>& a) {
	return glm::mat4(a[0], a[4], a[8], 0.f, a[1], a[5], a[9], 0.f, a[2], a[6], a[10], 0.f, a[3], a[7], a[11], 1.f);
}

} // namespace

bool projectOntoSurface(const EditableMesh& part, const EditableMesh& target, const std::array<float, 12>& partToWorld,
                        const std::array<float, 12>& targetToWorld, int axis, float offset, int cuts, EditableMesh& out,
                        std::string* error) {
	if (axis < 0 || axis > 5) return refuse(error, "the projection axis is not one of +x -x +y -y +z -z");
	if (!std::isfinite(offset)) return refuse(error, "the offset is not finite");
	for (const auto* map : { &partToWorld, &targetToWorld })
		for (float f : *map)
			if (!std::isfinite(f)) return refuse(error, "the transform is not finite");
	const glm::mat4 toWorld = toMatrix(partToWorld), targetMap = toMatrix(targetToWorld);
	if (std::fabs(glm::determinant(toWorld)) < 1e-12f || std::fabs(glm::determinant(targetMap)) < 1e-12f)
		return refuse(error, "the transform is singular (a zero scale)");
	if (target.faces.empty()) return refuse(error, "the target has no faces");

	EditableMesh work;
	if (!subdivideLinear(part, cuts, work, error)) return false;
	if (work.vertices.empty()) return refuse(error, "there is nothing to project");

	glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
	std::vector<detail::WorldTriangle> triangles;
	for (const auto& f : target.faces) {
		std::vector<glm::vec3> p;
		for (const auto& c : f.loop) {
			const float* v = target.findVertex(c.vertex)->pos;
			p.push_back(glm::vec3(targetMap * glm::vec4(v[0], v[1], v[2], 1.f)));
			lo = glm::min(lo, p.back()); hi = glm::max(hi, p.back());
		}
		for (size_t k = 1; k + 1 < p.size(); ++k) triangles.push_back({ p[0], p[k], p[k + 1], f.id });
	}
	detail::TriBvh bvh;
	bvh.build(triangles);

	glm::vec3 local(0.f);
	local[axis / 2] = (axis % 2) ? -1.f : 1.f;
	const glm::vec3 dir = glm::normalize(glm::mat3(toWorld) * local);

	std::vector<glm::vec3> points;
	points.reserve(work.vertices.size());
	float front = -std::numeric_limits<float>::max();
	for (const auto& v : work.vertices) {
		points.push_back(glm::vec3(toWorld * glm::vec4(v.pos[0], v.pos[1], v.pos[2], 1.f)));
		lo = glm::min(lo, points.back()); hi = glm::max(hi, points.back());
		front = std::max(front, glm::dot(points.back(), dir));
	}
	const float reach = glm::length(hi - lo) + 1.f;

	const glm::mat4 toLocal = glm::inverse(toWorld);
	size_t misses = 0;
	glm::vec3 missLo(std::numeric_limits<float>::max()), missHi(-std::numeric_limits<float>::max());
	for (size_t i = 0; i < points.size(); ++i) {
		const glm::vec3 origin = points[i] - dir * reach;
		float t = 0.f;
		uint32_t face = 0;
		if (!bvh.closest(origin, dir, 0.f, reach * 3.f, t, face, false)) { ++misses; missLo = glm::min(missLo, points[i]); missHi = glm::max(missHi, points[i]); continue; }
		const float behind = front - glm::dot(points[i], dir);
		const glm::vec3 moved = origin + dir * (t - offset - behind);
		const glm::vec3 back = glm::vec3(toLocal * glm::vec4(moved, 1.f));
		for (int k = 0; k < 3; ++k) work.vertices[i].pos[k] = back[k];
	}
	if (misses > 0) {
		// The ranges tell the caller where to move the part or which axis to try.
		glm::vec3 targetLo(std::numeric_limits<float>::max()), targetHi(-std::numeric_limits<float>::max());
		for (const auto& t : triangles)
			for (const glm::vec3& p : { t.a, t.b, t.c }) { targetLo = glm::min(targetLo, p); targetHi = glm::max(targetHi, p); }
		const auto range = [](const glm::vec3& a, const glm::vec3& b) {
			char text[192];
			std::snprintf(text, sizeof(text), "x %.3g..%.3g, y %.3g..%.3g, z %.3g..%.3g", a.x, b.x, a.y, b.y, a.z, b.z);
			return std::string(text);
		};
		return refuse(error, std::to_string(misses) + " of " + std::to_string(points.size()) + " vertices miss the target (missed: "
			+ range(missLo, missHi) + "; target: " + range(targetLo, targetHi) + "; world coordinates)");
	}

	// Stored normals describe the flat part: smoothed surfaces are recomputed, faceted ones stay faceted.
	std::vector<uint32_t> smooth;
	for (auto& f : work.faces) {
		bool stored = false;
		for (auto& c : f.loop) { stored |= c.hasNormal; c.hasNormal = false; }
		if (stored) smooth.push_back(f.id);
	}
	if (!work.validate(error)) return false;
	if (!smooth.empty()) {
		EditableMesh shaded;
		if (!shadeFaces(work, smooth, true, 30.f, shaded, error)) return false;
		work = std::move(shaded);
	}
	work.revision = nextEditableRevision();
	out = std::move(work);
	return true;
}

} // namespace Phantom::MeshEdit
