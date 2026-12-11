#pragma once
#include <stdint.h>
#ifdef _WIN32
#define SURFACE_API __declspec(dllexport)
#else
#define SURFACE_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif
// Fixed bicubic patch: 48 doubles (U varies fastest), 867 floats,
// 1536 indices. Returns 0 on success, 1 for invalid arguments, 2 for
// invalid geometry. Outputs are untouched on failure; buffers must not alias.
SURFACE_API int surface_build(const double* points, uint32_t point_count,
    float* positions, uint32_t position_capacity,
    uint32_t* indices, uint32_t index_capacity);
// As above, also returns 289 analytic unit normals (867 floats).
SURFACE_API int surface_build_normals(const double* points, uint32_t point_count,
    float* positions, uint32_t position_capacity,
    uint32_t* indices, uint32_t index_capacity,
    float* normals, uint32_t normal_capacity);
#ifdef __cplusplus
}
#endif
