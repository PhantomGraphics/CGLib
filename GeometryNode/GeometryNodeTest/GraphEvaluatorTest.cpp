#include "gtest/gtest.h"

#include <atomic>
#include <map>
#include <tuple>

#include "../Core/GeometryOps.h"
#include "../Core/GraphEvaluator.h"

using namespace Phantom::GeometryNode;

namespace {

const NodeRegistry& reg() { return NodeRegistry::builtin(); }

bool hasCode(const std::vector<Diagnostic>& d, DiagCode code, NodeId node = 0) {
    for (const Diagnostic& x : d)
        if (x.code == code && (node == 0 || x.node == node)) return true;
    return false;
}

struct Chain {
    Graph g;
    NodeId box = 0, transform = 0, join = 0, boxB = 0, out = 0;
};

// Box -> Transform Geometry --\
//                              Join Geometry -> Output
// Box (second) --------------/
Chain makeChain() {
    Chain c;
    c.box = addNode(c.g, "Box").id;
    c.transform = addNode(c.g, "TransformGeometry").id;
    c.boxB = addNode(c.g, "Box").id;
    c.join = addNode(c.g, "JoinGeometry").id;
    c.out = addNode(c.g, "Output").id;
    setParam(*c.g.findNode(c.box), "Size", Vec3{2, 2, 2});
    setParam(*c.g.findNode(c.transform), "Translation", Vec3{10, 0, 0});
    addLink(c.g, c.box, "Geometry", c.transform, "Geometry");
    addLink(c.g, c.transform, "Geometry", c.join, "Geometry");
    addLink(c.g, c.boxB, "Geometry", c.join, "Geometry");
    addLink(c.g, c.join, "Geometry", c.out, "Geometry");
    return c;
}

}  // namespace

TEST(GraphEvaluator, BoxTransformJoinOutput) {
    Chain c = makeChain();
    EvalResult r = evaluateGraph(c.g, reg(), EvalContext{});
    ASSERT_TRUE(r.success) << (r.diagnostics.empty() ? "" : r.diagnostics[0].message);
    ASSERT_TRUE(r.geometry);
    EXPECT_EQ(r.geometry->vertexCount(), 48u);
    EXPECT_EQ(r.geometry->indices.size(), 72u);
    const Bounds b = computeBounds(*r.geometry);
    EXPECT_EQ(b.min, (Vec3{-0.5f, -1, -1}));  // second box is the default 1x1x1
    EXPECT_EQ(b.max, (Vec3{11, 1, 1}));
    EXPECT_EQ(r.outputNode, c.out);
    EXPECT_EQ(r.stats.nodesEvaluated, 5u);
}

TEST(GraphEvaluator, TypedSocketsAndExplicitConversion) {
    Chain c = makeChain();
    NodeId x = addNode(c.g, "FloatValue").id;
    NodeId combine = addNode(c.g, "CombineXYZ").id;
    setParam(*c.g.findNode(x), "Value", 7.0f);
    addLink(c.g, x, "Value", combine, "X");
    addLink(c.g, combine, "Vector", c.transform, "Translation");
    EvalResult r = evaluateGraph(c.g, reg(), EvalContext{});
    ASSERT_TRUE(r.success);
    EXPECT_EQ(computeBounds(*r.geometry).max.x, 8.0f);  // translated box spans 6..8

    // Float -> Vector3 directly is a type mismatch, never converted implicitly.
    Chain bad = makeChain();
    NodeId f = addNode(bad.g, "FloatValue").id;
    addLink(bad.g, f, "Value", bad.transform, "Translation");
    auto diags = validateGraph(bad.g, reg());
    EXPECT_TRUE(hasCode(diags, DiagCode::TypeMismatch, bad.transform));
    EXPECT_FALSE(evaluateGraph(bad.g, reg(), EvalContext{}).success);
}

TEST(GraphEvaluator, StructuralErrors) {
    {  // duplicate id
        Chain c = makeChain();
        c.g.nodes[1].id = c.g.nodes[0].id;
        EXPECT_TRUE(hasCode(validateGraph(c.g, reg()), DiagCode::DuplicateNodeId));
    }
    {  // link to a missing node
        Chain c = makeChain();
        addLink(c.g, 999, "Geometry", c.join, "Geometry");
        EXPECT_TRUE(hasCode(validateGraph(c.g, reg()), DiagCode::UnknownSocket));
    }
    {  // unknown socket
        Chain c = makeChain();
        c.g.links[0].from.socket = "Nope";
        EXPECT_TRUE(hasCode(validateGraph(c.g, reg()), DiagCode::UnknownSocket));
    }
    {  // two links into a single-link input
        Chain c = makeChain();
        addLink(c.g, c.boxB, "Geometry", c.transform, "Geometry");
        EXPECT_TRUE(hasCode(validateGraph(c.g, reg()), DiagCode::MultipleLinks, c.transform));
    }
    {  // required input unconnected
        Chain c = makeChain();
        c.g.links.erase(c.g.links.begin());  // Box -> Transform
        auto d = validateGraph(c.g, reg());
        EXPECT_TRUE(hasCode(d, DiagCode::MissingInput, c.transform));
    }
    {  // no / several outputs
        Chain c = makeChain();
        removeNode(c.g, c.out);
        EXPECT_TRUE(hasCode(validateGraph(c.g, reg()), DiagCode::NoOutputNode));
        Chain d = makeChain();
        addNode(d.g, "Output");
        EXPECT_TRUE(hasCode(validateGraph(d.g, reg()), DiagCode::MultipleOutputNodes));
    }
}

TEST(GraphEvaluator, CycleIsRejected) {
    Chain c = makeChain();
    // join -> transform -> join
    addLink(c.g, c.join, "Geometry", c.transform, "Geometry");
    c.g.links.erase(c.g.links.begin());  // drop Box -> Transform so the input has a single link
    auto d = validateGraph(c.g, reg());
    EXPECT_TRUE(hasCode(d, DiagCode::Cycle));
    EXPECT_FALSE(evaluateGraph(c.g, reg(), EvalContext{}).success);
}

TEST(GraphEvaluator, DisconnectedCycleIsRejected) {
    Chain c = makeChain();
    const NodeId a = addNode(c.g, "TransformGeometry").id;
    const NodeId b = addNode(c.g, "TransformGeometry").id;
    addLink(c.g, a, "Geometry", b, "Geometry");
    addLink(c.g, b, "Geometry", a, "Geometry");
    EXPECT_TRUE(hasCode(validateGraph(c.g, reg()), DiagCode::Cycle));
    EXPECT_FALSE(evaluateGraph(c.g, reg(), EvalContext{}).success);
}

TEST(GraphEvaluator, UnknownTypeIsDiagnosedOnlyWhenReachable) {
    Chain c = makeChain();
    Node& stray = addNode(c.g, "FutureNode", 3);
    stray.params["Foo"] = 1;
    EvalResult ok = evaluateGraph(c.g, reg(), EvalContext{});
    EXPECT_TRUE(ok.success);  // unreachable: kept, not evaluated, not an error
    EXPECT_NE(c.g.findNode(stray.id), nullptr);

    addLink(c.g, stray.id, "Geometry", c.join, "Geometry");
    auto d = validateGraph(c.g, reg());
    EXPECT_TRUE(hasCode(d, DiagCode::UnknownNodeType, stray.id));
}

TEST(GraphEvaluator, ParameterDiagnostics) {
    Chain c = makeChain();
    c.g.findNode(c.box)->params["Size"] = "big";            // wrong type
    c.g.findNode(c.boxB)->params["Colour"] = 1;             // unknown -> warning only
    auto d = validateGraph(c.g, reg());
    EXPECT_TRUE(hasCode(d, DiagCode::InvalidParameter, c.box));
    EXPECT_TRUE(hasCode(d, DiagCode::UnknownParameter, c.boxB));

    Chain w = makeChain();
    w.g.findNode(w.boxB)->params["Colour"] = 1;
    EXPECT_TRUE(evaluateGraph(w.g, reg(), EvalContext{}).success);  // warning does not block

    Chain v = makeChain();
    v.g.findNode(v.box)->version = 99;
    EXPECT_TRUE(hasCode(validateGraph(v.g, reg()), DiagCode::UnsupportedNodeVersion, v.box));
}

TEST(GraphEvaluator, EvaluationFailureReportsNodeAndSkipsDownstream) {
    Chain c = makeChain();
    setParam(*c.g.findNode(c.transform), "Scale", Vec3{1, 0, 1});  // singular
    EvalResult r = evaluateGraph(c.g, reg(), EvalContext{});
    EXPECT_FALSE(r.success);
    EXPECT_FALSE(r.geometry);
    EXPECT_TRUE(hasCode(r.diagnostics, DiagCode::SingularTransform, c.transform));
    EXPECT_TRUE(hasCode(r.diagnostics, DiagCode::Upstream, c.join));
    EXPECT_TRUE(hasCode(r.diagnostics, DiagCode::Upstream, c.out));
}

TEST(GraphEvaluator, ResourceLimitsAreEnforcedBeforeAllocation) {
    Graph g;
    NodeId grid = addNode(g, "Grid").id;
    NodeId out = addNode(g, "Output").id;
    setParam(*g.findNode(grid), "VerticesX", int32_t(2000000000));
    setParam(*g.findNode(grid), "VerticesZ", int32_t(2000000000));
    addLink(g, grid, "Geometry", out, "Geometry");
    EvalResult r = evaluateGraph(g, reg(), EvalContext{});
    EXPECT_FALSE(r.success);
    EXPECT_TRUE(hasCode(r.diagnostics, DiagCode::LimitExceeded, grid));

    // Joined size can exceed the limit even when every input fits.
    Chain c = makeChain();
    EvalContext ctx;
    ctx.limits.maxVertices = 40;  // 24 + 24 = 48
    EvalResult j = evaluateGraph(c.g, reg(), ctx);
    EXPECT_FALSE(j.success);
    EXPECT_TRUE(hasCode(j.diagnostics, DiagCode::LimitExceeded, c.join));
}

TEST(GraphEvaluator, CancellationStopsEvaluation) {
    Chain c = makeChain();
    std::atomic<bool> cancel{true};
    EvalContext ctx;
    ctx.cancel = &cancel;
    EvalResult r = evaluateGraph(c.g, reg(), ctx);
    EXPECT_FALSE(r.success);
    EXPECT_TRUE(hasCode(r.diagnostics, DiagCode::Cancelled));
}

TEST(GraphEvaluator, CacheReusesUnchangedNodesAndInvalidatesDownstreamOnly) {
    Chain c = makeChain();
    EvalCache cache;
    EvalContext ctx;

    EvalResult first = evaluateGraph(c.g, reg(), ctx, &cache);
    ASSERT_TRUE(first.success);
    EXPECT_EQ(first.stats.nodesEvaluated, 5u);

    EvalResult again = evaluateGraph(c.g, reg(), ctx, &cache);
    ASSERT_TRUE(again.success);
    EXPECT_EQ(again.stats.nodesEvaluated, 0u);
    EXPECT_EQ(again.stats.nodesCached, 5u);
    EXPECT_EQ(again.geometry.get(), first.geometry.get());  // the very same immutable result

    // Editing the Transform recomputes Transform, Join, Output; both Boxes stay cached.
    setParam(*c.g.findNode(c.transform), "Translation", Vec3{20, 0, 0});
    EvalResult edited = evaluateGraph(c.g, reg(), ctx, &cache);
    ASSERT_TRUE(edited.success);
    EXPECT_EQ(edited.stats.nodesEvaluated, 3u);
    EXPECT_EQ(edited.stats.nodesCached, 2u);
    EXPECT_EQ(computeBounds(*edited.geometry).max.x, 21.0f);

    // Layout is not part of any key.
    c.g.layout[c.box] = NodeLayout{100, 200};
    EXPECT_EQ(evaluateGraph(c.g, reg(), ctx, &cache).stats.nodesEvaluated, 0u);

    // A different seed (context) invalidates everything.
    EvalContext seeded;
    seeded.seed = 7;
    EXPECT_EQ(evaluateGraph(c.g, reg(), seeded, &cache).stats.nodesEvaluated, 5u);

    // Removing a node prunes its cache entry.
    const size_t before = cache.size();
    removeNode(c.g, c.boxB);
    ASSERT_TRUE(evaluateGraph(c.g, reg(), seeded, &cache).success);
    EXPECT_EQ(cache.size(), before - 1);
}

TEST(GraphEvaluator, FailedNodeIsNotCachedAndRecovers) {
    Chain c = makeChain();
    EvalCache cache;
    Node& t = *c.g.findNode(c.transform);
    setParam(t, "Scale", Vec3{0, 1, 1});
    EXPECT_FALSE(evaluateGraph(c.g, reg(), EvalContext{}, &cache).success);
    setParam(t, "Scale", Vec3{1, 1, 1});
    EvalResult r = evaluateGraph(c.g, reg(), EvalContext{}, &cache);
    EXPECT_TRUE(r.success);
}

TEST(GraphEvaluator, DefinitionsExposeMetadataForUi) {
    const NodeDefinition* t = reg().find("TransformGeometry");
    ASSERT_NE(t, nullptr);
    const SocketDef* scale = t->findInput("Scale");
    ASSERT_NE(scale, nullptr);
    EXPECT_EQ(scale->type, SocketType::Vector3);
    EXPECT_EQ(std::get<Vec3>(scale->defaultValue), (Vec3{1, 1, 1}));
    EXPECT_TRUE(t->findInput("Geometry")->required);
    EXPECT_TRUE(reg().find("JoinGeometry")->findInput("Geometry")->multi);
    EXPECT_EQ(reg().find("Nope"), nullptr);
}


TEST(WaterTimeline, SeeksAndEvictionProduceIdenticalHeightsAndNormals) {
    Graph g;
    const auto water = addNode(g,"WaterSurface").id;
    const auto output = addNode(g,"Output").id;
    addLink(g,water,"Geometry",output,"Geometry");
    setParam(*g.findNode(water),"Resolution",int32_t(17));
    setParam(*g.findNode(water),"StartFrame",12.f);
    setParam(*g.findNode(water),"PlaybackSpeed",2.f);
    Phantom::Effects::WaterSurface::WaterReplayCache replay(17*17*8*2);
    EvalCache cache;
    EvalContext ctx; ctx.waterCache=&replay;
    for (double frame : {36.,72.,24.,60.,36.,12.,0.,48.}) {
        ctx.frame=frame;
        const auto cached=evaluateGraph(g,reg(),ctx,&cache);
        ctx.waterCache=nullptr;
        const auto fresh=evaluateGraph(g,reg(),ctx);
        ASSERT_TRUE(cached.success); ASSERT_TRUE(fresh.success);
        ASSERT_EQ(cached.geometry->positions.size(),fresh.geometry->positions.size());
        for(size_t i=0;i<fresh.geometry->positions.size();++i) {
            EXPECT_FLOAT_EQ(cached.geometry->positions[i].y,fresh.geometry->positions[i].y);
            EXPECT_FLOAT_EQ(cached.geometry->normals[i].x,fresh.geometry->normals[i].x);
            EXPECT_FLOAT_EQ(cached.geometry->normals[i].y,fresh.geometry->normals[i].y);
            EXPECT_FLOAT_EQ(cached.geometry->normals[i].z,fresh.geometry->normals[i].z);
            if(frame<=12) EXPECT_FLOAT_EQ(fresh.geometry->positions[i].y,0);
        }
        EXPECT_LE(replay.bytes(),17u*17*8*2);
        ctx.waterCache=&replay;
    }
    // Changing physical parameters must not reuse an incompatible checkpoint.
    setParam(*g.findNode(water),"Damping",3.f);
    const auto changed=evaluateGraph(g,reg(),ctx,&cache);
    ctx.waterCache=nullptr;
    const auto fresh=evaluateGraph(g,reg(),ctx);
    ASSERT_TRUE(changed.success); ASSERT_TRUE(fresh.success);
    for(size_t i=0;i<fresh.geometry->positions.size();++i)
        EXPECT_FLOAT_EQ(changed.geometry->positions[i].y,fresh.geometry->positions[i].y);
}

TEST(WaterTimeline, MissingModeRetainsLegacyManualTime) {
    Graph g;
    const auto water=addNode(g,"WaterSurface").id;
    const auto output=addNode(g,"Output").id;
    addLink(g,water,"Geometry",output,"Geometry");
    auto* n=g.findNode(water);
    n->params.erase("TimeMode");
    setParam(*n,"Time",.5f);
    EvalContext ctx; ctx.frame=120;
    const auto legacy=evaluateGraph(g,reg(),ctx);
    setParam(*n,"TimeMode",int32_t(1)); ctx.frame=12;
    const auto timeline=evaluateGraph(g,reg(),ctx);
    ASSERT_TRUE(legacy.success); ASSERT_TRUE(timeline.success);
    for(size_t i=0;i<legacy.geometry->positions.size();++i)
        EXPECT_FLOAT_EQ(legacy.geometry->positions[i].y,timeline.geometry->positions[i].y);
    std::atomic<bool> cancelled{true}; ctx.cancel=&cancelled;
    EXPECT_FALSE(evaluateGraph(g,reg(),ctx).success);
}

namespace {
Graph sprayGraph(NodeId& spray) {
    Graph g;
    spray = addNode(g, "Spray").id;
    const auto output = addNode(g, "Output").id;
    addLink(g, spray, "Geometry", output, "Geometry");
    return g;
}
double sprayExtent(const Mesh& m) {
    double sum = 0;
    for (size_t i = 0; i + 5 < m.positions.size(); i += 6) sum += std::abs(m.positions[i].x - m.positions[i + 1].x);
    return sum;
}
}

TEST(Spray, SeeksAreDeterministicWithConstantTopology) {
    NodeId spray = 0;
    Graph g = sprayGraph(spray);
    setParam(*g.findNode(spray), "StartFrame", 12.f);
    EvalCache cache;
    EvalContext ctx;
    for (double frame : {48., 12., 0., 72., 24., 48.}) {
        ctx.frame = frame;
        const auto cached = evaluateGraph(g, reg(), ctx, &cache);
        const auto fresh = evaluateGraph(g, reg(), ctx);
        ASSERT_TRUE(cached.success);
        ASSERT_TRUE(fresh.success);
        EXPECT_EQ(fresh.geometry->positions.size(), 120u * 6);
        EXPECT_EQ(fresh.geometry->indices.size(), 120u * 24);
        EXPECT_EQ(cached.geometry->positions, fresh.geometry->positions);
        if (frame < 12) EXPECT_EQ(sprayExtent(*fresh.geometry), 0);
        else EXPECT_GT(sprayExtent(*fresh.geometry), 0);
    }
}

TEST(Spray, DurationEndsEmissionAndSeedChangesTheDroplets) {
    NodeId spray = 0;
    Graph g = sprayGraph(spray);
    setParam(*g.findNode(spray), "Duration", .5f);
    EvalContext ctx;
    ctx.frame = 12;
    const auto first = evaluateGraph(g, reg(), ctx);
    setParam(*g.findNode(spray), "Seed", int32_t(7));
    const auto other = evaluateGraph(g, reg(), ctx);
    ASSERT_TRUE(first.success);
    ASSERT_TRUE(other.success);
    EXPECT_FALSE(first.geometry->positions == other.geometry->positions);
    ctx.frame = 240;
    const auto done = evaluateGraph(g, reg(), ctx);
    ASSERT_TRUE(done.success);
    EXPECT_EQ(sprayExtent(*done.geometry), 0);
}

namespace {
// Column-major translation matrices for frames 0..count-1, moving `step` along X per frame.
std::vector<float> movingEmitter(int count, float step) {
    std::vector<float> m(size_t(count) * 16, 0.f);
    for (int i = 0; i < count; ++i) {
        for (int k = 0; k < 4; ++k) m[size_t(i) * 16 + k * 5] = 1.f;
        m[size_t(i) * 16 + 12] = step * float(i);
    }
    return m;
}
double meanX(const Mesh& m) {
    double sum = 0;
    for (const auto& p : m.positions) sum += p.x;
    return sum / double(m.positions.size());
}
}

TEST(Spray, WorldSpaceLeavesDropletsBehindTheMovingEmitter) {
    NodeId spray = 0;
    Graph g = sprayGraph(spray);
    EvalContext ctx;
    ctx.frame = 48;
    const auto local = evaluateGraph(g, reg(), ctx);
    setParam(*g.findNode(spray), "Space", int32_t(1));
    const auto noPath = evaluateGraph(g, reg(), ctx);
    ASSERT_TRUE(local.success);
    ASSERT_TRUE(noPath.success);
    EXPECT_EQ(local.geometry->positions, noPath.geometry->positions);

    EvalCache cache;
    const auto still = movingEmitter(49, 0.f), moving = movingEmitter(49, .25f);
    ctx.emitterMatrices = still.data();
    ctx.emitterCount = 49;
    const auto atRest = evaluateGraph(g, reg(), ctx, &cache);
    ASSERT_TRUE(atRest.success);
    for (size_t i = 0; i < local.geometry->positions.size(); ++i)
        EXPECT_NEAR(atRest.geometry->positions[i].x, local.geometry->positions[i].x, 1e-4f);
    ctx.emitterMatrices = moving.data();
    const auto trail = evaluateGraph(g, reg(), ctx, &cache);
    ASSERT_TRUE(trail.success);
    // 6 units per second and a 1 s lifetime: the droplets average about 3 units behind.
    EXPECT_LT(meanX(*trail.geometry), meanX(*local.geometry) - 2.0);
}

TEST(Spray, WorldSpaceRejectsAFlatEmitterAndUnknownSpace) {
    NodeId spray = 0;
    Graph g = sprayGraph(spray);
    setParam(*g.findNode(spray), "Space", int32_t(1));
    std::vector<float> flat(16, 0.f);
    EvalContext ctx;
    ctx.emitterMatrices = flat.data();
    ctx.emitterCount = 1;
    EXPECT_FALSE(evaluateGraph(g, reg(), ctx).success);
    setParam(*g.findNode(spray), "Space", int32_t(2));
    EXPECT_FALSE(evaluateGraph(g, reg(), EvalContext{}).success);
}

namespace {
Graph wakeGraph(NodeId& wake) {
    Graph g;
    wake = addNode(g, "Wake").id;
    const auto output = addNode(g, "Output").id;
    addLink(g, wake, "Geometry", output, "Geometry");
    return g;
}
// Min and max of the corners of the cells that are shown (hidden cells have zero size).
struct Extent { float min[3] = {1e9f, 1e9f, 1e9f}, max[3] = {-1e9f, -1e9f, -1e9f}; int cells = 0; };
Extent shownExtent(const Mesh& m) {
    Extent e;
    for (size_t i = 0; i + 3 < m.positions.size(); i += 4) {
        if (m.positions[i] == m.positions[i + 2]) continue;
        ++e.cells;
        for (size_t c = i; c < i + 4; ++c) {
            const float p[3] = {m.positions[c].x, m.positions[c].y, m.positions[c].z};
            for (int k = 0; k < 3; ++k) { e.min[k] = std::min(e.min[k], p[k]); e.max[k] = std::max(e.max[k], p[k]); }
        }
    }
    return e;
}
}

TEST(Wake, TrailsTheMovingObjectAndVanishesAtRest) {
    NodeId wake = 0;
    Graph g = wakeGraph(wake);
    EvalContext ctx;
    ctx.frame = 120;
    const auto noPath = evaluateGraph(g, reg(), ctx);
    ASSERT_TRUE(noPath.success);
    EXPECT_EQ(shownExtent(*noPath.geometry).cells, 0);

    const auto still = movingEmitter(121, 0.f), moving = movingEmitter(121, .25f);
    EvalCache cache;
    ctx.emitterCount = 121;
    ctx.emitterMatrices = still.data();
    EXPECT_EQ(shownExtent(*evaluateGraph(g, reg(), ctx, &cache).geometry).cells, 0);
    ctx.emitterMatrices = moving.data();
    const auto trail = evaluateGraph(g, reg(), ctx, &cache);
    ASSERT_TRUE(trail.success);
    const Extent e = shownExtent(*trail.geometry);
    EXPECT_GT(e.cells, 40);
    // 6 units per second for 4 seconds: the foam reaches most of 24 units back, never ahead.
    EXPECT_LT(e.min[0], -15.f);
    EXPECT_GE(e.min[0], -24.01f);
    EXPECT_LE(e.max[0], .01f);
    EXPECT_GT(e.max[2], .4f);
    for (const Vec3& n : trail.geometry->normals) EXPECT_FLOAT_EQ(n.y, 1.f);
    // Seeking away and back gives the same cells.
    ctx.frame = 96;
    ASSERT_TRUE(evaluateGraph(g, reg(), ctx, &cache).success);
    ctx.frame = 120;
    EXPECT_EQ(evaluateGraph(g, reg(), ctx, &cache).geometry->positions, trail.geometry->positions);
}

TEST(Wake, LiesOnTheHostWater) {
    NodeId wake = 0;
    Graph g = wakeGraph(wake);
    const auto moving = movingEmitter(121, .25f);
    // A 100 x 100 plane that rises 1 unit over its width, lifted to y = 2 by its matrix.
    const float heights[4] = {-.5f, .5f, -.5f, .5f};
    const float matrix[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,2,0,1};
    EvalContext ctx;
    ctx.frame = 120;
    ctx.emitterMatrices = moving.data();
    ctx.emitterCount = 121;
    EvalCache cache;
    const auto dry = evaluateGraph(g, reg(), ctx, &cache);
    ctx.waterHeights = heights; ctx.waterMatrix = matrix; ctx.waterResolution = 2;
    ctx.waterWidth = 100; ctx.waterDepth = 100; ctx.waterLift = .1f;
    const auto wet = evaluateGraph(g, reg(), ctx, &cache);
    ASSERT_TRUE(dry.success);
    ASSERT_TRUE(wet.success);
    const auto& p = wet.geometry->positions;
    for (size_t i = 0; i + 3 < p.size(); i += 4) {
        if (p[i] == p[i + 2]) continue;
        for (size_t c = i; c < i + 4; ++c)   // local x + 30 = world x
            EXPECT_NEAR(p[c].y, 2.f + (p[c].x + 30.f) / 100.f + .1f, 1e-4f);
    }
    EXPECT_FALSE(p == dry.geometry->positions);
}

TEST(Wake, RejectsInvalidAndOversizedSettings) {
    NodeId wake = 0;
    Graph g = wakeGraph(wake);
    setParam(*g.findNode(wake), "Segments", int32_t(256));
    setParam(*g.findNode(wake), "Across", int32_t(32));
    EXPECT_FALSE(evaluateGraph(g, reg(), EvalContext{}).success);
    setParam(*g.findNode(wake), "Across", int32_t(2));
    setParam(*g.findNode(wake), "Lifetime", 0.f);
    EXPECT_FALSE(evaluateGraph(g, reg(), EvalContext{}).success);
}

TEST(Spray, RejectsInvalidAndOversizedSettings) {
    NodeId spray = 0;
    Graph g = sprayGraph(spray);
    setParam(*g.findNode(spray), "Rate", 3000.f);
    EXPECT_FALSE(evaluateGraph(g, reg(), EvalContext{}).success);
    setParam(*g.findNode(spray), "Rate", 100.f);
    setParam(*g.findNode(spray), "Lifetime", 0.f);
    EXPECT_FALSE(evaluateGraph(g, reg(), EvalContext{}).success);
}

namespace {
struct LoftGraph {
    Graph g;
    NodeId loft = 0;
    std::vector<NodeId> sections;
};
// Sections are given as (x, width), connected in the given order.
LoftGraph loftGraph(const std::vector<std::pair<float, float>>& stations) {
    LoftGraph l;
    for (const auto& [x, width] : stations) {
        const NodeId id = addNode(l.g, "Section").id;
        setParam(*l.g.findNode(id), "Center", Vec3{x, 0, 0});
        setParam(*l.g.findNode(id), "Width", width);
        l.sections.push_back(id);
    }
    l.loft = addNode(l.g, "Loft").id;
    for (const NodeId id : l.sections) addLink(l.g, id, "Geometry", l.loft, "Sections");
    const NodeId output = addNode(l.g, "Output").id;
    addLink(l.g, l.loft, "Geometry", output, "Geometry");
    return l;
}
double signedVolume(const Mesh& m) {
    double v = 0;
    for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        const Vec3 a = m.positions[m.indices[i]], b = m.positions[m.indices[i + 1]], c = m.positions[m.indices[i + 2]];
        v += (double(a.x) * (double(b.y) * c.z - double(b.z) * c.y) - double(a.y) * (double(b.x) * c.z - double(b.z) * c.x) +
              double(a.z) * (double(b.x) * c.y - double(b.y) * c.x)) / 6.0;
    }
    return v;
}
// Every directed edge has exactly one opposite once coincident positions are welded.
bool closedAndOriented(const Mesh& m) {
    std::map<std::tuple<float, float, float>, uint32_t> welded;
    std::vector<uint32_t> id;
    for (const Vec3& p : m.positions) id.push_back(welded.emplace(std::make_tuple(p.x, p.y, p.z), uint32_t(welded.size())).first->second);
    std::map<std::pair<uint32_t, uint32_t>, int> edges;
    for (size_t i = 0; i + 2 < m.indices.size(); i += 3)
        for (int k = 0; k < 3; ++k) ++edges[{id[m.indices[i + k]], id[m.indices[i + (k + 1) % 3]]}];
    for (const auto& [edge, count] : edges)
        if (count != 1 || edges.count({edge.second, edge.first}) != 1) return false;
    return !edges.empty();
}
}  // namespace

TEST(Loft, MakesAClosedOutwardBody) {
    LoftGraph l = loftGraph({{0.f, 1.f}, {1.f, 2.f}, {3.f, 1.f}});
    const auto r = evaluateGraph(l.g, reg(), EvalContext{});
    ASSERT_TRUE(r.success) << (r.diagnostics.empty() ? "" : r.diagnostics[0].message);
    EXPECT_TRUE(closedAndOriented(*r.geometry));
    EXPECT_GT(signedVolume(*r.geometry), 0);
    const Bounds b = computeBounds(*r.geometry);
    EXPECT_FLOAT_EQ(b.min.x, 0);
    EXPECT_FLOAT_EQ(b.max.x, 3);
}

TEST(Loft, OrdersSectionsByPositionNotByConnection) {
    const auto a = evaluateGraph(loftGraph({{0.f, 1.f}, {1.f, 2.f}, {3.f, 1.f}}).g, reg(), EvalContext{});
    const auto b = evaluateGraph(loftGraph({{3.f, 1.f}, {0.f, 1.f}, {1.f, 2.f}}).g, reg(), EvalContext{});
    ASSERT_TRUE(a.success);
    ASSERT_TRUE(b.success);
    EXPECT_EQ(a.geometry->positions, b.geometry->positions);
    EXPECT_EQ(a.geometry->indices, b.geometry->indices);
}

TEST(Loft, SmoothInterpolationDoesNotOvershootTheSections) {
    LoftGraph l = loftGraph({{0.f, 1.f}, {0.2f, 3.f}, {4.f, 3.f}, {5.f, 2.f}});
    const auto r = evaluateGraph(l.g, reg(), EvalContext{});
    ASSERT_TRUE(r.success);
    const Bounds b = computeBounds(*r.geometry);
    EXPECT_NEAR(b.max.z, 1.5f, 1.0e-5f);
    EXPECT_NEAR(b.min.z, -1.5f, 1.0e-5f);
}

TEST(Loft, MirroredSectionStillFacesOutward) {
    LoftGraph l = loftGraph({{0.f, 1.f}, {1.f, 1.f}});
    const NodeId mirror = addNode(l.g, "TransformGeometry").id;
    setParam(*l.g.findNode(mirror), "Scale", Vec3{1, 1, -1});
    l.g.links.erase(l.g.links.begin());
    addLink(l.g, l.sections[0], "Geometry", mirror, "Geometry");
    addLink(l.g, mirror, "Geometry", l.loft, "Sections");
    const auto r = evaluateGraph(l.g, reg(), EvalContext{});
    ASSERT_TRUE(r.success);
    EXPECT_GT(signedVolume(*r.geometry), 0);
}

TEST(Loft, RejectsBadInput) {
    EXPECT_FALSE(evaluateGraph(loftGraph({{0.f, 1.f}}).g, reg(), EvalContext{}).success);
    EXPECT_FALSE(evaluateGraph(loftGraph({{0.f, 1.f}, {0.f, 2.f}}).g, reg(), EvalContext{}).success);
    EXPECT_FALSE(evaluateGraph(loftGraph({{0.f, 1.f}, {1.f, 0.f}}).g, reg(), EvalContext{}).success);

    LoftGraph mismatch = loftGraph({{0.f, 1.f}, {1.f, 1.f}});
    setParam(*mismatch.g.findNode(mismatch.sections[1]), "Segments", int32_t(16));
    EXPECT_FALSE(evaluateGraph(mismatch.g, reg(), EvalContext{}).success);

    LoftGraph faces = loftGraph({{0.f, 1.f}, {1.f, 1.f}});
    const NodeId box = addNode(faces.g, "Box").id;
    addLink(faces.g, box, "Geometry", faces.loft, "Sections");
    EXPECT_FALSE(evaluateGraph(faces.g, reg(), EvalContext{}).success);
}
