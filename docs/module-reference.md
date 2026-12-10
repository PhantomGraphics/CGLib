# CGLib Module Reference

This reference summarizes CGLib's first-party modules and principal APIs.

First-party named namespaces belong under `Phantom` (`Phantom::<Module>` or
`Phantom::<Module>::<Feature>`). VulkanGraphics and VkAppBase share `Phantom::VKG`;
the former global `VKG` compatibility declarations have been removed. Editor's
shared command infrastructure uses `Phantom::Editor::CommandCore`. Viewers also
use the `Phantom` prefix, for example `Phantom::VolumeView` and `Phantom::MeshView`.
Anonymous implementation namespaces and standard-library specializations are
excluded from this convention.

## Dependency overview

```text
Math ──┬── Graphics ──┬── File
       │              └── UIWidgets ──┐
       ├── Numerics                   │
       ├── Space ──── Volume          │
       ├── GeometryNode               │
       ├── AssetCore ── SceneRuntime  │
       └── VulkanGraphics ──┬─────────┴── VkAppBase ──┬── GltfRenderer
                            └── Renderer ─────────────┘
```

## Core modules

- **Math:** GLM-backed vectors, matrices, quaternions, parametric geometry
  interfaces, primitives, and free-function algorithms. `BezierSurface3d<T>`
  provides editable bicubic control points and analytic first derivatives.
- **Graphics:** `Camera`, color types and conversion, color maps, `Image`, and
  STB-backed image readers and writers. `SurfaceMeshBuilder` tessellates unit-domain
  differentiable surfaces into `MeshData`; see [Bezier surface meshing](bezier-surface-meshing.md).
- **Numerics:** Eigen adapters plus 2D/3D symmetric eigendecomposition and
  Jacobi SVD.
- **File:** OBJ, glTF/GLB, PLY, and STL readers and writers.
- **Space:** octrees, KD-trees, BVHs, spatial hashes, Morton curves,
  intersections, closest-point queries, and distances.
- **GeometryNode:** CPU evaluation of node-graph geometry (fields, attribute domains, terrain nodes).
- **MeshEdit:** polygon mesh editing (`Phantom::MeshEdit`, CPU only): `EditableMesh` (logical topology, persistent vertex/edge/face
  ids, per-corner UV and normals), shape operations (extrude, inset, bevel, loop cut, merge, delete, shading), the modifier
  stack (mirror, subdivision), screen-space picking and box selection, and the edit-session selection state with its argument
  parsing. Conventions: counter-clockwise from outside, loops and render triangles share the order.
- **AssetCore:** project-relative asset ids, URIs and manifests (no Math or Vulkan dependency).
- **SceneRuntime:** UUID node hierarchy, TRS, generic components and schemas, play sessions, `.universe`
  v2 read/write and merge. Uses `AssetCore`'s `AssetId` as the node id.
- **Volume:** sparse volumes, level sets, sampling, and Marching Cubes.

## Vulkan modules

- **VulkanGraphics:** RAII wrappers for instances, devices, queues, swapchains,
  buffers, images, descriptors, render passes, pipelines, commands, and
  synchronization.
- **UIWidgets:** composable Dear ImGui widgets and panels.
- **VkAppBase:** window and Vulkan lifecycle, main loop, resize handling,
  command-line processing, screenshots, and scenario execution. The frame loop is built from
  small units: `FrameSync` (semaphores, fences, per-image fence table), `FrameRecording`
  (render-pass begin, clear values, viewport/scissor), `FrameReadback` (screenshot and
  single-pixel readback state), and `ScreenshotCapture` (argument parsing, BGRA handling, PNG
  output). `ScenarioRunner/CommandQueue.h` is the thread-safe command/response queue the
  viewers' command dispatchers share.
- **Renderer:** reusable triangle, point, line, mesh, grid, and skybox
  subrenderers implementing the `IVkSubRenderer` lifecycle.
- **GltfRenderer:** glTF 2.0, VRM, MMD, materials, animation, and IBL. `GltfSceneRenderer` is the
  entry point; its parts are separate units: `GltfObjectAnimation` (clip/time/animated-node mask),
  `GltfGlobalDescriptors` (set 0/1 layouts, pools, per-frame writes), `GltfMainPipelines` (the four
  blend x double-sided pipelines), `GltfPipelineVariantPool` (`.phmat` override pipelines),
  `GltfPrimitiveData` (AABB centre, animation geometry, blend sort) and `nodeLocalMatrix()`.
- **Animation:** skeletal clips, poses, interpolation, and playback.
- **Effects:** Vulkan visual effects. `Particles/` owns emission, GPU simulation and billboard rendering;
  `PostProcess/` owns bloom, SSAO, FXAA, tone mapping and the post-process chain.
  Target: `EffectsCore` / `CGLib::Effects`; namespaces: `Phantom::Effects::Particles` and
  `Phantom::Effects::PostProcess`.
- **Editor:** generic snapshot history (`Editor/History/UndoStack<T>`, host-owned capture/restore), CPU rectangle mesh selection (`Editor/Selection`, Vulkan clip-space convention without a Vulkan dependency), selection-centroid/pivot-delta maths (`Editor/Gizmo`, `GizmoTransform`), UI-independent header-only console state/catalog (`Editor/Console`, `Phantom::Editor`), ordered `SelectionSet<Id>` plus command registry/JSON responses/reference helpers (`Phantom::Editor::CommandCore` namespace; header-only nlohmann JSON dependency), and shared editing functionality, including UI/device-independent input notation, keymaps, command/action resolution and named action state (`Phantom::Editor`). Device polling and concrete game actions belong to the host. `Editor/Gizmo` provides transform gizmo types and geometry (`EditorCore`) plus the optional Vulkan backend (`EditorVulkanCore`). See `Editor/README.md`.

## Design conventions

- Public APIs use Phantom math types; third-party types stay behind module
  boundaries.
- Resource owners are non-copyable unless copying has explicit semantics.
- Registered raw pointers are non-owning; callers preserve their lifetime. UIWidgets children follow
  `docs/ui-widgets-ownership.md`; VulkanGraphics objects follow `docs/vulkan-ownership.md`
  (`create()` on a live object destroys first; a failed `create()` releases everything it made).
- Public headers listed for install are self-contained (the install consumer compiles each on its own).
- CPU-only modules must not acquire Vulkan dependencies.
- Tests cover empty, boundary, degenerate, and deterministic-order cases.
- Regressible viewer behavior belongs in JSON scenarios.

### Noise fields

Math/Noise provides seeded Perlin 2D/3D and normalized fBm, Turbulence and Ridged composition.
GeometryNode uses Math privately and exposes Noise2D (XZ) and Noise3D point fields through the Studio catalog.
See Math/Noise/README.md for the API and seed contract.

Noise mode 4 adds Ridged Multifractal (offset and octave feedback). DomainWarp2D/3D
provide independent fBm coordinate displacements, including zero-strength passthrough.
Integer socket choices are catalog metadata; Studio displays labels while keeping saved integers.
