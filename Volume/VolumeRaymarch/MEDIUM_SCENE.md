# Multiple participating media reference

`Core/MediumScene` evaluates overlapping, affine-transformed dense density grids in one
world-space ray integral. Extinction and scattering coefficients are summed before each
Beer-Lambert update, so object draw order does not determine the result. Samples use the
same half-cell support and edge extension as `DensityMedium`.

`add(grid, gridToWorld, optical, error)` copies a grid and converts its origin/cell size
into the placement. `optical` holds density multiplier, extinction, albedo and HG asymmetry.
`addShared(source, unitCellsToWorld, optical, error)` references an existing packed density
range without another density copy. Its transform maps unit cell coordinates directly to world.
Each resource reserves density plus an auxiliary float grid within 256 MiB. The reference
batch additionally limits the packed scene to 32M density samples, 64 placements and 64 lights.
This is an explicit limit; no data is resampled or dropped.

After editing a snapshot, call `validate(settings, error)` before `integrate(ray, settings)`.
A ray has a unit world direction and a world-distance limit, which may be the distance to
an opaque surface. `rayFromDepth` reconstructs such a ray from Vulkan depth (0..1), the
inverse view-projection matrix and normalized viewport coordinates. A zero distance
passes through no medium. Rays may begin inside any number of media.
`MediumSample.composite(background)` returns `radiance + transmittance * background`.

Directional, point and spot sources include attenuation along the light segment through
all media and two-sided opaque triangle visibility. Point sources use inverse-square
falloff with an optional smooth finite-range cutoff. Spot cones use inner/outer cosines.
The ambient source is isotropic and constant. Only single scattering is evaluated.
Triangles here are a reference visibility representation, not a production acceleration structure.

`MediumSceneGpu` is the matching Vulkan compute batch implementation, independent of
window/render-pass ownership. `create` takes `medium_scene.comp.spv`; `evaluate` validates
and uploads a snapshot and rays, dispatches, and synchronously reads back radiance and
transmittance. Call `destroy` before destroying the Vulkan context. It is thread-affine
with the context and command pool. Results that exceed the primary or shadow step cap
fail explicitly and return no partial output. The CPU reference exposes that status in
`MediumSample.status.y`. The synchronous batch is intended for reference validation.
The live Rendering package uses the same `medium_scene_common.glsl` equations in a
fullscreen fragment pass, with its actual scene depth and HDR color attachments.
Its opaque mesh visibility uses a balanced BVH; the compute reference retains the
simple triangle loop as an independent acceleration reference. Studio UI integration
is still pending.

Validation targets:

- `VolumeTest`: overlapping media against Beer-Lambert, reversed registration order,
  shared density storage, depth, internal camera, point/spot/directional lighting,
  opaque visibility, invalid data and work caps.
- `VolumeRaymarchGpuTest`: CPU/GPU comparisons under nonuniform scale and rotation,
  overlaps, order reversal, opaque depth, all supported light kinds and mesh shadows.
  The image test writes three CPU/GPU PPM pairs to `screenshots/medium_scene/` relative
  to its working directory: foreground sphere, background sphere, internal camera.
  The sphere supplies synthetic opaque depth; this does not test an application's depth attachment.

Compile shader changes with `VolumeRaymarch/shaders/compile_shaders.bat` and build/run
both targets using CMake. No Studio UI or persistence behavior changes in this component.
