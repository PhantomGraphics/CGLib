#include "ChainIK.h"

#define GLM_FORCE_RADIANS
#define GLM_FORCE_DEPTH_ZERO_TO_ONE
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace Phantom::Animation {

namespace {

glm::quat rotationOf(const glm::mat4& m) {
    glm::mat3 r(m);
    for (int c = 0; c < 3; ++c) {
        const float l = glm::length(r[c]);
        if (l > 1e-12f) r[c] /= l;
    }
    return glm::normalize(glm::quat_cast(r));
}

// `local` with its rotation replaced; translation and axis scales stay.
glm::mat4 withRotation(const glm::mat4& local, const glm::quat& rotation) {
    glm::mat4 out = glm::mat4_cast(rotation);
    for (int c = 0; c < 3; ++c) out[c] *= glm::length(glm::vec3(local[c]));
    out[3] = local[3];
    return out;
}

std::vector<glm::mat4> globalsOf(const glm::mat4& parent, const std::vector<glm::mat4>& local) {
    std::vector<glm::mat4> g(local.size());
    for (size_t i = 0; i < local.size(); ++i) g[i] = (i == 0 ? parent : g[i - 1]) * local[i];
    return g;
}

glm::vec3 effectorOf(const std::vector<glm::mat4>& global, const glm::vec3& tip) {
    return glm::vec3(global.back() * glm::vec4(tip, 1.f));
}

// Rotates chain node `i` by the world rotation `q` about its own joint.
void rotateNode(const glm::mat4& parent, std::vector<glm::mat4>& local, size_t i, const glm::quat& q) {
    const std::vector<glm::mat4> g = globalsOf(parent, local);
    const glm::vec3 at = glm::vec3(g[i][3]);
    const glm::mat4 turned = glm::translate(glm::mat4(1.f), at) * glm::mat4_cast(q) * glm::translate(glm::mat4(1.f), -at) * g[i];
    const glm::mat4 l = glm::inverse(i == 0 ? parent : g[i - 1]) * turned;
    local[i] = withRotation(local[i], rotationOf(l));
}

// Shortest arc from unit vector a to unit vector b.
glm::quat arc(const glm::vec3& a, const glm::vec3& b) {
    const float c = glm::clamp(glm::dot(a, b), -1.f, 1.f);
    if (c > 1.f - 1e-7f) return glm::quat(1.f, 0.f, 0.f, 0.f);
    glm::vec3 axis = glm::cross(a, b);
    if (glm::length(axis) < 1e-6f) {
        axis = glm::cross(a, glm::vec3(1.f, 0.f, 0.f));
        if (glm::length(axis) < 1e-6f) axis = glm::cross(a, glm::vec3(0.f, 1.f, 0.f));
    }
    return glm::angleAxis(std::acos(c), glm::normalize(axis));
}

// The part of v perpendicular to the unit vector u.
glm::vec3 across(const glm::vec3& v, const glm::vec3& u) { return v - u * glm::dot(v, u); }

bool solveTwoBones(const ChainIKRequest& request, std::vector<glm::mat4>& local) {
    std::vector<glm::mat4> g = globalsOf(request.parentGlobal, local);
    const glm::vec3 root(g[0][3]), joint(g[1][3]), effector = effectorOf(g, request.tip);
    const float a = glm::length(joint - root), b = glm::length(effector - joint);
    glm::vec3 toTarget = request.target - root;
    const float reach = glm::length(toTarget);
    if (a < 1e-6f || b < 1e-6f || reach < 1e-6f) return false;
    const glm::vec3 u = toTarget / reach;
    // Kept a hair inside the reachable shell so the bend plane stays defined.
    const float d = std::clamp(reach, std::abs(a - b) + 1e-5f * (a + b), (a + b) * (1.f - 1e-7f));

    const glm::vec3 upper = (joint - root) / a;
    const glm::vec3 oldLine = glm::length(effector - root) > 1e-6f ? glm::normalize(effector - root) : upper;
    // Where the joint sticks out in the incoming pose.
    glm::vec3 oldBend = across(joint - root, oldLine);
    const bool bent = glm::length(oldBend) > 1e-4f * a;
    if (!bent) {
        oldBend = across(glm::vec3(0.f, 0.f, 1.f), oldLine);
        if (glm::length(oldBend) < 1e-3f) oldBend = across(glm::vec3(1.f, 0.f, 0.f), oldLine);
    }
    oldBend = glm::normalize(oldBend);

    // The same bend direction carried over to the new root-to-target line, or the pole's.
    glm::vec3 bend = request.hasPole ? across(request.pole - root, u) : across(arc(oldLine, u) * oldBend, u);
    if (glm::length(bend) < 1e-6f) bend = across(arc(oldLine, u) * oldBend, u);
    bend = glm::normalize(bend);

    const float cosA = std::clamp((a * a + d * d - b * b) / (2.f * a * d), -1.f, 1.f);
    const glm::vec3 newUpper = u * cosA + bend * std::sqrt(1.f - cosA * cosA);

    // The root turns the frame (upper bone, bend plane normal) onto the new one, which fixes its twist as well as its direction.
    auto frame = [](const glm::vec3& x, const glm::vec3& normal) {
        const glm::vec3 z = glm::normalize(across(normal, x));
        return glm::mat3(x, glm::cross(z, x), z);
    };
    const glm::mat3 from = frame(upper, glm::cross(oldLine, oldBend));
    const glm::mat3 to = frame(newUpper, glm::cross(u, bend));
    rotateNode(request.parentGlobal, local, 0, glm::normalize(glm::quat_cast(to * glm::transpose(from))));

    g = globalsOf(request.parentGlobal, local);
    const glm::vec3 movedJoint(g[1][3]), movedEffector = effectorOf(g, request.tip);
    const glm::vec3 want = root + u * d - movedJoint;
    if (glm::length(want) < 1e-6f || glm::length(movedEffector - movedJoint) < 1e-6f) return false;
    rotateNode(request.parentGlobal, local, 1, arc(glm::normalize(movedEffector - movedJoint), glm::normalize(want)));
    return true;
}

void solveCcd(const ChainIKRequest& request, std::vector<glm::mat4>& local) {
    const size_t n = local.size();
    // 0 = the fixed base, 1..n = the chain, n + 1 = the effector, n + 2 = the target.
    Skeleton sk;
    std::vector<glm::mat4> global{ request.parentGlobal };
    sk.addBone(Bone{});
    for (size_t i = 0; i < n; ++i) {
        Bone b;
        b.parentIndex = static_cast<int>(i);
        b.localPosition = glm::vec3(local[i][3]);
        b.localRotation = i < request.restRotation.size() ? request.restRotation[i] : rotationOf(local[i]);
        sk.addBone(std::move(b));
        global.push_back(global[i] * local[i]);
    }
    Bone effector;
    effector.parentIndex = static_cast<int>(n);
    sk.addBone(std::move(effector));
    global.push_back(global[n] * glm::translate(glm::mat4(1.f), request.tip));
    sk.addBone(Bone{});
    global.push_back(glm::translate(glm::mat4(1.f), request.target));

    IKChain chain;
    chain.effectorBoneIndex = static_cast<int>(n + 1);
    chain.targetBoneIndex = static_cast<int>(n + 2);
    chain.iterationCount = request.iterations;
    chain.angleLimitRad = request.stepRad;
    for (size_t i = n; i >= 1; --i) {
        chain.chainBones.push_back(static_cast<int>(i));
        chain.limits.push_back(i - 1 < request.limits.size() ? request.limits[i - 1] : IKJointLimit{});
    }
    IKSolver().solve(sk, { chain }, global);
    for (size_t i = 0; i < n; ++i)
        local[i] = withRotation(local[i], rotationOf(glm::inverse(global[i]) * global[i + 1]));
}

// Turns the whole chain about the root-to-effector line so the second joint faces the pole; the effector does not move.
void aimAtPole(const ChainIKRequest& request, std::vector<glm::mat4>& local) {
    if (local.size() < 2) return;
    const std::vector<glm::mat4> g = globalsOf(request.parentGlobal, local);
    const glm::vec3 root(g[0][3]), line = effectorOf(g, request.tip) - root;
    if (glm::length(line) < 1e-6f) return;
    const glm::vec3 u = glm::normalize(line);
    const glm::vec3 now = across(glm::vec3(g[1][3]) - root, u), wanted = across(request.pole - root, u);
    if (glm::length(now) < 1e-6f || glm::length(wanted) < 1e-6f) return;
    const glm::vec3 a = glm::normalize(now), b = glm::normalize(wanted);
    rotateNode(request.parentGlobal, local, 0, glm::angleAxis(std::atan2(glm::dot(glm::cross(a, b), u), glm::dot(a, b)), u));
}

bool limited(const ChainIKRequest& request) {
    return std::any_of(request.limits.begin(), request.limits.end(), [](const IKJointLimit& l) { return l.enabled; });
}

} // namespace

namespace ChainIK {

void solve(const ChainIKRequest& request, std::vector<glm::mat4>& local, glm::mat4* tipNodeLocal) {
    const float weight = std::clamp(request.weight, 0.f, 1.f);
    if (local.empty() || weight <= 0.f) return;
    const std::vector<glm::mat4> incoming = local;
    glm::quat keptRotation(1.f, 0.f, 0.f, 0.f);
    if (tipNodeLocal) keptRotation = rotationOf(globalsOf(request.parentGlobal, incoming).back() * *tipNodeLocal);

    const bool exact = local.size() == 2 && !limited(request) && solveTwoBones(request, local);
    if (!exact) {
        if (local.size() == 2) solveTwoBones(request, local);   // a good start for the limited joints
        solveCcd(request, local);
        if (request.hasPole && !limited(request)) aimAtPole(request, local);
    }

    if (weight < 1.f)
        for (size_t i = 0; i < local.size(); ++i)
            local[i] = withRotation(local[i], glm::slerp(rotationOf(incoming[i]), rotationOf(local[i]), weight));

    if (tipNodeLocal) {
        const glm::quat parent = rotationOf(globalsOf(request.parentGlobal, local).back());
        *tipNodeLocal = withRotation(*tipNodeLocal, glm::normalize(glm::inverse(parent) * keptRotation));
    }
}

} // namespace ChainIK

} // namespace Phantom::Animation
