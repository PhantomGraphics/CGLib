#pragma once
// Pure shape operations on an EditableMesh (docs/todo/PLAN_phantomstudio_mesh_editing.md section 3.3/3.4).
// Every operation reads an immutable input and produces a NEW validated mesh (fresh revision); on failure the output is
// untouched and *error says why. No exceptions, no scene types.
#include "EditableMesh.h"
#include <array>
#include <string>
#include <vector>

namespace Phantom::MeshEdit {

	enum class ElementKind { Vertex, Edge, Face };

	const char* elementKindName(ElementKind kind);
	bool        elementKindFromName(const std::string& name, ElementKind& out);  // vertex|edge|face (case-insensitive)

	// True if `id` names an element of `kind` in `mesh`.
	bool hasElement(const EditableMesh& mesh, ElementKind kind, uint32_t id);
	// All element ids of `kind`, ascending.
	std::vector<uint32_t> allElementIds(const EditableMesh& mesh, ElementKind kind);

	// Expands a selection of edges / faces to the (sorted, unique) vertices they touch. False with *error if an id is missing.
	bool elementsToVertices(const EditableMesh& mesh, ElementKind kind, const std::vector<uint32_t>& ids,
	                        std::vector<uint32_t>& vertices, std::string* error = nullptr);

	// Mean position of the given vertices (the initial pivot). False if the set is empty or references a missing vertex.
	bool vertexCentroid(const EditableMesh& mesh, const std::vector<uint32_t>& vertices, std::array<float, 3>& out);

	// Moves the vertices by `delta` (object-local). Topology, ids and attributes are unchanged.
	bool translateVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& delta,
	                       EditableMesh& out, std::string* error = nullptr);
	// Proportional editing: moves the vertices by `delta` and every other vertex within `radius` (straight-line distance to the
	// nearest moved vertex) by `delta` times a falloff weight that is 1 at the selection and 0 at the radius.
	enum class Falloff { Smooth, Linear, Sharp, Constant };
	double falloffWeight(Falloff falloff, double normalizedDistance);
	bool falloffFromName(const std::string& name, Falloff& out);   // smooth|linear|sharp|constant (case-insensitive)
	// *affected (optional) receives how many vertices outside the selection moved.
	bool translateVerticesProportional(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& delta,
	                                   float radius, Falloff falloff, EditableMesh& out, std::string* error = nullptr,
	                                   size_t* affected = nullptr);
	// Rotates the vertices about `pivot` by Euler angles in degrees (applied Y, then X, then Z like object rotation: R = Ry*Rx*Rz).
	bool rotateVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& eulerDeg,
	                    const std::array<float, 3>& pivot, EditableMesh& out, std::string* error = nullptr);
	// Scales the vertices about `pivot` per axis (object-local axes).
	bool scaleVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& factor,
	                   const std::array<float, 3>& pivot, EditableMesh& out, std::string* error = nullptr);

	// Applies a row-major linear map about pivot. Supports shear from conjugating a world-space edit by a non-uniform object scale.
	// Keeps topology, ids, UVs and materials; clears authored normals on affected faces so the deformed surface derives fresh normals.
	bool transformVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<double, 9>& linear,
	                       const std::array<float, 3>& pivot, EditableMesh& out, std::string* error = nullptr);

	// Extrudes a connected, coplanar region of faces along its normal by `distance` (negative = into the solid).
	// Vertices on the region boundary are duplicated (the region's faces move onto the copies and keep their ids and UVs,
	// so the selection stays valid); vertices strictly inside the region are moved. One quad side wall is created per
	// boundary edge (UV: u = edge length, v = |distance|). Rejects: empty/missing faces, zero or non-finite distance,
	// a region that is not coplanar / not connected / has no boundary (the whole closed mesh) / pinches at a vertex.
	// *sideFaces (optional) receives the number of wall faces created.
	bool extrudeFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float distance, EditableMesh& out,
	                  std::string* error = nullptr, size_t* sideFaces = nullptr);

	// Insets a connected, coplanar region of faces: the boundary is shrunk toward the inside by `thickness` (> 0, mitered
	// corners) and one coplanar ring quad is created per boundary edge. `depth` (default 0) additionally moves the inner
	// region along its normal, like an extrude. The region's faces keep their ids and UVs (so the selection stays valid and
	// is the inner region). Same rejections as extrudeFaces, plus a thickness that would invert a face, or a corner too
	// sharp to miter. *ringFaces (optional) receives the number of ring faces created.
	bool insetFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float thickness, float depth, EditableMesh& out,
	                std::string* error = nullptr, size_t* ringFaces = nullptr);

	// Bevels interior edges with one flat segment: each edge is replaced by a quad of the given `width` measured on the two
	// adjacent faces (the new edges slide along the faces' other boundary edges, so a cube edge gets a flat chamfer).
	// Supports separate edges, or ALL edges of a closed convex mesh with exactly three faces per vertex (box-like corners).
	// The all-edge form creates an inset face, edge strips and triangular corner caps; the width must fit every face.
	// For separate edges both endpoints must have three faces and slides along a shared edge must fit. The third face gains a corner
	// and is split into quads/triangles when it would exceed four. The old endpoints are removed; ids are never reused.
	// *bevelFaces (optional) receives the ids of the new bevel quads.
	bool bevelEdges(const EditableMesh& in, const std::vector<uint32_t>& edgeIds, float width, EditableMesh& out,
	                std::string* error = nullptr, std::vector<uint32_t>* bevelFaces = nullptr);

	// Cuts the quad ring through `edgeId`: every edge of the ring (the edge, then the opposite edge of each quad, in both
	// directions until the ring closes or reaches a mesh border) gets a new vertex at `factor` (0..1, measured consistently
	// from one side of the ring, 0.5 = middle), and every quad of the ring is split into two quads. UVs are interpolated.
	// Rejects a ring that meets a non-quad face (it would leave a T-junction) and a position outside (0, 1).
	// *newVertices (optional) receives the new vertex ids, *splitFaces the number of quads split.
	bool loopCut(const EditableMesh& in, uint32_t edgeId, float factor, EditableMesh& out, std::string* error = nullptr,
	             std::vector<uint32_t>* newVertices = nullptr, size_t* splitFaces = nullptr);

	// Knife: cuts the whole mesh along the plane through `point` with `normal` (object-local). Every edge the plane crosses gets
	// a vertex (shared by the faces on both sides, with UV and normal interpolated per corner) and every face it crosses is
	// split along the cut into two pieces; a piece with five corners becomes a quad and a triangle, so faces stay 3..4 corners.
	// Vertices that already lie on the plane are used as they are. *cutVertices receives every vertex on the cut.
	// Fails -- `out` untouched -- when the plane crosses nothing or meets a face in more than two places (a non-convex face).
	bool knifePlane(const EditableMesh& in, const std::array<float, 3>& point, const std::array<float, 3>& normal, EditableMesh& out,
	                std::string* error = nullptr, std::vector<uint32_t>* cutVertices = nullptr, size_t* splitFaces = nullptr);

	// Sets the shading of the selected faces' corners. flat: drops the stored normals so the face normal is derived (and
	// follows later vertex edits). smooth: stores at every corner the area-weighted average normal of the faces around that
	// vertex whose normal is within `angleDeg` of this face's own (180 = fully smooth, smaller keeps creases). Smooth normals
	// are a snapshot: moving vertices does not update them, run smooth again. Geometry, UV and topology are unchanged.
	// *changedCorners (optional) receives how many corners changed.
	bool shadeFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, bool smooth, float angleDeg, EditableMesh& out,
	                std::string* error = nullptr, size_t* changedCorners = nullptr);

	// Automatic UV unwrap of the selected faces. The faces are split into charts (connected through shared edges while each
	// face stays within `angleDeg` of the chart's average normal), each chart is projected flat onto its average plane
	// (u runs along the world axis most perpendicular to the normal, so a box face comes out upright), and all charts are
	// packed into the unit square with one common scale (equal texel density) and a gap of `margin` (fraction of the packed
	// size). Only the selected faces' corner UVs change; geometry and topology do not. UV seams appear between charts.
	// *charts (optional) receives the number of charts.
	bool unwrapFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float angleDeg, float margin, EditableMesh& out,
	                 std::string* error = nullptr, size_t* charts = nullptr);

	// Marks (or clears) the selected edges as UV seams for unwrapFaces. Geometry and topology do not change (the revision is
	// renewed so caches redraw); *changed receives how many edges changed state. Fails if an id does not exist or nothing would change.
	bool markSeams(const EditableMesh& in, const std::vector<uint32_t>& edgeIds, bool mark, EditableMesh& out,
	               std::string* error = nullptr, size_t* changed = nullptr);

	// Gives the selected faces the material slot `slot` (EditableFace::material). The module does not know how many slots the object has: the caller checks that.
	// Geometry and topology do not change; the revision is renewed only when a face changed. *changed receives how many faces changed slot (0 = every face already had
	// it: `out` is an unchanged copy). Fails -- `out` untouched -- when no face is selected or an id does not exist.
	bool assignMaterial(const EditableMesh& in, const std::vector<uint32_t>& faceIds, uint32_t slot, EditableMesh& out,
	                    std::string* error = nullptr, size_t* changed = nullptr);

	// Edits the corner UVs of the selected faces about the centre of their UV bounds. Move adds (a, b) to every UV; Rotate turns them by `a` degrees
	// (counter-clockwise); Scale multiplies the offset from the centre by (a, b). Geometry, topology and the other faces are untouched; the revision is renewed.
	// Fails -- `out` untouched -- when a selected face does not exist, no face is selected, or a parameter is not finite (a scale factor of 0 is refused too).
	enum class UvTransform { Move, Rotate, Scale };
	bool transformFaceUvs(const EditableMesh& in, const std::vector<uint32_t>& faceIds, UvTransform mode, float a, float b, EditableMesh& out,
	                      std::string* error = nullptr);

	// Deletes the selected elements together with the faces that depend on them: a face deletes itself; an edge deletes the
	// faces using it; a vertex deletes the faces around it. Vertices left without any face are removed too (a face delete
	// never leaves isolated vertices behind that it created). The result may be empty. Ids are never reused.
	// *removedFaces / *removedVertices (optional) receive the counts.
	bool deleteElements(const EditableMesh& in, ElementKind kind, const std::vector<uint32_t>& ids, EditableMesh& out,
	                    std::string* error = nullptr, size_t* removedFaces = nullptr, size_t* removedVertices = nullptr);

	enum class MergeTarget { Center, First, Last };  // centroid / position of the lowest id / position of the highest id
	bool mergeTargetFromName(const std::string& name, MergeTarget& out);  // center|first|last (case-insensitive)

	// Collapses `vertices` (>= 2) into one vertex placed per `target`; the survivor is the lowest id. Faces keep their
	// corners' UVs; a face that loses a corner becomes a triangle, a face that collapses to fewer than 3 distinct
	// vertices is removed, and vertices left without faces are dropped. Rejects a merge whose result is not a valid
	// manifold (e.g. it would make an edge shared by three faces).
	bool mergeVertices(const EditableMesh& in, const std::vector<uint32_t>& vertices, MergeTarget target, EditableMesh& out,
	                   std::string* error = nullptr, size_t* removedFaces = nullptr);

	// Merges vertices that lie within `distance` of each other (grouped transitively, each group merged at its centre, like
	// mergeVertices). `vertices` limits the candidates; empty = every vertex. A group that would make the mesh invalid is left
	// alone (counted in *skippedGroups). False -- `out` untouched -- when nothing could be merged.
	bool mergeByDistance(const EditableMesh& in, const std::vector<uint32_t>& vertices, float distance, EditableMesh& out,
	                     std::string* error = nullptr, size_t* mergedVertices = nullptr, size_t* skippedGroups = nullptr);

	// Bridge: joins two boundary edge loops (or two open boundary chains) of the same length with one quad per edge pair.
	// Every selected edge must be a boundary edge (used by one face). The selection must form exactly two chains that are both
	// closed or both open, with the same edge count, and that share no vertex. The new quads run opposite to the faces that own
	// the boundary edges, so the result stays consistently oriented; closed loops are matched at the rotation that minimises
	// the total distance between paired vertices. Each new corner takes its UV from the adjacent face's corner at that vertex.
	// *newFaces (optional) receives the ids of the created quads.
	bool bridgeEdges(const EditableMesh& in, const std::vector<uint32_t>& edgeIds, EditableMesh& out, std::string* error = nullptr,
	                 std::vector<uint32_t>* newFaces = nullptr);

	// Bridge between two faces: removes both (they need the same corner count and must not share a vertex) and bridges the
	// holes they leave. Every edge of both faces must have a neighbouring face, so that it becomes a boundary edge.
	bool bridgeFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, EditableMesh& out, std::string* error = nullptr,
	                 std::vector<uint32_t>* newFaces = nullptr);

	// Dissolve: removes edges or vertices by merging the faces around them into one, keeping the surface shape. Faces are limited
	// to 3..4 corners, so only merges whose result fits are done: an edge joins its two faces (two triangles -> a quad); an
	// interior vertex joins the whole fan of faces around it (a fan of triangles of up to four faces, or a mix that still ends
	// with <= 4 outer corners). Edges / vertices that cannot be dissolved (border, too many corners, non-manifold) are skipped
	// and counted in *skipped. The merged face keeps the id of its first face and that face's corner attributes.
	// Fails -- `out` untouched -- when nothing could be dissolved. *mergedFaces receives the ids of the resulting faces.
	bool dissolveElements(const EditableMesh& in, ElementKind kind, const std::vector<uint32_t>& ids, EditableMesh& out,
	                      std::string* error = nullptr, std::vector<uint32_t>* mergedFaces = nullptr, size_t* skipped = nullptr);

	// ---- non-destructive modifiers (docs/todo/PLAN_phantomstudio_mesh_editing.md Phase 7) ----
	// A stack on an EditableMesh object: the editing master stays untouched, the evaluated mesh is what renders and exports.
	struct MeshModifier {
		enum class Type { Mirror, Subdivision, Array };
		Type                type = Type::Mirror;
		bool                enabled = true;
		std::array<bool, 3> axis = { true, false, false };  // Mirror: object-local planes x = 0 / y = 0 / z = 0
		float               mergeDistance = 0.001f;         // Mirror: vertices this close to the plane are welded onto it
		int                 levels = 1;                     // Subdivision: Catmull-Clark steps (1..4)
		int count = 2;
		std::array<float, 3> offset = {1.f, 0.f, 0.f};
		// Array: `offset` is a WORLD-space step between copies. The host resolves it to a local offset (inverse of the object's
		// world rotation/scale) before calling evaluateModifiers, which always reads `offset` as local.
		bool                worldSpace = false;
		bool                smoothShading = true;           // Subdivision: store smooth corner normals on the result
	};

	// Repeats disconnected copies in local space, including the original. Failure leaves out untouched.
	bool arrayMesh(const EditableMesh& in, int count, const std::array<float, 3>& offset,
	               EditableMesh& out, std::string* error = nullptr);

	// Catmull-Clark subdivision: every face becomes quads, interior vertices follow the standard rule, border vertices the
	// crease rule (1/8, 6/8, 1/8), non-manifold vertices stay. Corner UVs are averaged inside each face (seams stay seams).
	// smoothShading stores smooth corner normals on the result (otherwise it renders faceted). Rejects 0 or more than 4
	// levels, an empty mesh, and a result of more than 1,000,000 faces.
	bool subdivideMesh(const EditableMesh& in, int levels, bool smoothShading, EditableMesh& out, std::string* error = nullptr);

	// The topology of subdivideMesh without any smoothing (levels 0..4; 0 is a copy): the shape is unchanged, only denser.
	bool subdivideLinear(const EditableMesh& in, int levels, EditableMesh& out, std::string* error = nullptr);

	// Drapes `part` over `target` along one of the part's local axes (0..5 = +x -x +y -y +z -z). Both meshes are placed by
	// 12-float row-major 3x4 maps into a common (world) space, as transformMeshAffine. Each vertex moves along the world
	// direction of the axis onto the first target surface seen from behind the part, then back by `offset` (world units)
	// plus its depth behind the part's foremost vertex, so the part keeps its thickness. `cuts` linear subdivisions run
	// first. Fails -- `out` untouched -- when any ray misses, a map is singular or the target has no faces.
	bool projectOntoSurface(const EditableMesh& part, const EditableMesh& target, const std::array<float, 12>& partToWorld,
	                        const std::array<float, 12>& targetToWorld, int axis, float offset, int cuts, EditableMesh& out,
	                        std::string* error = nullptr);

	// Mirrors the mesh across each flagged object-local plane in turn (x, then y, then z, so two axes give four copies).
	// Vertices within `mergeDistance` of the plane are snapped onto it and shared with their mirror image, faces lying
	// entirely in the plane (the half-model's cap) are removed so the two halves join, mirrored faces keep their corner
	// attributes (UV, normals mirrored) with the loop reversed so they still face outward. The result must validate and
	// contain faces (a mesh entirely in the plane is rejected). Geometry that straddles the plane is mirrored as is.
	bool mirrorMesh(const EditableMesh& in, const std::array<bool, 3>& axes, float mergeDistance, EditableMesh& out,
	                std::string* error = nullptr);

	// Runs the enabled modifiers in order. `out` is the evaluated mesh; false (out untouched) with the reason on failure.
	bool evaluateModifiers(const EditableMesh& in, const std::vector<MeshModifier>& modifiers, EditableMesh& out,
	                       std::string* error = nullptr);

	// World-space edits of the selected vertices of an object whose world transform is T * Ry*Rx*Rz * S (the translation is not needed here).
	// All three fail -- `out` untouched -- for an object transform that is not invertible (a zero scale on an axis).
	// translateVerticesWorld: moves the vertices by the world-space offset (converted with worldVectorToLocal); `proportionalRadius` > 0 (a local distance, as
	// translateVerticesProportional) also moves nearby vertices by `falloff`; *affected as there.
	// rotateVerticesWorld / scaleVerticesWorld: rotate (Euler degrees, Y then X then Z) or scale per world axis about the world-space centre of the vertices, so the
	// result is the same as turning / scaling the selection in the world even when the object is rotated or non-uniformly scaled.
	struct ObjectTransform {
		std::array<float, 3> rotationEulerDeg = { 0.f, 0.f, 0.f };
		std::array<float, 3> scale = { 1.f, 1.f, 1.f };
	};
	bool translateVerticesWorld(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& worldDelta, const ObjectTransform& object,
	                            float proportionalRadius, Falloff falloff, EditableMesh& out, std::string* error = nullptr, size_t* affected = nullptr);
	bool rotateVerticesWorld(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& worldEulerDeg, const ObjectTransform& object,
	                         EditableMesh& out, std::string* error = nullptr);
	bool scaleVerticesWorld(const EditableMesh& in, const std::vector<uint32_t>& vertices, const std::array<float, 3>& worldFactor, const ObjectTransform& object,
	                        EditableMesh& out, std::string* error = nullptr);
	// extrudeFacesWorld: extrudeFaces by a distance measured in the world along the world-space normal of the first face (M = R*S, so the object-space move is
	// d * S^-2 n / |S^-1 n| for the face's object-space normal n; scaling the distance alone would add a tangential world offset on oblique faces). The region's vertices
	// are corrected once each. Fails -- `out` untouched -- for a non-invertible transform, a face without a normal or a distance that cannot be applied.
	bool extrudeFacesWorld(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float worldDistance, const ObjectTransform& object, EditableMesh& out,
	                       std::string* error = nullptr, size_t* sideFaces = nullptr);
	// transformMeshAffine: maps the whole mesh by the affine map p' = A*p + t given as 12 floats in row-major 3x4 order {a00 a01 a02 tx, a10 a11 a12 ty, a20 a21 a22 tz}
	// (column-vector convention). Positions are mapped, stored corner normals by the inverse transpose (renormalised), and the faces are reversed when the map mirrors
	// (a negative determinant) so they stay counter-clockwise. This is how a mesh is brought into another object's space before join / boolean
	// (relative = inverse(A's world) * B's world). Fails -- `out` untouched -- for a non-finite or singular map.
	bool transformMeshAffine(const EditableMesh& in, const std::array<float, 12>& affine, EditableMesh& out, std::string* error = nullptr);
	// bevelEdgesWorld: bevelEdges with the width measured in world units. The mesh is measured in the world (positions mapped by R*S, faces reversed when the
	// transform mirrors), beveled, and mapped back, so a rotated, non-uniformly scaled or mirrored object gets the world width. *createdFaces as bevelEdges.
	// Fails -- `out` untouched -- for a non-invertible transform or a result that does not validate.
	bool bevelEdgesWorld(const EditableMesh& in, const std::vector<uint32_t>& edgeIds, float worldWidth, const ObjectTransform& object, EditableMesh& out,
	                     std::string* error = nullptr, std::vector<uint32_t>* createdFaces = nullptr);
	// knifePlaneWorld: cuts along a plane given in world space. `pointFromOrigin` is the plane's point minus the object's world translation, `worldNormal` its normal.
	// In object space the point is S^-1 * R^T * p and the normal S * R^T * n (the transpose of the object matrix), as in knifePlane. Fails for a non-invertible transform.
	bool knifePlaneWorld(const EditableMesh& in, const std::array<float, 3>& pointFromOrigin, const std::array<float, 3>& worldNormal, const ObjectTransform& object,
	                     EditableMesh& out, std::string* error = nullptr, std::vector<uint32_t>* cutVertices = nullptr, size_t* splitFaces = nullptr);

	// Converts a world-space direction/offset into the object's local space for an object transform
	// (world = T * Ry*Rx*Rz * S, so local = S^-1 * R^T * world). False if any scale component is zero (not invertible).
	bool worldVectorToLocal(const std::array<float, 3>& rotationEulerDeg, const std::array<float, 3>& scale,
	                        const std::array<float, 3>& world, std::array<float, 3>& local, std::string* error = nullptr);

}
