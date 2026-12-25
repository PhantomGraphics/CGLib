// Extrude, inset and bevel.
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

// Shared by extrude (inset = 0) and inset (inset > 0, distance = depth along the normal, may be 0): the region's boundary
// vertices are duplicated, the region moves onto the copies, and one quad wall/ring is created per boundary edge.
bool extrudeRegion(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float distance, float inset, EditableMesh& out,
                   std::string* error, size_t* sideFaces) {
	if (faceIds.empty()) { fail(error, "no faces selected"); return false; }

	std::set<uint32_t> region(faceIds.begin(), faceIds.end());
	for (uint32_t id : region)
		if (!in.findFace(id)) { fail(error, "face " + std::to_string(id) + " does not exist"); return false; }

	// Directed edges of the region; a boundary edge is one whose reverse is not used by another region face.
	std::set<std::pair<uint32_t, uint32_t>> directed;
	for (uint32_t id : region) {
		const auto& loop = in.findFace(id)->loop;
		for (size_t i = 0; i < loop.size(); ++i) directed.insert({ loop[i].vertex, loop[(i + 1) % loop.size()].vertex });
	}
	std::vector<std::pair<uint32_t, uint32_t>> boundary;  // in face order, a -> b as walked by the region face
	std::map<uint32_t, int> boundaryOut;                  // vertex -> number of boundary edges leaving it
	for (uint32_t id : region) {
		const auto& loop = in.findFace(id)->loop;
		for (size_t i = 0; i < loop.size(); ++i) {
			const uint32_t a = loop[i].vertex, b = loop[(i + 1) % loop.size()].vertex;
			if (directed.count({ b, a })) continue;
			boundary.push_back({ a, b });
			++boundaryOut[a];
		}
	}
	if (boundary.empty()) { fail(error, "the selected faces have no boundary (they cover a closed surface), so there is nothing to extrude"); return false; }
	for (const auto& kv : boundaryOut)
		if (kv.second > 1) { fail(error, "the selected region touches itself at vertex " + std::to_string(kv.first) + " (non-manifold), extrude is not supported there"); return false; }

	// Connected through shared edges.
	{
		std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> edgeFaces;
		for (uint32_t id : region) {
			const auto& loop = in.findFace(id)->loop;
			for (size_t i = 0; i < loop.size(); ++i) {
				const uint32_t a = loop[i].vertex, b = loop[(i + 1) % loop.size()].vertex;
				edgeFaces[{ std::min(a, b), std::max(a, b) }].push_back(id);
			}
		}
		std::set<uint32_t> seen{ *region.begin() };
		std::vector<uint32_t> stack{ *region.begin() };
		while (!stack.empty()) {
			const uint32_t id = stack.back(); stack.pop_back();
			const auto& loop = in.findFace(id)->loop;
			for (size_t i = 0; i < loop.size(); ++i) {
				const uint32_t a = loop[i].vertex, b = loop[(i + 1) % loop.size()].vertex;
				for (uint32_t other : edgeFaces[{ std::min(a, b), std::max(a, b) }])
					if (seen.insert(other).second) stack.push_back(other);
			}
		}
		if (seen.size() != region.size()) { fail(error, "the selected faces are not connected; extrude one connected region at a time"); return false; }
	}

	// Common normal: every face must point (almost) the same way.
	double sum[3] = { 0, 0, 0 };
	std::vector<std::array<double, 3>> normals;
	for (uint32_t id : region) {
		const auto& loop = in.findFace(id)->loop;
		std::array<double, 3> n{ 0, 0, 0 };
		for (size_t i = 0; i < loop.size(); ++i) {
			const EditableVertex* p = in.findVertex(loop[i].vertex);
			const EditableVertex* q = in.findVertex(loop[(i + 1) % loop.size()].vertex);
			n[0] += (double(p->pos[1]) - q->pos[1]) * (double(p->pos[2]) + q->pos[2]);
			n[1] += (double(p->pos[2]) - q->pos[2]) * (double(p->pos[0]) + q->pos[0]);
			n[2] += (double(p->pos[0]) - q->pos[0]) * (double(p->pos[1]) + q->pos[1]);
		}
		for (int k = 0; k < 3; ++k) sum[k] += n[k];
		normals.push_back(n);
	}
	const double sumLen = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
	if (!(sumLen > 1e-12)) { fail(error, "the selected faces have no common direction to extrude along"); return false; }
	const double dir[3] = { sum[0] / sumLen, sum[1] / sumLen, sum[2] / sumLen };
	for (const auto& n : normals) {
		const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (!(len > 1e-12) || (n[0] * dir[0] + n[1] * dir[1] + n[2] * dir[2]) / len < 0.9999) {
			fail(error, "the selected faces are not coplanar; extrude a flat region (or one face at a time)");
			return false;
		}
	}
	const float offset[3] = { float(dir[0] * distance), float(dir[1] * distance), float(dir[2] * distance) };

	// Inset: every boundary vertex moves in-plane toward the region's inside so each boundary edge shifts by `inset`
	// (mitered corner: along the bisector of the two inward edge normals, scaled by 1/cos(half angle)).
	std::map<uint32_t, std::array<float, 3>> insetOffset;
	if (inset > 0.f) {
		std::map<uint32_t, uint32_t> nextOf, prevOf;
		for (const auto& e : boundary) { nextOf[e.first] = e.second; prevOf[e.second] = e.first; }
		auto inward = [&](uint32_t a, uint32_t b, double r[3]) {
			const EditableVertex* p = in.findVertex(a);
			const EditableVertex* q = in.findVertex(b);
			const double e[3] = { double(q->pos[0]) - p->pos[0], double(q->pos[1]) - p->pos[1], double(q->pos[2]) - p->pos[2] };
			// The region is on the left of a boundary edge walked counter-clockwise: inward = normal x edge.
			r[0] = dir[1] * e[2] - dir[2] * e[1];
			r[1] = dir[2] * e[0] - dir[0] * e[2];
			r[2] = dir[0] * e[1] - dir[1] * e[0];
			const double len = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
			if (!(len > 1e-12)) return false;
			for (int k = 0; k < 3; ++k) r[k] /= len;
			return true;
		};
		for (const auto& kv : nextOf) {
			const uint32_t v = kv.first;
			auto prev = prevOf.find(v);
			double i1[3], i2[3];
			if (prev == prevOf.end() || !inward(prev->second, v, i1) || !inward(v, kv.second, i2)) {
				fail(error, "the region boundary at vertex " + std::to_string(v) + " is degenerate, inset is not supported there");
				return false;
			}
			double d[3] = { i1[0] + i2[0], i1[1] + i2[1], i1[2] + i2[2] };
			const double len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
			if (!(len > 1e-9)) { fail(error, "the region boundary folds back at vertex " + std::to_string(v) + ", inset is not supported there"); return false; }
			for (int k = 0; k < 3; ++k) d[k] /= len;
			const double cosHalf = d[0] * i1[0] + d[1] * i1[1] + d[2] * i1[2];
			if (cosHalf < 0.2) { fail(error, "the corner at vertex " + std::to_string(v) + " is too sharp to inset"); return false; }
			const double scale = double(inset) / cosHalf;
			insetOffset[v] = { float(d[0] * scale), float(d[1] * scale), float(d[2] * scale) };
		}
	}

	EditableMesh work = in;
	// Boundary vertices are copied; interior vertices of the region are simply moved.
	std::set<uint32_t> boundaryVertices;
	for (const auto& e : boundary) { boundaryVertices.insert(e.first); boundaryVertices.insert(e.second); }
	std::set<uint32_t> regionVertices;
	for (uint32_t id : region)
		for (const auto& c : in.findFace(id)->loop) regionVertices.insert(c.vertex);
	std::map<uint32_t, uint32_t> top;  // original vertex -> vertex the region now uses
	for (uint32_t v : regionVertices) {
		const EditableVertex* source = in.findVertex(v);
		float p[3] = { source->pos[0] + offset[0], source->pos[1] + offset[1], source->pos[2] + offset[2] };
		auto in2 = insetOffset.find(v);
		if (in2 != insetOffset.end()) for (int k = 0; k < 3; ++k) p[k] += in2->second[k];
		if (boundaryVertices.count(v)) {
			top[v] = work.addVertex(p[0], p[1], p[2]);
		} else {
			auto it = std::lower_bound(work.vertices.begin(), work.vertices.end(), v,
			                           [](const EditableVertex& e, uint32_t value) { return e.id < value; });
			for (int k = 0; k < 3; ++k) it->pos[k] = p[k];
			top[v] = v;
		}
	}
	for (auto& face : work.faces)
		if (region.count(face.id))
			for (auto& c : face.loop) c.vertex = top[c.vertex];

	if (inset > 0.f) {
		// A thickness beyond the region's inradius turns faces inside out: reject instead of producing a bow-tie.
		// (A square inset past its centre is a 180-degree rotation with the same normal, so also compare edge directions.)
		for (const auto& e : boundary) {
			const EditableVertex* a = in.findVertex(e.first);
			const EditableVertex* b = in.findVertex(e.second);
			const EditableVertex* na = work.findVertex(top[e.first]);
			const EditableVertex* nb = work.findVertex(top[e.second]);
			double dot = 0;
			for (int k = 0; k < 3; ++k) dot += (double(nb->pos[k]) - na->pos[k]) * (double(b->pos[k]) - a->pos[k]);
			if (dot <= 1e-12) { fail(error, "the inset thickness is too large for this region"); return false; }
		}
		for (uint32_t id : region) {
			const auto& loop = work.findFace(id)->loop;
			double n[3] = { 0, 0, 0 };
			for (size_t i = 0; i < loop.size(); ++i) {
				const EditableVertex* p = work.findVertex(loop[i].vertex);
				const EditableVertex* q = work.findVertex(loop[(i + 1) % loop.size()].vertex);
				n[0] += (double(p->pos[1]) - q->pos[1]) * (double(p->pos[2]) + q->pos[2]);
				n[1] += (double(p->pos[2]) - q->pos[2]) * (double(p->pos[0]) + q->pos[0]);
				n[2] += (double(p->pos[0]) - q->pos[0]) * (double(p->pos[1]) + q->pos[1]);
			}
			if (n[0] * dir[0] + n[1] * dir[1] + n[2] * dir[2] <= 1e-12) {
				fail(error, "the inset thickness is too large for face " + std::to_string(id));
				return false;
			}
		}
	}

	const float height = std::sqrt(distance * distance + inset * inset);
	// The side walls take the material of the region face they grow from.
	std::map<std::pair<uint32_t, uint32_t>, uint32_t> wallMaterial;
	for (uint32_t id : region) {
		const EditableFace* rf = in.findFace(id);
		for (size_t i = 0; i < rf->loop.size(); ++i)
			wallMaterial[{ rf->loop[i].vertex, rf->loop[(i + 1) % rf->loop.size()].vertex }] = rf->material;
	}
	for (const auto& e : boundary) {
		const EditableVertex* a = in.findVertex(e.first);
		const EditableVertex* b = in.findVertex(e.second);
		const float dx = b->pos[0] - a->pos[0], dy = b->pos[1] - a->pos[1], dz = b->pos[2] - a->pos[2];
		const float width = std::sqrt(dx * dx + dy * dy + dz * dz);
		// a, b, b', a': outward for a positive distance, and automatically facing the pocket for a negative one.
		const uint32_t ids[4] = { e.first, e.second, top[e.second], top[e.first] };
		const float uv[4][2] = { { 0.f, 0.f }, { width, 0.f }, { width, height }, { 0.f, height } };
		std::vector<EditableCorner> loop(4);
		for (int k = 0; k < 4; ++k) { loop[k].vertex = ids[k]; loop[k].uv[0] = uv[k][0]; loop[k].uv[1] = uv[k][1]; }
		const auto mat = wallMaterial.find({ e.first, e.second });
		work.addFace(loop, mat != wallMaterial.end() ? mat->second : 0u);
	}
	work.rebuildEdges();
	if (!work.validate(error)) return false;
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (sideFaces) *sideFaces = boundary.size();
	return true;
}

} // namespace

bool extrudeFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float distance, EditableMesh& out,
                  std::string* error, size_t* sideFaces) {
	if (!std::isfinite(distance) || distance == 0.f) { fail(error, "the extrude distance must be a non-zero finite number"); return false; }
	return extrudeRegion(in, faceIds, distance, 0.f, out, error, sideFaces);
}

bool insetFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float thickness, float depth, EditableMesh& out,
                std::string* error, size_t* ringFaces) {
	if (!std::isfinite(thickness) || thickness <= 0.f) { fail(error, "the inset thickness must be a positive finite number"); return false; }
	if (!std::isfinite(depth)) { fail(error, "the inset depth is not finite"); return false; }
	return extrudeRegion(in, faceIds, depth, thickness, out, error, ringFaces);
}

// All-edge chamfer for closed convex, three-valent meshes (boxes, including non-cubic dimensions).
// One inset corner per original face/vertex; edge strips and triangular corner caps close the surface.
static bool bevelAllEdges(const EditableMesh& in, float width, EditableMesh& out,
                          std::string* error, std::vector<uint32_t>* bevelFaces) {
	if (!in.validate(error)) return false;
	EditableMesh work = in;
	std::map<std::pair<uint32_t, uint32_t>, EditableCorner> corners;
	std::map<uint32_t, std::vector<uint32_t>> incident;
	for (const auto& f : in.faces) for (const auto& c : f.loop) incident[c.vertex].push_back(f.id);
	for (const auto& [v, faces] : incident)
		if (faces.size() != 3) { fail(error, "all-edge bevel needs three faces at every vertex"); return false; }
	for (const auto& f : in.faces) {
		float normal[3];
		const float area = newellNormal(in, f, normal);
		for (auto& n : normal) n /= area;
		const auto* anchor = in.findVertex(f.loop.front().vertex);
		for (const auto& v : in.vertices) {
			double side = 0;
			for (int k = 0; k < 3; ++k) side += (double(v.pos[k]) - anchor->pos[k])*normal[k];
			if (side > 1e-6) { fail(error, "all-edge bevel needs a convex outward-oriented mesh"); return false; }
		}
		for (size_t i = 0; i < f.loop.size(); ++i) {
			const auto& c = f.loop[i];
			const auto& prev = f.loop[(i + f.loop.size() - 1) % f.loop.size()];
			const auto& next = f.loop[(i + 1) % f.loop.size()];
			const auto* p = in.findVertex(c.vertex);
			const auto* a = in.findVertex(prev.vertex);
			const auto* b = in.findVertex(next.vertex);
			double u[3], v[3], lu = 0, lv = 0;
			for (int k = 0; k < 3; ++k) { u[k] = a->pos[k] - p->pos[k]; v[k] = b->pos[k] - p->pos[k]; lu += u[k]*u[k]; lv += v[k]*v[k]; }
			lu = std::sqrt(lu); lv = std::sqrt(lv);
			if (lu < 1e-12 || lv < 1e-12) { fail(error, "degenerate bevel corner"); return false; }
			for (int k = 0; k < 3; ++k) { u[k] /= lu; v[k] /= lv; }
			const double dot = u[0]*v[0] + u[1]*v[1] + u[2]*v[2];
			const double sin = std::sqrt(std::max(0.0, 1.0 - dot*dot));
			const double turn = (v[1]*u[2]-v[2]*u[1])*normal[0] + (v[2]*u[0]-v[0]*u[2])*normal[1] + (v[0]*u[1]-v[1]*u[0])*normal[2];
			if (sin < 1e-6 || turn <= 0) { fail(error, "all-edge bevel needs convex face corners"); return false; }
			// width is the perpendicular offset from both incident edges in this face.
			const double d = width / sin;
			const double along = d * (1.0 + dot);
			if (!(along < 0.499 * std::min(lu, lv))) { fail(error, "the bevel width is too large for a face"); return false; }
			EditableCorner result = c;
			result.hasNormal = false;
			result.vertex = work.addVertex(float(p->pos[0] + d*(u[0]+v[0])), float(p->pos[1] + d*(u[1]+v[1])), float(p->pos[2] + d*(u[2]+v[2])));
			for (int k = 0; k < 2; ++k) result.uv[k] = float(c.uv[k] + d/lu*(prev.uv[k]-c.uv[k]) + d/lv*(next.uv[k]-c.uv[k]));
			corners[{f.id, c.vertex}] = result;
		}
	}
	for (auto& f : work.faces) for (auto& c : f.loop) c = corners.at({f.id, c.vertex});
	std::vector<uint32_t> created;
	// At each old vertex, directed strip boundaries determine the opposite direction for its cap.
	std::map<uint32_t, std::map<uint32_t, uint32_t>> capNext;
	for (const auto& e : in.edges) {
		const EditableFace* forward = nullptr; const EditableFace* reverse = nullptr;
		for (const auto& f : in.faces) for (size_t i = 0; i < f.loop.size(); ++i) {
			const auto a = f.loop[i].vertex, b = f.loop[(i+1)%f.loop.size()].vertex;
			if (a == e.a && b == e.b) forward = &f;
			if (a == e.b && b == e.a) reverse = &f;
		}
		if (!forward || !reverse) { fail(error, "all-edge bevel needs a closed mesh"); return false; }
		auto a = corners.at({forward->id, e.a}), b = corners.at({forward->id, e.b});
		auto c = corners.at({reverse->id, e.a}), d = corners.at({reverse->id, e.b});
		created.push_back(work.addFace({b, a, c, d}, (forward->id < reverse->id ? forward : reverse)->material));   // the neighbour with the smaller face id decides
		capNext[e.a][c.vertex] = a.vertex;
		capNext[e.b][b.vertex] = d.vertex;
	}
	for (const auto& [vertex, next] : capNext) {
		if (next.size() != 3) { fail(error, "invalid bevel corner fan"); return false; }
		std::vector<EditableCorner> loop;
		const uint32_t first = next.begin()->first;
		uint32_t v = first;
		for (int k = 0; k < 3; ++k) {
			EditableCorner c; c.vertex = v; c.uv[0] = k == 1 ? 1.f : 0.f; c.uv[1] = k == 2 ? 1.f : 0.f;
			loop.push_back(c);
			const auto it = next.find(v);
			if (it == next.end()) { fail(error, "invalid bevel corner fan"); return false; }
			v = it->second;
		}
		if (v != first) { fail(error, "invalid bevel corner fan"); return false; }
		uint32_t capMaterial = 0;
		{
			uint32_t smallest = UINT32_MAX;
			for (uint32_t fid : incident.at(vertex)) if (fid < smallest) { smallest = fid; capMaterial = in.findFace(fid)->material; }
		}
		created.push_back(work.addFace(loop, capMaterial));
	}
	work.vertices.erase(std::remove_if(work.vertices.begin(), work.vertices.end(), [&](const EditableVertex& v) { return incident.count(v.id) > 0; }), work.vertices.end());
	work.rebuildEdges();
	if (!work.validate(error)) return false;
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (bevelFaces) *bevelFaces = std::move(created);
	return true;
}

bool bevelEdges(const EditableMesh& in, const std::vector<uint32_t>& edgeIds, float width, EditableMesh& out,
                std::string* error, std::vector<uint32_t>* bevelFaces) {
	if (edgeIds.empty()) { fail(error, "no edges selected"); return false; }
	if (!std::isfinite(width) || width <= 0.f) { fail(error, "the bevel width must be a positive finite number"); return false; }
	const std::set<uint32_t> requested(edgeIds.begin(), edgeIds.end());
	if (requested.size() == in.edges.size() && std::all_of(in.edges.begin(), in.edges.end(), [&](const EditableEdge& e) { return requested.count(e.id) > 0; }))
		return bevelAllEdges(in, width, out, error, bevelFaces);

	// Per endpoint of a selected edge: the two faces of the edge (f1 walks a -> b, f2 walks b -> a), this vertex's
	// neighbours n1 / n2 in them (other than the partner), the slide fractions along vertex->n1 / vertex->n2, and the
	// replacement vertices v1 (on f1) / v2 (on f2).
	struct Info {
		uint32_t partner = 0, f1 = 0, f2 = 0;
		uint32_t n1 = 0, n2 = 0;
		float    s1 = 0.f, s2 = 0.f;
		uint32_t v1 = 0, v2 = 0;
	};
	std::map<uint32_t, Info> info;
	struct Selected { uint32_t a, b; };
	std::vector<Selected> selected;

	auto faceHasDirected = [&](const EditableFace& f, uint32_t a, uint32_t b) {
		for (size_t i = 0; i < f.loop.size(); ++i)
			if (f.loop[i].vertex == a && f.loop[(i + 1) % f.loop.size()].vertex == b) return true;
		return false;
	};
	auto neighbourOther = [&](const EditableFace& f, uint32_t v, uint32_t partner) {
		for (size_t i = 0; i < f.loop.size(); ++i) {
			if (f.loop[i].vertex != v) continue;
			const uint32_t prev = f.loop[(i + f.loop.size() - 1) % f.loop.size()].vertex;
			const uint32_t next = f.loop[(i + 1) % f.loop.size()].vertex;
			return prev == partner ? next : prev;
		}
		return partner;
	};
	auto faceCount = [&](uint32_t v) {
		size_t n = 0;
		for (const auto& f : in.faces)
			for (const auto& c : f.loop) if (c.vertex == v) { ++n; break; }
		return n;
	};

	const std::set<uint32_t> uniqueEdges(edgeIds.begin(), edgeIds.end());
	for (uint32_t id : uniqueEdges) {
		const EditableEdge* edge = nullptr;
		for (const auto& e : in.edges) if (e.id == id) { edge = &e; break; }
		if (!edge) { fail(error, "edge " + std::to_string(id) + " does not exist"); return false; }
		const uint32_t a = edge->a, b = edge->b;
		uint32_t f1 = 0, f2 = 0;
		bool have1 = false, have2 = false;
		for (const auto& f : in.faces) {
			if (faceHasDirected(f, a, b)) { f1 = f.id; have1 = true; }
			else if (faceHasDirected(f, b, a)) { f2 = f.id; have2 = true; }
		}
		if (!have1 || !have2) { fail(error, "edge " + std::to_string(id) + " is a border edge, bevel needs two faces"); return false; }
		if (info.count(a) || info.count(b)) { fail(error, "selected edges share a vertex, bevel supports separate edges only"); return false; }
		if (faceCount(a) != 3 || faceCount(b) != 3) {
			fail(error, "edge " + std::to_string(id) + " ends at a vertex that does not have exactly three faces, bevel is not supported there");
			return false;
		}
		selected.push_back({ a, b });
		for (int end = 0; end < 2; ++end) {
			Info i;
			const uint32_t v = end ? b : a;
			i.partner = end ? a : b;
			i.f1 = f1; i.f2 = f2;
			i.n1 = neighbourOther(*in.findFace(f1), v, i.partner);
			i.n2 = neighbourOther(*in.findFace(f2), v, i.partner);
			info[v] = i;
		}
	}

	// Slide distances and the new vertex positions.
	std::map<std::pair<uint32_t, uint32_t>, double> used;  // undirected neighbouring edge -> total fraction taken
	EditableMesh work = in;
	for (auto& kv : info) {
		const uint32_t v = kv.first;
		Info& i = kv.second;
		const EditableVertex* pv = in.findVertex(v);
		const EditableVertex* pp = in.findVertex(i.partner);
		for (int side = 0; side < 2; ++side) {
			const uint32_t n = side ? i.n2 : i.n1;
			const EditableVertex* pn = in.findVertex(n);
			double u[3], w[3];
			for (int k = 0; k < 3; ++k) { u[k] = double(pp->pos[k]) - pv->pos[k]; w[k] = double(pn->pos[k]) - pv->pos[k]; }
			const double lu = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
			const double lw = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
			if (!(lu > 1e-12) || !(lw > 1e-12)) { fail(error, "a degenerate edge next to vertex " + std::to_string(v)); return false; }
			const double cx = u[1] * w[2] - u[2] * w[1], cy = u[2] * w[0] - u[0] * w[2], cz = u[0] * w[1] - u[1] * w[0];
			const double sinT = std::sqrt(cx * cx + cy * cy + cz * cz) / (lu * lw);
			if (!(sinT > 1e-6)) { fail(error, "the faces at vertex " + std::to_string(v) + " are degenerate, bevel is not supported there"); return false; }
			const double fraction = (double(width) / sinT) / lw;
			double& total = used[{ std::min(v, n), std::max(v, n) }];
			total += fraction;
			if (!(total < 0.999)) { fail(error, "the bevel width is too large for the edge next to vertex " + std::to_string(v)); return false; }
			(side ? i.s2 : i.s1) = float(fraction);
			const uint32_t created = work.addVertex(float(pv->pos[0] + w[0] * fraction), float(pv->pos[1] + w[1] * fraction),
			                                       float(pv->pos[2] + w[2] * fraction));
			(side ? i.v2 : i.v1) = created;
		}
	}

	auto lerpCorner = [](const EditableCorner& from, const EditableCorner& to, float t, uint32_t vertex) {
		EditableCorner c = from;
		c.vertex = vertex;
		c.uv[0] = from.uv[0] + (to.uv[0] - from.uv[0]) * t;
		c.uv[1] = from.uv[1] + (to.uv[1] - from.uv[1]) * t;
		return c;
	};

	// Rewrite every face that touches an old endpoint.
	std::vector<std::pair<size_t, std::vector<std::vector<EditableCorner>>>> rewritten;  // face index -> pieces
	for (size_t fi = 0; fi < in.faces.size(); ++fi) {
		const EditableFace& f = in.faces[fi];
		bool touched = false;
		for (const auto& c : f.loop) if (info.count(c.vertex)) touched = true;
		if (!touched) continue;
		std::vector<EditableCorner> loop;
		const size_t n = f.loop.size();
		for (size_t i = 0; i < n; ++i) {
			const EditableCorner& c = f.loop[i];
			auto it = info.find(c.vertex);
			if (it == info.end()) { loop.push_back(c); continue; }
			const Info& inf = it->second;
			const EditableCorner& prev = f.loop[(i + n - 1) % n];
			const EditableCorner& next = f.loop[(i + 1) % n];
			if (f.id == inf.f1) {
				const EditableCorner& toward = prev.vertex == inf.n1 ? prev : next;
				loop.push_back(lerpCorner(c, toward, inf.s1, inf.v1));
			} else if (f.id == inf.f2) {
				const EditableCorner& toward = prev.vertex == inf.n2 ? prev : next;
				loop.push_back(lerpCorner(c, toward, inf.s2, inf.v2));
			} else {
				// The third face runs ... n2 -> a -> n1 ... at the edge's first end and ... n1 -> b -> n2 ... at the second;
				// the vertex becomes two corners, the one toward the previous neighbour first.
				if (prev.vertex == inf.n2 && next.vertex == inf.n1) {
					loop.push_back(lerpCorner(c, prev, inf.s2, inf.v2));
					loop.push_back(lerpCorner(c, next, inf.s1, inf.v1));
				} else if (prev.vertex == inf.n1 && next.vertex == inf.n2) {
					loop.push_back(lerpCorner(c, prev, inf.s1, inf.v1));
					loop.push_back(lerpCorner(c, next, inf.s2, inf.v2));
				} else {
					fail(error, "the faces around vertex " + std::to_string(c.vertex) + " are not consistently oriented");
					return false;
				}
			}
		}
		// Quads and triangles only: peel quads off the front of a longer loop.
		std::vector<std::vector<EditableCorner>> pieces;
		while (loop.size() > 4) {
			pieces.push_back({ loop[0], loop[1], loop[2], loop[3] });
			loop.erase(loop.begin() + 1, loop.begin() + 3);
		}
		pieces.push_back(std::move(loop));
		rewritten.push_back({ fi, std::move(pieces) });
	}
	for (auto& r : rewritten) {
		work.faces[r.first].loop = std::move(r.second[0]);
		for (size_t k = 1; k < r.second.size(); ++k) work.addFace(r.second[k], work.faces[r.first].material);
	}

	// The bevel quads: b1 a1 a2 b2 (b1->a1 reverses f1's a1->b1, a2->b2 reverses f2's b2->a2).
	std::vector<uint32_t> bevelIds;
	for (const auto& s : selected) {
		const Info& ia = info[s.a];
		const Info& ib = info[s.b];
		const EditableVertex* a1 = work.findVertex(ia.v1);
		const EditableVertex* a2 = work.findVertex(ia.v2);
		const EditableVertex* pa = in.findVertex(s.a);
		const EditableVertex* pb = in.findVertex(s.b);
		auto dist = [](const float* p, const float* q) {
			return std::sqrt((p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]));
		};
		const float length = dist(pa->pos, pb->pos), across = dist(a1->pos, a2->pos);
		const uint32_t ids[4] = { ib.v1, ia.v1, ia.v2, ib.v2 };
		const float uv[4][2] = { { length, 0.f }, { 0.f, 0.f }, { 0.f, across }, { length, across } };
		std::vector<EditableCorner> loop(4);
		for (int k = 0; k < 4; ++k) { loop[k].vertex = ids[k]; loop[k].uv[0] = uv[k][0]; loop[k].uv[1] = uv[k][1]; }
		// The bevel strip takes the material of the neighbouring face with the smaller id.
		uint32_t stripMaterial = 0, smallestFace = UINT32_MAX;
		for (const auto& nf : in.faces) {
			bool hasA = false, hasB = false;
			for (const auto& nc : nf.loop) { hasA = hasA || nc.vertex == s.a; hasB = hasB || nc.vertex == s.b; }
			if (hasA && hasB && nf.id < smallestFace) { smallestFace = nf.id; stripMaterial = nf.material; }
		}
		bevelIds.push_back(work.addFace(loop, stripMaterial));
	}

	work.vertices.erase(std::remove_if(work.vertices.begin(), work.vertices.end(),
		[&](const EditableVertex& v) { return info.count(v.id) != 0; }), work.vertices.end());
	work.rebuildEdges();
	if (!work.validate(error)) return false;
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (bevelFaces) *bevelFaces = bevelIds;
	return true;
}

} // namespace Phantom::MeshEdit
