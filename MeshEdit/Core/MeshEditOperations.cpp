// Element queries: kinds, ids, and the vertices behind a selection.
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

const char* elementKindName(ElementKind kind) {
	switch (kind) {
	case ElementKind::Vertex: return "vertex";
	case ElementKind::Edge:   return "edge";
	case ElementKind::Face:   return "face";
	}
	return "vertex";
}

bool elementKindFromName(const std::string& name, ElementKind& out) {
	std::string l = name;
	for (auto& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	if (l == "vertex" || l == "vertices") { out = ElementKind::Vertex; return true; }
	if (l == "edge" || l == "edges")      { out = ElementKind::Edge;   return true; }
	if (l == "face" || l == "faces")      { out = ElementKind::Face;   return true; }
	return false;
}

bool hasElement(const EditableMesh& mesh, ElementKind kind, uint32_t id) {
	switch (kind) {
	case ElementKind::Vertex: return mesh.findVertex(id) != nullptr;
	case ElementKind::Face:   return mesh.findFace(id) != nullptr;
	case ElementKind::Edge:
		for (const auto& e : mesh.edges) if (e.id == id) return true;
		return false;
	}
	return false;
}

std::vector<uint32_t> allElementIds(const EditableMesh& mesh, ElementKind kind) {
	std::vector<uint32_t> ids;
	switch (kind) {
	case ElementKind::Vertex: for (const auto& v : mesh.vertices) ids.push_back(v.id); break;
	case ElementKind::Face:   for (const auto& f : mesh.faces) ids.push_back(f.id); break;
	case ElementKind::Edge:   for (const auto& e : mesh.edges) ids.push_back(e.id); break;
	}
	std::sort(ids.begin(), ids.end());
	return ids;
}

bool elementsToVertices(const EditableMesh& mesh, ElementKind kind, const std::vector<uint32_t>& ids,
                        std::vector<uint32_t>& vertices, std::string* error) {
	std::set<uint32_t> set;
	for (uint32_t id : ids) {
		switch (kind) {
		case ElementKind::Vertex:
			if (!mesh.findVertex(id)) { fail(error, "vertex " + std::to_string(id) + " does not exist"); return false; }
			set.insert(id);
			break;
		case ElementKind::Face: {
			const EditableFace* f = mesh.findFace(id);
			if (!f) { fail(error, "face " + std::to_string(id) + " does not exist"); return false; }
			for (const auto& c : f->loop) set.insert(c.vertex);
			break;
		}
		case ElementKind::Edge: {
			bool found = false;
			for (const auto& e : mesh.edges)
				if (e.id == id) { set.insert(e.a); set.insert(e.b); found = true; break; }
			if (!found) { fail(error, "edge " + std::to_string(id) + " does not exist"); return false; }
			break;
		}
		}
	}
	vertices.assign(set.begin(), set.end());
	return true;
}

bool vertexCentroid(const EditableMesh& mesh, const std::vector<uint32_t>& vertices, std::array<float, 3>& out) {
	if (vertices.empty()) return false;
	double sum[3] = { 0, 0, 0 };
	for (uint32_t id : vertices) {
		const EditableVertex* v = mesh.findVertex(id);
		if (!v) return false;
		for (int k = 0; k < 3; ++k) sum[k] += v->pos[k];
	}
	for (int k = 0; k < 3; ++k) out[k] = static_cast<float>(sum[k] / vertices.size());
	return true;
}

} // namespace Phantom::MeshEdit
