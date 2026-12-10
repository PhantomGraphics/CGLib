# Bezier surface meshing

The CPU modeling source is `Phantom::Math::BezierSurface3d<T>`, a copyable
bicubic patch with 16 control points. Keep this value as the editable source
(including undo snapshots); regenerate `Graphics::MeshData` after edits.
Mesh conversion does not preserve an editable patch representation.

```cpp
#include <CGLib/Math/Core/BezierSurface3d.h>
#include <CGLib/Graphics/Core/SurfaceMeshBuilder.h>

Phantom::Math::BezierSurface3dd patch; // unit XY plane, normal +Z
if (!patch.setControlPoint(1, 1, {1.0 / 3, 1.0 / 3, 0.5})) {
    return false;
}
Phantom::Graphics::MeshData mesh;
Phantom::Graphics::SurfaceMeshOptions options;
options.segmentsU = 32;
options.segmentsV = 32;
if (!Phantom::Graphics::SurfaceMeshBuilder::build(patch, options, mesh)) {
    return false;
}
```

Link `CGLib::Graphics` (which depends on `CGLib::Math`). No Vulkan dependency.

## Contracts

- Control point `(i,j)` has U index `i`, V index `j`; the array offset is
  `j*4+i`. Both indices range from 0 to 3. Invalid or non-finite edits return
  false, log to stderr, and leave all points unchanged. Individual reads return
  `std::optional`; bulk reads return a const reference.
- Position and analytic first derivatives use the Bernstein polynomial basis.
  Callers should supply finite parameters in `[0,1]`; evaluation outside that
  domain extrapolates without clamping.
- `IDifferentiableSurface3d<T>` adds analytic derivatives and a unit-square
  domain to `ISurface3d<T>`. Existing implementations of `ISurface3d` are
  unaffected. The builder accepts either float or double differentiable surfaces.
- For U/V subdivision counts `m,n`, generation produces `(m+1)*(n+1)`
  vertices and `2*m*n` triangles. Counts must be positive and fit the vertex
  budget (default 1,048,576) and 32-bit indexing. Checks precede allocation.
- Normals follow `cross(dP/du,dP/dv)`. Tangent XYZ follows normalized `dP/du`,
  with handedness +1. UV and normalUV both use `(u,v)`. Material ranges are empty
  (the whole mesh uses slot 0). Output positions and attributes are floats.
- Non-finite samples, positions outside float range, zero derivatives, or
  derivative directions with cross-product length at most `1e-12` fail.
  Sampled singularities are rejected rather than assigned an arbitrary normal.
- Triangles collapsed by float conversion, or opposing their summed sampled
  normals, also fail. This can require finer subdivision or repairing the patch.
  Failure logs to stderr and preserves the previous output mesh.

This first implementation handles a single untrimmed patch with uniform
subdivision. It does not guarantee an approximation error bound, detect all
self intersections or unsampled singularities, weld patch boundaries, or
support NURBS, trimming, adaptive refinement, serialization, or editor UI.
