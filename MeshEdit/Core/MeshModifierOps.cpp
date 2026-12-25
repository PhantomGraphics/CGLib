// Mirror, array, subdivision and the modifier stack.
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

namespace {

bool mirrorOneAxis(const EditableMesh& in, int a, float merge, EditableMesh& out, std::string* error) {
	EditableMesh work = in;
	std::map<uint32_t, uint32_t> twin;
	std::set<uint32_t> onPlane;
	for (size_t i = 0; i < in.vertices.size(); ++i) {
		const EditableVertex& v = in.vertices[i];
		if (std::fabs(v.pos[a]) <= merge) {
			twin[v.id] = v.id;
			onPlane.insert(v.id);
			work.vertices[i].pos[a] = 0.f;  // snap so the seam is exactly closed
		} else {
			float p[3] = { v.pos[0], v.pos[1], v.pos[2] };
			p[a] = -p[a];
			twin[v.id] = work.addVertex(p[0], p[1], p[2]);
		}
	}
	std::set<uint32_t> caps;  // faces lying entirely in the plane: the half-model's cap, removed so the halves join
	for (const auto& f : in.faces) {
		bool allOnPlane = true;
		for (const auto& c : f.loop) if (!onPlane.count(c.vertex)) { allOnPlane = false; break; }
		if (allOnPlane) { caps.insert(f.id); continue; }
		std::vector<EditableCorner> loop;
		for (size_t k = f.loop.size(); k-- > 0;) {
			EditableCorner c = f.loop[k];
			c.vertex = twin[c.vertex];
			if (c.hasNormal) c.normal[a] = -c.normal[a];
			loop.push_back(c);
		}
		work.addFace(loop, f.material);
	}
	work.faces.erase(std::remove_if(work.faces.begin(), work.faces.end(),
		[&](const EditableFace& f) { return caps.count(f.id) != 0; }), work.faces.end());
	if (work.faces.empty()) { fail(error, "the mirror left no faces (the whole mesh lies in the mirror plane)"); return false; }
	std::set<uint32_t> used;
	for (const auto& f : work.faces) for (const auto& c : f.loop) used.insert(c.vertex);
	work.vertices.erase(std::remove_if(work.vertices.begin(), work.vertices.end(),
		[&](const EditableVertex& v) { return !used.count(v.id); }), work.vertices.end());
	work.rebuildEdges();
	if (!work.validate(error)) return false;
	out = std::move(work);
	return true;
}

} // namespace

bool mirrorMesh(const EditableMesh& in, const std::array<bool, 3>& axes, float mergeDistance, EditableMesh& out, std::string* error) {
	if (!std::isfinite(mergeDistance) || mergeDistance < 0.f) { fail(error, "the mirror merge distance must be a non-negative number"); return false; }
	if (!axes[0] && !axes[1] && !axes[2]) { fail(error, "the mirror modifier needs at least one axis"); return false; }
	EditableMesh current = in;
	for (int a = 0; a < 3; ++a) {
		if (!axes[a]) continue;
		EditableMesh next;
		std::string why;
		if (!mirrorOneAxis(current, a, mergeDistance, next, &why)) {
			fail(error, std::string("mirror ") + "xyz"[a] + ": " + why);
			return false;
		}
		current = std::move(next);
	}
	current.revision = nextEditableRevision();
	out = std::move(current);
	return true;
}

bool arrayMesh(const EditableMesh& in, int count, const std::array<float, 3>& offset, EditableMesh& out, std::string* error) {
	if (count < 1 || in.faces.empty() || in.faces.size() > 1000000u / static_cast<size_t>(count) ||
	    in.vertices.size() > 4000000u / static_cast<size_t>(count)) {
		fail(error, "array requires a positive count, nonempty mesh and at most 1000000 faces"); return false;
	}
	for (float x : offset) if (!std::isfinite(x)) { fail(error, "array offset must be finite"); return false; }
	if (!in.validate(error)) return false;
	EditableMesh result;
	for (int i = 0; i < count; ++i) {
		std::map<uint32_t, uint32_t> ids;
		for (const auto& v : in.vertices) {
			float p[3];
			for (int a = 0; a < 3; ++a) {
				p[a] = v.pos[a] + static_cast<float>(i) * offset[a];
				if (!std::isfinite(p[a])) { fail(error, "array coordinates overflow"); return false; }
			}
			ids.emplace(v.id, result.addVertex(p[0], p[1], p[2]));
		}
		for (const auto& f : in.faces) {
			auto loop = f.loop;
			for (auto& c : loop) c.vertex = ids[c.vertex];
			result.addFace(loop, f.material);
		}
		for (const auto& seam : in.seams) {
			auto a = ids[seam.first], b = ids[seam.second];
			result.seams.emplace_back(std::min(a,b), std::max(a,b));
		}
	}
	result.rebuildEdges();
	std::sort(result.seams.begin(), result.seams.end());
	if (!result.validate(error)) return false;
	result.revision = nextEditableRevision();
	out = std::move(result);
	return true;
}

bool evaluateModifiers(const EditableMesh& in, const std::vector<MeshModifier>& modifiers, EditableMesh& out, std::string* error) {
	EditableMesh current = in;
	bool any = false;
	for (const auto& m : modifiers) {
		if (!m.enabled) continue;
		EditableMesh next;
		switch (m.type) {
		case MeshModifier::Type::Array:
			if (!arrayMesh(current, m.count, m.offset, next, error)) return false;
			break;
		case MeshModifier::Type::Mirror:
			if (!mirrorMesh(current, m.axis, m.mergeDistance, next, error)) return false;
			break;
		case MeshModifier::Type::Subdivision:
			if (!subdivideMesh(current, m.levels, m.smoothShading, next, error)) return false;
			break;
		}
		current = std::move(next);
		any = true;
	}
	if (!any) { current = in; }
	out = std::move(current);
	return true;
}

namespace {

// One Catmull-Clark step. Every n-gon becomes n quads [corner', edge point, face point, previous edge point]; original vertex
// ids survive (moved), new vertices are appended. Corner UVs are averaged inside each face, so seams stay seams.
// `linear` keeps the same topology but moves nothing: new vertices are plain midpoints and face centres.
bool subdivideOnce(const EditableMesh& in, EditableMesh& out, std::string* error, bool linear = false) {
	using Key = std::pair<uint32_t, uint32_t>;
	auto key = [](uint32_t a, uint32_t b) { return Key{ std::min(a, b), std::max(a, b) }; };
	auto pos = [&](uint32_t id) { return in.findVertex(id)->pos; };

	std::vector<std::array<double, 3>> facePoint(in.faces.size());
	std::map<Key, std::vector<size_t>> edgeFaces;
	std::map<uint32_t, std::vector<size_t>> vertexFaces;
	for (size_t fi = 0; fi < in.faces.size(); ++fi) {
		const auto& loop = in.faces[fi].loop;
		std::array<double, 3> sum{ 0, 0, 0 };
		for (size_t i = 0; i < loop.size(); ++i) {
			const float* p = pos(loop[i].vertex);
			for (int k = 0; k < 3; ++k) sum[k] += p[k];
			edgeFaces[key(loop[i].vertex, loop[(i + 1) % loop.size()].vertex)].push_back(fi);
			vertexFaces[loop[i].vertex].push_back(fi);
		}
		for (int k = 0; k < 3; ++k) facePoint[fi][k] = sum[k] / loop.size();
	}

	EditableMesh work;
	work.nextVertexId = in.nextVertexId;
	work.vertices = in.vertices;

	// Edge points: average of both ends and both face points inside the surface, the plain midpoint on a border.
	std::map<Key, uint32_t> edgePoint;
	std::map<Key, std::array<double, 3>> edgeMid;
	for (const auto& kv : edgeFaces) {
		const float* a = pos(kv.first.first);
		const float* b = pos(kv.first.second);
		std::array<double, 3> mid{ (double(a[0]) + b[0]) / 2, (double(a[1]) + b[1]) / 2, (double(a[2]) + b[2]) / 2 };
		edgeMid[kv.first] = mid;
		std::array<double, 3> p = mid;
		if (!linear && kv.second.size() == 2)
			for (int k = 0; k < 3; ++k) p[k] = (double(a[k]) + b[k] + facePoint[kv.second[0]][k] + facePoint[kv.second[1]][k]) / 4;
		edgePoint[kv.first] = work.addVertex(float(p[0]), float(p[1]), float(p[2]));
	}

	// Moved original vertices (interior rule, border crease rule, or unchanged on non-manifold spots).
	std::map<uint32_t, std::set<uint32_t>> neighbours;
	for (const auto& kv : edgeFaces) {
		neighbours[kv.first.first].insert(kv.first.second);
		neighbours[kv.first.second].insert(kv.first.first);
	}
	for (size_t i = 0; !linear && i < in.vertices.size(); ++i) {
		const uint32_t v = in.vertices[i].id;
		const float* p = in.vertices[i].pos;
		const auto& around = neighbours[v];
		std::vector<uint32_t> border;
		bool nonManifold = false;
		for (uint32_t n : around) {
			const size_t count = edgeFaces[key(v, n)].size();
			if (count == 1) border.push_back(n);
			else if (count != 2) nonManifold = true;
		}
		if (nonManifold || around.size() < 2) continue;
		std::array<double, 3> q{ p[0], p[1], p[2] };
		if (border.empty()) {
			const double n = double(around.size());
			std::array<double, 3> F{ 0, 0, 0 }, R{ 0, 0, 0 };
			for (size_t fi : vertexFaces[v]) for (int k = 0; k < 3; ++k) F[k] += facePoint[fi][k] / vertexFaces[v].size();
			for (uint32_t nb : around) for (int k = 0; k < 3; ++k) R[k] += edgeMid[key(v, nb)][k] / around.size();
			for (int k = 0; k < 3; ++k) q[k] = (F[k] + 2 * R[k] + (n - 3) * p[k]) / n;
		} else if (border.size() == 2) {
			const float* a = pos(border[0]);
			const float* b = pos(border[1]);
			for (int k = 0; k < 3; ++k) q[k] = (6.0 * p[k] + a[k] + b[k]) / 8.0;
		} else continue;
		for (int k = 0; k < 3; ++k) work.vertices[i].pos[k] = float(q[k]);
	}

	// Faces: one quad per corner.
	for (size_t fi = 0; fi < in.faces.size(); ++fi) {
		const auto& loop = in.faces[fi].loop;
		const size_t n = loop.size();
		const uint32_t fv = work.addVertex(float(facePoint[fi][0]), float(facePoint[fi][1]), float(facePoint[fi][2]));
		float faceUv[2] = { 0.f, 0.f };
		for (const auto& c : loop) { faceUv[0] += c.uv[0] / n; faceUv[1] += c.uv[1] / n; }
		for (size_t i = 0; i < n; ++i) {
			const EditableCorner& cur = loop[i];
			const EditableCorner& next = loop[(i + 1) % n];
			const EditableCorner& prev = loop[(i + n - 1) % n];
			std::vector<EditableCorner> quad(4);
			quad[0].vertex = cur.vertex;                     quad[0].uv[0] = cur.uv[0];                     quad[0].uv[1] = cur.uv[1];
			quad[1].vertex = edgePoint[key(cur.vertex, next.vertex)];
			quad[1].uv[0] = (cur.uv[0] + next.uv[0]) / 2;    quad[1].uv[1] = (cur.uv[1] + next.uv[1]) / 2;
			quad[2].vertex = fv;                             quad[2].uv[0] = faceUv[0];                     quad[2].uv[1] = faceUv[1];
			quad[3].vertex = edgePoint[key(prev.vertex, cur.vertex)];
			quad[3].uv[0] = (cur.uv[0] + prev.uv[0]) / 2;    quad[3].uv[1] = (cur.uv[1] + prev.uv[1]) / 2;
			work.addFace(quad, in.faces[fi].material);
		}
	}
	work.rebuildEdges();
	if (!work.validate(error)) return false;
	out = std::move(work);
	return true;
}

} // namespace

bool subdivideLinear(const EditableMesh& in, int levels, EditableMesh& out, std::string* error) {
	if (levels < 0 || levels > 4) { fail(error, "cuts must be between 0 and 4"); return false; }
	size_t projected = 0;
	for (const auto& f : in.faces) projected += f.loop.size();
	for (int i = 1; i < levels; ++i) projected *= 4;
	if (levels > 0 && projected > 1000000) { fail(error, "the cut mesh would have more than 1,000,000 faces; use fewer cuts"); return false; }
	EditableMesh current = in;
	for (int i = 0; i < levels; ++i) {
		EditableMesh next;
		if (!subdivideOnce(current, next, error, true)) return false;
		current = std::move(next);
	}
	current.revision = nextEditableRevision();
	out = std::move(current);
	return true;
}

bool subdivideMesh(const EditableMesh& in, int levels, bool smoothShading, EditableMesh& out, std::string* error) {
	if (levels < 1 || levels > 4) { fail(error, "subdivision levels must be between 1 and 4"); return false; }
	if (in.faces.empty()) { fail(error, "there is nothing to subdivide"); return false; }
	const size_t kMaxFaces = 1000000;
	size_t projected = 0;
	for (const auto& f : in.faces) projected += f.loop.size();
	for (int i = 1; i < levels; ++i) projected *= 4;
	if (projected > kMaxFaces) { fail(error, "the subdivided mesh would have more than 1,000,000 faces; use fewer levels"); return false; }
	EditableMesh current = in;
	for (int i = 0; i < levels; ++i) {
		EditableMesh next;
		if (!subdivideOnce(current, next, error)) return false;
		current = std::move(next);
	}
	if (smoothShading) {
		std::vector<uint32_t> all;
		for (const auto& f : current.faces) all.push_back(f.id);
		EditableMesh shaded;
		if (!shadeFaces(current, all, true, 180.f, shaded, error)) return false;
		current = std::move(shaded);
	}
	current.revision = nextEditableRevision();
	out = std::move(current);
	return true;
}

} // namespace Phantom::MeshEdit
