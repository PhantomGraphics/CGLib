#pragma once
#include "../../Graphics/Core/MeshData.h"
#include <array>
#include <functional>
#include <string>
#include <vector>

// Signed distance modelling from parts (ellipsoids and swept tubes). Distances are negative inside and approximate
// (accurate near the surface). Parts are applied in list order: an added part is blended into what came before it,
// a subtracted part carves only what came before it.
namespace Phantom::Volume {

enum class SdfKind { Ellipsoid = 0, Tube = 1 };
enum class SdfOp { Add = 0, Subtract = 1 };
// The part also appears reflected through the plane x = 0, y = 0 or z = 0 of the model.
enum class SdfMirror { None = 0, X = 1, Y = 2, Z = 3 };

// One cross section of a tube: its centre and the radii above, below and to the side of it. With t the direction of the
// tube and Z the model's z axis, side = normalize(Z - t * t.z) (X when t is along Z) and up = cross(side, t).
struct SdfSection {
    int id = 0;
    std::array<float, 3> center{};
    float top = 0.5f, bottom = 0.5f, side = 0.5f;
};

struct SdfPart {
    int id = 0;
    SdfKind kind = SdfKind::Ellipsoid;
    SdfOp op = SdfOp::Add;
    SdfMirror mirror = SdfMirror::None;
    float blend = 0.f; // width of the smooth joint (or of the smooth cut)
    std::array<float, 3> center{}, radii{ 0.5f, 0.5f, 0.5f }, rotation{}; // ellipsoid only; rotation: YXZ Euler degrees
    std::vector<SdfSection> sections;                                    // tube only, at least two
};

struct SdfModel {
    std::vector<SdfPart> parts;
    int nextId = 1;
    int nextSectionId = 1;
    int resolution = 128; // cells along the longest side
};

inline constexpr size_t kSdfMaxParts = 256;
inline constexpr size_t kSdfMaxSections = 2048;
inline constexpr int kSdfMinResolution = 16;
inline constexpr int kSdfMaxResolution = 512;
inline constexpr size_t kSdfMaxSamples = 16'000'000;
inline constexpr size_t kSdfMaxTriangles = 2'000'000;

enum class SdfEditOp { AddPart, SetPart, RemovePart, DuplicatePart, MovePart, AddSection, SetSection, RemoveSection, Quality };

enum SdfField : unsigned {
    // SetPart
    SdfFieldOp = 1, SdfFieldMirror = 2, SdfFieldBlend = 4, SdfFieldCenter = 8, SdfFieldRadii = 16, SdfFieldRotation = 32,
    // SetSection (SdfFieldCenter for the centre)
    SdfFieldTop = 64, SdfFieldBottom = 128, SdfFieldSide = 256,
};

struct SdfEdit {
    SdfEditOp op = SdfEditOp::AddPart;
    int partId = 0;
    int sectionId = 0;   // AddSection: insert after this section (0 = at the end)
    unsigned fields = 0; // SetPart, SetSection
    int index = 0;       // MovePart: the new position in the list
    int resolution = 0;  // Quality
    SdfPart part;        // AddPart (ids are assigned here), SetPart; DuplicatePart: part.center is the offset of the copy
    SdfSection section;  // AddSection, SetSection
};

struct SdfEditResult {
    int partId = 0;
    int sectionId = 0;
    bool changed = false;
};

bool validateSdf(const SdfModel& model, std::string& error);

// Writes the edited copy of `model` to `output` (never changes `model`). False with a reason, and `output` untouched, when the edit
// refers to something missing (notFound is set) or breaks a limit.
bool editSdf(const SdfModel& model, const SdfEdit& edit, SdfModel& output, SdfEditResult& result, std::string& error, bool* notFound = nullptr);

// Signed distance at `count` points (xyz each). An empty model reads as far outside (1e6).
bool sampleSdf(const SdfModel& model, const float* points, size_t count, float* values, std::string& error);

// The part whose handle (a sphere at an ellipsoid's centre or at a tube section's centre) the ray hits first. Mirrored copies are not
// handles. Ids are 0 when nothing is hit; sectionId is 0 for an ellipsoid.
void pickSdf(const SdfModel& model, const std::array<float, 3>& origin, const std::array<float, 3>& direction, int& partId, int& sectionId);

// The surface at distance 0 (indexed marching cubes, normals from the distance gradient, uvs (x, z) / extent). resolution 0 uses the
// model's own. An empty mesh when nothing is added. Cancellation and budgets never expose a partial surface.
bool buildSdfSurface(const SdfModel& model, Graphics::MeshData& output, std::string& error, int resolution = 0,
                     const std::function<bool()>& cancelled = {});

}
