#include "SurfaceApi.h"
#include "SurfaceMeshBuilder.h"
#include "../../Math/Core/BezierSurface3d.h"

int surface_build(const double* points, uint32_t point_count,
    float* positions, uint32_t position_capacity,
    uint32_t* indices, uint32_t index_capacity) {
    if (!points || !positions || !indices || point_count != 48 ||
        position_capacity < 867 || index_capacity < 1536) return 1;
    Phantom::Math::BezierSurface3dd patch;
    Phantom::Math::BezierSurface3dd::ControlPoints control;
    for (size_t i = 0; i < 16; ++i)
        control[i] = Phantom::Math::Vector3dd(points[3*i], points[3*i+1], points[3*i+2]);
    if (!patch.setControlPoints(control)) return 1;
    Phantom::Graphics::MeshData mesh;
    if (!Phantom::Graphics::SurfaceMeshBuilder::build(patch, {16,16}, mesh)) return 2;
    for (size_t i = 0; i < mesh.vertices.size(); ++i)
        for (size_t k = 0; k < 3; ++k) positions[3*i+k] = mesh.vertices[i].pos[k];
    for (size_t i = 0; i < mesh.indices.size(); ++i) indices[i] = mesh.indices[i];
    return 0;
}
