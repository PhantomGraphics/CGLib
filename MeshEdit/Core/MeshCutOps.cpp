// Loop cut and knife plane.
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

bool loopCut(const EditableMesh& in, uint32_t edgeId, float factor, EditableMesh& out, std::string* error,
             std::vector<uint32_t>* newVertices, size_t* splitFaces) {
	if (!std::isfinite(factor) || !(factor > 0.f) || !(factor < 1.f)) { fail(error, "the loop cut position must be strictly between 0 and 1"); return false; }
	const EditableEdge* start = nullptr;
	for (const auto& e : in.edges) if (e.id == edgeId) { start = &e; break; }
	if (!start) { fail(error, "edge " + std::to_string(edgeId) + " does not exist"); return false; }

	using Key = std::pair<uint32_t, uint32_t>;
	auto key = [](uint32_t a, uint32_t b) { return Key{ std::min(a, b), std::max(a, b) }; };
	auto position = [](const EditableFace& f, uint32_t s, uint32_t e) {  // index i with {loop[i], loop[i+1]} == {s, e}, or -1
		for (size_t i = 0; i < f.loop.size(); ++i) {
			const uint32_t p = f.loop[i].vertex, q = f.loop[(i + 1) % f.loop.size()].vertex;
			if ((p == s && q == e) || (p == e && q == s)) return int(i);
		}
		return -1;
	};
	auto otherFace = [&](uint32_t s, uint32_t e, uint32_t except) -> const EditableFace* {
		for (const auto& f : in.faces) if (f.id != except && position(f, s, e) >= 0) return &f;
		return nullptr;
	};

	// Ring edges as parallel-directed pairs (s -> e), and the faces they cross, each with the loop index of its first cut edge.
	struct Cut { uint32_t s, e; };
	std::vector<Cut> cuts;
	std::set<Key> seen;
	std::map<uint32_t, int> faceStart;  // face id -> index i of the cut edge (i, i+1); the other is (i+2, i+3)
	cuts.push_back({ start->a, start->b });
	seen.insert(key(start->a, start->b));

	std::vector<const EditableFace*> firstFaces;
	for (const auto& f : in.faces) if (position(f, start->a, start->b) >= 0) firstFaces.push_back(&f);
	if (firstFaces.empty() || firstFaces.size() > 2) { fail(error, "the edge does not have one or two faces"); return false; }

	bool closed = false;
	for (const EditableFace* first : firstFaces) {
		uint32_t s = start->a, e = start->b;
		const EditableFace* face = first;
		while (face) {
			if (face->loop.size() != 4) { fail(error, "loop cut needs quad faces; face " + std::to_string(face->id) + " is not a quad"); return false; }
			const int i = position(*face, s, e);
			if (faceStart.count(face->id)) { closed = true; break; }  // the walk came back around
			faceStart[face->id] = i;
			const auto& q = face->loop;
			uint32_t ns, ne;
			if (q[i].vertex == s) { ns = q[(i + 3) % 4].vertex; ne = q[(i + 2) % 4].vertex; }
			else                  { ns = q[(i + 2) % 4].vertex; ne = q[(i + 3) % 4].vertex; }
			// `first` is the face on one side: the new edge continues on that side only.
			if (seen.count(key(ns, ne))) { closed = true; break; }
			seen.insert(key(ns, ne));
			// Edges found while walking from the second face go to the front conceptually; order does not matter for cutting.
			cuts.push_back({ ns, ne });
			s = ns; e = ne;
			face = otherFace(s, e, face->id);
		}
		if (closed) break;
	}

	// The faces cut: every face that has two cut edges opposite each other. Recompute from the final cut set so the
	// start face on each side is included even when the ring closed immediately.
	std::map<Key, uint32_t> midpoint;
	EditableMesh work = in;
	std::vector<uint32_t> created;
	for (const auto& c : cuts) {
		const EditableVertex* a = in.findVertex(c.s);
		const EditableVertex* b = in.findVertex(c.e);
		const uint32_t id = work.addVertex(a->pos[0] + (b->pos[0] - a->pos[0]) * factor, a->pos[1] + (b->pos[1] - a->pos[1]) * factor,
		                                  a->pos[2] + (b->pos[2] - a->pos[2]) * factor);
		midpoint[key(c.s, c.e)] = id;
		created.push_back(id);
	}
	std::map<Key, std::pair<uint32_t, float>> factorFrom;  // undirected edge -> (vertex the factor is measured from, factor)
	for (const auto& c : cuts) factorFrom[key(c.s, c.e)] = { c.s, factor };

	auto cornerOn = [&](const EditableCorner& from, const EditableCorner& to, uint32_t mid) {
		const auto& ff = factorFrom[key(from.vertex, to.vertex)];
		const float t = ff.first == from.vertex ? ff.second : 1.f - ff.second;
		EditableCorner c = from;
		c.vertex = mid;
		c.uv[0] = from.uv[0] + (to.uv[0] - from.uv[0]) * t;
		c.uv[1] = from.uv[1] + (to.uv[1] - from.uv[1]) * t;
		if (from.hasNormal && to.hasNormal) {
			double n[3], len = 0;
			for (int k = 0; k < 3; ++k) { n[k] = from.normal[k] + (to.normal[k] - from.normal[k]) * t; len += n[k] * n[k]; }
			len = std::sqrt(len);
			if (len > 1e-12) for (int k = 0; k < 3; ++k) c.normal[k] = float(n[k] / len);
			else c.hasNormal = false;
		} else c.hasNormal = false;
		return c;
	};

	size_t split = 0;
	std::vector<std::vector<EditableCorner>> extra;
	std::vector<uint32_t> extraMaterial;
	for (auto& face : work.faces) {
		const EditableFace* orig = in.findFace(face.id);
		if (!orig || orig->loop.size() != 4) continue;
		// Find a pair of opposite edges that are both cut.
		int at = -1;
		for (int i = 0; i < 2 && at < 0; ++i) {
			const auto& q = orig->loop;
			if (midpoint.count(key(q[i].vertex, q[(i + 1) % 4].vertex)) && midpoint.count(key(q[(i + 2) % 4].vertex, q[(i + 3) % 4].vertex))) at = i;
		}
		if (at < 0) continue;
		const auto& q = orig->loop;
		const EditableCorner &c0 = q[at], &c1 = q[(at + 1) % 4], &c2 = q[(at + 2) % 4], &c3 = q[(at + 3) % 4];
		const EditableCorner m1 = cornerOn(c0, c1, midpoint[key(c0.vertex, c1.vertex)]);
		const EditableCorner m1b = cornerOn(c1, c0, midpoint[key(c0.vertex, c1.vertex)]);
		const EditableCorner m2 = cornerOn(c2, c3, midpoint[key(c2.vertex, c3.vertex)]);
		const EditableCorner m2b = cornerOn(c3, c2, midpoint[key(c2.vertex, c3.vertex)]);
		// [c0, m1, m2, c3] keeps the id, [m1, c1, c2, m2] is new. The midpoint corner is taken from the nearer end per piece.
		face.loop = { c0, m1, m2b, c3 };
		extra.push_back({ m1b, c1, c2, m2 });
		extraMaterial.push_back(face.material);
		++split;
	}
	for (size_t i = 0; i < extra.size(); ++i) work.addFace(extra[i], extraMaterial[i]);
	// Every cut edge must belong to two split faces (or one, on a mesh border), otherwise a T-junction would remain.
	{
		std::map<Key, int> uses;
		for (const auto& f : in.faces) {
			if (f.loop.size() != 4) continue;
			for (int i = 0; i < 2; ++i)
				if (midpoint.count(key(f.loop[i].vertex, f.loop[(i + 1) % 4].vertex)) &&
				    midpoint.count(key(f.loop[(i + 2) % 4].vertex, f.loop[(i + 3) % 4].vertex))) {
					++uses[key(f.loop[i].vertex, f.loop[(i + 1) % 4].vertex)];
					++uses[key(f.loop[(i + 2) % 4].vertex, f.loop[(i + 3) % 4].vertex)];
				}
		}
		for (const auto& kv : midpoint) {
			int neighbours = 0;
			for (const auto& f : in.faces) if (position(f, kv.first.first, kv.first.second) >= 0) ++neighbours;
			if (uses[kv.first] != neighbours) { fail(error, "the edge ring does not close cleanly (a face next to it is not cut)"); return false; }
		}
	}
	work.rebuildEdges();
	if (!work.validate(error)) return false;
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (newVertices) *newVertices = created;
	if (splitFaces) *splitFaces = split;
	return true;
}

bool knifePlane(const EditableMesh& in, const std::array<float, 3>& point, const std::array<float, 3>& normal, EditableMesh& out,
                std::string* error, std::vector<uint32_t>* cutVertices, size_t* splitFaces) {
	using Key = std::pair<uint32_t, uint32_t>;
	auto key = [](uint32_t a, uint32_t b) { return a < b ? Key{ a, b } : Key{ b, a }; };
	double len = 0;
	for (float c : normal) { if (!std::isfinite(c)) { fail(error, "the plane normal must be finite"); return false; } len += double(c) * c; }
	for (float c : point) if (!std::isfinite(c)) { fail(error, "the plane point must be finite"); return false; }
	if (len < 1e-18) { fail(error, "the plane normal must not be zero"); return false; }
	len = std::sqrt(len);
	const double n[3] = { normal[0] / len, normal[1] / len, normal[2] / len };
	constexpr double kEps = 1.0e-5;
	std::map<uint32_t, double> dist;
	for (const auto& v : in.vertices)
		dist[v.id] = n[0] * (v.pos[0] - point[0]) + n[1] * (v.pos[1] - point[1]) + n[2] * (v.pos[2] - point[2]);
	auto side = [&](uint32_t id) { const double d = dist[id]; return d > kEps ? 1 : d < -kEps ? -1 : 0; };

	EditableMesh work = in;
	std::map<Key, uint32_t> crossing;   // undirected edge -> the vertex inserted where the plane crosses it
	auto crossVertex = [&](uint32_t a, uint32_t b) {
		const Key k = key(a, b);
		const auto it = crossing.find(k);
		if (it != crossing.end()) return it->second;
		const EditableVertex* va = in.findVertex(a);
		const EditableVertex* vb = in.findVertex(b);
		const double t = dist[a] / (dist[a] - dist[b]);   // measured from a
		const uint32_t id = work.addVertex(float(va->pos[0] + (vb->pos[0] - va->pos[0]) * t), float(va->pos[1] + (vb->pos[1] - va->pos[1]) * t),
		                                  float(va->pos[2] + (vb->pos[2] - va->pos[2]) * t));
		crossing[k] = id;
		return id;
	};

	struct Node { EditableCorner corner; bool onPlane = false; };
	std::set<uint32_t> cut;
	size_t split = 0;
	std::vector<std::vector<EditableCorner>> extra;
	std::vector<uint32_t> extraMaterial;
	for (auto& face : work.faces) {
		const EditableFace* orig = in.findFace(face.id);
		if (!orig) continue;   // (only original faces are in `work.faces` at this point)
		bool anyPlus = false, anyMinus = false;
		for (const auto& c : orig->loop) { const int s = side(c.vertex); anyPlus = anyPlus || s > 0; anyMinus = anyMinus || s < 0; }
		if (!anyPlus || !anyMinus) continue;

		// The loop with a corner inserted wherever the plane crosses an edge.
		std::vector<Node> ring;
		const auto& loop = orig->loop;
		for (size_t i = 0; i < loop.size(); ++i) {
			const EditableCorner& from = loop[i];
			const EditableCorner& to = loop[(i + 1) % loop.size()];
			ring.push_back({ from, side(from.vertex) == 0 });
			if (side(from.vertex) * side(to.vertex) < 0) {
				const double t = dist[from.vertex] / (dist[from.vertex] - dist[to.vertex]);
				EditableCorner c = from;
				c.vertex = crossVertex(from.vertex, to.vertex);
				c.uv[0] = float(from.uv[0] + (to.uv[0] - from.uv[0]) * t);
				c.uv[1] = float(from.uv[1] + (to.uv[1] - from.uv[1]) * t);
				if (from.hasNormal && to.hasNormal) {
					double m[3], l = 0;
					for (int k = 0; k < 3; ++k) { m[k] = from.normal[k] + (to.normal[k] - from.normal[k]) * t; l += m[k] * m[k]; }
					l = std::sqrt(l);
					if (l > 1e-12) for (int k = 0; k < 3; ++k) c.normal[k] = float(m[k] / l); else c.hasNormal = false;
				} else c.hasNormal = false;
				ring.push_back({ c, true });
			}
		}
		std::vector<size_t> onPlane;
		for (size_t i = 0; i < ring.size(); ++i) if (ring[i].onPlane) onPlane.push_back(i);
		if (onPlane.size() != 2) { fail(error, "the plane meets face " + std::to_string(face.id) + " in " + std::to_string(onPlane.size()) + " places; only convex faces can be cut"); return false; }

		auto piece = [&](size_t from, size_t to) {
			std::vector<EditableCorner> p;
			for (size_t i = from;; i = (i + 1) % ring.size()) { p.push_back(ring[i].corner); if (i == to) break; }
			return p;
		};
		std::vector<std::vector<EditableCorner>> pieces;
		for (auto& p : { piece(onPlane[0], onPlane[1]), piece(onPlane[1], onPlane[0]) }) {
			// Faces stay triangles or quads: a five-corner piece becomes a quad and a triangle.
			std::vector<EditableCorner> rest = p;
			while (rest.size() > 4) {
				pieces.push_back({ rest[0], rest[1], rest[2], rest[3] });
				rest.erase(rest.begin() + 1, rest.begin() + 3);   // [0, 3, 4, ...]
			}
			pieces.push_back(rest);
		}
		face.loop = pieces[0];
		for (size_t i = 1; i < pieces.size(); ++i) { extra.push_back(pieces[i]); extraMaterial.push_back(face.material); }
		for (const Node& node : ring) if (node.onPlane) cut.insert(node.corner.vertex);
		++split;
	}
	if (split == 0) { fail(error, "the plane does not cross any face"); return false; }
	for (size_t i = 0; i < extra.size(); ++i) work.addFace(extra[i], extraMaterial[i]);
	work.rebuildEdges();
	if (!work.validate(error)) { if (error) *error = "the cut would produce an invalid mesh: " + *error; return false; }
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (cutVertices) cutVertices->assign(cut.begin(), cut.end());
	if (splitFaces) *splitFaces = split;
	return true;
}

} // namespace Phantom::MeshEdit
