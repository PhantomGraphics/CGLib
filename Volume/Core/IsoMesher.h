#pragma once
#include "MarchingCubesTable.h"
#include "../../Graphics/Core/MeshData.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Phantom::Volume {

// Indexed marching cubes over a sampled scalar field. Larger values are inside; lattice sample (x, y, z) sits at lo + (x, y, z) * step
// and field is x-fastest. Lattice-edge keys share vertices across adjacent cells. `gradient(p)` returns the gradient of the field at a
// vertex (the outward normal is its negation). Vertex uvs are (x, z) / uvExtent. A fresh result is returned only on success.
// orientByGradient turns each triangle to face its vertex normals. Without it the table's own order is kept (counter-clockwise from
// outside), which stays consistent at sharp creases where the normals of one triangle disagree.
template <typename Gradient>
bool marchIsoSurface(const std::array<int, 3>& n, const std::array<float, 3>& lo, float step, const std::vector<float>& field,
                     float iso, float uvExtent, const Gradient& gradient, size_t maxIndices, const char* budgetError,
                     const std::function<bool()>& cancelled, Graphics::MeshData& output, std::string& error,
                     bool orientByGradient = true) {
    auto index = [&](int x, int y, int z) { return uint32_t((z * n[1] + y) * n[0] + x); };
    auto position = [&](int x, int y, int z) { return std::array<float, 3>{ lo[0] + x * step, lo[1] + y * step, lo[2] + z * step }; };
    constexpr int corners[8][3] = { {0,0,0},{1,0,0},{1,1,0},{0,1,0},{0,0,1},{1,0,1},{1,1,1},{0,1,1} };
    constexpr int edges[12][2] = { {0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7} };
    Graphics::MeshData mesh;
    std::unordered_map<uint64_t, uint32_t> shared;
    using namespace Space::MarchingCubesTable;
    for (int z = 0; z < n[2] - 1; ++z) {
        if (cancelled && cancelled()) { error = "cancelled"; return false; }
        for (int y = 0; y < n[1] - 1; ++y) for (int x = 0; x < n[0] - 1; ++x) {
            uint32_t lattice[8]; int code = 0;
            for (int c = 0; c < 8; ++c) {
                const auto& o = corners[c];
                lattice[c] = index(x + o[0], y + o[1], z + o[2]);
                if (field[lattice[c]] < iso) code |= 1 << c;
            }
            if (!edgeTable[code]) continue;
            std::array<float, 3> p[8];
            for (int c = 0; c < 8; ++c) p[c] = position(x + corners[c][0], y + corners[c][1], z + corners[c][2]);
            uint32_t v[12]{};
            for (int e = 0; e < 12; ++e) if (edgeTable[code] & (1 << e)) {
                const int a = edges[e][0], b = edges[e][1];
                const float t = std::clamp((iso - field[lattice[a]]) / (field[lattice[b]] - field[lattice[a]]), 0.f, 1.f);
                // Exact endpoint intersections must also share across distinct incident lattice edges.
                uint32_t ka = lattice[a], kb = lattice[b];
                if (t == 0.f) kb = ka; else if (t == 1.f) ka = kb;
                const uint64_t key = (uint64_t(std::min(ka, kb)) << 32) | std::max(ka, kb);
                auto it = shared.find(key);
                if (it != shared.end()) { v[e] = it->second; continue; }
                Graphics::MeshVertex vertex{}; std::array<float, 3> q;
                for (int axis = 0; axis < 3; ++axis) vertex.pos[axis] = q[axis] = p[a][axis] + t * (p[b][axis] - p[a][axis]);
                const std::array<float, 3> g = gradient(q);
                const float len = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
                for (int axis = 0; axis < 3; ++axis) vertex.nrm[axis] = len > 1.e-12f ? -g[axis] / len : (axis == 1 ? 1.f : 0.f);
                vertex.uv[0] = q[0] / uvExtent; vertex.uv[1] = q[2] / uvExtent;
                v[e] = uint32_t(mesh.vertices.size()); shared.emplace(key, v[e]); mesh.vertices.push_back(vertex);
            }
            for (int t = 0; Space::triTable[code][t] >= 0; t += 3) {
                uint32_t a = v[Space::triTable[code][t]], b = v[Space::triTable[code][t + 1]], c = v[Space::triTable[code][t + 2]];
                if (a == b || b == c || a == c) continue;
                const auto& va = mesh.vertices[a]; const auto& vb = mesh.vertices[b]; const auto& vc = mesh.vertices[c];
                float u[3], w[3], normal[3];
                for (int k = 0; k < 3; ++k) { u[k] = vb.pos[k] - va.pos[k]; w[k] = vc.pos[k] - va.pos[k]; }
                for (int k = 0; k < 3; ++k) normal[k] = u[(k + 1) % 3] * w[(k + 2) % 3] - u[(k + 2) % 3] * w[(k + 1) % 3];
                float area = 0.f, dot = 0.f;
                for (int k = 0; k < 3; ++k) { area += normal[k] * normal[k]; dot += normal[k] * (va.nrm[k] + vb.nrm[k] + vc.nrm[k]); }
                if (area == 0.f && orientByGradient) continue;
                if (orientByGradient && dot < 0.f) std::swap(b, c);
                mesh.indices.insert(mesh.indices.end(), { a, b, c });
                if (mesh.indices.size() > maxIndices) { error = budgetError; return false; }
            }
        }
    }
    output = std::move(mesh); error.clear(); return true;
}
}
