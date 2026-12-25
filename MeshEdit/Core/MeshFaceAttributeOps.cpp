// Per-face attributes: UVs, seams, material slots, shading.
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

bool unwrapFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float angleDeg, float margin, EditableMesh& out,
                 std::string* error, size_t* charts) {
	if (faceIds.empty()) { fail(error, "no faces selected"); return false; }
	if (!std::isfinite(margin) || margin < 0.f || margin > 0.25f) { fail(error, "the margin must be between 0 and 0.25"); return false; }
	std::vector<detail::FaceChart> split;
	if (!detail::splitCharts(in, faceIds, angleDeg, split, error, true)) return false;

	struct Chart {
		std::vector<uint32_t> faces;
		std::array<double, 3> n{ 0, 0, 0 };
		double u[3]{}, v[3]{};
		double minU = 0, minV = 0;
	};
	std::vector<Chart> list;
	for (auto& s : split) list.push_back({ std::move(s.faces), s.normal });

	// Planar projection per chart. u = ref x n, v = n x u (u x v = n: the chart reads upright and unmirrored from outside).
	std::vector<detail::PackRect> rects;
	for (auto& c : list) {
		double len = std::sqrt(c.n[0] * c.n[0] + c.n[1] * c.n[1] + c.n[2] * c.n[2]);
		if (!(len > 1e-12)) {   // opposite faces cancel out: project along the first face
			float n[3];
			const float twice = newellNormal(in, *in.findFace(c.faces[0]), n);
			c.n = { n[0] / twice, n[1] / twice, n[2] / twice };
			len = 1.0;
		}
		for (int k = 0; k < 3; ++k) c.n[k] /= len;
		double ref[3] = { 0, 1, 0 };
		if (std::fabs(c.n[1]) > 0.9) { ref[1] = 0; ref[2] = 1; }
		double u[3] = { ref[1] * c.n[2] - ref[2] * c.n[1], ref[2] * c.n[0] - ref[0] * c.n[2], ref[0] * c.n[1] - ref[1] * c.n[0] };
		const double ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
		for (int k = 0; k < 3; ++k) c.u[k] = u[k] / ul;
		c.v[0] = c.n[1] * c.u[2] - c.n[2] * c.u[1];
		c.v[1] = c.n[2] * c.u[0] - c.n[0] * c.u[2];
		c.v[2] = c.n[0] * c.u[1] - c.n[1] * c.u[0];
		double lo[2] = { 1e300, 1e300 }, hi[2] = { -1e300, -1e300 };
		for (uint32_t fid : c.faces)
			for (const auto& corner : in.findFace(fid)->loop) {
				const EditableVertex* p = in.findVertex(corner.vertex);
				const double s = p->pos[0] * c.u[0] + p->pos[1] * c.u[1] + p->pos[2] * c.u[2];
				const double t = p->pos[0] * c.v[0] + p->pos[1] * c.v[1] + p->pos[2] * c.v[2];
				lo[0] = std::min(lo[0], s); hi[0] = std::max(hi[0], s);
				lo[1] = std::min(lo[1], t); hi[1] = std::max(hi[1], t);
			}
		c.minU = lo[0]; c.minV = lo[1];
		rects.push_back({ hi[0] - lo[0], hi[1] - lo[1] });
	}

	const double scale = detail::shelfPack(rects, margin);

	EditableMesh work = in;
	std::map<uint32_t, const Chart*> chartOf;
	std::map<uint32_t, const detail::PackRect*> rectOf;
	for (size_t i = 0; i < list.size(); ++i) for (uint32_t fid : list[i].faces) { chartOf[fid] = &list[i]; rectOf[fid] = &rects[i]; }
	for (auto& f : work.faces) {
		auto it = chartOf.find(f.id);
		if (it == chartOf.end()) continue;
		const Chart& c = *it->second;
		const detail::PackRect& r = *rectOf[f.id];
		for (auto& corner : f.loop) {
			const EditableVertex* p = in.findVertex(corner.vertex);
			const double s = p->pos[0] * c.u[0] + p->pos[1] * c.u[1] + p->pos[2] * c.u[2];
			const double t = p->pos[0] * c.v[0] + p->pos[1] * c.v[1] + p->pos[2] * c.v[2];
			corner.uv[0] = float((r.x + (s - c.minU)) * scale);
			corner.uv[1] = float((r.y + (t - c.minV)) * scale);
		}
	}
	if (!work.validate(error)) return false;
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (charts) *charts = list.size();
	return true;
}

bool markSeams(const EditableMesh& in, const std::vector<uint32_t>& edgeIds, bool mark, EditableMesh& out,
               std::string* error, size_t* changed) {
	if (edgeIds.empty()) { fail(error, "no edges selected"); return false; }
	EditableMesh work = in;
	size_t count = 0;
	for (uint32_t id : std::set<uint32_t>(edgeIds.begin(), edgeIds.end())) {
		const EditableEdge* e = nullptr;
		for (const auto& cand : work.edges) if (cand.id == id) { e = &cand; break; }
		if (!e) { fail(error, "edge " + std::to_string(id) + " does not exist"); return false; }
		const std::pair<uint32_t, uint32_t> key{ e->a, e->b };
		auto it = std::lower_bound(work.seams.begin(), work.seams.end(), key);
		const bool present = it != work.seams.end() && *it == key;
		if (mark && !present) { work.seams.insert(it, key); ++count; }
		else if (!mark && present) { work.seams.erase(it); ++count; }
	}
	if (count == 0) { fail(error, mark ? "the selected edges are already seams" : "none of the selected edges is a seam"); return false; }
	work.revision = nextEditableRevision();   // caches keyed on the revision (the edit overlay) must redraw the seams
	out = std::move(work);
	if (changed) *changed = count;
	return true;
}

bool assignMaterial(const EditableMesh& in, const std::vector<uint32_t>& faceIds, uint32_t slot, EditableMesh& out,
                    std::string* error, size_t* changed) {
	if (faceIds.empty()) { fail(error, "no faces selected"); return false; }
	const std::set<uint32_t> wanted(faceIds.begin(), faceIds.end());
	EditableMesh work = in;
	size_t found = 0, count = 0;
	for (auto& f : work.faces) {
		if (!wanted.count(f.id)) continue;
		++found;
		if (f.material != slot) { f.material = slot; ++count; }
	}
	if (found != wanted.size()) {
		for (uint32_t id : wanted) {
			bool exists = false;
			for (const auto& f : in.faces) if (f.id == id) { exists = true; break; }
			if (!exists) { fail(error, "face " + std::to_string(id) + " does not exist"); return false; }
		}
	}
	if (count > 0) work.revision = nextEditableRevision();   // a changed slot must redraw (the render mesh is split by slot)
	out = std::move(work);
	if (changed) *changed = count;
	return true;
}

bool transformFaceUvs(const EditableMesh& in, const std::vector<uint32_t>& faceIds, UvTransform mode, float a, float b, EditableMesh& out,
                      std::string* error) {
	if (faceIds.empty()) { fail(error, "no faces selected"); return false; }
	if (!std::isfinite(a) || !std::isfinite(b)) { fail(error, "the UV parameters must be finite"); return false; }
	if (mode == UvTransform::Scale && (a == 0.f || b == 0.f)) { fail(error, "uv scale factors must not be zero"); return false; }
	const std::set<uint32_t> selected(faceIds.begin(), faceIds.end());
	EditableMesh work = in;
	float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f };
	size_t found = 0;
	for (const auto& f : work.faces) {
		if (!selected.count(f.id)) continue;
		++found;
		for (const auto& c : f.loop)
			for (int k = 0; k < 2; ++k) { lo[k] = std::min(lo[k], c.uv[k]); hi[k] = std::max(hi[k], c.uv[k]); }
	}
	if (found != selected.size()) { fail(error, "a selected face does not exist"); return false; }
	const float pu = 0.5f * (lo[0] + hi[0]), pv = 0.5f * (lo[1] + hi[1]);
	const float rad = (mode == UvTransform::Rotate ? a : 0.f) * 3.14159265358979f / 180.f, cs = std::cos(rad), sn = std::sin(rad);
	for (auto& f : work.faces) {
		if (!selected.count(f.id)) continue;
		for (auto& c : f.loop) {
			if (mode == UvTransform::Move) { c.uv[0] += a; c.uv[1] += b; }
			else if (mode == UvTransform::Rotate) {
				const float x = c.uv[0] - pu, y = c.uv[1] - pv;
				c.uv[0] = pu + x * cs - y * sn;
				c.uv[1] = pv + x * sn + y * cs;
			} else {
				c.uv[0] = pu + (c.uv[0] - pu) * a;
				c.uv[1] = pv + (c.uv[1] - pv) * b;
			}
		}
	}
	work.revision = nextEditableRevision();
	out = std::move(work);
	return true;
}

bool shadeFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, bool smooth, float angleDeg, EditableMesh& out,
                std::string* error, size_t* changedCorners) {
	if (faceIds.empty()) { fail(error, "no faces selected"); return false; }
	if (!std::isfinite(angleDeg) || angleDeg < 0.f || angleDeg > 180.f) { fail(error, "the smoothing angle must be between 0 and 180 degrees"); return false; }
	const std::set<uint32_t> selected(faceIds.begin(), faceIds.end());
	for (uint32_t id : selected)
		if (!in.findFace(id)) { fail(error, "face " + std::to_string(id) + " does not exist"); return false; }

	EditableMesh work = in;
	size_t changed = 0;
	if (!smooth) {
		for (auto& f : work.faces) {
			if (!selected.count(f.id)) continue;
			for (auto& c : f.loop)
				if (c.hasNormal) { c.hasNormal = false; c.normal[0] = c.normal[1] = c.normal[2] = 0.f; ++changed; }
		}
	} else {
		// Area-weighted face normals (Newell vector: length = twice the area), then per corner the average of the faces at
		// that vertex whose normal is within the angle of this face's own normal (180 = fully smooth, small = keeps creases).
		std::map<uint32_t, std::array<double, 3>> areaNormal;
		std::map<uint32_t, std::vector<uint32_t>> facesAt;
		for (const auto& f : in.faces) {
			std::array<double, 3> n{ 0, 0, 0 };
			for (size_t i = 0; i < f.loop.size(); ++i) {
				const EditableVertex* p = in.findVertex(f.loop[i].vertex);
				const EditableVertex* q = in.findVertex(f.loop[(i + 1) % f.loop.size()].vertex);
				n[0] += (double(p->pos[1]) - q->pos[1]) * (double(p->pos[2]) + q->pos[2]);
				n[1] += (double(p->pos[2]) - q->pos[2]) * (double(p->pos[0]) + q->pos[0]);
				n[2] += (double(p->pos[0]) - q->pos[0]) * (double(p->pos[1]) + q->pos[1]);
				facesAt[f.loop[i].vertex].push_back(f.id);
			}
			areaNormal[f.id] = n;
		}
		const double kPi = 3.14159265358979323846;
		const double limit = std::cos(double(angleDeg) * kPi / 180.0) - 1e-9;
		auto length = [](const std::array<double, 3>& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
		for (auto& f : work.faces) {
			if (!selected.count(f.id)) continue;
			const auto& own = areaNormal[f.id];
			const double ownLen = length(own);
			if (!(ownLen > 1e-12)) continue;
			for (auto& c : f.loop) {
				std::array<double, 3> sum{ 0, 0, 0 };
				for (uint32_t gid : facesAt[c.vertex]) {
					const auto& g = areaNormal[gid];
					const double gl = length(g);
					if (!(gl > 1e-12)) continue;
					if ((own[0] * g[0] + own[1] * g[1] + own[2] * g[2]) / (ownLen * gl) < limit) continue;
					for (int k = 0; k < 3; ++k) sum[k] += g[k];
				}
				const double len = length(sum);
				const bool before = c.hasNormal;
				float prev[3] = { c.normal[0], c.normal[1], c.normal[2] };
				if (!(len > 1e-12) || (sum[0] * own[0] + sum[1] * own[1] + sum[2] * own[2]) / (len * ownLen) > 0.99999) {
					c.hasNormal = false;  // identical to the flat normal: keep deriving it
					c.normal[0] = c.normal[1] = c.normal[2] = 0.f;
				} else {
					c.hasNormal = true;
					for (int k = 0; k < 3; ++k) c.normal[k] = float(sum[k] / len);
				}
				if (before != c.hasNormal || (c.hasNormal && (prev[0] != c.normal[0] || prev[1] != c.normal[1] || prev[2] != c.normal[2]))) ++changed;
			}
		}
	}
	if (!work.validate(error)) return false;
	work.revision = nextEditableRevision();
	out = std::move(work);
	if (changedCorners) *changedCorners = changed;
	return true;
}

} // namespace Phantom::MeshEdit
