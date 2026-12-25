// Vertex transforms (translate, proportional, rotate, scale) in object space.
#include "MeshEditOperations.h"
#include "MeshEditOperationsInternal.h"
#include "MeshUvUnwrap.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <set>

namespace Phantom::MeshEdit {

using namespace detail;

bool translateVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& delta,
                       EditableMesh& out, std::string* error) {
	if (!finite3(delta)) { fail(error, "the offset is not finite"); return false; }
	return editVertices(in, vertices, out, error, [&](float* p) { for (int k = 0; k < 3; ++k) p[k] += delta[k]; });
}

bool falloffFromName(const std::string& name, Falloff& out) {
	std::string l = name;
	for (auto& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	if (l == "smooth")   { out = Falloff::Smooth;   return true; }
	if (l == "linear")   { out = Falloff::Linear;   return true; }
	if (l == "sharp")    { out = Falloff::Sharp;    return true; }
	if (l == "constant") { out = Falloff::Constant; return true; }
	return false;
}

double falloffWeight(Falloff falloff, double t) {
	switch (falloff) {
		case Falloff::Smooth: return 1.0 - (3.0 * t * t - 2.0 * t * t * t);
		case Falloff::Linear: return 1.0 - t;
		case Falloff::Sharp: return (1.0 - t) * (1.0 - t);
		case Falloff::Constant: return 1.0;
	}
	return 1.0;
}

bool translateVerticesProportional(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& delta,
                                   float radius, Falloff falloff, EditableMesh& out, std::string* error, size_t* affected) {
	if (vertices.empty()) { fail(error, "no vertices selected"); return false; }
	if (!std::isfinite(radius) || radius <= 0.f) { fail(error, "radius must be a positive number"); return false; }
	if (!finite3(delta)) { fail(error, "the offset has a non-finite component"); return false; }
	const std::set<uint32_t> selected(vertices.begin(), vertices.end());
	std::vector<const EditableVertex*> sources;
	for (uint32_t id : selected) {
		const EditableVertex* v = in.findVertex(id);
		if (!v) { fail(error, "vertex " + std::to_string(id) + " does not exist"); return false; }
		sources.push_back(v);
	}
	EditableMesh work = in;
	size_t moved = 0;
	for (auto& v : work.vertices) {
		double w = 1.0;
		if (!selected.count(v.id)) {
			double best = 1e300;
			for (const EditableVertex* s : sources) {
				const double dx = double(v.pos[0]) - s->pos[0], dy = double(v.pos[1]) - s->pos[1], dz = double(v.pos[2]) - s->pos[2];
				best = std::min(best, dx * dx + dy * dy + dz * dz);
			}
			const double t = std::sqrt(best) / radius;
			if (t >= 1.0) continue;
			w = falloffWeight(falloff, t);
			if (w <= 0.0) continue;
			++moved;
		}
		for (int k = 0; k < 3; ++k) v.pos[k] += static_cast<float>(delta[k] * w);
	}
	if (!work.validateGeometry(error)) return false;
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (affected) *affected = moved;
	return true;
}

bool rotateVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& eulerDeg,
                    const std::array<float, 3>& pivot, EditableMesh& out, std::string* error) {
	if (!finite3(eulerDeg) || !finite3(pivot)) { fail(error, "the rotation is not finite"); return false; }
	const Mat3 r = rotationYXZ(eulerDeg);
	return editVertices(in, vertices, out, error, [&](float* p) {
		const double d[3] = { p[0] - double(pivot[0]), p[1] - double(pivot[1]), p[2] - double(pivot[2]) };
		for (int i = 0; i < 3; ++i)
			p[i] = static_cast<float>(pivot[i] + r[i][0] * d[0] + r[i][1] * d[1] + r[i][2] * d[2]);
	});
}

bool scaleVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& factor,
                   const std::array<float, 3>& pivot, EditableMesh& out, std::string* error) {
	if (!finite3(factor) || !finite3(pivot)) { fail(error, "the scale is not finite"); return false; }
	return editVertices(in, vertices, out, error, [&](float* p) {
		for (int k = 0; k < 3; ++k) p[k] = pivot[k] + (p[k] - pivot[k]) * factor[k];
	});
}

bool transformVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<double, 9>& linear,
                       const std::array<float, 3>& pivot, EditableMesh& out, std::string* error) {
	if (!finite3(pivot) || !std::all_of(linear.begin(), linear.end(), [](double x) { return std::isfinite(x); })) {
		fail(error, "the transform is not finite"); return false;
	}
	EditableMesh work;
	if (!editVertices(in, vertices, work, error, [&](float* p) {
		const double d[3] = { p[0] - double(pivot[0]), p[1] - double(pivot[1]), p[2] - double(pivot[2]) };
		for (int i = 0; i < 3; ++i)
			p[i] = static_cast<float>(pivot[i] + linear[i*3] * d[0] + linear[i*3+1] * d[1] + linear[i*3+2] * d[2]);
	})) return false;
	const std::set<uint32_t> selected(vertices.begin(), vertices.end());
	for (auto& face : work.faces)
		if (std::any_of(face.loop.begin(), face.loop.end(), [&](const EditableCorner& c) { return selected.count(c.vertex) != 0; }))
			for (auto& corner : face.loop) corner.hasNormal = false;
	out = std::move(work);
	return true;
}

} // namespace Phantom::MeshEdit
