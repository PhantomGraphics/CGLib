#pragma once
// Seam-based UV unwrap (LSCM), UV islands, island packing and distortion measures for EditableMesh.
// Same contract as MeshEditOperations: the input is immutable,
// the output is a new validated mesh, a failure leaves `out` untouched and says why. No exceptions.
#include "EditableMesh.h"
#include <array>
#include <string>
#include <vector>

namespace Phantom::MeshEdit {

	// Distortion of the UVs of a set of faces, over their render triangles (fan from corner 0).
	struct UvMetrics {
		size_t charts = 0;          // UV islands among the faces
		size_t triangles = 0;       // triangles measured (zero-area ones are skipped)
		size_t flipped = 0;         // triangles mirrored in UV space
		double angleErrorMean = 0;  // degrees, over all triangle corners
		double angleErrorMax = 0;
		double areaStretchMin = 0;  // UV area / surface area, divided by the same ratio of all the faces together (1 = even density)
		double areaStretchMax = 0;
	};

	// Cuts the faces along the seams (and, when angleDeg < 180, into charts like unwrapFaces), flattens every chart with a
	// least-squares conformal map, gives all charts the same texel density, turns world +Y up (-Z for level surfaces), and
	// packs them into the unit square with a gap of `margin`. Every chart must be a disk after cutting: a closed or
	// ring-shaped one is rejected (mark more seams). Only the selected faces' corner UVs change.
	bool unwrapFacesConformal(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float angleDeg, float margin,
	                          EditableMesh& out, std::string* error = nullptr, size_t* charts = nullptr);

	// Repacks the existing UV islands of the whole mesh into the unit square with equal texel density. `rotate` also turns
	// each island (by at most 45 degrees) to its smallest bounding rectangle. Island shapes are kept. *islands receives the count.
	bool packUvIslands(const EditableMesh& in, float margin, bool rotate, EditableMesh& out, std::string* error = nullptr,
	                   size_t* islands = nullptr);

	// The faces of every UV island that contains one of `faceIds`, ascending. An island is connected through shared edges whose
	// two end UVs agree on both faces. False when no face is given or an id does not exist.
	bool uvIslandFaces(const EditableMesh& in, const std::vector<uint32_t>& faceIds, std::vector<uint32_t>& out,
	                   std::string* error = nullptr);

	// *perFace (optional) receives, for the measured faces in mesh face order, { mean corner angle error in degrees, area
	// stretch as in UvMetrics }.
	bool measureUv(const EditableMesh& in, const std::vector<uint32_t>& faceIds, UvMetrics& out, std::string* error = nullptr,
	               std::vector<std::array<float, 2>>* perFace = nullptr);

	namespace detail {
		struct FaceChart {
			std::vector<uint32_t> faces;
			std::array<double, 3> normal{ 0, 0, 0 };  // area-weighted sum (not normalized)
		};
		// Flood fill over non-seam edges while each face stays within angleDeg of the chart's running average normal (180 = no
		// angle limit). `planar`: the charts are projected flat, so a chart with faces turned away from its average is split again.
		// Charts come in mesh face order. Fails for an empty selection, a missing face or a face without area.
		bool splitCharts(const EditableMesh& in, const std::vector<uint32_t>& faceIds, float angleDeg, std::vector<FaceChart>& charts,
		                 std::string* error, bool planar = false);

		struct PackRect { double w = 0, h = 0, x = 0, y = 0; };
		// Shelf packing, tallest first; fills x / y and returns the scale that brings the packing into the unit square.
		double shelfPack(std::vector<PackRect>& rects, float margin);
	}

}
