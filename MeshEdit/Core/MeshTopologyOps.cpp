// Delete, merge, bridge and dissolve.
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

bool deleteElements(const EditableMesh& in, ElementKind kind, const std::vector<uint32_t>& ids, EditableMesh& out,
                    std::string* error, size_t* removedFaces, size_t* removedVertices) {
	if (ids.empty()) { fail(error, "no elements selected"); return false; }
	std::set<uint32_t> dropFaces;
	for (uint32_t id : ids) {
		switch (kind) {
		case ElementKind::Face:
			if (!in.findFace(id)) { fail(error, "face " + std::to_string(id) + " does not exist"); return false; }
			dropFaces.insert(id);
			break;
		case ElementKind::Vertex:
			if (!in.findVertex(id)) { fail(error, "vertex " + std::to_string(id) + " does not exist"); return false; }
			for (const auto& f : in.faces)
				for (const auto& c : f.loop) if (c.vertex == id) { dropFaces.insert(f.id); break; }
			break;
		case ElementKind::Edge: {
			const EditableEdge* edge = nullptr;
			for (const auto& e : in.edges) if (e.id == id) { edge = &e; break; }
			if (!edge) { fail(error, "edge " + std::to_string(id) + " does not exist"); return false; }
			for (const auto& f : in.faces) {
				bool a = false, b = false;
				for (const auto& c : f.loop) { a = a || c.vertex == edge->a; b = b || c.vertex == edge->b; }
				if (a && b) {
					// Both endpoints in the face is not enough for a triangle/quad diagonal: require a consecutive pair.
					for (size_t i = 0; i < f.loop.size(); ++i) {
						const uint32_t p = f.loop[i].vertex, q = f.loop[(i + 1) % f.loop.size()].vertex;
						if ((p == edge->a && q == edge->b) || (p == edge->b && q == edge->a)) { dropFaces.insert(f.id); break; }
					}
				}
			}
			break;
		}
		}
	}
	EditableMesh work = in;
	std::set<uint32_t> touched;
	for (const auto& f : in.faces)
		if (dropFaces.count(f.id)) for (const auto& c : f.loop) touched.insert(c.vertex);
	work.faces.erase(std::remove_if(work.faces.begin(), work.faces.end(),
		[&](const EditableFace& f) { return dropFaces.count(f.id) != 0; }), work.faces.end());
	std::set<uint32_t> used;
	for (const auto& f : work.faces) for (const auto& c : f.loop) used.insert(c.vertex);
	size_t vertexCount = 0;
	work.vertices.erase(std::remove_if(work.vertices.begin(), work.vertices.end(), [&](const EditableVertex& v) {
		const bool drop = touched.count(v.id) && !used.count(v.id);
		vertexCount += drop;
		return drop;
	}), work.vertices.end());
	work.rebuildEdges();
	if (!work.validate(error)) return false;
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (removedFaces) *removedFaces = dropFaces.size();
	if (removedVertices) *removedVertices = vertexCount;
	return true;
}

bool mergeTargetFromName(const std::string& name, MergeTarget& out) {
	std::string l = name;
	for (auto& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	if (l == "center" || l == "centre") { out = MergeTarget::Center; return true; }
	if (l == "first")                   { out = MergeTarget::First;  return true; }
	if (l == "last")                    { out = MergeTarget::Last;   return true; }
	return false;
}

bool mergeVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, MergeTarget target, EditableMesh& out,
                   std::string* error, size_t* removedFaces) {
	std::set<uint32_t> group(vertices.begin(), vertices.end());
	if (group.size() < 2) { fail(error, "merge needs at least two distinct vertices"); return false; }
	for (uint32_t id : group)
		if (!in.findVertex(id)) { fail(error, "vertex " + std::to_string(id) + " does not exist"); return false; }

	const uint32_t survivor = *group.begin();
	std::array<float, 3> position{};
	if (target == MergeTarget::Center) {
		if (!vertexCentroid(in, std::vector<uint32_t>(group.begin(), group.end()), position)) { fail(error, "cannot compute the centre"); return false; }
	} else {
		const EditableVertex* source = in.findVertex(target == MergeTarget::First ? *group.begin() : *group.rbegin());
		position = { source->pos[0], source->pos[1], source->pos[2] };
	}

	EditableMesh work = in;
	std::set<uint32_t> touched;
	std::vector<EditableFace> kept;
	size_t dropped = 0;
	for (auto& face : work.faces) {
		bool affected = false;
		for (auto& c : face.loop) if (group.count(c.vertex)) { affected = true; touched.insert(c.vertex); c.vertex = survivor; }
		if (!affected) { kept.push_back(std::move(face)); continue; }
		// Remove consecutive duplicates (cyclic); any vertex still repeated means the face is degenerate.
		std::vector<EditableCorner> loop;
		for (const auto& c : face.loop)
			if (loop.empty() || loop.back().vertex != c.vertex) loop.push_back(c);
		while (loop.size() > 1 && loop.front().vertex == loop.back().vertex) loop.pop_back();
		std::set<uint32_t> distinct;
		for (const auto& c : loop) distinct.insert(c.vertex);
		if (loop.size() < 3 || distinct.size() != loop.size()) { ++dropped; continue; }
		face.loop = std::move(loop);
		kept.push_back(std::move(face));
	}
	work.faces = std::move(kept);
	for (auto& v : work.vertices)
		if (v.id == survivor) { v.pos[0] = position[0]; v.pos[1] = position[1]; v.pos[2] = position[2]; }
	std::set<uint32_t> used;
	for (const auto& f : work.faces) for (const auto& c : f.loop) used.insert(c.vertex);
	work.vertices.erase(std::remove_if(work.vertices.begin(), work.vertices.end(), [&](const EditableVertex& v) {
		return touched.count(v.id) && !used.count(v.id);
	}), work.vertices.end());
	work.rebuildEdges();
	if (!work.validate(error)) {
		if (error) *error = "the merge would produce an invalid mesh: " + *error;
		return false;
	}
	// The faces around the merged vertex must still form one fan; two fans meeting at a point are a non-manifold vertex.
	{
		std::vector<const EditableFace*> around;
		for (const auto& f : work.faces)
			for (const auto& c : f.loop) if (c.vertex == survivor) { around.push_back(&f); break; }
		auto neighbours = [&](const EditableFace& f, uint32_t other) {
			for (size_t i = 0; i < f.loop.size(); ++i) {
				const uint32_t p = f.loop[i].vertex, q = f.loop[(i + 1) % f.loop.size()].vertex;
				if (p == survivor && q == other) return true;
				if (q == survivor && p == other) return true;
			}
			return false;
		};
		if (!around.empty()) {
			std::set<const EditableFace*> seen{ around.front() };
			std::vector<const EditableFace*> stack{ around.front() };
			while (!stack.empty()) {
				const EditableFace* f = stack.back(); stack.pop_back();
				for (const auto& c : f->loop) {
					if (c.vertex == survivor || !neighbours(*f, c.vertex)) continue;
					for (const EditableFace* g : around)
						if (neighbours(*g, c.vertex) && seen.insert(g).second) stack.push_back(g);
				}
			}
			if (seen.size() != around.size()) { fail(error, "the merge would join two separate fans at one vertex (non-manifold); merge neighbouring vertices instead"); return false; }
		}
	}
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (removedFaces) *removedFaces = dropped;
	return true;
}

bool mergeByDistance(const EditableMesh& in, const std::vector<uint32_t>& vertices, float distance, EditableMesh& out,
                     std::string* error, size_t* mergedVertices, size_t* skippedGroups) {
	if (!std::isfinite(distance) || distance < 0.f) { fail(error, "distance must be a non-negative number"); return false; }
	std::vector<const EditableVertex*> candidates;
	if (vertices.empty()) {
		for (const auto& v : in.vertices) candidates.push_back(&v);
	} else {
		for (uint32_t id : std::set<uint32_t>(vertices.begin(), vertices.end())) {
			const EditableVertex* v = in.findVertex(id);
			if (!v) { fail(error, "vertex " + std::to_string(id) + " does not exist"); return false; }
			candidates.push_back(v);
		}
	}
	// Union-find over candidates closer than `distance` (a grid of cells `distance` wide limits the comparisons to neighbours).
	std::vector<size_t> parent(candidates.size());
	for (size_t i = 0; i < parent.size(); ++i) parent[i] = i;
	auto root = [&](size_t i) { while (parent[i] != i) { parent[i] = parent[parent[i]]; i = parent[i]; } return i; };
	const float cell = std::max(distance, 1.0e-6f);
	using Cell = std::array<long long, 3>;
	std::map<Cell, std::vector<size_t>> grid;
	auto cellOf = [&](const EditableVertex& v) { return Cell{ (long long)std::floor(v.pos[0] / cell), (long long)std::floor(v.pos[1] / cell), (long long)std::floor(v.pos[2] / cell) }; };
	for (size_t i = 0; i < candidates.size(); ++i) {
		const Cell c = cellOf(*candidates[i]);
		for (long long dx = -1; dx <= 1; ++dx) for (long long dy = -1; dy <= 1; ++dy) for (long long dz = -1; dz <= 1; ++dz) {
			const auto it = grid.find(Cell{ c[0] + dx, c[1] + dy, c[2] + dz });
			if (it == grid.end()) continue;
			for (size_t j : it->second) {
				const float ex = candidates[i]->pos[0] - candidates[j]->pos[0], ey = candidates[i]->pos[1] - candidates[j]->pos[1], ez = candidates[i]->pos[2] - candidates[j]->pos[2];
				if (ex * ex + ey * ey + ez * ez <= distance * distance) parent[root(i)] = root(j);
			}
		}
		grid[c].push_back(i);
	}
	std::map<size_t, std::vector<uint32_t>> groups;
	for (size_t i = 0; i < candidates.size(); ++i) groups[root(i)].push_back(candidates[i]->id);

	EditableMesh work = in;
	size_t merged = 0, skipped = 0;
	for (auto& entry : groups) {
		if (entry.second.size() < 2) continue;
		EditableMesh next;
		std::string why;
		// A group whose merge would make the mesh invalid (e.g. non-manifold) is left alone.
		if (mergeVertices(work, entry.second, MergeTarget::Center, next, &why)) { work = std::move(next); merged += entry.second.size(); }
		else ++skipped;
	}
	if (merged > 0 && work.faces.empty()) { fail(error, "merging that many vertices would leave no faces"); return false; }
	if (merged == 0) {
		fail(error, skipped ? "the vertices within the distance cannot be merged without making the mesh invalid" : "no vertices are within that distance of each other");
		return false;
	}
	out = std::move(work);
	if (mergedVertices) *mergedVertices = merged;
	if (skippedGroups) *skippedGroups = skipped;
	return true;
}

bool bridgeEdges(const EditableMesh& in, const std::vector<uint32_t>& edgeIds, EditableMesh& out, std::string* error,
                 std::vector<uint32_t>* newFaces) {
	const std::set<uint32_t> ids(edgeIds.begin(), edgeIds.end());
	if (ids.size() < 2) { fail(error, "bridge needs the edges of two loops (select more edges)"); return false; }

	// Every directed use of an edge by a face, keyed by the unordered vertex pair.
	struct Use { size_t face, corner; };
	std::map<std::pair<uint32_t, uint32_t>, std::vector<Use>> uses;
	for (size_t fi = 0; fi < in.faces.size(); ++fi) {
		const auto& loop = in.faces[fi].loop;
		for (size_t ci = 0; ci < loop.size(); ++ci) {
			const uint32_t p = loop[ci].vertex, q = loop[(ci + 1) % loop.size()].vertex;
			uses[{ std::min(p, q), std::max(p, q) }].push_back({ fi, ci });
		}
	}

	// The selected boundary edges, directed the way their owning face runs.
	std::map<uint32_t, uint32_t> next, prev;
	std::map<uint32_t, EditableCorner> cornerOut, cornerIn;
	for (uint32_t id : ids) {
		const EditableEdge* edge = nullptr;
		for (const auto& e : in.edges) if (e.id == id) { edge = &e; break; }
		if (!edge) { fail(error, "edge " + std::to_string(id) + " does not exist"); return false; }
		const auto it = uses.find({ edge->a, edge->b });
		if (it == uses.end() || it->second.size() != 1) { fail(error, "edge " + std::to_string(id) + " is not a boundary edge (bridge joins open edges)"); return false; }
		const auto& loop = in.faces[it->second[0].face].loop;
		const size_t ci = it->second[0].corner;
		const EditableCorner& from = loop[ci];
		const EditableCorner& to = loop[(ci + 1) % loop.size()];
		if (next.count(from.vertex) || prev.count(to.vertex)) { fail(error, "the selected edges branch at a vertex; select two simple loops"); return false; }
		next[from.vertex] = to.vertex;
		prev[to.vertex] = from.vertex;
		cornerOut[from.vertex] = from;
		cornerIn[to.vertex] = to;
	}
	auto cornerAt = [&](uint32_t vertex) {
		const auto o = cornerOut.find(vertex);
		EditableCorner c = o != cornerOut.end() ? o->second : cornerIn.at(vertex);
		c.hasNormal = false;
		c.normal[0] = c.normal[1] = c.normal[2] = 0.f;
		return c;
	};

	struct Chain { std::vector<uint32_t> verts; bool closed = false; };
	std::vector<Chain> chains;
	std::set<uint32_t> visited;
	for (const auto& entry : next) {
		if (prev.count(entry.first)) continue;                 // not the start of an open chain
		Chain chain;
		for (uint32_t v = entry.first;; v = next.at(v)) {
			chain.verts.push_back(v);
			visited.insert(v);
			if (!next.count(v)) break;
		}
		chains.push_back(std::move(chain));
	}
	for (const auto& entry : next) {
		if (visited.count(entry.first)) continue;              // what remains are closed loops
		Chain chain;
		chain.closed = true;
		uint32_t v = entry.first;
		do { chain.verts.push_back(v); visited.insert(v); v = next.at(v); } while (v != entry.first);
		chains.push_back(std::move(chain));
	}
	if (chains.size() != 2) { fail(error, "the selected edges form " + std::to_string(chains.size()) + " chain(s); bridge needs exactly two"); return false; }
	if (chains[0].closed != chains[1].closed) { fail(error, "bridge needs two closed loops or two open chains, not one of each"); return false; }
	if (chains[0].verts.size() != chains[1].verts.size()) {
		fail(error, "the two chains have different lengths (" + std::to_string(chains[0].verts.size()) + " and " + std::to_string(chains[1].verts.size()) + " vertices)");
		return false;
	}
	for (uint32_t v : chains[0].verts)
		if (std::find(chains[1].verts.begin(), chains[1].verts.end(), v) != chains[1].verts.end()) { fail(error, "the two chains share a vertex"); return false; }

	const std::vector<uint32_t>& a = chains[0].verts;
	std::vector<uint32_t> b = chains[1].verts;
	std::reverse(b.begin(), b.end());                           // the new quads run against the owning faces, so one side is reversed
	const size_t count = a.size();
	size_t shift = 0;
	if (chains[0].closed) {
		double best = 1e300;
		for (size_t s = 0; s < count; ++s) {
			double sum = 0;
			for (size_t i = 0; i < count; ++i) {
				const EditableVertex* p = in.findVertex(a[i]);
				const EditableVertex* q = in.findVertex(b[(i + s) % count]);
				for (int k = 0; k < 3; ++k) { const double d = double(p->pos[k]) - q->pos[k]; sum += d * d; }
			}
			if (sum < best) { best = sum; shift = s; }
		}
	}

	EditableMesh work = in;
	std::vector<uint32_t> created;
	const size_t quads = chains[0].closed ? count : count - 1;
	for (size_t i = 0; i < quads; ++i) {
		const uint32_t a0 = a[i], a1 = a[(i + 1) % count];
		const uint32_t b0 = b[(i + shift) % count], b1 = b[(i + shift + 1) % count];
		created.push_back(work.addFace({ cornerAt(a1), cornerAt(a0), cornerAt(b0), cornerAt(b1) }));
	}
	work.rebuildEdges();
	if (!work.validate(error)) {
		if (error) *error = "the bridge would produce an invalid mesh: " + *error;
		return false;
	}
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (newFaces) *newFaces = std::move(created);
	return true;
}

bool bridgeFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, EditableMesh& out, std::string* error,
                 std::vector<uint32_t>* newFaces) {
	const std::set<uint32_t> ids(faceIds.begin(), faceIds.end());
	if (ids.size() != 2) { fail(error, "bridge between faces needs exactly two faces"); return false; }
	std::vector<const EditableFace*> faces;
	for (uint32_t id : ids) {
		const EditableFace* f = in.findFace(id);
		if (!f) { fail(error, "face " + std::to_string(id) + " does not exist"); return false; }
		faces.push_back(f);
	}
	if (faces[0]->loop.size() != faces[1]->loop.size()) { fail(error, "the two faces have different corner counts"); return false; }
	for (const auto& c : faces[0]->loop)
		for (const auto& d : faces[1]->loop)
			if (c.vertex == d.vertex) { fail(error, "the two faces share a vertex"); return false; }

	EditableMesh holes = in;
	holes.faces.erase(std::remove_if(holes.faces.begin(), holes.faces.end(),
		[&](const EditableFace& f) { return ids.count(f.id) != 0; }), holes.faces.end());
	holes.rebuildEdges();
	std::vector<uint32_t> edges;
	for (const EditableFace* f : faces)
		for (size_t i = 0; i < f->loop.size(); ++i) {
			const EditableEdge* e = holes.findEdge(f->loop[i].vertex, f->loop[(i + 1) % f->loop.size()].vertex);
			if (!e) { fail(error, "every edge of the faces needs a neighbouring face, so that the hole has an edge to bridge"); return false; }
			edges.push_back(e->id);
		}
	return bridgeEdges(holes, edges, out, error, newFaces);
}

bool dissolveElements(const EditableMesh& in, ElementKind kind, const std::vector<uint32_t>& ids, EditableMesh& out,
                      std::string* error, std::vector<uint32_t>* mergedFaces, size_t* skipped) {
	if (kind == ElementKind::Face) { fail(error, "dissolve works on edges or vertices (faces: use delete)"); return false; }
	if (ids.empty()) { fail(error, "no elements selected"); return false; }
	EditableMesh work = in;
	std::set<uint32_t> merged;
	size_t skippedCount = 0, done = 0;

	// Rotates a face's loop so that it starts at the corner of `vertex`.
	auto rotated = [](const EditableFace& f, uint32_t vertex, std::vector<EditableCorner>& loop) {
		loop.clear();
		size_t start = f.loop.size();
		for (size_t i = 0; i < f.loop.size(); ++i) if (f.loop[i].vertex == vertex) start = i;
		if (start == f.loop.size()) return false;
		for (size_t i = 0; i < f.loop.size(); ++i) loop.push_back(f.loop[(start + i) % f.loop.size()]);
		return true;
	};
	auto eraseFace = [&](uint32_t id) {
		work.faces.erase(std::remove_if(work.faces.begin(), work.faces.end(), [&](const EditableFace& f) { return f.id == id; }), work.faces.end());
		merged.erase(id);
	};
	auto findFace = [&](uint32_t id) -> EditableFace* {
		for (auto& f : work.faces) if (f.id == id) return &f;
		return nullptr;
	};

	std::vector<std::pair<uint32_t, uint32_t>> pairs;   // edges as vertex pairs (face ids change, vertex ids do not)
	if (kind == ElementKind::Edge) {
		for (uint32_t id : std::set<uint32_t>(ids.begin(), ids.end())) {
			const EditableEdge* e = nullptr;
			for (const auto& c : in.edges) if (c.id == id) { e = &c; break; }
			if (!e) { fail(error, "edge " + std::to_string(id) + " does not exist"); return false; }
			pairs.push_back({ e->a, e->b });
		}
		for (const auto& p : pairs) {
			std::vector<uint32_t> users;
			for (const auto& f : work.faces)
				for (size_t i = 0; i < f.loop.size(); ++i) {
					const uint32_t a = f.loop[i].vertex, b = f.loop[(i + 1) % f.loop.size()].vertex;
					if ((a == p.first && b == p.second) || (a == p.second && b == p.first)) users.push_back(f.id);
				}
			if (users.size() != 2) { ++skippedCount; continue; }
			EditableFace* f = findFace(users[0]);
			EditableFace* g = findFace(users[1]);
			if (f->loop.size() + g->loop.size() - 2 > 4) { ++skippedCount; continue; }
			// f runs a->b, g runs b->a (opposite, as validated): f rotated to start at b, g rotated to start at a.
			uint32_t a = p.first, b = p.second;
			for (size_t i = 0; i < f->loop.size(); ++i)
				if (f->loop[i].vertex == p.first && f->loop[(i + 1) % f->loop.size()].vertex == p.second) { a = p.first; b = p.second; break; }
				else if (f->loop[i].vertex == p.second && f->loop[(i + 1) % f->loop.size()].vertex == p.first) { a = p.second; b = p.first; break; }
			std::vector<EditableCorner> fl, gl;
			if (!rotated(*f, b, fl) || !rotated(*g, a, gl)) { ++skippedCount; continue; }
			// fl = [b, ..., a]; gl = [a, ..., b]: keep fl whole, then gl without its first (a) and last (b) corner.
			std::vector<EditableCorner> loop = fl;
			for (size_t i = 1; i + 1 < gl.size(); ++i) loop.push_back(gl[i]);
			const uint32_t keep = f->id;
			f->loop = std::move(loop);
			eraseFace(users[1]);
			merged.insert(keep);
			++done;
		}
	} else {
		for (uint32_t id : std::set<uint32_t>(ids.begin(), ids.end())) {
			if (!work.findVertex(id)) {
				if (!in.findVertex(id)) { fail(error, "vertex " + std::to_string(id) + " does not exist"); return false; }
				++skippedCount;   // already removed by an earlier dissolve
				continue;
			}
			// The fan of faces around the vertex, each as [v, p1, ..., pm].
			std::vector<std::pair<uint32_t, std::vector<EditableCorner>>> fan;
			for (const auto& f : work.faces) {
				std::vector<EditableCorner> loop;
				if (rotated(f, id, loop)) fan.push_back({ f.id, std::move(loop) });
			}
			if (fan.size() < 3) { ++skippedCount; continue; }   // a border vertex, or a vertex of just two faces
			// Chain the faces: the face after `i` starts its first neighbour where face i ends.
			std::vector<size_t> order{ 0 };
			std::set<size_t> used{ 0 };
			bool closed = false;
			while (true) {
				const uint32_t tail = fan[order.back()].second.back().vertex;
				size_t nextFace = fan.size();
				for (size_t j = 0; j < fan.size(); ++j)
					if (!used.count(j) && fan[j].second[1].vertex == tail) { nextFace = j; break; }
				if (nextFace == fan.size()) { closed = fan[order.front()].second[1].vertex == tail; break; }
				order.push_back(nextFace);
				used.insert(nextFace);
			}
			if (!closed || order.size() != fan.size()) { ++skippedCount; continue; }
			std::vector<EditableCorner> loop;
			for (size_t i : order) {
				const auto& l = fan[i].second;
				for (size_t k = 1; k + 1 < l.size(); ++k) loop.push_back(l[k]);
			}
			if (loop.size() < 3 || loop.size() > 4) { ++skippedCount; continue; }
			const uint32_t keep = fan[order.front()].first;
			findFace(keep)->loop = std::move(loop);
			for (size_t i = 1; i < order.size(); ++i) eraseFace(fan[order[i]].first);
			merged.insert(keep);
			work.vertices.erase(std::remove_if(work.vertices.begin(), work.vertices.end(), [&](const EditableVertex& v) { return v.id == id; }), work.vertices.end());
			++done;
		}
	}
	if (done == 0) { fail(error, "nothing could be dissolved (border elements, or the merged face would have more than four corners)"); return false; }
	work.rebuildEdges();
	if (!work.validate(error)) {
		if (error) *error = "the dissolve would produce an invalid mesh: " + *error;
		return false;
	}
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (mergedFaces) mergedFaces->assign(merged.begin(), merged.end());
	if (skipped) *skipped = skippedCount;
	return true;
}

} // namespace Phantom::MeshEdit
