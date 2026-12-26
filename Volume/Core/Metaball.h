#pragma once
#include "IsoMesher.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace Phantom::Volume {
struct Metaball {
    int id = 1;
    std::array<float, 3> center{};
    float radius = 1.f, strength = 1.f;
};
struct MetaballModel {
    std::vector<Metaball> balls{{}};
    int nextId = 2;
    int resolution = 64; // cells along the longest side
    float isoLevel = .5f;
};
inline bool validateMetaballs(const MetaballModel& m, std::string& error) {
    auto bad = [&](const char* text) { error = text; return false; };
    if (m.balls.size() > 256 || m.resolution < 16 || m.resolution > 128 ||
        !std::isfinite(m.isoLevel) || m.isoLevel < .01f || m.isoLevel > 100.f)
        return bad("metaballs require at most 256 balls, resolution 16..128 and iso 0.01..100");
    std::map<int, bool> ids;
    for (const auto& b : m.balls) {
        if (b.id <= 0 || b.id >= m.nextId || !ids.emplace(b.id, true).second ||
            !std::isfinite(b.radius) || b.radius < .001f || b.radius > 10000.f ||
            !std::isfinite(b.strength) || std::abs(b.strength) > 100.f)
            return bad("invalid metaball id, radius (0.001..10000), or strength (-100..100)");
        for (float c : b.center) if (!std::isfinite(c) || std::abs(c) > 1000000.f) return bad("invalid metaball center");
    }
    if (m.nextId <= 0 || m.nextId == std::numeric_limits<int>::max()) return bad("metaball id budget exhausted");
    error.clear(); return true;
}
// Compact C2 kernel. Positive values are inside; the outward normal is minus the gradient.
inline float metaballField(const MetaballModel& m, const std::array<float, 3>& p, std::array<float, 3>* gradient = nullptr) {
    float field = 0.f;
    if (gradient) *gradient = {};
    for (const auto& b : m.balls) {
        float d2 = 0.f;
        for (int a = 0; a < 3; ++a) d2 += (p[a] - b.center[a]) * (p[a] - b.center[a]);
        const float rr = b.radius * b.radius;
        if (d2 >= rr) continue;
        const float t = 1.f - d2 / rr;
        field += b.strength * t * t * t;
        if (gradient) for (int a = 0; a < 3; ++a) (*gradient)[a] -= 6.f * b.strength * t * t * (p[a] - b.center[a]) / rr;
    }
    return field;
}

// Indexed marching cubes. Lattice-edge keys share vertices across adjacent cells. A fresh result is
// returned only on success; cancellation and budgets never expose a partially generated surface.
inline bool buildMetaballs(const MetaballModel& m, Graphics::MeshData& output, std::string& error,
                          int resolution = 0, const std::function<bool()>& cancelled = {}) {
    if (!validateMetaballs(m, error)) return false;
    std::array<float, 3> lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};
    bool positive = false;
    for (const auto& b : m.balls) if (b.strength > 0.f) {
        positive = true;
        for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], b.center[a] - b.radius); hi[a] = std::max(hi[a], b.center[a] + b.radius); }
    }
    if (!positive) { output = {}; return true; }
    const int res = resolution ? resolution : m.resolution;
    if (res < 16 || res > 128) { error = "invalid generation resolution"; return false; }
    const float extent = std::max({hi[0]-lo[0], hi[1]-lo[1], hi[2]-lo[2]});
    const float step = extent / static_cast<float>(res);
    std::array<int, 3> n;
    for (int a = 0; a < 3; ++a) { n[a] = static_cast<int>(std::ceil((hi[a]-lo[a])/step)) + 3; lo[a] -= step; }
    const size_t samples = size_t(n[0])*n[1]*n[2];
    if (samples > 2300000 || samples * m.balls.size() > 300000000) { error = "metaball generation budget exceeded; reduce quality or ball count"; return false; }
    auto index = [&](int x, int y, int z) { return size_t((z*n[1]+y)*n[0]+x); };
    auto position = [&](int x, int y, int z) { return std::array<float,3>{lo[0]+x*step,lo[1]+y*step,lo[2]+z*step}; };
    std::vector<float> field(samples);
    for (int z = 0; z < n[2]; ++z) {
        if (cancelled && cancelled()) { error = "cancelled"; return false; }
        for (int y = 0; y < n[1]; ++y) for (int x = 0; x < n[0]; ++x) field[index(x,y,z)] = metaballField(m, position(x,y,z));
    }
    const auto gradient = [&](const std::array<float,3>& q) { std::array<float,3> g; metaballField(m, q, &g); return g; };
    return marchIsoSurface(n, lo, step, field, m.isoLevel, extent, gradient, size_t(3000000), "metaball triangle budget exceeded",
                           cancelled, output, error);
}
}
