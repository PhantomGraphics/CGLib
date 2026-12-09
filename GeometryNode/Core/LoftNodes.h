#pragma once

// Section / Loft: a body made from a row of cross sections along +X.
//
//   Section  a closed ring (a point set, no triangles) in the YZ plane
//   Loft     skins rings with the same point count, ordered by the X of their centroid

#include "NodeRegistry.h"

namespace Phantom::GeometryNode {

void registerLoftNodes(NodeRegistry& registry);

}  // namespace Phantom::GeometryNode
