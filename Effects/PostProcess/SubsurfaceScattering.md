# Screen-space subsurface diffusion

`SubsurfaceEffect` is an opt-in, two-pass Vulkan post effect in `EffectsCore`.
`scatterSubsurface` is the CPU reference, with the same parameters and sampling
rules. Both use a normalized separable Gaussian with independent RGB distances.
This is a diffusion approximation, not a measured skin profile or volumetric
BSSRDF. It does not implement back-lit thickness transmission.

## Required render inputs

The caller must separate **linear HDR diffuse lighting** from **specular lighting**
before composition. Do not pass an already composed PBR image as the diffuse
input; doing so would blur specular and add it a second time. Emission may be
included in the unfiltered specular input. Tone mapping happens after this stage.

All input images have the same extent, one sample per pixel, a linear sampling
format, and `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL` before `apply`. Images,
samplers and descriptors must remain valid until GPU completion.

| Input | Contents |
|---|---|
| `init` diffuse image | RGB diffuse radiance, A preserved in final output |
| specular | RGB additive radiance, never filtered |
| normal | signed XYZ surface normals in one common space; not normal-map encoded |
| metadata (RGBA32F) | R positive linear view depth, G mask in [0,1], B integer region ID, A unused |

Region 0 and mask 0 bypass scattering. Use distinct IDs at object/material/skin
region boundaries that must not exchange light (e.g. skin vs lips or eyeballs).
IDs must be exactly representable integers in [0,16777215]. The current radius is
global to an effect; IDs gate boundaries rather than select different parameter
tables. All sampled skin normals must be finite and nonzero; normalize them when
writing the G-buffer. Hardware/nonlinear or reversed-Z depth must first be
converted to positive linear view depth. Background may have depth/mask/ID zero.

## C++ integration

```cpp
using namespace Phantom::Effects::PostProcess;
SubsurfaceEffect sss;
sss.setShaders({loadSPV("passthrough.vert.spv"), loadSPV("subsurface.frag.spv")});
SubsurfaceParams params;
// World units: use these values only if one scene unit is one metre.
params.radius = {0.0012f, 0.0006f, 0.0003f}; // Gaussian sigma, not kernel diameter
params.strength = 0.7f;
SubsurfaceProjection projection;
projection.scaleX = std::abs(cameraProjection[0][0]);
projection.scaleY = std::abs(cameraProjection[1][1]);
projection.orthographic = false;
if (!sss.setParams(params, projection) ||
    !sss.setInputs(specularView, normalView, metadataView, nearestSampler) ||
    !sss.init(context, diffuseView, nearestSampler)) {
    // Handle failure. init releases partial allocations and may be retried.
}
// After writing the inputs and transitioning them to shader-read-only:
sss.apply(commandBuffer, frameIndex);
// Sample sss.getOutputView() with sss.getOutputSampler(), then tone map.
// After all work referencing the effect has completed:
sss.destroy(device);
```

It can be the **first** stage of a `PostProcessChain` whose source is separated
diffuse lighting. Set its auxiliary inputs before chain initialization. Follow it
with bloom/tone mapping/AA, not a stage that adds specular again. Updating
parameters/projection is supported before recording each frame. Resolution or
input-view changes require GPU completion, destruction and reinitialization.
Call `apply` once per frame slot per submission; do not overwrite that slot's
UBOs until its GPU work completes. Internal output images are shared between
frame slots, as with the other post effects: serialize their use on one queue.

## Filter and bounds

Perspective sigma in pixels is `radius * abs(Pxx) * width / (2 * depth)` on X,
and similarly with `Pyy` and height on Y. Orthographic projection omits depth.
This preserves scene-unit scale under distance/resolution changes within the
sampling limits. Integer texel sampling avoids mixing metadata across edges.
The support is three times the largest sigma, capped by `maxRadiusPixels`
(default 32, allowed 1..128); sigma is capped too. Large radii beyond this budget
therefore under-scatter. Subpixel radii can be effectively indistinguishable
from no scattering; this implementation does not supersample them.

Each neighbor must match the center's region, have nonzero mask, lie within
`depthTolerance` scene units, and satisfy `minimumNormalDot`. Neighbor masks
weight the normalized kernel. The center mask blends original and scattered
diffuse **once, after both passes**. Specular is then added unchanged. Weights
are renormalized at edges, preventing constant-light darkening there. A channel
with zero radius retains its original diffuse contribution. Strength zero or
unmarked pixels produce diffuse plus specular, preserving ordinary PBR output.

Boundary rejection is local to each separable pass; it cannot reconstruct
unseen/offscreen surfaces or guarantee volumetric separation around every
curved silhouette. The approach is intended as a standalone library building
block, not evidence of final character/skin quality.

Two RGBA32F color targets and two D32 attachments use approximately **40 bytes per
pixel** (about 79 MiB at 1920x1080), excluding input images, alignment and driver
overhead. Each axis reads up to `2*maxRadiusPixels+1` taps per eligible pixel;
budget quality/resolution accordingly. No GPU timing benchmark is claimed.

## Validation and current scope

Compile shaders with `PostProcess/shaders/compile_shaders.bat`. `subsurface.frag.spv`
is supplied like the existing post shaders. Build `SubsurfaceTest` and
`SubsurfaceGpuTest` using CMake.

Release validation: six CPU tests and two Vulkan GPU tests passed (Intel Graphics,
no skips). GPU RGBA32F readback matched CPU RGB within 2e-5 while preserving input
alpha. Cases include RGB spread, specular isolation, depth/normal/mask/region
boundaries, disabled operation, projection changes, frame-slot updates and
initialization rollback. The CPU suite also checks world/depth/resolution scaling,
HDR constant preservation and invalid input handling.

PhantomStudio bindings, shader-graph material outputs, material serialization,
dual-lobe specular, skin texture authoring and back-light transmission are not
part of this library addition. A facial lighting comparison and performance
measurements remain necessary before treating the skin-quality plan as complete.
