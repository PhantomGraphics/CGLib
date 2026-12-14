# Effects

Reusable Vulkan visual effects, built as `EffectsCore` (`CGLib::Effects`).

- `Particles/`: emitter configuration, GPU particle storage and compute updates,
  and billboard rendering. Namespace: `Phantom::Effects::Particles`.
- `WaterSurface/`: height-field ripple simulation and planar reflection/refraction
  rendering. Namespace: `Phantom::Effects::WaterSurface`. See
  [WaterSurface integration and demo](WaterSurface/README.md).
- `PostProcess/`: image-space Bloom, SSAO, tone mapping and FXAA, plus
  `PostProcessChain`. Namespace: `Phantom::Effects::PostProcess`.
  [Subsurface diffusion](PostProcess/SubsurfaceScattering.md) adds opt-in RGB
  diffusion of separated HDR diffuse lighting with an unfiltered specular composite.

Effects uses VulkanGraphics for GPU resources and pipelines. The application
provides shader SPIR-V, command buffers, camera/input images and execution order.
`IPostEffect` is specific to image-space processing; particle simulation and
rendering have their own interfaces. Physics solvers and scene ownership belong
to their respective modules.

Build from the CGLib root:

```sh
cmake -S Effects -B build/Effects -DCMAKE_BUILD_TYPE=Debug
cmake --build build/Effects
```

The top-level Vulkan-enabled CGLib build also includes this module. Vulkan
headers are required; CPU-only configurations omit it. Effects is a build-tree
component and is not currently exported by the installed CGLib package.

Shaders and their compilation scripts remain under each subdirectory's
`shaders/`. Shader lookup and packaging are managed by the application.

## Post-process initialization

`IPostEffect::init` and `PostProcessChain::init` return `bool`. Check the result
before recording draws. Allocation or shader failures release partial resources.
A failed chain retains its stages and can be retried after correcting shader
inputs; no final image is exposed until initialization succeeds. Destroy a live
chain after GPU completion before changing its resolution or initializing again.
SSAO requires a command pool and valid linear-depth/normal views and samplers.

## Particle integration

ParticlePool::create, ParticleSimulator::create and ParticleBillboardRenderer::onInit
return bool; check failures before recording commands. Destroy partial resources
safely after GPU completion. The simulator supports up to 64 uniform slots; use
a distinct frameIndex for each update recorded before the same submission.
Compute-to-compute and compute-to-vertex barriers protect the shared pool.
Billboards use additive blending with premultiplied lifetime/edge fading and no
depth writes. ParticleEmitterTest covers fractional emission, reset, invalid
steps, disabling emission and saturation without an emission backlog.
