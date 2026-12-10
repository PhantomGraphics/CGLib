#include "SurfaceMeshBuilder.h"
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace Phantom::Graphics {
namespace {
using Math::Vector3dd;
bool finite(const Vector3dd& p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}
bool fail(const char* reason) {
    std::fprintf(stderr, "SurfaceMeshBuilder: %s\n", reason);
    return false;
}
template<typename T>
bool buildSurface(const Math::IDifferentiableSurface3d<T>& surface,
                  const SurfaceMeshOptions& o, MeshData& output) {
    const uint64_t width = uint64_t(o.segmentsU)+1;
    const uint64_t height = uint64_t(o.segmentsV)+1;
    if (!o.segmentsU || !o.segmentsV || width > o.maxVertices ||
        height > o.maxVertices || width*height > o.maxVertices ||
        width*height > std::numeric_limits<uint32_t>::max())
        return fail("invalid subdivision count or vertex budget exceeded");
    const uint64_t indexCount = uint64_t(o.segmentsU)*o.segmentsV*6;
    MeshData mesh;
    if (width*height > mesh.vertices.max_size() || indexCount > mesh.indices.max_size())
        return fail("mesh exceeds container capacity");
    mesh.vertices.reserve(static_cast<size_t>(width*height));
    mesh.indices.reserve(static_cast<size_t>(indexCount));
    for (uint64_t j = 0; j < height; ++j) {
        for (uint64_t i = 0; i < width; ++i) {
            const T u = T(i)/T(o.segmentsU), v = T(j)/T(o.segmentsV);
            const Vector3dd p(surface.getPosition(u,v));
            Vector3dd du(surface.getDerivativeU(u,v)), dv(surface.getDerivativeV(u,v));
            if (!finite(p) || !finite(du) || !finite(dv)) return fail("non-finite sample");
            const double lu = glm::length(du), lv = glm::length(dv);
            if (!std::isfinite(lu) || !std::isfinite(lv) || lu == 0 || lv == 0)
                return fail("singular derivative");
            du /= lu;
            dv /= lv;
            Vector3dd n = glm::cross(du,dv);
            const double ln = glm::length(n);
            if (!std::isfinite(ln) || ln <= 1e-12) return fail("singular normal");
            n /= ln;
            MeshVertex vertex{};
            for (int k = 0; k < 3; ++k) {
                if (std::abs(p[k]) > std::numeric_limits<float>::max())
                    return fail("position exceeds float range");
                vertex.pos[k] = static_cast<float>(p[k]);
                vertex.nrm[k] = static_cast<float>(n[k]);
                vertex.tangent[k] = static_cast<float>(du[k]);
            }
            vertex.uv[0] = vertex.normalUV[0] = static_cast<float>(u);
            vertex.uv[1] = vertex.normalUV[1] = static_cast<float>(v);
            mesh.vertices.push_back(vertex);
        }
    }
    for (uint32_t j = 0; j < o.segmentsV; ++j) {
        for (uint32_t i = 0; i < o.segmentsU; ++i) {
            const auto a = static_cast<uint32_t>(uint64_t(j)*width+i);
            const auto b = a+1, c = static_cast<uint32_t>(a+width), d = c+1;
            mesh.indices.insert(mesh.indices.end(), {a,b,d,a,d,c});
        }
    }
    // Check the actual float mesh: conversion may collapse otherwise valid double positions.
    for (size_t i = 0; i < mesh.indices.size(); i += 3) {
        const auto& a = mesh.vertices[mesh.indices[i]];
        const auto& b = mesh.vertices[mesh.indices[i+1]];
        const auto& c = mesh.vertices[mesh.indices[i+2]];
        const auto position = [](const MeshVertex& v) { return Vector3dd(v.pos[0],v.pos[1],v.pos[2]); };
        const auto normal = [](const MeshVertex& v) { return Vector3dd(v.nrm[0],v.nrm[1],v.nrm[2]); };
        const auto face = glm::cross(position(b)-position(a),position(c)-position(a));
        if (glm::dot(face,normal(a)+normal(b)+normal(c)) <= 0)
            return fail("collapsed or inverted triangle; increase subdivisions or repair the patch");
    }
    output = std::move(mesh);
    return true;
}
}
bool SurfaceMeshBuilder::build(const Math::IDifferentiableSurface3dd& s, const SurfaceMeshOptions& o, MeshData& out) {
    return buildSurface(s,o,out);
}
bool SurfaceMeshBuilder::build(const Math::IDifferentiableSurface3df& s, const SurfaceMeshOptions& o, MeshData& out) {
    return buildSurface(s,o,out);
}
}
