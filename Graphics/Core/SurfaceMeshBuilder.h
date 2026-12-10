#pragma once
#include "MeshData.h"
#include "../../Math/Core/IDifferentiableSurface3d.h"

namespace Phantom::Graphics {

struct SurfaceMeshOptions {
    uint32_t segmentsU = 16;
    uint32_t segmentsV = 16;
    // Allocation guard, checked before evaluating the surface.
    uint32_t maxVertices = 1024 * 1024;
};

class SurfaceMeshBuilder {
public:
    // Samples [0,1]^2. Normals follow dP/du x dP/dv; UV and normalUV use (u,v).
    // Fails on invalid counts, non-finite/unrepresentable samples, singular sampled
    // normals, collapsed triangles or triangles opposing the sampled normals.
    // Output is unchanged on failure. No welding, trimming or error-bound guarantee.
    static bool build(const Math::IDifferentiableSurface3dd& surface,
                      const SurfaceMeshOptions& options, MeshData& output);
    static bool build(const Math::IDifferentiableSurface3df& surface,
                      const SurfaceMeshOptions& options, MeshData& output);
};
}
