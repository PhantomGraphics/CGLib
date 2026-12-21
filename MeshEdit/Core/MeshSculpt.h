#pragma once

#include "MeshEditOperations.h"
#include "CGLib/Math/Core/Vector3d.h"
#include <memory>
#include <optional>
#include <span>

namespace Phantom::MeshEdit {

enum class SculptBrush { Grab, Draw, Smooth };

struct SculptDab {
    SculptBrush brush = SculptBrush::Draw;
    Math::Vector3df center{0.f};
    float radius = 1.f;
    float strength = 1.f; // Draw: signed object-space distance. Smooth: blend in [0, 1].
    Falloff falloff = Falloff::Smooth;
    Math::Vector3df displacement{0.f}; // Grab: total displacement from beginGrab(), scaled by strength.
    // Unit normal and plane offset (dot(normal, position) = offset), in object space.
    std::optional<std::pair<Math::Vector3df, float>> mirrorPlane;
};

struct SculptHit {
    uint32_t face;
    float distance;
    Math::Vector3df position;
    Math::Vector3df normal;
};

class SculptSurface {
public:
    // The source must be a validated EditableMesh. The surface owns its working state.
    explicit SculptSurface(const EditableMesh& mesh);
    ~SculptSurface();

    std::span<const Math::Vector3df> positions() const;
    // Area-weighted geometric normals per logical vertex. Stored corner normals
    // (including hard-edge splits) are handled by withPositions().
    std::span<const Math::Vector3df> normals() const;
    std::optional<SculptHit> raycast(const Math::Vector3df& origin, const Math::Vector3df& direction) const;

    void beginGrab();
    void endGrab();
    // Grab requires beginGrab(); Draw/Smooth require no active grab. A mask is empty or
    // parallel to positions, with values in [0, 1] (1 protects a vertex). Returns dense
    // vertex indices changed by this dab. An invalid dab leaves the surface unchanged.
    bool dab(const SculptDab& dab, std::span<const float> mask, std::vector<uint32_t>& changed);

private:
    struct State;
    std::unique_ptr<State> state;
};

// Positions follow source.vertices order. The source must be validated. On failure out is unchanged.
bool withPositions(const EditableMesh& source, std::span<const Math::Vector3df> positions,
                   EditableMesh& out, std::string* error = nullptr);

}
