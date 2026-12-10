#pragma once
#include "ISurface3d.h"

namespace Phantom::Math {

// A surface on the unit parameter square [0,1]^2, with analytic first derivatives.
// Existing ISurface3d implementations need not implement this interface.
template<typename T>
class IDifferentiableSurface3d : public ISurface3d<T> {
public:
    virtual Vector3d<T> getDerivativeU(T u, T v) const = 0;
    virtual Vector3d<T> getDerivativeV(T u, T v) const = 0;
};

using IDifferentiableSurface3df = IDifferentiableSurface3d<float>;
using IDifferentiableSurface3dd = IDifferentiableSurface3d<double>;
}
