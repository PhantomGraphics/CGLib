#include <gtest/gtest.h>

#include "../Gltf/CharacterPose.h"
#include "../Gltf/GltfAccessorBuilder.h"
#include "../Gltf/GltfAnimationEvaluator.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <memory>

// Character pose evaluation, moved from PhantomStudio (docs/todo/PLAN_phantomstudio_library_extraction.md Phase 3).
using namespace Phantom::Gltf;
using namespace Phantom::Animation;

namespace {

// A synthetic two-bone chain with one (empty) morph target: root (node 0) at the origin, child (node 1) one unit up, both
// skin joints with identity inverse binds.
std::shared_ptr<GltfDocument> chainDoc() {
    auto doc = std::make_shared<GltfDocument>();
    doc->nodes.resize(2);
    doc->nodes[0].name = "Root";
    doc->nodes[0].children = { 1 };
    doc->nodes[1].name = "Arm";
    doc->nodes[1].translation = { 0.f, 1.f, 0.f };
    GltfScene scene;
    scene.nodes = { 0 };
    doc->scenes.push_back(scene);
    GltfSkin skin;
    skin.joints = { 0, 1 };
    skin.inverseBindMatrices = { glm::mat4(1.f), glm::mat4(1.f) };
    doc->skins.push_back(skin);
    GltfMesh mesh;
    GltfPrimitive prim;
    prim.targets.resize(1);
    mesh.primitives.push_back(prim);
    doc->meshes.push_back(mesh);
    return doc;
}

glm::vec3 jointPosition(const std::vector<glm::mat4>& skin, size_t joint) { return glm::vec3(skin[joint][3]); }

// The chain's root slides along +x in clip 0 (0 -> 2 over one second) and along +y in clip 1 (0 -> 4).
std::shared_ptr<GltfDocument> twoClipChainDoc() {
    auto doc = chainDoc();
    auto slide = [&](const char* name, glm::vec3 end) {
        GltfAnimation anim;
        anim.name = name;
        std::vector<float> times = { 0.f, 1.f };
        std::vector<glm::vec3> values = { glm::vec3(0.f), end };
        GltfAnimationSampler sampler;
        sampler.input = appendAccessor(*doc, times, GltfComponentType::Float, GltfAccessorType::Scalar);
        sampler.output = appendAccessor(*doc, values, GltfComponentType::Float, GltfAccessorType::Vec3);
        anim.samplers.push_back(sampler);
        anim.channels.push_back({ 0, { 0, GltfAnimationPath::Translation } });
        doc->animations.push_back(anim);
    };
    slide("SlideX", glm::vec3(2.f, 0.f, 0.f));
    slide("SlideY", glm::vec3(0.f, 4.f, 0.f));
    return doc;
}

BoneTrack bone(int node, const char* name) {
    BoneTrack b;
    b.node = node;
    b.name = name;
    return b;
}

} // namespace

TEST(CharacterPose, UnauthoredCharacterMatchesTheEvaluatorExactly) {
    const auto doc = chainDoc();
    CharacterPoseSource src;
    src.doc = doc.get();
    const auto mine = evaluateCharacterSkin(src, 0, 12.0, 30.0);
    const auto reference = GltfAnimationEvaluator::evaluateSkin(*doc, -1, 0, 0.f);
    ASSERT_EQ(reference.size(), mine.size());
    for (size_t j = 0; j < mine.size(); ++j)
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row) EXPECT_EQ(reference[j][col][row], mine[j][col][row]);

    // An explicitly empty authored block takes the same path.
    CharacterAnimation none;
    src.authored = &none;
    EXPECT_EQ(mine, evaluateCharacterSkin(src, 0, 12.0, 30.0));
}

TEST(CharacterPose, OutOfRangeSkinOrMissingDocumentIsEmpty) {
    const auto doc = chainDoc();
    CharacterPoseSource src;
    EXPECT_TRUE(evaluateCharacterSkin(src, 0, 0.0, 30.0).empty());
    src.doc = doc.get();
    EXPECT_TRUE(evaluateCharacterSkin(src, 1, 0.0, 30.0).empty());
    EXPECT_TRUE(evaluateCharacterSkin(src, -1, 0.0, 30.0).empty());
    EXPECT_DOUBLE_EQ(0.0, characterClipTime(src, 10.0, 30.0));
    EXPECT_DOUBLE_EQ(0.0, characterClipDuration(src));
}

TEST(CharacterPose, BoneDeltaMovesTheBoneAndItsChildren) {
    const auto doc = chainDoc();
    CharacterAnimation anim;
    anim.bones = { bone(0, "Root") };
    anim.bones[0].pose.rotationEulerDeg = { 0.f, 0.f, 90.f };  // turn the root a quarter about Z
    CharacterPoseSource src;
    src.doc = doc.get();
    src.authored = &anim;
    auto skin = evaluateCharacterSkin(src, 0, 0.0, 30.0);
    EXPECT_NEAR(-1.f, jointPosition(skin, 1).x, 1e-5f);  // the arm (0,1,0) swings to (-1,0,0)
    EXPECT_NEAR(0.f, jointPosition(skin, 1).y, 1e-5f);

    anim.bones.push_back(bone(1, "Arm"));
    anim.bones[1].pose.translation = { 0.f, 0.5f, 0.f };  // along the arm's own (now rotated) axis
    skin = evaluateCharacterSkin(src, 0, 0.0, 30.0);
    EXPECT_NEAR(-1.5f, jointPosition(skin, 1).x, 1e-5f);
}

TEST(CharacterPose, KeyedBoneRotationOverridesTheStaticPoseAndInterpolates) {
    const auto doc = chainDoc();
    CharacterAnimation anim;
    anim.bones = { bone(0, "Root") };
    TrackKey a; a.frame = 0;  a.value = { 0, 0, 0 };
    TrackKey b; b.frame = 10; b.value = { 0, 0, 90 };
    anim.bones[0].tracks.track(AnimChannel::Rotation) = { a, b };
    CharacterPoseSource src;
    src.doc = doc.get();
    src.authored = &anim;

    auto skin = evaluateCharacterSkin(src, 0, 0.0, 30.0);
    EXPECT_NEAR(0.f, jointPosition(skin, 1).x, 1e-5f);
    skin = evaluateCharacterSkin(src, 0, 10.0, 30.0);
    EXPECT_NEAR(-1.f, jointPosition(skin, 1).x, 1e-5f);
    skin = evaluateCharacterSkin(src, 0, 5.0, 30.0);  // 45 degrees
    EXPECT_NEAR(-std::sqrt(0.5f), jointPosition(skin, 1).x, 1e-4f);
    EXPECT_NEAR(std::sqrt(0.5f), jointPosition(skin, 1).y, 1e-4f);
}

TEST(CharacterPose, MorphKeysBeatTheManualOverrideAndAreClamped) {
    const auto doc = chainDoc();
    std::vector<float> manual = { 0.9f };
    CharacterAnimation anim;
    CharacterPoseSource src;
    src.doc = doc.get();
    src.authored = &anim;
    src.morphOverride = &manual;
    EXPECT_FLOAT_EQ(0.9f, evaluateCharacterMorphWeights(src, -1, 1, 0, 0.0, 30.0)[0]);  // the manual override

    TrackKey a; a.frame = 0;  a.value = { 0.f, 0, 0 };
    TrackKey b; b.frame = 10; b.value = { 2.f, 0, 0 };   // 2 is clamped to 1
    anim.morphs[0].track(AnimChannel::Translation) = { a, b };
    EXPECT_NEAR(0.5f, evaluateCharacterMorphWeights(src, -1, 1, 0, 2.5, 30.0)[0], 1e-5f);  // keys win over the override (2 * 0.25)
    EXPECT_FLOAT_EQ(1.f, evaluateCharacterMorphWeights(src, -1, 1, 0, 10.0, 30.0)[0]);

    // A zero override does not win, and a flat index past the override array is just not overridden.
    anim.morphs.clear();
    manual[0] = 0.f;
    EXPECT_FLOAT_EQ(0.f, evaluateCharacterMorphWeights(src, -1, 1, 0, 0.0, 30.0)[0]);
    EXPECT_FLOAT_EQ(0.f, evaluateCharacterMorphWeights(src, -1, 1, 5, 0.0, 30.0)[0]);
}

TEST(CharacterPose, ClipPlacementMapsSceneTimeToClipTime) {
    const auto doc = twoClipChainDoc();
    CharacterAnimation anim;
    anim.clip.startFrame = 30;  // starts at 1 s
    CharacterPoseSource src;
    src.doc = doc.get();
    src.activeAnimation = 0;
    src.authored = &anim;
    EXPECT_DOUBLE_EQ(1.0, characterClipDuration(src));
    EXPECT_DOUBLE_EQ(0.0, characterClipTime(src, 15.0, 30.0));   // before the start: the first pose
    EXPECT_DOUBLE_EQ(0.5, characterClipTime(src, 45.0, 30.0));
    auto skin = evaluateCharacterSkin(src, 0, 45.0, 30.0);       // half way along clip 0: x = 1
    EXPECT_NEAR(1.f, jointPosition(skin, 0).x, 1e-5f);
}

TEST(ClipBlend, CrossFadeMixesTheTwoClipsPerBone) {
    const auto doc = twoClipChainDoc();
    CharacterAnimation anim;
    anim.blend.clip = 1;
    anim.blend.fadeStart = 0;
    anim.blend.fadeFrames = 30;
    CharacterPoseSource src;
    src.doc = doc.get();
    src.activeAnimation = 0;
    src.authored = &anim;

    // frame 0: weight 0 = the main clip only (both clips are at their first pose here anyway)
    auto skin = evaluateCharacterSkin(src, 0, 0.0, 30.0);
    EXPECT_NEAR(0.f, jointPosition(skin, 0).x, 1e-5f);
    // frame 15: A is at x = 1, B at y = 2, weight 0.5 -> (0.5, 1, 0); the child sits one unit above its root
    skin = evaluateCharacterSkin(src, 0, 15.0, 30.0);
    EXPECT_NEAR(0.5f, jointPosition(skin, 0).x, 1e-4f);
    EXPECT_NEAR(1.0f, jointPosition(skin, 0).y, 1e-4f);
    EXPECT_NEAR(2.0f, jointPosition(skin, 1).y, 1e-4f);
    // frame 30 and later: the blended clip only (y = 4, x back to 0)
    skin = evaluateCharacterSkin(src, 0, 30.0, 30.0);
    EXPECT_NEAR(0.f, jointPosition(skin, 0).x, 1e-4f);
    EXPECT_NEAR(4.f, jointPosition(skin, 0).y, 1e-4f);

    // a late fade holds the main clip until it starts: at frame 15 with fadeStart 30 only clip 0 plays
    anim.blend.fadeStart = 30;
    skin = evaluateCharacterSkin(src, 0, 15.0, 30.0);
    EXPECT_NEAR(1.f, jointPosition(skin, 0).x, 1e-4f);
    EXPECT_NEAR(0.f, jointPosition(skin, 0).y, 1e-4f);
}

TEST(CharacterPose, BindPoseBoundsCoverEveryPrimitive) {
    auto doc = chainDoc();
    glm::vec3 lo(0.f), hi(0.f);
    EXPECT_FALSE(computeBindPoseBounds(*doc, lo, hi));   // no geometry
    const std::vector<glm::vec3> positions = { { -1.f, 0.f, 2.f }, { 3.f, 4.f, -5.f } };
    doc->meshes[0].primitives[0].positionAccessor = appendAccessor(*doc, positions, GltfComponentType::Float, GltfAccessorType::Vec3);
    ASSERT_TRUE(computeBindPoseBounds(*doc, lo, hi));
    EXPECT_EQ(glm::vec3(-1.f, 0.f, -5.f), lo);
    EXPECT_EQ(glm::vec3(3.f, 4.f, 2.f), hi);
}

// ---- node globals and the morph pose, the host pose Phantom.Rendering draws from ---------------------------------------------

TEST(CharacterPose, UnauthoredNodeGlobalsAreTheEvaluatorsExactly) {
    const auto doc = twoClipChainDoc();
    CharacterPoseSource src;
    src.doc = doc.get();
    src.activeAnimation = 0;
    const auto mine = evaluateCharacterNodeGlobals(src, 15.0, 30.0);   // half a second into the clip
    const auto reference = GltfAnimationEvaluator::evaluateNodeGlobalTransforms(*doc, 0, 0.5f);
    ASSERT_EQ(reference.size(), mine.size());
    for (size_t n = 0; n < mine.size(); ++n)
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row) EXPECT_EQ(reference[n][col][row], mine[n][col][row]);
    EXPECT_NEAR(1.f, mine[0][3][0], 1e-6f);   // the root slid half of 2 units along x
}

TEST(CharacterPose, NodeGlobalsAndSkinMatricesDescribeTheSamePose) {
    // Bone delta + a cross-faded second clip: every joint's skin matrix is its node global times its inverse bind.
    const auto doc = twoClipChainDoc();
    doc->skins[0].inverseBindMatrices = { glm::mat4(1.f), glm::translate(glm::mat4(1.f), glm::vec3(0.f, -1.f, 0.f)) };
    CharacterAnimation anim;
    BoneTrack b = bone(1, "Arm");
    b.pose.rotationEulerDeg = { 0.0, 0.0, 40.0 };
    anim.bones.push_back(b);
    anim.blend.clip = 1;
    anim.blend.fadeStart = 0;
    anim.blend.fadeFrames = 30;
    CharacterPoseSource src;
    src.doc = doc.get();
    src.activeAnimation = 0;
    src.authored = &anim;
    for (double frame : { 0.0, 10.0, 24.0 }) {
        const auto globals = evaluateCharacterNodeGlobals(src, frame, 30.0);
        const auto skin = evaluateCharacterSkin(src, 0, frame, 30.0);
        ASSERT_EQ(doc->nodes.size(), globals.size());
        ASSERT_EQ(doc->skins[0].joints.size(), skin.size());
        for (size_t j = 0; j < skin.size(); ++j) {
            const glm::mat4 expected = globals[doc->skins[0].joints[j]] * doc->skins[0].inverseBindMatrices[j];
            for (int col = 0; col < 4; ++col)
                for (int row = 0; row < 4; ++row) EXPECT_NEAR(expected[col][row], skin[j][col][row], 1e-5f) << "frame " << frame << " joint " << j;
        }
    }
    // The delta really is in the pose: without the bone track the child's global differs.
    CharacterAnimation none = anim;
    none.bones.clear();
    CharacterPoseSource plain = src;
    plain.authored = &none;
    const auto with = evaluateCharacterNodeGlobals(src, 0.0, 30.0);
    const auto without = evaluateCharacterNodeGlobals(plain, 0.0, 30.0);
    EXPECT_GT(glm::length(glm::vec3(with[1][0]) - glm::vec3(without[1][0])), 0.1f);
}

TEST(CharacterPose, MorphPoseFollowsNodeOrderNotTheFlatMorphNumbering) {
    // mesh 0 has one target (flat 0), mesh 1 has two (flat 1, 2). Node 0 draws mesh 1, node 1 draws mesh 0, node 2 has none,
    // and mesh 0's second primitive has no POSITION accessor so it contributes nothing.
    auto doc = std::make_shared<GltfDocument>();
    doc->nodes.resize(3);
    doc->nodes[0].meshIndex = 1;
    doc->nodes[1].meshIndex = 0;
    GltfScene scene;
    scene.nodes = { 0, 1, 2 };
    doc->scenes.push_back(scene);
    GltfMesh mesh0, mesh1;
    GltfPrimitive a; a.positionAccessor = 0; a.targets.resize(1);
    GltfPrimitive skipped; skipped.positionAccessor = -1; skipped.targets.resize(1);
    mesh0.primitives = { a, skipped };
    GltfPrimitive c; c.positionAccessor = 0; c.targets.resize(2);
    mesh1.primitives = { c };
    doc->meshes = { mesh0, mesh1 };
    // Flat numbering: mesh 0 primitive 0 -> 0, mesh 0 primitive 1 (skipped) -> 1, mesh 1 -> 2, 3.
    const std::vector<float> overrides = { 0.25f, 0.9f, 0.5f, 0.75f };
    CharacterPoseSource src;
    src.doc = doc.get();
    src.morphOverride = &overrides;
    const auto pose = evaluateCharacterMorphPose(src, 0.0, 30.0);
    ASSERT_EQ(3u, pose.size());
    EXPECT_FLOAT_EQ(0.5f, pose[0]);    // node 0: mesh 1, targets 2 and 3
    EXPECT_FLOAT_EQ(0.75f, pose[1]);
    EXPECT_FLOAT_EQ(0.25f, pose[2]);   // node 1: mesh 0 primitive 0
    EXPECT_TRUE(evaluateCharacterMorphPose(CharacterPoseSource{}, 0.0, 30.0).empty());
    EXPECT_TRUE(evaluateCharacterNodeGlobals(CharacterPoseSource{}, 0.0, 30.0).empty());
}

namespace {

// Hip (node 0, at y = 2) -> Knee (1) -> Ankle (2), one unit each, straight down; a Foot (3) hangs off the ankle.
std::shared_ptr<GltfDocument> legDoc() {
    auto doc = std::make_shared<GltfDocument>();
    doc->nodes.resize(4);
    for (int i = 0; i < 3; ++i) doc->nodes[i].children = { i + 1 };
    doc->nodes[0].translation = { 0.f, 2.f, 0.f };
    for (int i = 1; i < 4; ++i) doc->nodes[i].translation = { 0.f, -1.f, 0.f };
    doc->nodes[3].translation = { 0.f, 0.f, 0.f };
    doc->nodes[2].translation = { 0.f, -1.f, 0.f };
    GltfScene scene;
    scene.nodes = { 0 };
    doc->scenes.push_back(scene);
    return doc;
}

// The ankle (the tail of the knee bone) held at `at` over [first, last].
IkConstraint plant(glm::vec3 at, int first, int last) {
    IkConstraint c;
    c.chain = { 0, 1 };
    c.tip = { 0.f, -1.f, 0.f };
    c.firstFrame = first;
    c.targets.assign(static_cast<size_t>(last - first + 1), { at.x, at.y, at.z });
    c.poles.assign(c.targets.size(), { 0.f, 1.f, 5.f });
    c.keepTipNode = 2;
    return c;
}

// The hip slides forward over the first 10 frames.
BoneTrack walkingHip() {
    BoneTrack hip = bone(0, "Hip");
    hip.tracks.channels[0] = { TrackKey{ 0, { 0.f, -0.2f, 0.f } }, TrackKey{ 10, { 0.f, -0.2f, 0.8f } } };
    return hip;
}

} // namespace

TEST(CharacterPose, AConstraintHoldsTheAnkleWhileTheHipMoves) {
    const auto doc = legDoc();
    CharacterAnimation authored;
    authored.bones = { walkingHip() };
    authored.constraints = { plant({ 0.f, 0.f, 0.3f }, 0, 10) };
    CharacterPoseSource src;
    src.doc = doc.get();
    src.authored = &authored;

    for (double f = 0.0; f <= 10.0; f += 0.5) {
        const auto g = evaluateCharacterNodeGlobals(src, f, 30.0);
        const glm::vec3 ankle(g[2][3]);
        EXPECT_NEAR(ankle.x, 0.f, 1e-4f) << f;
        EXPECT_NEAR(ankle.y, 0.f, 1e-4f) << f;
        EXPECT_NEAR(ankle.z, 0.3f, 1e-4f) << f;
        EXPECT_GT(g[1][3].z, g[0][3].z - 0.5f) << "the knee bends toward the pole";
        EXPECT_NEAR(glm::distance(glm::vec3(g[0][3]), glm::vec3(g[1][3])), 1.f, 1e-4f);
        EXPECT_NEAR(glm::distance(glm::vec3(g[1][3]), ankle), 1.f, 1e-4f);
        // The foot keeps the orientation of the unconstrained pose (no rotation there).
        EXPECT_NEAR(g[2][0][0], 1.f, 1e-4f) << f;
        EXPECT_NEAR(g[2][1][1], 1.f, 1e-4f) << f;
    }
}

TEST(CharacterPose, OutsideItsRangeAConstraintChangesNothingAndBlendRampsInside) {
    const auto doc = legDoc();
    CharacterAnimation authored;
    authored.bones = { walkingHip() };
    CharacterPoseSource src;
    src.doc = doc.get();
    src.authored = &authored;
    const auto free11 = evaluateCharacterNodeGlobals(src, 11.0, 30.0);
    const auto free2 = evaluateCharacterNodeGlobals(src, 2.0, 30.0);

    IkConstraint c = plant({ 0.f, 0.f, 0.3f }, 2, 10);
    c.blend = 2;
    authored.constraints = { c };
    EXPECT_EQ(free11, evaluateCharacterNodeGlobals(src, 11.0, 30.0));
    const auto partial = evaluateCharacterNodeGlobals(src, 2.0, 30.0);
    const auto full = evaluateCharacterNodeGlobals(src, 4.0, 30.0);
    const float error = glm::distance(glm::vec3(partial[2][3]), glm::vec3(0.f, 0.f, 0.3f));
    EXPECT_GT(error, 1e-2f);
    EXPECT_LT(error, glm::distance(glm::vec3(free2[2][3]), glm::vec3(0.f, 0.f, 0.3f)));
    EXPECT_NEAR(glm::distance(glm::vec3(full[2][3]), glm::vec3(0.f, 0.f, 0.3f)), 0.f, 1e-4f);
}

TEST(CharacterPose, AnUnreachableOrLimitedConstraintStaysFinite) {
    const auto doc = legDoc();
    CharacterAnimation authored;
    authored.constraints = { plant({ 0.f, -5.f, 0.f }, 0, 0) };
    CharacterPoseSource src;
    src.doc = doc.get();
    src.authored = &authored;
    auto g = evaluateCharacterNodeGlobals(src, 0.0, 30.0);
    EXPECT_NEAR(g[2][3].y, 0.f, 1e-3f) << "the leg stretches straight down";

    // A knee that may only bend backward by rotating about +x, with a reachable target.
    IkConstraint c = plant({ 0.f, 0.5f, 0.f }, 0, 0);
    c.limits = { { 1, { 0.f, -0.05f, -0.05f }, { 2.4f, 0.05f, 0.05f } } };
    authored.constraints = { c };
    g = evaluateCharacterNodeGlobals(src, 0.0, 30.0);
    EXPECT_NEAR(glm::distance(glm::vec3(g[2][3]), glm::vec3(0.f, 0.5f, 0.f)), 0.f, 2e-2f);
    EXPECT_GT(g[1][3].z, 0.f);
}
