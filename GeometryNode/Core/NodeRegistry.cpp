#include "NodeRegistry.h"

#include <algorithm>
#include <array>

#include "FieldNodes.h"
#include "GeometryOps.h"
#include "LoftNodes.h"
#include "../../Effects/WaterSurface/WaterSurfaceReference.h"

namespace Phantom::GeometryNode {

// --- NodeEvalContext ---------------------------------------------------------

const Value* NodeEvalContext::first(const std::string& id) const {
    auto it = inputs.find(id);
    if (it == inputs.end() || it->second.empty()) return nullptr;
    return &it->second.front();
}

float NodeEvalContext::getFloat(const std::string& id) const {
    const Value* v = first(id);
    if (v) {
        if (const float* f = std::get_if<float>(v)) return *f;
    }
    return 0.0f;
}

int32_t NodeEvalContext::getInt(const std::string& id) const {
    const Value* v = first(id);
    if (v) {
        if (const int32_t* i = std::get_if<int32_t>(v)) return *i;
    }
    return 0;
}

bool NodeEvalContext::getBool(const std::string& id) const {
    const Value* v = first(id);
    if (v) {
        if (const bool* b = std::get_if<bool>(v)) return *b;
    }
    return false;
}

Vec3 NodeEvalContext::getVec3(const std::string& id) const {
    const Value* v = first(id);
    if (v) {
        if (const Vec3* p = std::get_if<Vec3>(v)) return *p;
    }
    return Vec3{};
}

GeometryPtr NodeEvalContext::getGeometry(const std::string& id) const {
    const Value* v = first(id);
    if (v) {
        if (const GeometryPtr* g = std::get_if<GeometryPtr>(v)) return *g;
    }
    return nullptr;
}

FieldPtr NodeEvalContext::getField(const std::string& id) const {
    const Value* v = first(id);
    if (v) {
        if (const FieldPtr* f = std::get_if<FieldPtr>(v)) return *f;
    }
    return nullptr;
}

std::vector<GeometryPtr> NodeEvalContext::getGeometries(const std::string& id) const {
    std::vector<GeometryPtr> out;
    auto it = inputs.find(id);
    if (it == inputs.end()) return out;
    for (const Value& v : it->second) {
        if (const GeometryPtr* g = std::get_if<GeometryPtr>(&v)) out.push_back(*g);
    }
    return out;
}

void NodeEvalContext::fail(DiagCode code, std::string message, std::string socket) {
    failed_ = true;
    Diagnostic d;
    d.severity = Severity::Error;
    d.code = code;
    d.node = node_;
    d.socket = std::move(socket);
    d.message = std::move(message);
    diagnostics_.push_back(std::move(d));
}

// --- NodeDefinition / NodeRegistry --------------------------------------------

const SocketDef* NodeDefinition::findInput(const std::string& id) const {
    for (const SocketDef& s : inputs)
        if (s.id == id) return &s;
    return nullptr;
}

const SocketDef* NodeDefinition::findOutput(const std::string& id) const {
    for (const SocketDef& s : outputs)
        if (s.id == id) return &s;
    return nullptr;
}

bool NodeRegistry::add(NodeDefinition def) {
    if (!def.evaluate || def.typeId.empty() || find(def.typeId)) return false;
    defs_.push_back(std::move(def));
    return true;
}

const NodeDefinition* NodeRegistry::find(const std::string& typeId) const {
    for (const NodeDefinition& d : defs_)
        if (d.typeId == typeId) return &d;
    return nullptr;
}

// --- Built-in nodes -------------------------------------------------------------

namespace {

SocketDef sock(const char* id, const char* name, SocketType type, Value def = {}, const char* desc = "") {
    SocketDef s;
    s.id = id;
    s.displayName = name;
    s.type = type;
    s.defaultValue = std::move(def);
    s.description = desc;
    return s;
}

SocketDef geomIn(const char* id, const char* name, bool multi, const char* desc) {
    SocketDef s = sock(id, name, SocketType::Geometry, {}, desc);
    s.required = !multi;
    s.multi = multi;
    return s;
}

// Maps a geometry-op status to a node failure. Returns true when ok.
bool noInstances(NodeEvalContext& c, const GeometryPtr& g, const char* what) {
    if (!g || g->instances.empty()) return true;
    c.fail(DiagCode::InvalidGeometry, std::string(what) + ": geometry has unrealized instances; add Realize Instances first", "Geometry");
    return false;
}

bool check(NodeEvalContext& c, OpStatus s, const char* what) {
    switch (s) {
        case OpStatus::Ok: return true;
        case OpStatus::InvalidArgument: c.fail(DiagCode::InvalidParameter, std::string(what) + ": invalid parameter value"); break;
        case OpStatus::LimitExceeded: c.fail(DiagCode::LimitExceeded, std::string(what) + ": result exceeds the resource limits"); break;
        case OpStatus::SingularTransform: c.fail(DiagCode::SingularTransform, std::string(what) + ": singular transform (zero scale)"); break;
        case OpStatus::InvalidMesh: c.fail(DiagCode::InvalidGeometry, std::string(what) + ": invalid or non-finite geometry"); break;
    }
    return false;
}

NodeRegistry makeBuiltin() {
    NodeRegistry r;

    {
        NodeDefinition d;
        d.typeId = "Box";
        d.displayName = "Box";
        d.category = "Mesh Primitives";
        d.description = "Axis-aligned box centred on the origin (24 vertices, flat normals).";
        d.inputs = {sock("Size", "Size", SocketType::Vector3, Vec3{1, 1, 1}, "Extent along X, Y, Z (>= 0).")};
        d.outputs = {sock("Geometry", "Geometry", SocketType::Geometry)};
        d.evaluate = [](NodeEvalContext& c) {
            Mesh m;
            if (!check(c, makeBox(c.getVec3("Size"), c.limits(), m), "Box")) return;
            c.setOutput("Geometry", GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
        };
        r.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "Grid";
        d.displayName = "Grid";
        d.category = "Mesh Primitives";
        d.description = "Plane on XZ, +Y up, centred on the origin.";
        d.inputs = {sock("SizeX", "Size X", SocketType::Float, 1.0f), sock("SizeZ", "Size Z", SocketType::Float, 1.0f),
                    sock("VerticesX", "Vertices X", SocketType::Int, int32_t(3), "Vertex count along X (>= 2)."),
                    sock("VerticesZ", "Vertices Z", SocketType::Int, int32_t(3), "Vertex count along Z (>= 2).")};
        d.outputs = {sock("Geometry", "Geometry", SocketType::Geometry)};
        d.evaluate = [](NodeEvalContext& c) {
            Mesh m;
            if (!check(c, makeGrid(c.getFloat("SizeX"), c.getFloat("SizeZ"), c.getInt("VerticesX"),
                                   c.getInt("VerticesZ"), c.limits(), m), "Grid")) return;
            c.setOutput("Geometry", GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
        };
        r.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "Terrain";
        d.displayName = "Terrain";
        d.category = "Mesh Primitives";
        d.description = "Height-field terrain on XZ (+Y up, centred): seeded gradient-noise fBm, normalised by the "
                        "amplitude sum so Height Scale keeps its meaning. Reproduces the former Terrain generator v1.";
        d.inputs = {sock("Width", "Width", SocketType::Float, 10.0f, "X extent (> 0)."),
                    sock("Depth", "Depth", SocketType::Float, 10.0f, "Z extent (> 0)."),
                    sock("SegmentsX", "Segments X", SocketType::Int, int32_t(128), "Quad columns (1..4096)."),
                    sock("SegmentsZ", "Segments Z", SocketType::Int, int32_t(128), "Quad rows (1..4096)."),
                    sock("HeightScale", "Height Scale", SocketType::Float, 2.0f, "fBm amplitude (>= 0)."),
                    sock("Frequency", "Frequency", SocketType::Float, 0.15f, "Base spatial frequency (> 0)."),
                    sock("Octaves", "Octaves", SocketType::Int, int32_t(5), "fBm octaves (1..12)."),
                    sock("Lacunarity", "Lacunarity", SocketType::Float, 2.0f, "Per-octave frequency multiplier (> 1)."),
                    sock("Persistence", "Persistence", SocketType::Float, 0.5f, "Per-octave amplitude multiplier (0..1)."),
                    sock("Seed", "Seed", SocketType::Int, int32_t(0), "Noise permutation seed (a 32-bit seed is stored as its int32 bit pattern)."),
                    sock("HeightOffset", "Height Offset", SocketType::Float, 0.0f, "Added to every height.")};
        d.outputs = {sock("Geometry", "Geometry", SocketType::Geometry)};
        d.evaluate = [](NodeEvalContext& c) {
            TerrainParams p;
            p.width = c.getFloat("Width");
            p.depth = c.getFloat("Depth");
            p.segmentsX = c.getInt("SegmentsX");
            p.segmentsZ = c.getInt("SegmentsZ");
            p.heightScale = c.getFloat("HeightScale");
            p.frequency = c.getFloat("Frequency");
            p.octaves = c.getInt("Octaves");
            p.lacunarity = c.getFloat("Lacunarity");
            p.persistence = c.getFloat("Persistence");
            p.seed = c.getInt("Seed");
            p.heightOffset = c.getFloat("HeightOffset");
            Mesh m;
            if (!check(c, makeTerrain(p, c.limits(), m), "Terrain")) return;
            c.setOutput("Geometry", GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
        };
        r.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "TransformGeometry";
        d.displayName = "Transform Geometry";
        d.category = "Geometry";
        d.description = "p' = T * R * S * p. Rotation is Euler XYZ in degrees.";
        d.inputs = {geomIn("Geometry", "Geometry", false, "Geometry to transform."),
                    sock("Translation", "Translation", SocketType::Vector3, Vec3{0, 0, 0}),
                    sock("Rotation", "Rotation", SocketType::Vector3, Vec3{0, 0, 0}, "Degrees, Euler XYZ."),
                    sock("Scale", "Scale", SocketType::Vector3, Vec3{1, 1, 1}, "Negative values mirror; zero is rejected.")};
        d.outputs = {sock("Geometry", "Geometry", SocketType::Geometry)};
        d.evaluate = [](NodeEvalContext& c) {
            const GeometryPtr in = c.getGeometry("Geometry");
            if (!in) {
                c.fail(DiagCode::MissingInput, "Transform Geometry: no geometry input", "Geometry");
                return;
            }
            if (!noInstances(c, in, "Transform Geometry")) return;
            Mesh m;
            if (!check(c, transformMesh(*in, c.getVec3("Translation"), c.getVec3("Rotation"), c.getVec3("Scale"), m),
                       "Transform Geometry")) return;
            c.setOutput("Geometry", GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
        };
        r.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "JoinGeometry";
        d.displayName = "Join Geometry";
        d.category = "Geometry";
        d.description = "Concatenates every linked geometry in link order. No input yields an empty mesh.";
        d.inputs = {geomIn("Geometry", "Geometry", true, "Any number of geometries.")};
        d.outputs = {sock("Geometry", "Geometry", SocketType::Geometry)};
        d.evaluate = [](NodeEvalContext& c) {
            const std::vector<GeometryPtr> inputs = c.getGeometries("Geometry");
            for (const GeometryPtr& g : inputs)
                if (!noInstances(c, g, "Join Geometry")) return;
            Mesh m;
            if (!check(c, joinMeshes(inputs, c.limits(), m), "Join Geometry")) return;
            c.setOutput("Geometry", GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
        };
        r.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "FloatValue";
        d.displayName = "Float";
        d.category = "Input";
        d.description = "A constant float.";
        d.inputs = {sock("Value", "Value", SocketType::Float, 0.0f)};
        d.outputs = {sock("Value", "Value", SocketType::Float)};
        d.evaluate = [](NodeEvalContext& c) { c.setOutput("Value", c.getFloat("Value")); };
        r.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "CombineXYZ";
        d.displayName = "Combine XYZ";
        d.category = "Input";
        d.description = "Builds a Vector3 from three floats (the explicit Float -> Vector3 conversion).";
        d.inputs = {sock("X", "X", SocketType::Float, 0.0f), sock("Y", "Y", SocketType::Float, 0.0f),
                    sock("Z", "Z", SocketType::Float, 0.0f)};
        d.outputs = {sock("Vector", "Vector", SocketType::Vector3)};
        d.evaluate = [](NodeEvalContext& c) {
            c.setOutput("Vector", Vec3{c.getFloat("X"), c.getFloat("Y"), c.getFloat("Z")});
        };
        r.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "Output";
        d.displayName = "Output";
        d.category = "Output";
        d.description = "The graph result. Exactly one per graph.";
        d.inputs = {geomIn("Geometry", "Geometry", false, "Final geometry (object-local).")};
        d.isOutput = true;
        d.evaluate = [](NodeEvalContext& c) {
            const GeometryPtr in = c.getGeometry("Geometry");
            if (!in) {
                c.fail(DiagCode::MissingInput, "Output: no geometry input", "Geometry");
                return;
            }
            if (!noInstances(c, in, "Output")) return;
            c.setOutput("Geometry", in);
        };
        r.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "WaterSurface";
        d.displayName = "Water Surface";
        d.category = "Effects";
        d.description = "Deterministic CPU water effect. Waveform 0 ripple: replay a centred ripple with the Effects water solver. Waveform 1 ocean: closed-form sum of three sine waves that loops exactly every WavePeriod seconds. No GPU reflection/refraction.";
        d.inputs = {sock("Width", "Width", SocketType::Float, 10.f), sock("Depth", "Depth", SocketType::Float, 10.f),
            sock("Resolution", "Resolution", SocketType::Int, int32_t(33)),
            sock("Speed", "Speed", SocketType::Float, 1.f), sock("Damping", "Damping", SocketType::Float, .5f),
            sock("TimeMode", "Time Mode (0 manual, 1 timeline)", SocketType::Int, int32_t(0)),
            sock("StartFrame", "Start Frame", SocketType::Float, 0.f),
            sock("PlaybackSpeed", "Playback Speed", SocketType::Float, 1.f),
            sock("Time", "Time", SocketType::Float, 0.f), sock("Radius", "Radius", SocketType::Float, 1.f),
            sock("Velocity", "Velocity", SocketType::Float, 1.f), sock("Center", "Center", SocketType::Vector3, Vec3{}),
            sock("Waveform", "Waveform (0 ripple, 1 ocean)", SocketType::Int, int32_t(0)),
            sock("WaveDirection", "Wave Direction (degrees from +X toward +Z)", SocketType::Float, 0.f),
            sock("WaveAmplitude", "Wave Amplitude", SocketType::Float, .1f),
            sock("WaveLength", "Wave Length", SocketType::Float, 4.f),
            sock("WavePeriod", "Wave Period (seconds, loop length)", SocketType::Float, 4.f),
            // Water material, consumed by the viewport water renderer (the mesh output itself is unaffected).
            sock("WaterColor", "Water Color (linear RGB)", SocketType::Vector3, Vec3{.02f,.22f,.28f}),
            sock("WaterAbsorption", "Water Absorption (per-channel depth absorption)", SocketType::Vector3, Vec3{.3f,.12f,.06f}),
            sock("WaterDistortion", "Refraction Distortion", SocketType::Float, .025f),
            sock("WaterReflection", "Reflection (0 off, 1 on)", SocketType::Int, int32_t(1)),
            sock("WaterRefraction", "Refraction (0 off, 1 on)", SocketType::Int, int32_t(1))};
        d.outputs = {sock("Geometry", "Geometry", SocketType::Geometry)};
        d.evaluate = [](NodeEvalContext& c) {
            using namespace Phantom::Effects::WaterSurface;
            {
                const Vec3 color = c.getVec3("WaterColor"), absorb = c.getVec3("WaterAbsorption");
                auto ok = [](const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && v.x >= 0 && v.y >= 0 && v.z >= 0; };
                const float distortion = c.getFloat("WaterDistortion");
                const int reflection = c.getInt("WaterReflection"), refraction = c.getInt("WaterRefraction");
                if (!ok(color) || !ok(absorb) || !std::isfinite(distortion) || distortion < 0 || distortion > 1 ||
                    (reflection != 0 && reflection != 1) || (refraction != 0 && refraction != 1)) {
                    c.fail(DiagCode::InvalidParameter,"WaterSurface: invalid water material (color/absorption must be finite and >= 0, distortion 0..1, reflection/refraction 0 or 1)"); return;
                }
            }
            if (c.getInt("Waveform") == 1) {
                // Ocean: closed-form height field. Components 1..3 have period T/n, so the sum repeats exactly every T.
                const int resolution = c.getInt("Resolution");
                const int mode = c.getInt("TimeMode");
                const double start = c.getFloat("StartFrame"), speed = c.getFloat("PlaybackSpeed");
                const double width = c.getFloat("Width"), depth = c.getFloat("Depth");
                const double amp = c.getFloat("WaveAmplitude"), length = c.getFloat("WaveLength");
                const double period = c.getFloat("WavePeriod"), dirDeg = c.getFloat("WaveDirection");
                if ((mode != 0 && mode != 1) || !std::isfinite(start) || start < 0 || !std::isfinite(speed) || speed <= 0 ||
                    !std::isfinite(c.eval().frame) || !std::isfinite(c.eval().fps) || c.eval().fps <= 0) {
                    c.fail(DiagCode::InvalidParameter,"WaterSurface: invalid time mode, start frame, playback speed or frame context"); return;
                }
                const double time = mode == 1 ? std::max(0.0,(c.eval().frame-start)/c.eval().fps*speed) : c.getFloat("Time");
                if (resolution < 3 || resolution > 129 || !std::isfinite(width) || !std::isfinite(depth) || width <= 0 || depth <= 0 ||
                    !std::isfinite(time) || time < 0 || time > 60 || !std::isfinite(amp) || amp < 0 || amp > 100 ||
                    !std::isfinite(length) || length < 0.01 || length > 10000 || !std::isfinite(period) || period < 0.05 || period > 60 ||
                    !std::isfinite(dirDeg)) {
                    c.fail(DiagCode::InvalidParameter,"WaterSurface: invalid ocean dimensions, wave (amplitude >=0, length 0.01..10000, period 0.05..60), time (0..60) or resolution (3..129)"); return;
                }
                Mesh m;
                if (!check(c,makeGrid(float(width),float(depth),resolution,resolution,c.limits(),m),"WaterSurface")) return;
                const double kPi = 3.14159265358979323846;
                const double ampScale[3] = {1.0, 0.5, 0.3}, lenScale[3] = {1.0, 0.55, 0.31}, dirOffset[3] = {0.0, 25.0, -40.0}, phase[3] = {0.0, 1.3, 2.9};
                for (auto& pos : m.positions) {
                    double h = 0;
                    for (int i = 0; i < 3; ++i) {
                        const double a = (dirDeg + dirOffset[i]) * kPi / 180, k = 2 * kPi / (length * lenScale[i]);
                        const double omega = 2 * kPi * (i + 1) / period;
                        h += amp * ampScale[i] * std::sin(k * (std::cos(a) * pos.x + std::sin(a) * pos.z) - omega * time + phase[i]);
                    }
                    pos.y = float(h);
                }
                m.normals=computeSmoothNormals(m);
                c.setOutput("Geometry",GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
                return;
            }
            const int resolution = c.getInt("Resolution");
            const int mode = c.getInt("TimeMode");
            const double start = c.getFloat("StartFrame"), speed = c.getFloat("PlaybackSpeed");
            if ((mode != 0 && mode != 1) || !std::isfinite(start) || start < 0 ||
                !std::isfinite(speed) || speed <= 0 || !std::isfinite(c.eval().frame) ||
                !std::isfinite(c.eval().fps) || c.eval().fps <= 0) {
                c.fail(DiagCode::InvalidParameter,"WaterSurface: invalid time mode, start frame, playback speed or frame context"); return;
            }
            const double time = mode == 1 ? std::max(0.0,(c.eval().frame-start)/c.eval().fps*speed) : c.getFloat("Time");
            const Vec3 center = c.getVec3("Center");
            WaterSurfaceConfig config{uint32_t(resolution),uint32_t(resolution),c.getFloat("Width"),c.getFloat("Depth"),c.getFloat("Speed"),c.getFloat("Damping")};
            if (resolution < 3 || resolution > 129 || !isValidWaterSurfaceConfig(config) ||
                !std::isfinite(time) || time < 0 || time > 60 || !std::isfinite(center.x) || !std::isfinite(center.z) ||
                !std::isfinite(c.getFloat("Radius")) || c.getFloat("Radius") <= 0 ||
                !std::isfinite(c.getFloat("Velocity")) || std::abs(c.getFloat("Velocity")) > 100 ||
                std::abs(center.x) > config.width*.5f || std::abs(center.z) > config.depth*.5f) {
                c.fail(DiagCode::InvalidParameter,"WaterSurface: invalid dimensions, ripple, time (0..60) or resolution (3..129)"); return;
            }
            const double count = std::floor(double(time)/waterSurfaceStepSize(config)+1e-6);
            if (!std::isfinite(count) || count > 20000) {
                c.fail(DiagCode::LimitExceeded,"WaterSurface: excessive replay step count"); return;
            }
            const auto steps = static_cast<uint64_t>(count);
            if (steps > 20000 || steps*uint64_t(resolution)*resolution > 50000000) {
                c.fail(DiagCode::LimitExceeded,"WaterSurface: replay exceeds work limit; reduce time, resolution or speed"); return;
            }
            Mesh m;
            if (!check(c,makeGrid(config.width,config.depth,resolution,resolution,c.limits(),m),"WaterSurface")) return;
            WaterSurfaceReference solver;
            WaterReplayCache uncached(0);
            auto& replay = c.eval().waterCache ? *c.eval().waterCache : uncached;
            if (!replay.evaluate(config, {center.x+config.width*.5f,center.z+config.depth*.5f,c.getFloat("Radius"),c.getFloat("Velocity")},
                                 steps, solver, c.cancelFlag(), c.eval().progress)) {
                c.fail(DiagCode::InvalidParameter,"WaterSurface: ripple rejected"); return;
            }
            if (c.eval().cancelled()) { c.fail(DiagCode::Cancelled,"WaterSurface: cancelled"); return; }
            for (size_t i=0;i<m.positions.size();++i) m.positions[i].y=solver.cells()[i].height;
            m.normals=computeSmoothNormals(m);
            c.setOutput("Geometry",GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
        };
        r.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "Spray";
        d.displayName = "Spray";
        d.category = "Effects";
        d.description = "Deterministic spray driven by the timeline: droplet i leaves at i/Rate seconds and follows a ballistic path (no collisions, no water coupling). The vertex count is constant; unused droplets have zero size.";
        d.inputs = {sock("Rate", "Rate (droplets per second)", SocketType::Float, 120.f),
            sock("Lifetime", "Lifetime (seconds)", SocketType::Float, 1.f),
            sock("Velocity", "Velocity", SocketType::Vector3, Vec3{0.f, 3.f, 0.f}),
            sock("Spread", "Spread (cone half angle, degrees)", SocketType::Float, 25.f),
            sock("Gravity", "Gravity (toward -Y)", SocketType::Float, 9.8f),
            sock("Radius", "Emitter Radius (XZ disc)", SocketType::Float, .2f),
            sock("Size", "Droplet Size", SocketType::Float, .05f),
            sock("Seed", "Seed", SocketType::Int, int32_t(0)),
            sock("StartFrame", "Start Frame", SocketType::Float, 0.f),
            sock("Duration", "Duration (seconds, 0 = endless)", SocketType::Float, 0.f),
            sock("Space", "Space", SocketType::Int, int32_t(0))};
        d.inputs.back().choices = {{0, "Follow emitter"}, {1, "World (leave behind)"}};
        d.inputs.back().description = "World: a droplet keeps the emitter pose of its birth (needs the host's emitter path; without it, same as Follow emitter). Gravity is then world -Y.";
        d.outputs = {sock("Geometry", "Geometry", SocketType::Geometry)};
        d.evaluate = [](NodeEvalContext& c) {
            const double rate = c.getFloat("Rate"), life = c.getFloat("Lifetime"), spread = c.getFloat("Spread");
            const double gravity = c.getFloat("Gravity"), radius = c.getFloat("Radius"), size = c.getFloat("Size");
            const double start = c.getFloat("StartFrame"), duration = c.getFloat("Duration");
            const Vec3 velocity = c.getVec3("Velocity");
            auto in = [](double v, double lo, double hi) { return std::isfinite(v) && v >= lo && v <= hi; };
            if (!in(rate, .001, 100000) || !in(life, .001, 60) || !in(spread, 0, 180) || !in(gravity, -1000, 1000) ||
                !in(radius, 0, 10000) || !in(size, 0, 1000) || !in(start, 0, 1e9) || !in(duration, 0, 1e9) ||
                !in(velocity.x, -1000, 1000) || !in(velocity.y, -1000, 1000) || !in(velocity.z, -1000, 1000) ||
                !std::isfinite(c.eval().frame) || !std::isfinite(c.eval().fps) || c.eval().fps <= 0) {
                c.fail(DiagCode::InvalidParameter, "Spray: invalid rate, lifetime (0.001..60), spread (0..180), velocity, gravity, radius, size, start frame or duration"); return;
            }
            const double slots = std::ceil(rate * life - 1e-6);
            if (slots > 2000) { c.fail(DiagCode::LimitExceeded, "Spray: rate * lifetime exceeds 2000 droplets"); return; }
            const int64_t count = std::max<int64_t>(1, static_cast<int64_t>(slots));
            const double time = (c.eval().frame - start) / c.eval().fps;
            // The newest droplet emitted so far; -1 before the start.
            const int64_t newest = time < 0 ? -1 : static_cast<int64_t>(std::min(std::floor(time * rate + 1e-6), 1e15));

            const double kPi = 3.14159265358979323846;
            const double speed = std::sqrt(double(velocity.x) * velocity.x + double(velocity.y) * velocity.y + double(velocity.z) * velocity.z);
            // Cone axis (the velocity) and two directions across it.
            double axis[3] = {0, 1, 0};
            if (speed > 0) { axis[0] = velocity.x / speed; axis[1] = velocity.y / speed; axis[2] = velocity.z / speed; }
            const double helper[3] = {std::abs(axis[0]) < .9 ? 1.0 : 0.0, std::abs(axis[0]) < .9 ? 0.0 : 1.0, 0.0};
            double side[3] = {axis[1] * helper[2] - axis[2] * helper[1], axis[2] * helper[0] - axis[0] * helper[2], axis[0] * helper[1] - axis[1] * helper[0]};
            const double sideLength = std::sqrt(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);
            for (double& v : side) v /= sideLength;
            const double up[3] = {axis[1] * side[2] - axis[2] * side[1], axis[2] * side[0] - axis[0] * side[2], axis[0] * side[1] - axis[1] * side[0]};

            const Vec3 corners[6] = {{1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1}};
            const uint32_t faces[24] = {0,2,4, 4,2,1, 1,2,5, 5,2,0, 0,4,3, 4,1,3, 1,5,3, 5,0,3};
            if (uint64_t(count) * 24 > c.limits().maxIndices || uint64_t(count) * 6 > c.limits().maxVertices) {
                c.fail(DiagCode::LimitExceeded, "Spray: result exceeds the resource limits"); return;
            }
            const int32_t space = c.getInt("Space");
            if (space != 0 && space != 1) { c.fail(DiagCode::InvalidParameter, "Spray: space must be 0 (follow emitter) or 1 (world)"); return; }
            const EvalContext& eval = c.eval();
            const bool world = space == 1 && eval.emitterMatrices && eval.emitterCount > 0;
            // The emitter's affine matrix at a frame: linear between the samples, held outside them.
            auto emitterAt = [&eval](double frame) {
                const double at = std::clamp(frame - eval.emitterFirstFrame, 0.0, double(eval.emitterCount - 1));
                const size_t i = static_cast<size_t>(at), j = std::min(i + 1, eval.emitterCount - 1);
                const double f = at - double(i);
                std::array<double, 16> matrix{};
                for (int k = 0; k < 16; ++k)
                    matrix[k] = eval.emitterMatrices[i * 16 + k] * (1 - f) + eval.emitterMatrices[j * 16 + k] * f;
                return matrix;
            };
            std::array<double, 16> now{};
            double inverse[9] = {};   // row major inverse of the 3x3 part of `now`
            if (world) {
                now = emitterAt(eval.frame);
                auto a = [&now](int row, int col) { return now[col * 4 + row]; };
                for (int row = 0; row < 3; ++row)
                    for (int col = 0; col < 3; ++col)
                        inverse[row * 3 + col] = a((col + 1) % 3, (row + 1) % 3) * a((col + 2) % 3, (row + 2) % 3)
                            - a((col + 1) % 3, (row + 2) % 3) * a((col + 2) % 3, (row + 1) % 3);
                const double det = a(0, 0) * inverse[0] + a(0, 1) * inverse[3] + a(0, 2) * inverse[6];
                if (!std::isfinite(det) || std::abs(det) < 1e-12) { c.fail(DiagCode::InvalidParameter, "Spray: World space needs an emitter with a non-zero scale"); return; }
                for (double& v : inverse) v /= det;
            }
            Mesh m;
            m.positions.reserve(size_t(count) * 6);
            m.normals.reserve(size_t(count) * 6);
            m.indices.reserve(size_t(count) * 24);
            const uint64_t seed = (uint64_t(c.seed()) << 32) ^ uint32_t(c.getInt("Seed"));
            for (int64_t slot = 0; slot < count; ++slot) {
                double p[3] = {0, 0, 0}, half = 0;
                const int64_t i = newest < slot ? -1 : newest - (newest - slot) % count;
                if (i >= 0) {
                    const double born = double(i) / rate, age = std::max(0.0, time - born);
                    if (age < life && (duration == 0 || born < duration)) {
                        // SplitMix64 of (seed, droplet): independent of the evaluation order.
                        uint64_t state = seed * 0x9E3779B97F4A7C15ull + uint64_t(i);
                        auto next = [&state]() {
                            uint64_t z = (state += 0x9E3779B97F4A7C15ull);
                            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
                            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
                            return double((z ^ (z >> 31)) >> 11) * (1.0 / 9007199254740992.0);
                        };
                        const double cosTheta = 1 - next() * (1 - std::cos(spread * kPi / 180)), phi = 2 * kPi * next();
                        const double sinTheta = std::sqrt(std::max(0.0, 1 - cosTheta * cosTheta));
                        const double v = speed * (.8 + .4 * next());
                        const double r = radius * std::sqrt(next()), angle = 2 * kPi * next();
                        for (int k = 0; k < 3; ++k)
                            p[k] = v * age * (axis[k] * cosTheta + (side[k] * std::cos(phi) + up[k] * std::sin(phi)) * sinTheta);
                        p[0] += r * std::cos(angle);
                        p[2] += r * std::sin(angle);
                        if (world) {
                            // Birth pose -> world, fall in world space, back into the emitter's current space.
                            const std::array<double, 16> birth = emitterAt(start + born * c.eval().fps);
                            double q[3];
                            for (int k = 0; k < 3; ++k)
                                q[k] = birth[k] * p[0] + birth[4 + k] * p[1] + birth[8 + k] * p[2] + birth[12 + k] - now[12 + k];
                            q[1] -= .5 * gravity * age * age;
                            for (int k = 0; k < 3; ++k)
                                p[k] = inverse[k * 3] * q[0] + inverse[k * 3 + 1] * q[1] + inverse[k * 3 + 2] * q[2];
                        } else {
                            p[1] -= .5 * gravity * age * age;
                        }
                        half = .5 * size * (.5 + next()) * (1 - .7 * age / life);
                    }
                }
                const uint32_t base = static_cast<uint32_t>(m.positions.size());
                for (const Vec3& corner : corners) {
                    m.positions.push_back({float(p[0] + corner.x * half), float(p[1] + corner.y * half), float(p[2] + corner.z * half)});
                    m.normals.push_back(corner);
                }
                for (const uint32_t index : faces) m.indices.push_back(base + index);
            }
            c.setOutput("Geometry", GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
        };
        r.add(std::move(d));
    }
    registerFieldNodes(r);
    registerLoftNodes(r);
    return r;
}

}  // namespace

const NodeRegistry& NodeRegistry::builtin() {
    static const NodeRegistry registry = makeBuiltin();
    return registry;
}

}  // namespace Phantom::GeometryNode
