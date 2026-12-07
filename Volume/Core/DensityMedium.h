#pragma once
#include <algorithm>
#include "ScalarGrid3d.h"
#include "VolumeScattering.h"

namespace Phantom::Volume {
// Local rays retain the WORLD distance parameter after an affine inverse transform.
// Constant boundary extension inside the half-cell support avoids losing half a voxel.
inline RayResult integrateDensity(const ScalarGrid3d& grid, const Math::Vector3df& origin,
    const Math::Vector3df& direction, float distance, float step, float densityScale,
    float extinction, float albedo, float source)
{
    RayResult result;
    float nearT, farT;
    const auto& d = grid.desc();
    if (!VolumeScattering::intersectBox(origin, direction, d.origin, d.maxCorner(), nearT, farT)) return result;
    farT = std::min(farT, distance);
    if (nearT >= farT) return result;
    // Bound work explicitly; never silently return a partially integrated result.
    const double count = std::ceil(double(farT - nearT) / step);
    if (count > 1000000) { result.hitCap = true; return result; }
    for (float t = nearT; t < farT;) {
        const float ds = std::min(step, farT - t);
        if (t + ds <= t) { result.hitCap = true; break; }
        auto p = origin + direction * (t + ds * 0.5f);
        const auto lo = d.origin + Math::Vector3df(0.5f * d.cellSize);
        const auto hi = d.maxCorner() - Math::Vector3df(0.5f * d.cellSize);
        p.x = std::clamp(p.x, lo.x, hi.x); p.y = std::clamp(p.y, lo.y, hi.y); p.z = std::clamp(p.z, lo.z, hi.z);
        const float a = -std::expm1(-grid.sample(p) * densityScale * extinction * ds);
        result.radiance += Math::Vector3df(result.transmittance * a * albedo * source);
        result.transmittance *= 1 - a;
        ++result.steps;
        t += ds;
    }
    return result;
}
}
