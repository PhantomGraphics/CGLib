#pragma once

#include "AuthoredRig.h"
#include "RigSkinning.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Phantom::Animation {

// Shape values of a generated human body. Every value except height is in [-1, 1] and 0 is the standard body.
// The order is part of the C ABI (pan_human_create takes the values as an array in this order).
struct HumanShape {
    static constexpr int Count = 21;

    float build = 0.f, muscle = 0.f, shoulders = 0.f, chest = 0.f, waist = 0.f, hips = 0.f;
    float armLength = 0.f, legLength = 0.f, neck = 0.f, headSize = 0.f;
    float faceWidth = 0.f, jaw = 0.f, chin = 0.f, cheekbones = 0.f, eyeSpacing = 0.f, eyeSize = 0.f;
    float noseWidth = 0.f, noseLength = 0.f, mouthWidth = 0.f, lips = 0.f, earSize = 0.f;

    static HumanShape fromArray(const std::array<float, Count>& v);
};

struct HumanParams {
    float      height = 1.7f;   // standing height in rig units, feet at y = 0
    int        detail = 2;      // Catmull-Clark steps over the base cage (1 or 2)
    HumanShape shape;
    bool       fingers = false; // adds finger bones (2 for the thumb, 3 for the others) and moves the hand weights to them
};

// Points of the face on the finished surface, in rig units. Left is +X.
struct HumanLandmarks {
    glm::vec3 eyeLeft{0.f}, eyeRight{0.f}, noseTip{0.f}, mouth{0.f}, chin{0.f}, crown{0.f};
    float     eyeHalfWidth = 0.f, eyeHalfHeight = 0.f;
};

// A closed quad mesh in a T pose facing +Z (left is +X), the bones that fit it and one weight set per vertex.
// Vertex count and faces depend only on detail, so two bodies of the same detail can exchange vertex positions.
struct HumanBody {
    RigResult                            status;
    std::vector<glm::vec3>               positions;
    std::vector<std::array<uint32_t, 4>> faces;   // counter-clockwise seen from outside
    AuthoredRig                          rig;     // Root, Spine, Neck, Head and per side arm and leg chains (.L / .R)
    std::vector<VertexInfluence>         weights; // per vertex, up to 4 bones, sum 1
    // Texture coordinates per face corner (4 per face, in face order), one chart per body part in 0..1 without overlap.
    // Like the faces they depend only on detail.
    std::vector<glm::vec2>               cornerUvs;
    HumanLandmarks                       landmarks;
};

HumanBody makeHumanBody(const HumanParams& params);

} // namespace Phantom::Animation
