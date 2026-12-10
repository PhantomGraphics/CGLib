#pragma once
#include "IDifferentiableSurface3d.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <type_traits>

namespace Phantom::Math {

// Bicubic, non-rational Bezier patch. Point (i,j) is stored at j*4+i (U varies fastest).
// Evaluation requires finite u,v in [0,1]; values outside this range extrapolate.
template<typename T>
class BezierSurface3d final : public IDifferentiableSurface3d<T> {
    static_assert(std::is_floating_point_v<T>, "BezierSurface3d requires floating-point coordinates");
public:
    using ControlPoints = std::array<Vector3d<T>, 16>;

    // Initially a unit XY plane, facing +Z. This value type is suitable for undo snapshots.
    BezierSurface3d() {
        for (size_t j = 0; j < 4; ++j)
            for (size_t i = 0; i < 4; ++i)
                points_[j*4+i] = Vector3d<T>(T(i)/T(3), T(j)/T(3), T(0));
    }

    const ControlPoints& getControlPoints() const { return points_; }
    std::optional<Vector3d<T>> getControlPoint(size_t i, size_t j) const {
        if (i >= 4 || j >= 4) return std::nullopt;
        return points_[j*4+i];
    }
    bool setControlPoint(size_t i, size_t j, const Vector3d<T>& p) {
        if (i >= 4 || j >= 4 || !finite(p)) {
            std::fprintf(stderr, "BezierSurface3d: invalid control point\n");
            return false;
        }
        points_[j*4+i] = p;
        return true;
    }
    bool setControlPoints(const ControlPoints& points) {
        for (const auto& p : points) {
            if (!finite(p)) {
                std::fprintf(stderr, "BezierSurface3d: non-finite control point\n");
                return false;
            }
        }
        points_ = points;
        return true;
    }
    Vector3d<T> getPosition(T u, T v) const override {
        const auto bu = basis(u), bv = basis(v);
        Vector3d<T> p(T(0));
        for (size_t j = 0; j < 4; ++j)
            for (size_t i = 0; i < 4; ++i)
                p += points_[j*4+i] * (bu[i]*bv[j]);
        return p;
    }
    Vector3d<T> getDerivativeU(T u, T v) const override {
        const auto bu = quadratic(u);
        const auto bv = basis(v);
        Vector3d<T> p(T(0));
        for (size_t j = 0; j < 4; ++j)
            for (size_t i = 0; i < 3; ++i)
                p += (points_[j*4+i+1]-points_[j*4+i]) * (T(3)*bu[i]*bv[j]);
        return p;
    }
    Vector3d<T> getDerivativeV(T u, T v) const override {
        const auto bu = basis(u);
        const auto bv = quadratic(v);
        Vector3d<T> p(T(0));
        for (size_t j = 0; j < 3; ++j)
            for (size_t i = 0; i < 4; ++i)
                p += (points_[(j+1)*4+i]-points_[j*4+i]) * (T(3)*bu[i]*bv[j]);
        return p;
    }
private:
    static bool finite(const Vector3d<T>& p) {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
    }
    static std::array<T,4> basis(T t) {
        const T s = T(1)-t;
        return {s*s*s, T(3)*t*s*s, T(3)*t*t*s, t*t*t};
    }
    static std::array<T,3> quadratic(T t) {
        const T s = T(1)-t;
        return {s*s, T(2)*t*s, t*t};
    }
    ControlPoints points_;
};
using BezierSurface3df = BezierSurface3d<float>;
using BezierSurface3dd = BezierSurface3d<double>;
}
