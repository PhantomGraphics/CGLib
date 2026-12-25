// World-space variants of the operations, and affine transforms of a whole mesh.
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

bool worldVectorToLocal(const std::array<float, 3>& rotationEulerDeg, const std::array<float, 3>& scale,
                        const std::array<float, 3>& world, std::array<float, 3>& local, std::string* error) {
	for (float s : scale)
		if (!std::isfinite(s) || std::fabs(s) < 1e-12f) {
			fail(error, "the object has a zero scale on an axis, so a world-space offset cannot be applied; use space=local or fix the scale");
			return false;
		}
	const Mat3 r = rotationYXZ(rotationEulerDeg);
	for (int i = 0; i < 3; ++i) {
		// (R^T * world)[i] = sum_j R[j][i] * world[j]
		const double v = r[0][i] * world[0] + r[1][i] * world[1] + r[2][i] * world[2];
		local[i] = static_cast<float>(v / scale[i]);
	}
	return true;
}

namespace {
bool invertibleScale(const ObjectTransform& object, std::string* error) {
	for (float k : object.scale)
		if (!std::isfinite(k) || k == 0.f) { fail(error, "world-space mesh edit requires an invertible object transform"); return false; }
	return true;
}

// The object-space linear map that does `change` (a world-space linear map) on world positions: S^-1 * R^T * change * R * S.
std::array<double, 9> localLinear(const ObjectTransform& object, const Mat3& change) {
	const Mat3 r = rotationYXZ(object.rotationEulerDeg);
	Mat3 axes = r, inverse{};
	for (int row = 0; row < 3; ++row)
		for (int col = 0; col < 3; ++col) axes[row][col] = r[row][col] * object.scale[col];                      // R * S
	for (int row = 0; row < 3; ++row)
		for (int col = 0; col < 3; ++col) inverse[row][col] = r[col][row] / double(object.scale[row]);            // S^-1 * R^T
	const Mat3 local = mul(inverse, mul(change, axes));
	std::array<double, 9> linear{};
	for (int row = 0; row < 3; ++row)
		for (int col = 0; col < 3; ++col) linear[row * 3 + col] = local[row][col];
	return linear;
}
} // namespace

bool translateVerticesWorld(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& worldDelta, const ObjectTransform& object,
                            float proportionalRadius, Falloff falloff, EditableMesh& out, std::string* error, size_t* affected) {
	std::array<float, 3> local{};
	if (!worldVectorToLocal(object.rotationEulerDeg, object.scale, worldDelta, local, error)) return false;
	if (proportionalRadius > 0.f) return translateVerticesProportional(in, vertices, local, proportionalRadius, falloff, out, error, affected);
	return translateVertices(in, vertices, local, out, error);
}

bool rotateVerticesWorld(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& worldEulerDeg, const ObjectTransform& object,
                         EditableMesh& out, std::string* error) {
	if (!finite3(worldEulerDeg)) { fail(error, "the rotation is not finite"); return false; }
	if (!invertibleScale(object, error)) return false;
	std::array<float, 3> pivot{};
	if (!vertexCentroid(in, vertices, pivot)) { fail(error, "the selected vertices do not exist"); return false; }
	return transformVertices(in, vertices, localLinear(object, rotationYXZ(worldEulerDeg)), pivot, out, error);
}

bool scaleVerticesWorld(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& worldFactor, const ObjectTransform& object,
                        EditableMesh& out, std::string* error) {
	if (!finite3(worldFactor)) { fail(error, "the scale is not finite"); return false; }
	if (!invertibleScale(object, error)) return false;
	std::array<float, 3> pivot{};
	if (!vertexCentroid(in, vertices, pivot)) { fail(error, "the selected vertices do not exist"); return false; }
	const Mat3 change = {{ { worldFactor[0], 0, 0 }, { 0, worldFactor[1], 0 }, { 0, 0, worldFactor[2] } }};
	return transformVertices(in, vertices, localLinear(object, change), pivot, out, error);
}

bool transformMeshAffine(const EditableMesh& in, const std::array<float, 12>& affine, EditableMesh& out, std::string* error) {
	for (float f : affine)
		if (!std::isfinite(f)) { fail(error, "the transform is not finite"); return false; }
	double a[3][3], t[3];
	for (int i = 0; i < 3; ++i) { for (int j = 0; j < 3; ++j) a[i][j] = affine[i * 4 + j]; t[i] = affine[i * 4 + 3]; }
	// Cofactor matrix: (A^-1)^T = cofactor / det, which is the normal matrix.
	double cof[3][3];
	for (int i = 0; i < 3; ++i)
		for (int j = 0; j < 3; ++j) {
			const int i1 = (i + 1) % 3, i2 = (i + 2) % 3, j1 = (j + 1) % 3, j2 = (j + 2) % 3;
			cof[i][j] = a[i1][j1] * a[i2][j2] - a[i1][j2] * a[i2][j1];
		}
	const double det = a[0][0] * cof[0][0] + a[0][1] * cof[0][1] + a[0][2] * cof[0][2];
	if (!std::isfinite(det) || std::abs(det) < 1e-12) { fail(error, "the transform is singular (a zero scale)"); return false; }
	EditableMesh result = in;
	for (auto& v : result.vertices) {
		const double p[3] = { v.pos[0], v.pos[1], v.pos[2] };
		for (int i = 0; i < 3; ++i) v.pos[i] = static_cast<float>(a[i][0] * p[0] + a[i][1] * p[1] + a[i][2] * p[2] + t[i]);
	}
	for (auto& f : result.faces)
		for (auto& c : f.loop)
			if (c.hasNormal) {
				const double n[3] = { c.normal[0], c.normal[1], c.normal[2] };
				double m[3];
				for (int i = 0; i < 3; ++i) m[i] = (cof[i][0] * n[0] + cof[i][1] * n[1] + cof[i][2] * n[2]) / det;
				const double length = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
				if (length > 0.0) for (int i = 0; i < 3; ++i) c.normal[i] = static_cast<float>(m[i] / length);
			}
	if (det < 0.0) for (auto& f : result.faces) std::reverse(f.loop.begin(), f.loop.end());
	out = std::move(result);
	return true;
}

bool bevelEdgesWorld(const EditableMesh& in, const std::vector<uint32_t>& edgeIds, float worldWidth, const ObjectTransform& object, EditableMesh& out,
                     std::string* error, std::vector<uint32_t>* createdFaces) {
	if (!std::isfinite(worldWidth)) { fail(error, "mesh bevel requires width=<number>"); return false; }
	if (!invertibleScale(object, error)) return false;
	const Mat3 r = rotationYXZ(object.rotationEulerDeg);
	Mat3 toWorld{}, toLocal{};
	for (int row = 0; row < 3; ++row)
		for (int col = 0; col < 3; ++col) {
			toWorld[row][col] = r[row][col] * object.scale[col];                    // R * S
			toLocal[row][col] = r[col][row] / double(object.scale[row]);            // S^-1 * R^T
		}
	const bool reflected = double(object.scale[0]) * object.scale[1] * object.scale[2] < 0.0;   // det(R) = 1
	const auto map = [](EditableMesh& m, const Mat3& matrix) {
		for (auto& v : m.vertices) {
			const double p[3] = { v.pos[0], v.pos[1], v.pos[2] };
			for (int i = 0; i < 3; ++i) v.pos[i] = static_cast<float>(matrix[i][0] * p[0] + matrix[i][1] * p[1] + matrix[i][2] * p[2]);
		}
	};
	EditableMesh measured = in;
	map(measured, toWorld);
	if (reflected) for (auto& f : measured.faces) std::reverse(f.loop.begin(), f.loop.end());
	EditableMesh result;
	if (!bevelEdges(measured, edgeIds, worldWidth, result, error, createdFaces)) return false;
	map(result, toLocal);
	if (reflected) for (auto& f : result.faces) std::reverse(f.loop.begin(), f.loop.end());
	if (!result.validate(error)) return false;
	out = std::move(result);
	return true;
}

bool extrudeFacesWorld(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float worldDistance, const ObjectTransform& object, EditableMesh& out,
                       std::string* error, size_t* sideFaces) {
	if (!std::isfinite(worldDistance)) { fail(error, "distance must be a number"); return false; }
	if (!invertibleScale(object, error)) return false;
	const EditableFace* face = faceIds.empty() ? nullptr : in.findFace(faceIds.front());
	float n[3] = { 0.f, 0.f, 0.f };
	if (!face || newellNormal(in, *face, n) <= 0.f) { fail(error, "the selected face has no normal"); return false; }
	const double len = std::sqrt(double(n[0]) * n[0] + double(n[1]) * n[1] + double(n[2]) * n[2]);
	const auto& sc = object.scale;
	const double fx = n[0] / len / sc[0], fy = n[1] / len / sc[1], fz = n[2] / len / sc[2];
	const float factor = static_cast<float>(std::sqrt(fx * fx + fy * fy + fz * fz));
	const float localDistance = worldDistance * factor;
	if (!std::isfinite(localDistance) || localDistance == 0.f) { fail(error, "the world-space extrude distance cannot be applied to this transform"); return false; }
	double correction[3] = {};
	for (int k = 0; k < 3; ++k)
		correction[k] = double(worldDistance) * (n[k] / len) / (double(sc[k]) * sc[k] * factor) - double(localDistance) * n[k] / len;
	EditableMesh result;
	if (!extrudeFaces(in, faceIds, localDistance, result, error, sideFaces)) return false;
	// Region face IDs survive extrusion; their vertices include both copied boundary vertices and moved interior vertices. Correct each only once.
	std::set<uint32_t> top;
	for (uint32_t id : faceIds)
		for (const auto& c : result.findFace(id)->loop) top.insert(c.vertex);
	for (auto& v : result.vertices) if (top.count(v.id))
		for (int k = 0; k < 3; ++k) v.pos[k] = static_cast<float>(v.pos[k] + correction[k]);
	if (!result.validate(error)) return false;
	out = std::move(result);
	return true;
}

bool knifePlaneWorld(const EditableMesh& in, const std::array<float, 3>& pointFromOrigin, const std::array<float, 3>& worldNormal, const ObjectTransform& object,
                     EditableMesh& out, std::string* error, std::vector<uint32_t>* cutVertices, size_t* splitFaces) {
	if (!finite3(pointFromOrigin) || !finite3(worldNormal)) { fail(error, "the knife plane is not finite"); return false; }
	std::array<float, 3> localPoint{}, localNormal{};
	if (!worldVectorToLocal(object.rotationEulerDeg, object.scale, pointFromOrigin, localPoint, error) ||
	    !worldVectorToLocal(object.rotationEulerDeg, object.scale, worldNormal, localNormal, error))
		return false;
	for (int i = 0; i < 3; ++i) localNormal[i] *= object.scale[i] * object.scale[i];
	return knifePlane(in, localPoint, localNormal, out, error, cutVertices, splitFaces);
}

} // namespace Phantom::MeshEdit
