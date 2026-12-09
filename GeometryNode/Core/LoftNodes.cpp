#include "LoftNodes.h"

#include "GeometryOps.h"

#include <algorithm>
#include <cmath>

namespace Phantom::GeometryNode {

namespace {

constexpr double kPi = 3.14159265358979323846;

SocketDef input(const char* id, const char* name, SocketType type, Value def, const char* desc) {
    SocketDef s;
    s.id = id;
    s.displayName = name;
    s.type = type;
    s.defaultValue = std::move(def);
    s.description = desc;
    return s;
}

SocketDef geometryOutput() {
    return input("Geometry", "Geometry", SocketType::Geometry, {}, "");
}

float component(const Vec3& v, int axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

// One ring ready to be skinned. `x` is the station (centroid X).
struct Ring {
    double x = 0.0;
    std::vector<Vec3> points;  // counter-clockwise in (z, y)
};

// Slopes of a monotone piecewise cubic (PCHIP): the curve never leaves the range of the two values around it.
std::vector<double> monotoneSlopes(const std::vector<double>& x, const std::vector<double>& y) {
    const size_t n = x.size();
    std::vector<double> h(n - 1), d(n - 1), m(n);
    for (size_t i = 0; i + 1 < n; ++i) {
        h[i] = x[i + 1] - x[i];
        d[i] = (y[i + 1] - y[i]) / h[i];
    }
    if (n == 2) {
        m[0] = m[1] = d[0];
        return m;
    }
    for (size_t i = 1; i + 1 < n; ++i) {
        if (d[i - 1] * d[i] <= 0.0) continue;  // a local extreme stays flat
        const double a = 2.0 * h[i] + h[i - 1], b = h[i] + 2.0 * h[i - 1];
        m[i] = (a + b) / (a / d[i - 1] + b / d[i]);
    }
    auto end = [](double h0, double h1, double d0, double d1) {
        double s = ((2.0 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
        if (s * d0 <= 0.0) s = 0.0;
        else if (d0 * d1 <= 0.0 && std::abs(s) > 3.0 * std::abs(d0)) s = 3.0 * d0;
        return s;
    };
    m[0] = end(h[0], h[1], d[0], d[1]);
    m[n - 1] = end(h[n - 2], h[n - 3], d[n - 2], d[n - 3]);
    return m;
}

void evaluateSection(NodeEvalContext& c) {
    const Vec3 center = c.getVec3("Center");
    const double width = c.getFloat("Width"), up = c.getFloat("HeightUp"), down = c.getFloat("HeightDown");
    const double roundUp = c.getFloat("RoundUp"), roundDown = c.getFloat("RoundDown");
    const int32_t segments = c.getInt("Segments");
    auto in = [](double v, double lo, double hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z) || !in(width, 1e-4, 1e6) ||
        !in(up, 1e-4, 1e6) || !in(down, 1e-4, 1e6) || !in(roundUp, 1, 16) || !in(roundDown, 1, 16) || segments < 8 || segments > 256) {
        c.fail(DiagCode::InvalidParameter, "Section: width and heights must be positive, roundness 1..16, segments 8..256");
        return;
    }
    if (!fitsLimits(uint64_t(segments), 0, c.limits())) {
        c.fail(DiagCode::LimitExceeded, "Section: result exceeds the resource limits");
        return;
    }
    Mesh m;
    m.positions.reserve(size_t(segments));
    for (int32_t i = 0; i < segments; ++i) {
        const double angle = 2.0 * kPi * i / segments;
        const double cs = std::cos(angle), sn = std::sin(angle);
        const bool upper = sn >= 0.0;
        const double power = 2.0 / (upper ? roundUp : roundDown);
        auto super = [power](double v) { return std::abs(v) < 1e-12 ? 0.0 : std::copysign(std::pow(std::abs(v), power), v); };
        m.positions.push_back({center.x, float(center.y + (upper ? up : down) * super(sn)), float(center.z + 0.5 * width * super(cs))});
    }
    c.setOutput("Geometry", GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
}

bool collectRings(NodeEvalContext& c, std::vector<Ring>& rings) {
    const std::vector<GeometryPtr> inputs = c.getGeometries("Sections");
    if (inputs.size() < 2) {
        c.fail(DiagCode::MissingInput, "Loft: connect at least two sections", "Sections");
        return false;
    }
    for (const GeometryPtr& g : inputs) {
        if (!g || !g->indices.empty() || !g->instances.empty() || g->positions.size() < 3 || validateMesh(*g) != OpStatus::Ok) {
            c.fail(DiagCode::InvalidGeometry, "Loft: every input must be a section ring (points without faces)", "Sections");
            return false;
        }
        if (g->positions.size() != inputs.front()->positions.size()) {
            c.fail(DiagCode::InvalidGeometry, "Loft: all sections need the same Segments value", "Sections");
            return false;
        }
        Ring ring;
        ring.points = g->positions;
        double area = 0.0;
        for (size_t i = 0; i < ring.points.size(); ++i) {
            const Vec3& a = ring.points[i];
            const Vec3& b = ring.points[(i + 1) % ring.points.size()];
            area += double(a.z) * b.y - double(b.z) * a.y;
            ring.x += a.x;
        }
        ring.x /= double(ring.points.size());
        if (area == 0.0) {
            c.fail(DiagCode::InvalidGeometry, "Loft: a section has no area when seen along X", "Sections");
            return false;
        }
        // A mirrored section runs the other way; keep point 0 and reverse the rest.
        if (area < 0.0) std::reverse(ring.points.begin() + 1, ring.points.end());
        rings.push_back(std::move(ring));
    }
    std::stable_sort(rings.begin(), rings.end(), [](const Ring& a, const Ring& b) { return a.x < b.x; });
    for (size_t i = 1; i < rings.size(); ++i) {
        if (rings[i].x - rings[i - 1].x <= 1e-5) {
            c.fail(DiagCode::InvalidGeometry, "Loft: two sections are at the same X position", "Sections");
            return false;
        }
    }
    return true;
}

void evaluateLoft(NodeEvalContext& c) {
    const int32_t steps = c.getInt("Steps");
    if (steps < 1 || steps > 64) {
        c.fail(DiagCode::InvalidParameter, "Loft: Steps must be 1..64", "Steps");
        return;
    }
    std::vector<Ring> rings;
    if (!collectRings(c, rings)) return;
    const bool smooth = c.getBool("Smooth"), caps = c.getBool("Caps");
    const uint64_t around = rings.front().points.size();
    const uint64_t rows = uint64_t(rings.size() - 1) * uint64_t(steps) + 1;
    const uint64_t vertices = rows * around + (caps ? 2 * (around + 1) : 0);
    const uint64_t indices = (rows - 1) * around * 6 + (caps ? around * 6 : 0);
    if (!fitsLimits(vertices, indices, c.limits())) {
        c.fail(DiagCode::LimitExceeded, "Loft: result exceeds the resource limits");
        return;
    }

    Mesh m;
    m.positions.assign(size_t(rows * around), Vec3{});
    std::vector<double> x(rings.size()), y(rings.size());
    for (size_t i = 0; i < rings.size(); ++i) x[i] = rings[i].x;
    for (size_t k = 0; k < size_t(around); ++k) {
        for (int axis = 0; axis < 3; ++axis) {
            for (size_t i = 0; i < rings.size(); ++i) y[i] = component(rings[i].points[k], axis);
            const std::vector<double> slope = smooth ? monotoneSlopes(x, y) : std::vector<double>{};
            for (size_t row = 0; row < size_t(rows); ++row) {
                const size_t i = std::min(row / size_t(steps), rings.size() - 2);
                const double t = double(row - i * size_t(steps)) / steps;
                double value = y[i] + (y[i + 1] - y[i]) * t;
                if (smooth) {
                    const double h = x[i + 1] - x[i], t2 = t * t, t3 = t2 * t;
                    value = (2 * t3 - 3 * t2 + 1) * y[i] + (t3 - 2 * t2 + t) * h * slope[i] +
                            (-2 * t3 + 3 * t2) * y[i + 1] + (t3 - t2) * h * slope[i + 1];
                }
                Vec3& p = m.positions[row * size_t(around) + k];
                (axis == 0 ? p.x : axis == 1 ? p.y : p.z) = float(value);
            }
        }
    }

    const uint32_t n = uint32_t(around);
    m.indices.reserve(size_t(indices));
    for (uint32_t row = 0; row + 1 < uint32_t(rows); ++row) {
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t a = row * n + k, b = row * n + (k + 1) % n, d = a + n, e = b + n;
            for (uint32_t index : {a, d, e, a, e, b}) m.indices.push_back(index);
        }
    }
    if (caps) {
        // Own vertices, so the end faces keep a hard edge against the wall.
        for (int end = 0; end < 2; ++end) {
            const size_t first = end == 0 ? 0 : size_t(rows - 1) * n;
            const uint32_t base = uint32_t(m.positions.size());
            double sum[3] = {0, 0, 0};
            for (uint32_t k = 0; k < n; ++k) {
                const Vec3 p = m.positions[first + k];
                m.positions.push_back(p);
                for (int axis = 0; axis < 3; ++axis) sum[axis] += component(p, axis);
            }
            m.positions.push_back({float(sum[0] / n), float(sum[1] / n), float(sum[2] / n)});
            for (uint32_t k = 0; k < n; ++k) {
                const uint32_t a = base + k, b = base + (k + 1) % n;
                const uint32_t from = end == 0 ? a : b, to = end == 0 ? b : a;
                for (uint32_t index : {base + n, from, to}) m.indices.push_back(index);
            }
        }
    }
    m.normals = computeSmoothNormals(m);
    c.setOutput("Geometry", GeometryPtr(std::make_shared<const Mesh>(std::move(m))));
}

}  // namespace

void registerLoftNodes(NodeRegistry& registry) {
    {
        NodeDefinition d;
        d.typeId = "Section";
        d.displayName = "Section";
        d.category = "Loft";
        d.description = "Cross section of a lofted body: a closed ring of points in the YZ plane (+X is the length).";
        d.inputs = {input("Center", "Center", SocketType::Vector3, Vec3{0, 0, 0}, "X is the station along the body."),
                    input("Width", "Width", SocketType::Float, 1.0f, "Full width along Z (> 0)."),
                    input("HeightUp", "Height Up", SocketType::Float, 0.5f, "Height above the centre (> 0)."),
                    input("HeightDown", "Height Down", SocketType::Float, 0.5f, "Depth below the centre (> 0)."),
                    input("RoundUp", "Roundness Up", SocketType::Float, 2.0f, "2 = ellipse, larger = boxier (1..16)."),
                    input("RoundDown", "Roundness Down", SocketType::Float, 2.0f, "2 = ellipse, larger = boxier (1..16)."),
                    input("Segments", "Segments", SocketType::Int, int32_t(32), "Points around the ring (8..256).")};
        d.outputs = {geometryOutput()};
        d.evaluate = evaluateSection;
        registry.add(std::move(d));
    }
    {
        NodeDefinition d;
        d.typeId = "Loft";
        d.displayName = "Loft";
        d.category = "Loft";
        d.description = "Skins the connected sections in the order of their X position.";
        SocketDef sections = input("Sections", "Sections", SocketType::Geometry, {}, "Two or more Section rings.");
        sections.required = false;
        sections.multi = true;
        d.inputs = {std::move(sections),
                    input("Steps", "Steps", SocketType::Int, int32_t(8), "Subdivisions between two sections (1..64)."),
                    input("Smooth", "Smooth", SocketType::Bool, true, "Smooth (monotone cubic) or straight between sections."),
                    input("Caps", "Caps", SocketType::Bool, true, "Close both ends.")};
        d.outputs = {geometryOutput()};
        d.evaluate = evaluateLoft;
        registry.add(std::move(d));
    }
}

}  // namespace Phantom::GeometryNode
