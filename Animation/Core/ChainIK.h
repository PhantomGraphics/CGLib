#pragma once

#define GLM_FORCE_RADIANS
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/glm.hpp>

#include "IKSolver.h"

#include <vector>

namespace Phantom::Animation {

// IK on a run of nodes of an already posed hierarchy, used to evaluate constraints every frame (CharacterPose.cpp). Unlike RigIK it
// takes the current local matrices, needs no rig, and blends its result with the incoming pose.
//
// A chain of two bones is solved exactly (law of cosines). The bend plane is the pole's when there is one, else the one of the
// incoming pose, so the result is continuous over time; a perfectly straight incoming chain without a pole bends toward +Z of the
// space of `parentGlobal`. Other chain lengths, and a two bone chain whose joint limits cut the exact solution, use CCD (IKSolver).
struct ChainIKRequest {
    glm::mat4                 parentGlobal{ 1.f };  // global of the parent of chain[0]
    glm::vec3                 tip{ 0.f };           // effector in the last node's local space
    glm::vec3                 target{ 0.f };        // in the space of parentGlobal
    bool                      hasPole = false;
    glm::vec3                 pole{ 0.f };          // the middle joint turns toward this point
    float                     weight = 1.f;         // 0 = incoming pose, 1 = solved
    std::vector<glm::quat>    restRotation;         // rest local rotation per chain node (what the limits are measured from)
    std::vector<IKJointLimit> limits;               // per chain node, root first; empty or short = free
    int                       iterations = 60;
    float                     stepRad = 0.5f;
};

namespace ChainIK {

// `local` holds the chain's local matrices, root first, and receives the result (only rotations change). `tipNodeLocal`, when
// given, is the local matrix of a child of the last node: its orientation in the space of parentGlobal is kept as it came in.
void solve(const ChainIKRequest& request, std::vector<glm::mat4>& local, glm::mat4* tipNodeLocal);

} // namespace ChainIK

} // namespace Phantom::Animation
