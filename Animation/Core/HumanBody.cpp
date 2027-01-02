#include "HumanBody.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <tuple>
#include <utility>

// The body is modelled in two steps.
// 1. A base cage: the outer faces of a set of unit cells in an integer lattice (torso, legs, arms, hands, neck, head, ears).
//    The union of cells gives a closed quad surface whose topology never changes; each lattice vertex is then placed by the
//    part it belongs to, using the shape values.
// 2. Catmull-Clark subdivision, which also blends the bone weights, followed by the face features on the head.
// Lattice axes follow the body: i = across (+X), j = up, k = front (+Z). Torso cells are i 0..4, j 0..6, k 0..2.

namespace Phantom::Animation {

HumanShape HumanShape::fromArray(const std::array<float, Count>& v)
{
    HumanShape s;
    float* fields[Count] = { &s.build, &s.muscle, &s.shoulders, &s.chest, &s.waist, &s.hips, &s.armLength, &s.legLength, &s.neck, &s.headSize,
                             &s.faceWidth, &s.jaw, &s.chin, &s.cheekbones, &s.eyeSpacing, &s.eyeSize, &s.noseWidth, &s.noseLength, &s.mouthWidth,
                             &s.lips, &s.earSize };
    for (int i = 0; i < Count; ++i) *fields[i] = v[static_cast<size_t>(i)];
    return s;
}

namespace {

enum Bone : int { Root, Spine, Neck, Head, UpperArmL, LowerArmL, HandL, UpperLegL, LowerLegL, FootL, UpperArmR, LowerArmR, HandR, UpperLegR, LowerLegR, FootR,
                  FingerL, // Thumb1..2, then Index, Middle, Ring, Little 1..3; the right hand follows
                  FingerBones = 14, FingerR = FingerL + FingerBones, BoneCount = FingerR + FingerBones };

// The first finger bone of a hand, as an offset from FingerL: thumb, index, middle, ring, little.
constexpr int FingerStart[5] = { 0, 2, 5, 8, 11 };

constexpr int ArmLayers = 7;                  // cells from the torso side to the wrist
constexpr int HeadJ0 = 9, HeadJ1 = 17;        // head vertex levels
constexpr int HeadI0 = -1, HeadI1 = 6;        // head vertex columns (wider and finer than the neck, for the face)
constexpr int HeadK0 = -2, HeadK1 = 5;
constexpr int EarJ = 12;                      // first ear vertex level (the ears span three)
constexpr int LegBottom = -8;                 // sole level

struct Vertex {
    glm::vec3 p{0.f};
    std::array<float, BoneCount> w{};
    float head = 0.f; // 1 on the head, blends to 0 at the neck
};

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<std::array<uint32_t, 4>> faces;
    std::vector<std::array<glm::vec2, 4>> uvs; // per face corner
};

// Proportions in reference units (a standard body is about 1.7 tall); the finished body is scaled to the requested height.
struct Layout {
    HumanShape s;
    float fat, muscle;
    bool fingers = false;
    // torso levels j = 0..7
    std::array<float, 8> torsoY{}, torsoW{}, torsoD{}, torsoZ{};
    float hipJointY, kneeY, ankleY, legX;
    float shoulderX, elbowX, wristX, handTipX, armY;
    float neckRadius, neckBaseY, headBaseY;
    glm::vec3 headCentre{0.f}, headRadius{0.f};

    explicit Layout(const HumanShape& shape) : s(shape), fat(shape.build), muscle(shape.muscle)
    {
        const float leg = 1.f + 0.12f * s.legLength;
        ankleY = 0.085f;
        kneeY = ankleY + 0.40f * leg;
        hipJointY = kneeY + 0.40f * leg;
        legX = 0.092f * (1.f + 0.12f * s.hips + 0.08f * fat);

        const float crotch = hipJointY - 0.035f;
        const float ys[8] = { 0.f, 0.070f, 0.150f, 0.230f, 0.310f, 0.375f, 0.465f, 0.505f };
        const float ws[8] = { 0.142f, 0.168f, 0.144f, 0.130f, 0.152f, 0.172f, 0.186f, 0.108f };
        const float ds[8] = { 0.085f, 0.108f, 0.095f, 0.088f, 0.102f, 0.108f, 0.085f, 0.058f };
        const float zs[8] = { -0.005f, -0.012f, -0.002f, 0.006f, 0.008f, 0.008f, -0.006f, -0.008f };
        for (int j = 0; j < 8; ++j) { torsoY[j] = crotch + ys[j]; torsoW[j] = ws[j]; torsoD[j] = ds[j]; torsoZ[j] = zs[j]; }
        const float hipScale[8] = { 0.6f, 1.f, 0.5f, 0.f, 0.f, 0.f, 0.f, 0.f };
        const float waistScale[8] = { 0.f, 0.2f, 0.7f, 1.f, 0.4f, 0.f, 0.f, 0.f };
        const float chestScale[8] = { 0.f, 0.f, 0.f, 0.f, 0.5f, 1.f, 0.4f, 0.f };
        const float shoulderScale[8] = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.5f, 1.f, 0.6f };
        const float fatScale[8] = { 0.5f, 0.8f, 1.f, 1.f, 0.6f, 0.5f, 0.3f, 0.1f };
        for (int j = 0; j < 8; ++j) {
            torsoW[j] *= 1.f + 0.16f * s.hips * hipScale[j] + 0.18f * s.waist * waistScale[j] + 0.10f * s.chest * chestScale[j]
                       + 0.17f * s.shoulders * shoulderScale[j] + 0.22f * fat * fatScale[j] + 0.07f * muscle * (chestScale[j] + shoulderScale[j]);
            torsoD[j] *= 1.f + 0.10f * s.hips * hipScale[j] + 0.14f * s.waist * waistScale[j] + 0.20f * s.chest * chestScale[j]
                       + 0.42f * fat * fatScale[j] + 0.08f * muscle * chestScale[j];
        }
        torsoZ[2] += 0.02f * std::max(fat, 0.f);
        torsoZ[3] += 0.015f * std::max(fat, 0.f);

        armY = 0.5f * (torsoY[5] + torsoY[6]) + 0.004f;
        shoulderX = torsoW[6] + 0.008f;
        const float arm = 1.f + 0.12f * s.armLength;
        elbowX = shoulderX + 0.262f * arm;
        wristX = elbowX + 0.238f * arm;
        handTipX = wristX + 0.175f;

        neckRadius = 0.058f * (1.f + 0.18f * fat + 0.14f * muscle);
        neckBaseY = torsoY[7];
        headBaseY = neckBaseY + 0.078f * (1.f + 0.40f * s.neck);
        const float head = 1.f + 0.14f * s.headSize;
        headRadius = glm::vec3(0.081f * (1.f + 0.12f * s.faceWidth), 0.117f, 0.100f) * head;
        headCentre = glm::vec3(0.f, headBaseY + headRadius.y * 0.86f, 0.012f);
    }
};

// Square to disc: keeps a lattice cross section round.
glm::vec2 disc(float u, float v)
{
    return { u * std::sqrt(std::max(0.f, 1.f - 0.5f * v * v)), v * std::sqrt(std::max(0.f, 1.f - 0.5f * u * u)) };
}

void weigh(Vertex& v, std::initializer_list<std::pair<int, float>> list)
{
    v.w.fill(0.f);
    for (const auto& [bone, weight] : list) v.w[static_cast<size_t>(bone)] += weight;
}

int side(int bone, bool left) { return left ? bone : bone + (UpperArmR - UpperArmL); }

Vertex torsoVertex(const Layout& L, int i, int j, int k)
{
    static constexpr float U[6] = { -1.f, -0.66f, -0.22f, 0.22f, 0.66f, 1.f };
    static constexpr float V[4] = { -1.f, -0.42f, 0.42f, 1.f };
    Vertex out;
    const glm::vec2 d = disc(U[i], V[k]);
    out.p = { d.x * L.torsoW[j], L.torsoY[j], L.torsoZ[j] + d.y * L.torsoD[j] };
    // Chest and belly carry a little more volume in front.
    if (V[k] > 0.f && (j == 4 || j == 5)) out.p.z += V[k] * 0.012f * (L.s.chest + 0.5f * L.s.muscle) * (1.f - 0.5f * std::abs(U[i]));
    // The crotch stays slightly above the leg roots.
    if (j == 0 && (i == 2 || i == 3)) out.p.y -= 0.015f;

    const bool left = i >= 3;
    switch (j) {
    case 0: if (i == 2 || i == 3) weigh(out, { { Root, 1.f } }); else weigh(out, { { Root, 0.45f }, { side(UpperLegL, left), 0.55f } }); break;
    case 1: if (i == 2 || i == 3) weigh(out, { { Root, 1.f } }); else weigh(out, { { Root, 0.82f }, { side(UpperLegL, left), 0.18f } }); break;
    case 2: weigh(out, { { Root, 0.6f }, { Spine, 0.4f } }); break;
    case 3: weigh(out, { { Root, 0.15f }, { Spine, 0.85f } }); break;
    case 5: if (i == 0 || i == 5) weigh(out, { { Spine, 0.45f }, { side(UpperArmL, left), 0.55f } }); else weigh(out, { { Spine, 1.f } }); break;
    case 6: if (i == 0 || i == 5) weigh(out, { { Spine, 0.55f }, { side(UpperArmL, left), 0.45f } }); else weigh(out, { { Spine, 1.f } }); break;
    case 7: if (i >= 1 && i <= 4) weigh(out, { { Spine, 0.7f }, { Neck, 0.3f } }); else weigh(out, { { Spine, 1.f } }); break;
    default: weigh(out, { { Spine, 1.f } }); break;
    }
    return out;
}

Vertex legVertex(const Layout& L, int i, int j, int k)
{
    const bool left = i >= 3;
    const int column = left ? i - 3 : i;               // 0..2, from -X to +X
    const float u = static_cast<float>(column - 1);
    Vertex out;

    const float thigh = 1.f + 0.30f * L.fat + 0.14f * L.muscle + 0.10f * L.s.hips;
    const float calf = 1.f + 0.20f * L.fat + 0.18f * L.muscle;
    const float hipY = L.hipJointY, kneeY = L.kneeY, ankleY = L.ankleY;

    if (k > 3 || (j == LegBottom) || (j == LegBottom + 1)) {
        // Foot: sole (LegBottom) and instep (LegBottom + 1), extending to the front.
        const bool sole = j == LegBottom;
        static constexpr float Z[6] = { -0.055f, -0.020f, 0.022f, 0.062f, 0.112f, 0.158f };
        static constexpr float Top[6] = { 0.092f, 0.108f, 0.100f, 0.080f, 0.050f, 0.034f };
        static constexpr float Half[6] = { 0.033f, 0.041f, 0.044f, 0.050f, 0.053f, 0.040f };
        const float grow = 1.f + 0.10f * L.fat;
        const float corner = column == 1 ? 1.f : 0.92f;
        out.p = { (left ? 1.f : -1.f) * L.legX + u * Half[k] * grow * 1.1f, sole ? 0.f : Top[k] * corner, Z[k] * (column == 1 ? 1.04f : 0.97f) };
        if (sole || k >= 3) weigh(out, { { side(FootL, left), 1.f } });
        else weigh(out, { { side(FootL, left), 0.55f }, { side(LowerLegL, left), 0.45f } });
        return out;
    }

    float y = 0.f, rx = 0.f, rz = 0.f, z = 0.f, x = L.legX;
    switch (j) {
    case -1: y = hipY - 0.110f; rx = 0.082f * thigh; rz = 0.090f * thigh; z = -0.004f; weigh(out, { { side(UpperLegL, left), 0.9f }, { Root, 0.1f } }); break;
    case -2: y = 0.5f * (hipY + kneeY) - 0.02f; rx = 0.068f * thigh; rz = 0.074f * thigh; weigh(out, { { side(UpperLegL, left), 1.f } }); break;
    case -3: y = kneeY + 0.065f; rx = 0.054f * thigh; rz = 0.058f * thigh; weigh(out, { { side(UpperLegL, left), 0.85f }, { side(LowerLegL, left), 0.15f } }); break;
    case -4: y = kneeY; rx = 0.052f * (1.f + 0.16f * L.fat); rz = 0.056f * (1.f + 0.16f * L.fat); z = 0.004f; weigh(out, { { side(UpperLegL, left), 0.5f }, { side(LowerLegL, left), 0.5f } }); break;
    case -5: y = kneeY - 0.110f; rx = 0.054f * calf; rz = 0.062f * calf; z = -0.010f; weigh(out, { { side(LowerLegL, left), 0.92f }, { side(UpperLegL, left), 0.08f } }); break;
    default: y = ankleY + 0.095f; rx = 0.037f * (1.f + 0.15f * L.fat); rz = 0.042f * (1.f + 0.15f * L.fat); z = -0.006f; weigh(out, { { side(LowerLegL, left), 1.f } }); break;
    }
    static constexpr float V[4] = { -1.f, -0.45f, 0.45f, 1.f };
    const glm::vec2 d = disc(u, V[k]);
    // The thighs stay just apart so the mesh never passes through itself.
    const float inner = left ? -d.x : d.x;
    if (inner > 0.f) rx = std::min(rx, x - 0.006f);
    out.p = { (left ? x : -x) + d.x * rx * 1.08f, y, z + d.y * rz * 1.08f };
    return out;
}

Vertex armVertex(const Layout& L, int d, bool left, int j, int k)
{
    Vertex out;
    const float upper = 1.f + 0.28f * L.fat + 0.24f * L.muscle;
    const float lower = 1.f + 0.18f * L.fat + 0.18f * L.muscle;
    const float span = L.elbowX - L.shoulderX, fore = L.wristX - L.elbowX;
    float x = 0.f, r = 0.f;
    switch (d) {
    case 1: x = L.shoulderX + 0.040f; r = 0.059f * upper; weigh(out, { { side(UpperArmL, left), 0.82f }, { Spine, 0.18f } }); break;
    case 2: x = L.shoulderX + 0.50f * span; r = 0.047f * upper; weigh(out, { { side(UpperArmL, left), 1.f } }); break;
    case 3: x = L.elbowX - 0.045f; r = 0.036f * upper; weigh(out, { { side(UpperArmL, left), 0.85f }, { side(LowerArmL, left), 0.15f } }); break;
    case 4: x = L.elbowX; r = 0.035f * (1.f + 0.12f * L.fat); weigh(out, { { side(UpperArmL, left), 0.5f }, { side(LowerArmL, left), 0.5f } }); break;
    case 5: x = L.elbowX + 0.050f; r = 0.039f * lower; weigh(out, { { side(LowerArmL, left), 0.85f }, { side(UpperArmL, left), 0.15f } }); break;
    case 6: x = L.elbowX + 0.55f * fore; r = 0.033f * lower; weigh(out, { { side(LowerArmL, left), 1.f } }); break;
    default: x = L.wristX; r = 0.027f * (1.f + 0.10f * L.fat); weigh(out, { { side(LowerArmL, left), 0.5f }, { side(HandL, left), 0.5f } }); break;
    }
    const float u = j == 5 ? -1.f : 1.f;
    static constexpr float V[4] = { -1.f, -0.42f, 0.42f, 1.f };
    const glm::vec2 q = disc(u, V[k]);
    out.p = { left ? x : -x, L.armY + q.x * r * (d == 7 ? 0.82f : 1.05f), q.y * r * 1.12f };
    return out;
}

Vertex handVertex(const Layout& L, int d, bool left, int j, int k)
{
    Vertex out;
    const float u = j == 5 ? -1.f : 1.f;
    const float grow = 1.f + 0.12f * L.fat + 0.08f * L.muscle;
    float x = L.wristX, y = L.armY, z = 0.f;
    // Finger order by k pair: little (k -2,-1), ring (0,1), middle (2,3), index (4,5).
    static constexpr float Length[4] = { 0.062f, 0.080f, 0.088f, 0.078f };
    static constexpr float FingerZ[4] = { -0.033f, -0.011f, 0.011f, 0.033f };
    const int finger = std::clamp((k + 2) / 2, 0, 3);
    const float half = ((k + 2) % 2 == 0) ? -1.f : 1.f;

    if (k >= 6) {
        // Thumb: two cells towards the front, angled along the arm.
        const float t = static_cast<float>(k - 5);
        x = L.wristX + 0.028f + 0.026f * t + (d == 8 ? 0.020f : 0.f);
        z = 0.036f + 0.017f * t - (d == 8 ? 0.006f : 0.f);
        y = L.armY + u * (0.0125f - 0.002f * t) * grow - 0.004f * t;
    } else if (d >= 10) {
        const float t = static_cast<float>(d - 9) / 3.f;
        x = L.wristX + 0.090f + Length[finger] * t;
        z = FingerZ[finger] * (1.f + 0.18f * t) + half * 0.0098f * grow * (1.f - 0.15f * t);
        y = L.armY + u * 0.0108f * grow * (1.f - 0.2f * t);
    } else {
        // Palm levels d = 7 (heel), 8 and 9 (knuckles).
        const float across = (static_cast<float>(k) - 1.5f) / 3.5f; // -1..1
        const float width = d == 7 ? 0.031f : d == 8 ? 0.041f : 0.043f;
        x = L.wristX + (d == 7 ? 0.014f : d == 8 ? 0.052f : 0.090f) - (d == 9 ? 0.008f * across * across : 0.f);
        z = across * width * grow;
        y = L.armY + u * (d == 7 ? 0.017f : d == 8 ? 0.015f : 0.012f) * grow;
    }
    weigh(out, { { side(HandL, left), 1.f } });
    if (L.fingers) {
        const int first = left ? FingerL : FingerR;
        if (k >= 6) {
            if (k == 6) weigh(out, { { first, 0.5f }, { first + 1, 0.5f } });
            else weigh(out, { { first + 1, 1.f } });
        } else if (k == 5 && (d == 7 || d == 8)) {
            weigh(out, { { side(HandL, left), 0.5f }, { first, 0.5f } });
        } else if (d >= 9) {
            const int bone = first + FingerStart[4 - finger]; // finger counts from the little finger
            if (d == 9) weigh(out, { { side(HandL, left), 0.5f }, { bone, 0.5f } });
            else if (d == 10) weigh(out, { { bone, 0.5f }, { bone + 1, 0.5f } });
            else if (d == 11) weigh(out, { { bone + 1, 0.5f }, { bone + 2, 0.5f } });
            else weigh(out, { { bone + 2, 1.f } });
        }
    }
    out.p = { left ? x : -x, y, z };
    return out;
}

Vertex neckVertex(const Layout& L, int i, int k)
{
    Vertex out;
    const float u = (static_cast<float>(i) - 2.5f) / 1.5f;
    const float v = (static_cast<float>(k) - 1.5f) / 1.5f;
    const glm::vec2 d = disc(u, v);
    out.p = { d.x * L.neckRadius, 0.5f * (L.neckBaseY + L.headBaseY), -0.004f + d.y * L.neckRadius };
    weigh(out, { { Neck, 1.f } });
    out.head = 0.f;
    return out;
}

Vertex headVertex(const Layout& L, int i, int j, int k)
{
    Vertex out;
    const float u = 2.f * static_cast<float>(i - HeadI0) / static_cast<float>(HeadI1 - HeadI0) - 1.f;
    const float v = 2.f * static_cast<float>(j - HeadJ0) / static_cast<float>(HeadJ1 - HeadJ0) - 1.f;
    const float w = 2.f * static_cast<float>(k - HeadK0) / static_cast<float>(HeadK1 - HeadK0) - 1.f;
    const float x2 = u * u, y2 = v * v, z2 = w * w;
    glm::vec3 q{ u * std::sqrt(1.f - y2 / 2.f - z2 / 2.f + y2 * z2 / 3.f), v * std::sqrt(1.f - z2 / 2.f - x2 / 2.f + z2 * x2 / 3.f),
                 w * std::sqrt(1.f - x2 / 2.f - y2 / 2.f + x2 * y2 / 3.f) };
    // A skull is fuller than an ellipsoid: push towards the box it came from.
    q = glm::mix(q, glm::vec3(u, v, w) * 0.86f, 0.12f);
    // Narrow the lower half towards the jaw and pull the chin forward.
    const float low = std::max(0.f, -q.y);
    glm::vec3 p = q * L.headRadius;
    p.x *= 1.f - low * low * (0.26f - 0.20f * L.s.jaw);
    if (q.z > 0.f) {
        p.z += low * low * q.z * (0.010f + 0.016f * L.s.chin);
        p.y -= low * low * q.z * 0.014f * L.s.chin;
    } else {
        p.z *= 1.f - low * 0.28f; // the back of the skull rounds into the neck
    }
    out.p = L.headCentre + p;
    weigh(out, { { Head, 1.f } });
    if (j == HeadJ0 && q.z < 0.3f) weigh(out, { { Head, 0.6f }, { Neck, 0.4f } });
    out.head = j == HeadJ0 ? 0.6f : 1.f;
    return out;
}

Vertex earVertex(const Layout& L, int i, int j, int k)
{
    const bool left = i > HeadI1;
    Vertex out;
    const float scale = 1.f + 0.35f * L.s.earSize;
    const float v = static_cast<float>(j - EarJ - 1);     // -1..1
    const float w = k == 1 ? -1.f : 1.f;
    const float x = L.headRadius.x * 0.99f + 0.012f * scale;
    out.p = L.headCentre + glm::vec3(left ? x : -x, -0.004f + v * 0.030f * scale, -0.008f + w * 0.012f * scale - 0.006f * std::max(v, 0.f));
    weigh(out, { { Head, 1.f } });
    out.head = 0.f; // face features are not applied to the ears
    return out;
}

Vertex place(const Layout& L, int i, int j, int k)
{
    const bool outside = i < 0 || i > 5;
    const int d = i < 0 ? -i : i - 5; // distance along the arm from the torso side
    if (j >= HeadJ0) return i < HeadI0 || i > HeadI1 ? earVertex(L, i, j, k) : headVertex(L, i, j, k);
    if (outside) {
        const bool left = i > 5;
        if (d >= 8 || k < 0 || k > 3) return handVertex(L, d, left, j, k);
        return armVertex(L, d, left, j, k);
    }
    if (j == 8) return neckVertex(L, i, k);
    if (j < 0) return legVertex(L, i, j, k);
    return torsoVertex(L, i, j, k);
}

using Cell = std::tuple<int, int, int>;

std::set<Cell> bodyCells()
{
    std::set<Cell> cells;
    const auto box = [&](int i0, int i1, int j0, int j1, int k0, int k1) {
        for (int i = i0; i <= i1; ++i)
            for (int j = j0; j <= j1; ++j)
                for (int k = k0; k <= k1; ++k) cells.insert({ i, j, k });
    };
    box(0, 4, 0, 6, 0, 2);       // torso
    box(1, 3, 7, 8, 0, 2);       // neck
    box(HeadI0, HeadI1 - 1, HeadJ0, HeadJ1 - 1, HeadK0, HeadK1 - 1);
    box(HeadI0 - 1, HeadI0 - 1, EarJ, EarJ + 1, 1, 1); // ears
    box(HeadI1, HeadI1, EarJ, EarJ + 1, 1, 1);
    for (const bool left : { false, true }) {
        const auto along = [&](int first, int last, int j0, int j1, int k0, int k1) {
            // first..last count cells outwards from the torso side (1 = touching it).
            if (left) box(4 + first, 4 + last, j0, j1, k0, k1);
            else box(-last, -first, j0, j1, k0, k1);
        };
        const int leg = left ? 3 : 0;
        box(leg, leg + 1, LegBottom, -1, 0, 2);
        box(leg, leg + 1, LegBottom, LegBottom, 3, 4);      // front of the foot
        along(1, ArmLayers, 5, 5, 0, 2);
        along(ArmLayers + 1, ArmLayers + 2, 5, 5, -2, 4);   // palm
        for (int k = -2; k <= 4; k += 2) along(ArmLayers + 3, ArmLayers + 5, 5, 5, k, k); // fingers
        along(ArmLayers + 1, ArmLayers + 1, 5, 5, 5, 6);    // thumb
    }
    return cells;
}

// The part of the body a cell belongs to. A part is crossed at most once by a line along any lattice axis, so projecting the
// faces of one part and one direction along that axis never overlaps.
int partOf(int i, int j, int k)
{
    const bool left = i > 4;
    const int side = left ? 1 : 0;
    const int d = i < 0 ? -i : i - 4;                   // cells from the torso side
    if (j >= HeadJ0) return i < HeadI0 ? 0 : i >= HeadI1 ? 1 : 2; // ears, head
    if (j >= 7) return 3;                               // neck
    if (j < 0) return 4 + (i >= 3 ? 1 : 0);             // legs
    if (i >= 0 && i <= 4) return 6;                     // torso
    if (d <= ArmLayers) return 7 + side;
    if (d <= ArmLayers + 2 && k < 5) return 9 + side;   // palm
    if (d == ArmLayers + 1 && k >= 5) return 11 + side; // thumb
    return 13 + side + 2 * ((k + 2) / 2);               // fingers
}

// Lays the charts (part and face direction) out on shelves in 0..1. Only the lattice is used, so the coordinates do not
// depend on the shape.
void unwrap(const std::vector<std::array<Cell, 4>>& corners, const std::vector<std::pair<int, int>>& chartOf, Mesh& mesh)
{
    struct Chart { glm::vec2 low{ 1.0e9f }, high{ -1.0e9f }, at{ 0.f }; };
    std::map<std::pair<int, int>, Chart> charts;
    std::vector<std::array<glm::vec2, 4>> flat(corners.size());
    for (size_t f = 0; f < corners.size(); ++f) {
        const auto [part, direction] = chartOf[f];
        Chart& chart = charts[chartOf[f]];
        // The face is what is seen most; it gets more texels.
        const float scale = part == 2 && direction == 4 ? 2.5f : 1.f;
        for (size_t c = 0; c < 4; ++c) {
            const auto [i, j, k] = corners[f][c];
            const float x = static_cast<float>(i), y = static_cast<float>(j), z = static_cast<float>(k);
            // Counter-clockwise seen from outside stays counter-clockwise in UV (+X, -X, +Y, -Y, +Z, -Z).
            const glm::vec2 uv[6] = { { -z, y }, { z, y }, { x, -z }, { x, z }, { x, y }, { -x, y } };
            flat[f][c] = uv[direction] * scale;
            chart.low = glm::min(chart.low, flat[f][c]);
            chart.high = glm::max(chart.high, flat[f][c]);
        }
    }
    constexpr float Gap = 0.3f, Width = 60.f;
    std::vector<Chart*> order;
    for (auto& [key, chart] : charts) order.push_back(&chart);
    std::stable_sort(order.begin(), order.end(), [](const Chart* a, const Chart* b) { return a->high.y - a->low.y > b->high.y - b->low.y; });
    glm::vec2 pen{ Gap };
    float shelf = 0.f, used = 0.f;
    for (Chart* chart : order) {
        const glm::vec2 size = chart->high - chart->low;
        if (pen.x + size.x + Gap > Width) { pen = { Gap, pen.y + shelf + Gap }; shelf = 0.f; }
        chart->at = pen;
        pen.x += size.x + Gap;
        shelf = std::max(shelf, size.y);
        used = std::max(used, pen.y + size.y + Gap);
    }
    const float unit = 1.f / std::max(Width, used);
    mesh.uvs.resize(corners.size());
    for (size_t f = 0; f < corners.size(); ++f) {
        const Chart& chart = charts[chartOf[f]];
        for (size_t c = 0; c < 4; ++c) mesh.uvs[f][c] = (flat[f][c] - chart.low + chart.at) * unit;
    }
}

Mesh buildCage(const Layout& L)
{
    const std::set<Cell> cells = bodyCells();
    Mesh mesh;
    std::map<Cell, uint32_t> ids;
    const auto vertex = [&](int i, int j, int k) {
        const auto [it, added] = ids.try_emplace(Cell{ i, j, k }, static_cast<uint32_t>(mesh.vertices.size()));
        if (added) mesh.vertices.push_back(place(L, i, j, k));
        return it->second;
    };
    // The four corners of each cell face, counter-clockwise seen from outside.
    struct Side { int n[3]; int c[4][3]; };
    static constexpr Side Sides[6] = {
        { { 1, 0, 0 },  { { 1, 0, 0 }, { 1, 1, 0 }, { 1, 1, 1 }, { 1, 0, 1 } } },
        { { -1, 0, 0 }, { { 0, 0, 0 }, { 0, 0, 1 }, { 0, 1, 1 }, { 0, 1, 0 } } },
        { { 0, 1, 0 },  { { 0, 1, 0 }, { 0, 1, 1 }, { 1, 1, 1 }, { 1, 1, 0 } } },
        { { 0, -1, 0 }, { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 }, { 0, 0, 1 } } },
        { { 0, 0, 1 },  { { 0, 0, 1 }, { 1, 0, 1 }, { 1, 1, 1 }, { 0, 1, 1 } } },
        { { 0, 0, -1 }, { { 0, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 }, { 1, 0, 0 } } },
    };
    std::vector<std::array<Cell, 4>> corners;
    std::vector<std::pair<int, int>> chartOf;
    for (const auto& [i, j, k] : cells)
        for (int direction = 0; direction < 6; ++direction) {
            const Side& s = Sides[direction];
            if (cells.contains({ i + s.n[0], j + s.n[1], k + s.n[2] })) continue;
            std::array<uint32_t, 4> face{};
            std::array<Cell, 4> lattice{};
            for (int c = 0; c < 4; ++c) {
                lattice[static_cast<size_t>(c)] = { i + s.c[c][0], j + s.c[c][1], k + s.c[c][2] };
                face[static_cast<size_t>(c)] = vertex(i + s.c[c][0], j + s.c[c][1], k + s.c[c][2]);
            }
            mesh.faces.push_back(face);
            corners.push_back(lattice);
            chartOf.push_back({ partOf(i, j, k), direction });
        }
    unwrap(corners, chartOf, mesh);
    return mesh;
}

void add(Vertex& to, const Vertex& from, float scale)
{
    to.p += from.p * scale;
    to.head += from.head * scale;
    for (size_t b = 0; b < BoneCount; ++b) to.w[b] += from.w[b] * scale;
}

// One Catmull-Clark step of a closed quad mesh; bone weights follow the same rules as positions.
Mesh subdivide(const Mesh& in)
{
    const size_t vertexCount = in.vertices.size(), faceCount = in.faces.size();
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> edgeIds;
    std::vector<std::pair<uint32_t, uint32_t>> edges;
    std::vector<std::array<uint32_t, 2>> edgeFaces;
    std::vector<std::array<uint32_t, 4>> faceEdges(faceCount);
    for (uint32_t f = 0; f < faceCount; ++f)
        for (size_t c = 0; c < 4; ++c) {
            const uint32_t a = in.faces[f][c], b = in.faces[f][(c + 1) % 4];
            const auto key = std::minmax(a, b);
            const auto [it, added] = edgeIds.try_emplace({ key.first, key.second }, static_cast<uint32_t>(edges.size()));
            if (added) { edges.push_back({ key.first, key.second }); edgeFaces.push_back({ f, f }); }
            else edgeFaces[it->second][1] = f;
            faceEdges[f][c] = it->second;
        }

    std::vector<Vertex> facePoints(faceCount);
    for (size_t f = 0; f < faceCount; ++f)
        for (uint32_t v : in.faces[f]) add(facePoints[f], in.vertices[v], 0.25f);

    Mesh out;
    out.vertices.resize(vertexCount + edges.size() + faceCount);
    std::vector<uint32_t> valence(vertexCount, 0);
    for (const auto& [a, b] : edges) { ++valence[a]; ++valence[b]; }
    // Vertex points: (F + 2R + (n - 3) P) / n, with F the mean face point and R the mean edge midpoint.
    for (size_t f = 0; f < faceCount; ++f)
        for (uint32_t v : in.faces[f]) add(out.vertices[v], facePoints[f], 1.f / static_cast<float>(valence[v] * valence[v]));
    for (const auto& [a, b] : edges)
        for (const uint32_t v : { a, b }) {
            const float share = 2.f / static_cast<float>(valence[v] * valence[v]);
            add(out.vertices[v], in.vertices[a], 0.5f * share);
            add(out.vertices[v], in.vertices[b], 0.5f * share);
        }
    for (size_t v = 0; v < vertexCount; ++v) {
        const float n = static_cast<float>(valence[v]);
        add(out.vertices[v], in.vertices[v], (n - 3.f) / n);
    }
    for (size_t e = 0; e < edges.size(); ++e) {
        Vertex& point = out.vertices[vertexCount + e];
        add(point, in.vertices[edges[e].first], 0.25f);
        add(point, in.vertices[edges[e].second], 0.25f);
        add(point, facePoints[edgeFaces[e][0]], 0.25f);
        add(point, facePoints[edgeFaces[e][1]], 0.25f);
    }
    for (size_t f = 0; f < faceCount; ++f) out.vertices[vertexCount + edges.size() + f] = facePoints[f];

    out.faces.reserve(faceCount * 4);
    out.uvs.reserve(faceCount * 4);
    const uint32_t edgeBase = static_cast<uint32_t>(vertexCount), faceBase = static_cast<uint32_t>(vertexCount + edges.size());
    for (uint32_t f = 0; f < faceCount; ++f)
        for (size_t c = 0; c < 4; ++c) {
            out.faces.push_back({ in.faces[f][c], edgeBase + faceEdges[f][c], faceBase + f, edgeBase + faceEdges[f][(c + 3) % 4] });
            const auto& uv = in.uvs[f];
            out.uvs.push_back({ uv[c], 0.5f * (uv[c] + uv[(c + 1) % 4]), 0.25f * (uv[0] + uv[1] + uv[2] + uv[3]), 0.5f * (uv[(c + 3) % 4] + uv[c]) });
        }
    return out;
}

float bump(float x, float y, float cx, float cy, float rx, float ry)
{
    const float dx = (x - cx) / rx, dy = (y - cy) / ry;
    return std::exp(-(dx * dx + dy * dy));
}

// Where the face features sit, in head radius units from the head centre.
struct Face {
    float eyeX, eyeY, eyeR, noseY, mouthY;

    explicit Face(const HumanShape& s)
        : eyeX(0.38f * (1.f + 0.20f * s.eyeSpacing)), eyeY(0.02f), eyeR(0.17f * (1.f + 0.28f * s.eyeSize)),
          noseY(-0.30f - 0.07f * s.noseLength), mouthY(-0.53f - 0.03f * s.noseLength) {}
};

// Eyes, brows, nose, mouth and cheekbones: displacements of the front of the head, in head radius units.
void faceFeatures(const Layout& L, Mesh& mesh)
{
    const HumanShape& s = L.s;
    const auto [eyeX, eyeY, eyeR, noseY, mouthY] = Face(s);
    const float noseW = 0.11f * (1.f + 0.40f * s.noseWidth);
    const float mouthW = 0.27f * (1.f + 0.42f * s.mouthWidth);
    const float lip = 1.f + 0.55f * s.lips;

    for (Vertex& v : mesh.vertices) {
        if (v.head <= 0.f) continue;
        const glm::vec3 q = (v.p - L.headCentre) / L.headRadius;
        if (q.z <= 0.15f) continue;
        const float front = std::clamp((q.z - 0.15f) / 0.35f, 0.f, 1.f) * v.head;
        const float x = q.x, y = q.y, ax = std::abs(q.x);
        float depth = 0.f; // metres along +Z

        depth -= 0.014f * bump(ax, y, eyeX, eyeY, eyeR * 1.25f, eyeR * 0.85f);       // socket
        depth += 0.0115f * bump(ax, y, eyeX, eyeY, eyeR * 0.62f, eyeR * 0.40f);       // eyeball and lids
        depth -= 0.0045f * bump(ax, y, eyeX, eyeY, eyeR * 0.80f, eyeR * 0.10f);      // lid line
        depth += 0.0055f * bump(ax, y, eyeX, eyeY + eyeR * 1.05f, eyeR * 1.3f, 0.07f); // brow

        const float ridge = std::clamp((0.08f - y) / (0.08f - noseY), 0.f, 1.f);      // bridge grows towards the tip
        const float below = y < noseY ? std::exp(-std::pow((y - noseY) / 0.05f, 2.f)) : 1.f;
        const float ridgeY = y > 0.08f ? std::exp(-std::pow((y - 0.08f) / 0.10f, 2.f)) : 1.f;
        const float ridgeW = noseW * (0.65f + 0.35f * ridge);
        depth += (0.004f + 0.021f * ridge * ridge * (1.f + 0.30f * s.noseLength)) * below * ridgeY * std::exp(-(x * x) / (ridgeW * ridgeW));
        depth += 0.0065f * bump(ax, y, noseW * 0.95f, noseY + 0.015f, noseW * 0.55f, 0.055f); // wings

        depth += 0.0062f * lip * bump(x, y, 0.f, mouthY + 0.055f, mouthW * 0.80f, 0.040f);  // upper lip
        depth += 0.0066f * lip * bump(x, y, 0.f, mouthY - 0.060f, mouthW * 0.72f, 0.045f);  // lower lip
        depth -= 0.0060f * bump(x, y, 0.f, mouthY, mouthW, 0.026f);                        // mouth line

        depth -= 0.0032f * bump(ax, y, mouthW * 1.05f, mouthY, 0.050f, 0.035f);           // mouth corners

        const float cheek = bump(ax, y, 0.58f, -0.18f, 0.22f, 0.16f);
        depth += 0.006f * s.cheekbones * cheek;
        v.p.x += (x < 0.f ? -1.f : 1.f) * 0.004f * s.cheekbones * cheek * front;
        v.p.z += depth * front;
    }
}

// The front-most point of the surface at (x, y).
glm::vec3 frontAt(const Mesh& mesh, float x, float y)
{
    float z = -1.0e9f;
    for (const auto& f : mesh.faces)
        for (const auto& t : { std::array<size_t, 3>{ 0, 1, 2 }, std::array<size_t, 3>{ 0, 2, 3 } }) {
            const glm::vec3 a = mesh.vertices[f[t[0]]].p, b = mesh.vertices[f[t[1]]].p, c = mesh.vertices[f[t[2]]].p;
            const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
            if (std::abs(area) < 1.0e-12f) continue;
            const float u = ((x - a.x) * (c.y - a.y) - (c.x - a.x) * (y - a.y)) / area;
            const float v = ((b.x - a.x) * (y - a.y) - (x - a.x) * (b.y - a.y)) / area;
            if (u < -1.0e-4f || v < -1.0e-4f || u + v > 1.f + 1.0e-4f) continue;
            z = std::max(z, a.z + u * (b.z - a.z) + v * (c.z - a.z));
        }
    return { x, y, z };
}

} // namespace

HumanBody makeHumanBody(const HumanParams& params)
{
    HumanBody body;
    const auto fail = [&](const char* message) { body.status = RigResult::failure(message); return body; };
    if (!(std::isfinite(params.height) && params.height >= 0.3f && params.height <= 3.f)) return fail("height must be between 0.3 and 3");
    if (params.detail < 1 || params.detail > 2) return fail("detail must be 1 or 2");
    const HumanShape& s = params.shape;
    for (const float value : { s.build, s.muscle, s.shoulders, s.chest, s.waist, s.hips, s.armLength, s.legLength, s.neck, s.headSize, s.faceWidth,
                               s.jaw, s.chin, s.cheekbones, s.eyeSpacing, s.eyeSize, s.noseWidth, s.noseLength, s.mouthWidth, s.lips, s.earSize })
        if (!(std::isfinite(value) && value >= -1.f && value <= 1.f)) return fail("shape values must be between -1 and 1");

    Layout L(s);
    L.fingers = params.fingers;
    Mesh mesh = buildCage(L);
    for (int step = 0; step < params.detail; ++step) mesh = subdivide(mesh);
    faceFeatures(L, mesh);

    // Stand on y = 0 at exactly the requested height.
    float low = mesh.vertices.front().p.y, high = low;
    for (const Vertex& v : mesh.vertices) { low = std::min(low, v.p.y); high = std::max(high, v.p.y); }
    const float scale = params.height / (high - low);
    const auto fit = [&](const glm::vec3& p) { return glm::vec3(p.x, p.y - low, p.z) * scale; };

    struct Spec { const char* name; int parent; glm::vec3 head, tail; bool connected; };
    const float top = L.headCentre.y + L.headRadius.y;
    const float root = L.hipJointY;
    std::vector<Spec> specs = {
        { "Root", -1, { 0, root, 0 }, { 0, root + 0.10f, 0 }, false },
        { "Spine", Root, { 0, root + 0.10f, 0 }, { 0, L.neckBaseY - 0.02f, 0 }, true },
        { "Neck", Spine, { 0, L.neckBaseY - 0.02f, 0 }, { 0, L.headBaseY + 0.02f, 0 }, true },
        { "Head", Neck, { 0, L.headBaseY + 0.02f, 0 }, { 0, top, 0 }, true },
    };
    for (const bool left : { true, false }) {
        const float m = left ? 1.f : -1.f;
        static const char* const Names[6] = { "UpperArm", "LowerArm", "Hand", "UpperLeg", "LowerLeg", "Foot" };
        const glm::vec3 points[6][2] = {
            { { m * L.shoulderX, L.armY, 0 }, { m * L.elbowX, L.armY, 0 } },
            { { m * L.elbowX, L.armY, 0 }, { m * L.wristX, L.armY, 0 } },
            { { m * L.wristX, L.armY, 0 }, { m * L.handTipX, L.armY, 0 } },
            { { m * L.legX, root, 0 }, { m * L.legX, L.kneeY, 0 } },
            { { m * L.legX, L.kneeY, 0 }, { m * L.legX, L.ankleY, 0 } },
            { { m * L.legX, L.ankleY, 0 }, { m * L.legX, 0.025f, 0.14f } },
        };
        const int first = static_cast<int>(specs.size());
        for (int b = 0; b < 6; ++b) {
            const int parent = b == 0 ? Spine : b == 3 ? Root : first + b - 1;
            specs.push_back({ Names[b], parent, points[b][0], points[b][1], b != 0 && b != 3 });
        }
    }
    if (params.fingers) {
        static const char* const Fingers[FingerBones] = { "Thumb1", "Thumb2", "Index1", "Index2", "Index3", "Middle1", "Middle2", "Middle3",
                                                          "Ring1", "Ring2", "Ring3", "Little1", "Little2", "Little3" };
        // Positions along the fingers, as in handVertex.
        static constexpr float Length[4] = { 0.078f, 0.088f, 0.080f, 0.062f };  // index, middle, ring, little
        static constexpr float FingerZ[4] = { 0.033f, 0.011f, -0.011f, -0.033f };
        for (const bool left : { true, false }) {
            const float m = left ? 1.f : -1.f;
            const int hand = left ? HandL : HandR;
            const int first = static_cast<int>(specs.size());
            const auto thumb = [&](int t) { return glm::vec3(m * (L.wristX + 0.038f + 0.026f * static_cast<float>(t)), L.armY, 0.036f + 0.017f * static_cast<float>(t)); };
            specs.push_back({ Fingers[0], hand, thumb(0), thumb(1), false });
            specs.push_back({ Fingers[1], first, thumb(1), thumb(2), true });
            for (int finger = 0; finger < 4; ++finger) {
                const auto joint = [&](int n) {
                    const float t = static_cast<float>(n) / 3.f;
                    return glm::vec3(m * (L.wristX + 0.090f + Length[finger] * t), L.armY, FingerZ[finger] * (1.f + 0.18f * t));
                };
                for (int n = 0; n < 3; ++n) {
                    const int parent = n == 0 ? hand : static_cast<int>(specs.size()) - 1;
                    specs.push_back({ Fingers[FingerStart[finger + 1] + n], parent, joint(n), joint(n + 1), n != 0 });
                }
            }
        }
    }

    std::array<uint32_t, BoneCount> boneIds{};
    for (size_t b = 0; b < specs.size(); ++b) {
        const Spec& spec = specs[b];
        std::string name = spec.name;
        if (b >= UpperArmL) name += b < UpperArmR || (b >= FingerL && b < FingerR) ? ".L" : ".R";
        const uint32_t parent = spec.parent < 0 ? 0u : boneIds[static_cast<size_t>(spec.parent)];
        const RigResult added = body.rig.addBone(name, fit(spec.head), fit(spec.tail), 0.f, parent, spec.connected);
        if (!added) { body.status = added; return body; }
        boneIds[b] = added.id;
    }

    body.positions.reserve(mesh.vertices.size());
    body.weights.reserve(mesh.vertices.size());
    for (const Vertex& v : mesh.vertices) {
        body.positions.push_back(fit(v.p));
        std::array<std::pair<float, int>, BoneCount> order;
        for (int b = 0; b < BoneCount; ++b) order[static_cast<size_t>(b)] = { v.w[static_cast<size_t>(b)], b };
        std::partial_sort(order.begin(), order.begin() + 4, order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        VertexInfluence influence;
        float sum = 0.f;
        for (size_t n = 0; n < 4; ++n)
            if (order[n].first > 1.0e-3f) sum += order[n].first;
        for (size_t n = 0; n < 4; ++n)
            if (order[n].first > 1.0e-3f) {
                influence.boneId[n] = boneIds[static_cast<size_t>(order[n].second)];
                influence.weight[n] = order[n].first / sum;
            }
        body.weights.push_back(influence);
    }
    body.faces = mesh.faces;
    body.cornerUvs.reserve(mesh.uvs.size() * 4);
    for (const auto& uv : mesh.uvs) body.cornerUvs.insert(body.cornerUvs.end(), uv.begin(), uv.end());

    const Face face(s);
    const auto onHead = [&](float x, float y) { return fit(frontAt(mesh, L.headCentre.x + x * L.headRadius.x, L.headCentre.y + y * L.headRadius.y)); };
    HumanLandmarks& marks = body.landmarks;
    marks.eyeLeft = onHead(face.eyeX, face.eyeY);
    marks.eyeRight = onHead(-face.eyeX, face.eyeY);
    marks.noseTip = onHead(0.f, face.noseY);
    marks.mouth = onHead(0.f, face.mouthY);
    marks.chin = onHead(0.f, -0.80f);
    marks.crown = fit({ 0.f, high, L.headCentre.z });
    // The size of the eye opening, corner to corner and lid to lid, halved.
    marks.eyeHalfWidth = face.eyeR * 0.95f * L.headRadius.x * scale;
    marks.eyeHalfHeight = face.eyeR * 0.34f * L.headRadius.y * scale;
    body.status = body.rig.validate();
    return body;
}

} // namespace Phantom::Animation
