#pragma once
// Helpers shared by the MeshEditOperations implementation files. Not part of the public API.
#include "EditableMesh.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace Phantom::MeshEdit::detail {

inline void fail(std::string* error, const std::string& message) {
	if (error) *error = message;
}

inline bool finite3(const std::array<float, 3>& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

using Mat3 = std::array<std::array<double, 3>, 3>;

inline Mat3 mul(const Mat3& a, const Mat3& b) {
	Mat3 r{};
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j)
			for (int k = 0; k < 3; ++k) r[i][j] += a[i][k] * b[k][j];
	return r;
}

// R = Ry * Rx * Rz, the same order as the object transform (glm::eulerAngleYXZ).
inline Mat3 rotationYXZ(const std::array<float, 3>& deg) {
	const double kDeg = 3.14159265358979323846 / 180.0;
	const double x = deg[0] * kDeg, y = deg[1] * kDeg, z = deg[2] * kDeg;
	const double cx = std::cos(x), sx = std::sin(x), cy = std::cos(y), sy = std::sin(y), cz = std::cos(z), sz = std::sin(z);
	const Mat3 rx = {{ { 1, 0, 0 }, { 0, cx, -sx }, { 0, sx, cx } }};
	const Mat3 ry = {{ { cy, 0, sy }, { 0, 1, 0 }, { -sy, 0, cy } }};
	const Mat3 rz = {{ { cz, -sz, 0 }, { sz, cz, 0 }, { 0, 0, 1 } }};
	return mul(mul(ry, rx), rz);
}

// Applies `edit(position)` to every listed vertex of a copy, then validates and stamps a new revision.
template <typename Edit>
bool editVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, EditableMesh& out, std::string* error,
                  Edit edit) {
	if (vertices.empty()) { fail(error, "no vertices selected"); return false; }
	EditableMesh work = in;
	for (uint32_t id : vertices) {
		auto it = std::lower_bound(work.vertices.begin(), work.vertices.end(), id,
		                           [](const EditableVertex& v, uint32_t value) { return v.id < value; });
		if (it == work.vertices.end() || it->id != id) { fail(error, "vertex " + std::to_string(id) + " does not exist"); return false; }
		edit(it->pos);
		if (!std::isfinite(it->pos[0]) || !std::isfinite(it->pos[1]) || !std::isfinite(it->pos[2])) {
			fail(error, "the result has a non-finite coordinate");
			return false;
		}
	}
	// Only positions changed (`work` is a copy of a validated mesh), so topology need not be re-checked.
	if (!work.validateGeometry(error)) return false;
	work.revision = nextEditableRevision();
	out = std::move(work);
	return true;
}


} // namespace Phantom::MeshEdit::detail
