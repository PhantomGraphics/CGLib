#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace Phantom::Texture {
using Color = std::array<float, 4>; // Straight alpha, linear RGB.
enum class NodeType { Solid, Noise, Gradient, Checker, Blend, BaseColor, Paint, Perlin, Mandelbrot, Julia,
    HeightOutput, OcclusionOutput, RoughnessOutput, MetallicOutput, Stripe, Sun, Stars,
    Image, Noise3D, Cells3D, Remap, Ramp, Ellipsoid, Tiles, Wood, Stencil, Text, Dots, Streaks };
enum class NoiseMapping : unsigned { Plane, WrapU, Sphere, Tile };
struct SunSettings {
    float longitude = 0, latitude = 30, radius = 0.5f, glow = 2, intensity = 20;
    bool operator==(const SunSettings&) const = default;
};
// A star field added to its input on the equirectangular sphere (recipe version 7). Angles are in degrees.
struct StarSettings {
    unsigned count = 6000;       // Stars over the whole sphere.
    float radius = 0.05f;        // Gaussian sigma of one star. Below a pixel the star dims instead of vanishing.
    float intensity = 2;         // Peak radiance of the brightest star.
    float falloff = 0.65f;       // The n-th brightest star has intensity * n^-falloff.
    float color = 0.6f;          // 0: every star has the node colour, 1: full blue-white to orange spread.
    float bandFraction = 0.4f;   // Share of the stars gathered in the band (the Milky Way).
    float bandGlow = 0;          // Radiance of the diffuse, clouded light of the band.
    float bandWidth = 12;        // Gaussian sigma of the band.
    float bandLongitude = 0, bandLatitude = 30; // Direction of the pole of the band's great circle.
    bool operator==(const StarSettings&) const = default;
};
struct NoiseSettings {
    unsigned mode = 0, octaves = 5;
    float lacunarity = 2, gain = 0.5f, ridgeOffset = 1, ridgeFeedback = 2;
    bool operator==(const NoiseSettings&) const = default;
};
struct EscapeSettings {
    double centerReal = -0.5, centerImaginary = 0, width = 3.5;
    unsigned iterations = 256;
    double constantReal = -0.8, constantImaginary = 0.156;
    bool operator==(const EscapeSettings&) const = default;
};
struct RampStop {
    float position = 0;
    Color color{0, 0, 0, 1};
    bool operator==(const RampStop&) const = default;
};
// Parameters of the nodes that work on images and on positions in space (recipe version 8). A position is the RGB of
// the input, normally an image node reading a baked position map, so that patterns have no seams at UV borders.
struct SpatialSettings {
    std::string path;              // image: relative to the recipe, forward slashes, no "..".
    float range = 0;               // image: 0 reads the stored values; above 0 maps 0..1 to -range..range.
    bool srgb = false;             // image: decode sRGB (colour images). Data maps stay as stored.
    float frequency = 1;           // noise3d, cells3d: cells per unit of position.
    unsigned cellMode = 0;         // cells3d: 0 distance to the nearest centre, 1 distance to the cell border, 2 a value per cell.
    float jitter = 1;              // cells3d: 0 puts the centres on a lattice, 1 anywhere in their cube.
    unsigned channel = 0;          // remap, ramp: which of R, G, B of the input is used.
    float low = 0, high = 1;       // remap: the input values that give the first and the second colour; low may exceed high.
    bool smooth = false;           // remap: smoothstep instead of linear.
    float exponent = 1;            // remap: the blend weight (after smooth) is raised to this power; other than 1 needs version 9.
    std::vector<RampStop> stops;   // ramp: 2..16, positions ascending.
    std::array<float, 3> center{0, 0, 0}, radius{1, 1, 1}; // ellipsoid.
    float softness = 0.25f;        // ellipsoid: width of the soft border as a fraction of the radius.
    bool mirrorZ = false;          // ellipsoid: also at -center.z (both sides of a symmetric body).
    bool operator==(const SpatialSettings&) const = default;
};
// A grid of tiles with grout between them (recipe version 11). `scale` is the number of columns; the tiles take
// `first` and `second` in a checker. Even row and column counts (and even rows with a shift) repeat without seams.
struct TileSettings {
    unsigned rows = 0;             // 0: as many rows as columns.
    float gap = 0.05f;             // Grout width as a fraction of the tile width, the same in both directions.
    Color gapColor{0.05f, 0.05f, 0.05f, 1};
    float shift = 0;               // How far the odd rows move along U, as a fraction of a tile (0.5 = running bond).
    bool operator==(const TileSettings&) const = default;
};
// Growth rings of sawn wood (recipe version 12). `scale` is the number of rings across the grain; the early wood is
// `first` and the late wood `second`. The grain runs along U (node angle 0) or along V (angle 90). Repeats without seams.
struct WoodSettings {
    unsigned waves = 1;            // Bends of the rings along one image length.
    float warp = 1;                // Largest bend, in ring spacings.
    float sharpness = 3;           // Higher: narrower late-wood lines.
    float fibers = 0.2f;           // Strength of the fine streaks along the grain.
    bool operator==(const WoodSettings&) const = default;
};
// A line or block of text (recipe version 14). The background is `first` and the letters are `second`.
struct TextSettings {
    std::string text = "Text";     // UTF-8; '\n' starts a new line.
    std::string font;              // File name of an installed font; empty picks a default with Japanese glyphs.
    float size = 0.1f;             // Height of one line as a fraction of the image height.
    std::array<float, 2> center{0.5f, 0.5f}; // The block is centred vertically here; `align` anchors it horizontally.
    unsigned align = 1;            // 0: lines start at center U, 1: centred on it, 2: end at it.
    float lineSpacing = 1.2f;      // Distance between lines in line heights.
    bool operator==(const TextSettings&) const = default;
};
// A lattice of round dots such as rivets (recipe version 15): `first` between them, `second` on them. `scale` is the number
// of columns and each dot sits in the middle of its cell. Repeats without seams (with a shift, use an even row count).
struct DotSettings {
    unsigned rows = 0;             // 0: as many rows as columns. 1 gives a single row, placed with offset.
    float radius = 0.25f;          // Fraction of the cell width.
    float softness = 0;            // 0: a one-pixel edge, 1: fades from the centre.
    float shift = 0;               // How far the odd rows move along U, as a fraction of a cell.
    std::array<float, 2> offset{0, 0}; // Moves the lattice, as a fraction of the image.
    bool operator==(const DotSettings&) const = default;
};
// Streaks running down from random points, such as drips of dirt (recipe version 15): `first` is the clean surface and
// `second` the dirt. `scale` is the number of streaks; one starts in each of that many columns. Repeats without seams.
struct StreakSettings {
    float length = 0.4f;           // Longest streak as a fraction of the image height; each takes 50..100 % of it.
    float width = 0.02f;           // Width at the start as a fraction of the image width; at most 2 columns.
    float taper = 0.7f;            // How much of the width is lost at the tip.
    float start = 0;               // Streaks start at V in [start, start + spread], wrapping.
    float spread = 1;
    bool operator==(const StreakSettings&) const = default;
};
struct Stroke {
    Color color{1, 0, 0, 1};
    float radius = 0.025f, strength = 1, hardness = 0.8f;
    bool erase = false;
    float radiusV = 0;               // Vertical radius as a fraction of the height; 0 = same as radius (a circle). Needs recipe version 5.
    bool wrapU = false, wrapV = false; // Dabs crossing an image edge continue on the opposite side. Needs recipe version 5.
    std::vector<std::array<float, 2>> samples; // UV; outside [-1,2] is rejected.
};
struct NodeInfo { NodeType type; const char* name; unsigned inputs; };
const std::vector<NodeInfo>& catalog();
struct Node {
    std::string id;
    NodeType type = NodeType::Solid;
    Color first{0, 0, 0, 1}, second{1, 1, 1, 1};
    uint32_t seed = 0;
    unsigned scale = 8;
    float angle = 0; // Stripe and gradient: degrees from the positive U axis toward V.
    NoiseMapping mapping = NoiseMapping::Plane;
    SunSettings sun;
    StarSettings stars;
    NoiseSettings noise;
    EscapeSettings escape;
    SpatialSettings spatial;
    TileSettings tiles;
    WoodSettings wood;
    TextSettings text;
    DotSettings dots;
    StreakSettings streaks;
    float x = 0, y = 0; // Editor placement, not evaluation coordinates.
    std::vector<Stroke> strokes;
};
struct Connection { std::string source, target; unsigned input = 0; };
struct Recipe {
    unsigned formatVersion = 1, evaluatorVersion = 1, resolution = 1024;
    std::vector<Node> nodes;
    std::vector<Connection> connections;
    std::string output;
    unsigned height = 0; // Zero uses the legacy square size.
    unsigned imageHeight() const { return height ? height : resolution; }
    // Where image nodes look for their files. Not part of the document; load() sets it to the file's directory.
    std::filesystem::path baseDirectory;
};
struct Image { unsigned width = 0, height = 0; std::vector<Color> pixels; };
struct ByteImage { unsigned width = 0, height = 0; std::vector<uint8_t> pixels; };
// Failure preserves destination objects. Cancellation is checked once per row.
bool validate(const Recipe&, std::string& diagnostic);
bool evaluate(const Recipe&, Image&, std::string& diagnostic, const std::atomic_bool* cancel = nullptr);
// Packed straight-alpha sRGB bytes. blueFirst selects BGRA for display consumers.
// Uses the same evaluation and encoding as PNG export without a float result copy.
bool evaluateSrgb8(const Recipe&, ByteImage&, std::string& diagnostic, bool blueFirst = false, const std::atomic_bool* cancel = nullptr);
// Optional memory-only BGRA8 display cache. Appended strokes update only their bounds;
// all other semantic edits rebuild. Not thread safe; callers serialize access.
class PreviewEvaluator {
public:
    PreviewEvaluator();
    ~PreviewEvaluator();
    PreviewEvaluator(const PreviewEvaluator&)=delete;
    PreviewEvaluator& operator=(const PreviewEvaluator&)=delete;
    bool evaluate(const Recipe&,ByteImage&,std::string&,const std::atomic_bool* cancel=nullptr);
private:
    struct State;
    std::unique_ptr<State> state_;
};
bool serialize(const Recipe&, std::string& json, std::string& diagnostic);
bool deserialize(const std::string& json, Recipe&, std::string& diagnostic);
bool save(const std::filesystem::path&, const Recipe&, std::string& diagnostic);
bool load(const std::filesystem::path&, Recipe&, std::string& diagnostic);
bool writePng(const std::filesystem::path&, const Image&, std::string& diagnostic);
bool writeHdr(const std::filesystem::path&, const Image&, std::string& diagnostic);
Recipe example();
}
