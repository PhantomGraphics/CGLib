# Annotation rendering

Link `CGLib::Annotation`. Public headers are `Core/BillboardRenderer.h` and
`Core/TextRenderer.h`. The module is available in the build tree, not the installed
Vulkan package. It works independently of particle simulation and ImGui.

## Lifecycle

1. Load SPIR-V from `shaders/annotation.{vert,frag}.spv`. Recompile GLSL using
   `shaders/compile_shaders.bat` after shader changes.
2. Call `create` with a compatible render pass, sample count, frames-in-flight
   and maximum number of quads. A text renderer also takes a font and pixel height.
3. After waiting for the target frame's fence, call `prepareFrame` outside a render
   pass. The text path uploads changed atlas pages using the supplied command pool;
   its current upload helper blocks until transfer completion.
4. Inside a compatible render pass, set viewport/scissor, then call `render`.
   Render opaque geometry first, world annotations next, HUD last.
5. After GPU completion call `destroy`. Render-pass compatibility changes require
   destroy/create. A viewport resize only requires a new `Camera::viewport`.

External `TextureRef` objects are non-owning; image views and samplers must remain
valid through GPU completion, and images must be in SHADER_READ_ONLY_OPTIMAL.
Input images and tint use straight alpha and linear RGB; the shader premultiplies
its output. Font alpha is coverage. Additive mode also respects coverage.
The renderer owns its buffers and descriptor pools. Text owns a separate GPU atlas
per frame, replacing only a frame whose fence has completed. Callers serialize
atlas preparation and GPU queue access. Do not destroy a live renderer implicitly.

## Coordinates and ordering

Camera matrices use Vulkan's [0,1] depth convention; supply projection Y orientation
consistent with the viewport. Screen coordinates are physical target pixels, X right,
Y down. The text position is the baseline origin; its anchor offsets the line box.
Billboard anchors are normalized in the quad, defaulting to its center.
Camera-facing billboards support world units or fixed pixel size. Axis-facing
billboards use world units. Text world sizes scale the rasterized glyph dimensions
by `worldUnitsPerPixel`.

World items are stably sorted by layer, then back-to-front by center depth (leave the
layer at 0 for pure depth order; raise it for overlays such as damage numbers). Screen
items follow, ordered by layer and submission order. Depth testing is optional, depth writes are
always disabled. Center sorting does not solve intersecting transparent surfaces.
Separate renderer instances cannot interleave their transparent sort order; callers
choose pass order. Consecutive quads sharing a texture and pipeline are batched without changing order.

## Demo and checks

`AnnotationView --font <font.ttf-or-ttc> --frames 12 --screenshot out.png`
shows world-size, pixel-size and axis-fixed markers, Japanese HUD and a 3D label.
Without `--font` it uses the synthetic test font (rectangles). Without `--frames`
it stays interactive. Windows example font: `C:/Windows/Fonts/meiryo.ttc` (not bundled).
`TextTest` checks CPU behavior; `AnnotationGpuTest` reads back alpha-blended pixels
and reuses both frame slots. GPU tests skip if no Vulkan device is available.
