# Texture recipe evaluation

CPU-only C++20 texture recipe evaluation. No WPF, Vulkan, PhantomStudio or image inputs are required.

```powershell
cmake -S Phantom/CGLib/Texture -B build/texture -G "Visual Studio 18 2026" -A x64
cmake --build build/texture --config Debug --parallel 1
ctest --test-dir build/texture -C Debug --output-on-failure
build/texture/Debug/TextureCLI.exe --example example.texture.json
build/texture/Debug/TextureCLI.exe example.texture.json example.png
```

The module is also included by CGLib and Phantom's CMake builds. Link `TextureCore` (`CGLib::Texture`) and include `CGLib/Texture/Texture.h`.
Tests use the repository's pinned GoogleTest; for offline configuration set `FETCHCONTENT_SOURCE_DIR_GOOGLETEST` to an existing v1.15.2 source directory.

## Recipe version 1

UTF-8 JSON stores `format_version`, `evaluator_version`, square `resolution` (512/1024/2048/4096; default 1024), `output`, `nodes`, `connections`, and an empty `external_dependencies` array. All node fields are explicit: stable string `id`, `type`, linear straight RGBA `first`/`second`, unsigned 32-bit `seed`, integer `scale` (1..4096), and editor `position` [x,y]. Node IDs and connections are sorted on save. Pixels are never serialized. Save replaces the destination through a temporary file in the same directory. A failed load leaves the caller's recipe intact.

| Type | Required input sockets | Behavior |
|---|---|---|
| solid | none | first color |
| noise | none | seeded integer-hash grid, scale cells across the canvas |
| gradient | none | horizontal first-to-second at pixel centers |
| checker | none | first/second alternating grid, scale cells |
| blend | 0 background, 1 foreground, 2 mask | straight-alpha source-over; mask red multiplies foreground alpha |
| base_color | 0 color | terminal output |

All ordinary sources produce linear RGBA color; Base Color is terminal and cannot be connected as a source. The catalog exposes names and required socket counts. Validation rejects unknown types, duplicate IDs/connections, invalid parameters, missing inputs and cycles across the entire graph (including unused nodes). Graphs are limited to 256 nodes. Evaluation uses a topological order and one pixel's intermediate colors rather than an image per node. Optional cancellation is checked each row and preserves the previous image.

PNG output converts linear RGB to sRGB and keeps alpha linear. Stateless evaluation regenerates pixels from the recipe. The optional preview context retains only derived memory; no disk cache is required. Examples and tests use synthetic data only.

## Recipe version 6

Version 6 stores independent integer `width` and `height` in 1–4096 pixels
in place of `resolution`. Recipes from versions 1–5 keep their square format.
Gradient `angle` is measured in degrees from positive U toward positive V.
The `sun` node takes a sky color input and adds radiance in the direction
specified by `sun.longitude` and `sun.latitude`. The same settings object
stores angular disk `radius`, angular `glow` width, and linear `intensity`.
Longitude zero is +X and latitude +90 is +Y. The azimuth seam is at −X, matching
the renderer's equirectangular environment sampling.

Perlin's optional `mapping` selects plane (0), cylindrical U repeat (1),
or sphere (2). Both 3D mappings remain continuous across the longitude seam at
each octave, including when lacunarity is fractional. Tile (3, recipe/evaluator
version 10) is planar noise whose lattice repeats every `scale` cells (times the
octave frequency), so the image joins itself left to right and top to bottom. With
a fractal mode, `lacunarity` must be a whole number.

## Paint (recipe/evaluator version 2)

Version 1 remains supported. Version 2 adds `paint`, a zero-input linear RGBA source
with a `strokes` array. Each stroke stores `color` (four floats), `radius` (fraction
of canvas width, 0.00025..1), `strength` and `hardness` (0..1), `erase` (bool), and
`samples` (UV pairs). UVs in -1..2 permit captured pointer motion outside the canvas;
dabs clip rather than wrap. Strokes are limited to 10,000 and samples to 100,000 per
recipe. Paint is forbidden in version 1, as are nonempty strokes on ordinary nodes.

Evaluation interpolates dabs at quarter-radius spacing (minimum half a pixel),
carrying arc length across samples. Hardness controls the linear edge falloff.
Brushes compose in linear straight-alpha; erasing reduces layer alpha and reveals
the background when used as a blend foreground. Re-evaluation at another resolution
replays the normalized samples. Row/dab cancellation preserves the caller's image.
No raster cache is serialized. Existing version 1 serialization is unchanged.

Managed editing/history, Native C ABI/Interop, WPF node editing and 2D paint UI are
implemented under `CGApp/TextureStudio` in the parent workspace. UV/color transform
nodes, image input, persistent disk cache and progress callbacks remain for subsequent
work. PhantomStudio integration is implemented in the parent workspace.

## Packed and incremental previews

`evaluateSrgb8` directly returns packed sRGB RGBA8 or BGRA8 using the PNG encoder's
rounding, avoiding a float-result transfer. `PreviewEvaluator::evaluate` returns BGRA8
and caches the last successful recipe, paint layers and output in memory. Appending
strokes replays their bounds and reevaluates the affected rectangle. Changing previous
strokes, graph semantics or resolution rebuilds. Placement-only changes preserve pixels.
Changed rectangles are backed up and restored on cancellation/failure; both the
caller's result and previous cache remain valid. Destroying the evaluator releases its cache.

Evaluation and painting use up to eight independent row-band workers. Each pixel keeps
the original node/stroke arithmetic order. Tests compare packed bytes against PNGs
from float evaluation and incremental results against complete replay, including erase,
clipping, cancellation, undo-like removal and resolution changes. Recipe/evaluator
versions are unchanged because these paths produce the same pixels.

## Procedural sources (recipe/evaluator version 3)

Version 3 adds zero-input RGBA nodes `perlin`, `mandelbrot`, and `julia`.
Existing v1/v2 recipes and the integer-hash `noise` node keep their behavior and serialization.
Only adding a new procedural node upgrades a TextureStudio recipe; adding paint cannot downgrade it.
The common native evaluator also makes these recipes usable in PhantomStudio.

All source nodes retain `first`/`second` linear RGBA. Perlin uses pixel-center UV times
`scale`, with a seed-prepared Math PerlinNoise instance. Its `noise` object contains
`mode` (0 None, 1 fBm, 2 Turbulence, 3 Ridged, 4 RidgedMultifractal), `octaves` (1..12,
default 5), `lacunarity` (>1, default 2), `gain` (0..1, default 0.5), `ridge_offset`
(positive, default 1), and `ridge_feedback` (nonnegative, default 2).
Mode defaults to None. Ridge parameters apply only to mode 4. Frequencies must remain
in Math's supported coordinate range. None/fBm map signed n to 0.5*n+0.5;
other modes use n directly. Clamp to [0,1] and interpolate first/second.

Both sets use an `escape` object: `center_real`, `center_imaginary`, `width`,
`iterations`, `constant_real`, `constant_imaginary`. Defaults: center (-0.5,0) for
Mandelbrot or (0,0) for Julia, width 3.5, iterations 256, Julia constant (-0.8,0.156).
Centers/constants must be finite and within +/-1e6, width 1e-9..1e6, iterations 1..4096.
Pixel centers map onto the complex plane with imaginary positive upward.
Mandelbrot starts z=0 and uses the coordinate as c; Julia starts z at the coordinate.
Iterate z=z*z+c and escape when squared magnitude exceeds 4. Interior uses first;
escaped points interpolate first/second by iterations/limit. No smooth coloring is applied.

New settings serialize only for the corresponding node type. Preview cache comparisons
include all new settings. Cancellation is checked per row and every 64 escape iterations;
failed or cancelled work cannot publish pixels or advance the cache.

## Recipe version 8: images and positions in space

Six node types work on baked maps, so that patterns have no seams at UV borders. An `image` node reads a PNG
(8 or 16 bit) and normally holds a baked position map; the other nodes take its RGB as a point in space.
Their settings are stored in an object named after the type.

| Type | Inputs | Settings | Result |
|---|---|---|---|
| image | none | `path`, `range`, `srgb` | The image, sampled bilinearly. `range` > 0 maps stored 0..1 to -range..range |
| noise3d | position | `frequency`, `mode`, `octaves`, `lacunarity`, `gain`, `ridge_offset`, `ridge_feedback` | Perlin fractal at `position * frequency`, mixed from `first` to `second` |
| cells3d | position | `frequency`, `mode`, `jitter` | Worley cells: mode 0 distance to the centre, 1 distance to the border, 2 a value per cell |
| remap | value | `channel`, `low`, `high`, `smooth`, `exponent` | `first` at `low`, `second` at `high`. The weight between them (after `smooth`) is raised to `exponent` (above 0, default 1; other values need version 9) |
| ramp | value | `channel`, `stops` (2..16 of `position`, `color`) | Gradient with several stops |
| ellipsoid | position | `center`, `radius`, `softness`, `mirror_z` | `second` inside, `first` outside |

`image.path` is relative to the recipe's directory, uses forward slashes and may not contain `..`.
`load()` sets `Recipe::baseDirectory`, which is not part of the document.

## Recipe version 11: tiles

The `tiles` node (no inputs) paints a grid of tiles with grout. `scale` is the number of columns. The tiles take
`first` and `second` in a checker (set them equal for one colour). Its `tiles` object holds `rows` (0: the same as
`scale`), `gap` (grout width as a fraction of the tile width, 0..0.9, the same thickness in both directions),
`gap_color` (linear RGBA) and `shift` (0..1: how far the odd rows move along U; 0.5 is a running bond).
The image repeats without seams; for the two colours to keep alternating across its edges, use even column and row
counts. With a shift, the row count must be even too.

## Recipe version 12: wood

The `wood` node (no inputs) paints the growth rings of sawn wood. `scale` is the number of rings across the grain,
`first` the early wood and `second` the late wood. `angle` is 0 (the grain runs along U, the default) or 90 (along V).
Its `wood` object holds `waves` (1..256: bends of the rings along one image length), `warp` (0..8: the largest bend,
in ring spacings), `sharpness` (1..32: higher makes the dark lines narrower) and `fibers` (0..1: fine streaks along
the grain). `seed` picks the pattern. The image repeats without seams.

## Recipe version 13: stencil

The `stencil` node (one input, a mask) returns `first` where the mask is empty, `second` where it is full and a
linear mix between them. The amount is the mask's red times its alpha, clamped to 0..1: a paint node (whose stroke
strength is in alpha) and an opaque grayscale pattern both work.

## Recipe version 14: text

The `text` node (no inputs) draws text: `first` is the background and `second` the letters. Its `text` object holds
`text` (UTF-8, at most 2048 bytes, `\n` starts a new line), `font`, `size` (0.005..1: line height as a fraction of the
image height), `center` (u, v), `align` (0 left, 1 center, 2 right: how lines sit on center u) and `line_spacing`
(0.5..4). Lines are not wrapped, and text outside the image is clipped.

`font` is the file name of an installed font (`.ttf`, `.ttc` or `.otf`, no folders); the first face of a collection is
used. An empty name picks Meiryo, Yu Gothic, MS Gothic, Arial, Noto Sans CJK or DejaVu Sans, whichever is found first.
Font files beside a recipe are deliberately not read, because `stb_truetype` is not safe on untrusted files. The recipe
stores no glyphs, so its pixels depend on the fonts of the machine. A missing font or glyph is an evaluation error.

## Recipe version 15: dots and streaks

The `dots` node (no inputs) paints a lattice of round dots such as rivets: `first` between them, `second` on them.
`scale` is the number of columns and each dot sits in the middle of its cell. Its `dots` object holds `rows` (0: the
same as `scale`; 1 gives a single row), `radius` (fraction of the cell width, above 0 up to 1), `softness` (0..1),
`shift` (0..1: how far the odd rows move along U) and `offset` (u, v: moves the lattice, -1..1). The image repeats
without seams; with a shift, use an even row count.

The `streaks` node (no inputs) paints streaks running down (towards growing V), such as drips of dirt: `first` is the
clean surface and `second` the dirt. `scale` is the number of streaks (1..512), one starting in each of that many
columns. Its `streaks` object holds `length` (longest streak as a fraction of the image height; each takes 50..100 %),
`width` (at the start, fraction of the image width, at most two columns), `taper` (0..1: width lost at the tip) and
`start`, `spread` (streaks start at V in [start, start + spread], wrapping). `seed` picks the pattern. Where dirt
appears can be restricted with a `blend` mask. The image repeats without seams.
