#include "SdfModel.h"
#include "IsoMesher.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <set>
#include <thread>

namespace Phantom::Volume {
namespace {

using Vec = std::array<float, 3>;

Vec operator+(const Vec& a, const Vec& b) { return { a[0] + b[0], a[1] + b[1], a[2] + b[2] }; }
Vec operator-(const Vec& a, const Vec& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
Vec operator*(const Vec& a, float s) { return { a[0] * s, a[1] * s, a[2] * s }; }
float dot(const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float length(const Vec& a) { return std::sqrt(dot(a, a)); }
Vec cross(const Vec& a, const Vec& b) { return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; }
Vec normalized(const Vec& a) { const float l = length(a); return l > 1e-20f ? a * (1.f / l) : Vec{ 1.f, 0.f, 0.f }; }

constexpr float kFar = 1e6f;
constexpr float kMaxCoordinate = 1e6f;

bool finiteCenter(const Vec& c)
{
    for (float v : c) if (!std::isfinite(v) || std::abs(v) > kMaxCoordinate) return false;
    return true;
}
bool radiusOk(float r) { return std::isfinite(r) && r >= 0.001f && r <= 10000.f; }

float smoothMin(float a, float b, float k)
{
    if (k <= 0.f) return std::min(a, b);
    const float h = std::max(k - std::abs(a - b), 0.f) / k;
    return std::min(a, b) - h * h * k * .25f;
}

// Distance to an ellipse with different radii above and below, rounded along the axis (RexGen's Sweep.Elliptic).
float elliptic(float u, float s, float axial, float top, float bottom, float side)
{
    // The radius changes over the middle height, to leave no edge along the flanks.
    const float w = std::clamp(u / std::max(.001f, std::min(top, bottom)) * 1.5f + .5f, 0.f, 1.f);
    const float ru = bottom + (top - bottom) * w;
    const Vec radii{ ru, side, std::min(ru, side) };
    const Vec scaled{ u / radii[0], s / radii[1], axial / radii[2] };
    const float k0 = length(scaled);
    const float k1 = length({ scaled[0] / radii[0], scaled[1] / radii[1], scaled[2] / radii[2] });
    return k1 > 1e-6f ? k0 * (k0 - 1.f) / k1 : -radii[2];
}

struct Segment {
    Vec a, ab, t, up, side;
    float inverseLength2;
    float top[2], bottom[2], sideR[2];
    Vec mid;
    float reach; // bounding sphere around mid
    float radius; // the largest of the radii
};

// A run of consecutive segments with a common bounding sphere, to skip them together.
struct Run {
    size_t first, last;
    Vec mid;
    float reach;
};

struct Compiled {
    SdfOp op = SdfOp::Add;
    float blend = 0.f;
    SdfKind kind = SdfKind::Ellipsoid;
    int flip = -1; // mirrored axis of this copy, -1 for the original
    Vec lo{}, hi{};
    Vec center{}, radii{};
    Vec axis[3]{}; // ellipsoid local axes in model space
    std::vector<Segment> segments;
    std::vector<Run> runs;
};

void rotationAxes(const Vec& degrees, Vec (&axis)[3])
{
    // Studio's convention: M = Ry * Rx * Rz.
    constexpr float toRadians = 3.14159265358979323846f / 180.f;
    const float cx = std::cos(degrees[0] * toRadians), sx = std::sin(degrees[0] * toRadians);
    const float cy = std::cos(degrees[1] * toRadians), sy = std::sin(degrees[1] * toRadians);
    const float cz = std::cos(degrees[2] * toRadians), sz = std::sin(degrees[2] * toRadians);
    axis[0] = { cy * cz + sy * sx * sz, cx * sz, -sy * cz + cy * sx * sz };
    axis[1] = { -cy * sz + sy * sx * cz, cx * cz, sy * sz + cy * sx * cz };
    axis[2] = { sy * cx, -sx, cy * cx };
}

// Centres and radii are cubic Hermite curves over the chord length, evaluated on short straight pieces.
void compileTube(const SdfPart& part, Compiled& out)
{
    const auto& s = part.sections;
    const size_t count = s.size();
    std::vector<float> u(count, 0.f);
    for (size_t i = 1; i < count; ++i) u[i] = u[i - 1] + std::max(length(s[i].center - s[i - 1].center), 1e-5f);

    auto channel = [&](size_t i, int c) {
        return c < 3 ? s[i].center[c] : c == 3 ? s[i].top : c == 4 ? s[i].bottom : s[i].side;
    };
    auto slope = [&](size_t i, int c) {
        const size_t a = i == 0 ? 0 : i - 1, b = std::min(i + 1, count - 1);
        return (channel(b, c) - channel(a, c)) / (u[b] - u[a]);
    };

    struct Point { Vec p; float top, bottom, side; };
    std::vector<Point> points;
    for (size_t i = 0; i + 1 < count; ++i) {
        const float h = u[i + 1] - u[i];
        const float smallest = std::max(.001f, std::min({ s[i].top, s[i].bottom, s[i].side, s[i + 1].top, s[i + 1].bottom, s[i + 1].side }));
        // Pieces much shorter than the radius, or the rounded joints show as bands on the surface.
        const int pieces = static_cast<int>(std::clamp(std::ceil(h / (smallest * .35f)), 6.f, 48.f));
        for (int k = i == 0 ? 0 : 1; k <= pieces; ++k) {
            const float t = static_cast<float>(k) / pieces, t2 = t * t, t3 = t2 * t;
            float v[6];
            for (int c = 0; c < 6; ++c)
                v[c] = (2 * t3 - 3 * t2 + 1) * channel(i, c) + (t3 - 2 * t2 + t) * h * slope(i, c)
                    + (-2 * t3 + 3 * t2) * channel(i + 1, c) + (t3 - t2) * h * slope(i + 1, c);
            points.push_back({ { v[0], v[1], v[2] }, std::max(.001f, v[3]), std::max(.001f, v[4]), std::max(.001f, v[5]) });
        }
    }

    for (size_t i = 0; i + 1 < points.size(); ++i) {
        const Point& a = points[i];
        const Point& b = points[i + 1];
        Segment g{};
        g.a = a.p;
        g.ab = b.p - a.p;
        const float length2 = dot(g.ab, g.ab);
        g.inverseLength2 = length2 > 1e-12f ? 1.f / length2 : 0.f;
        g.t = normalized(g.ab);
        const Vec side = Vec{ 0.f, 0.f, 1.f } - g.t * g.t[2];
        g.side = dot(side, side) > 1e-4f ? normalized(side) : Vec{ 1.f, 0.f, 0.f };
        g.up = cross(g.side, g.t);
        g.top[0] = a.top; g.top[1] = b.top;
        g.bottom[0] = a.bottom; g.bottom[1] = b.bottom;
        g.sideR[0] = a.side; g.sideR[1] = b.side;
        g.mid = a.p + g.ab * .5f;
        g.radius = std::max({ a.top, a.bottom, a.side, b.top, b.bottom, b.side });
        g.reach = length(g.ab) * .5f + g.radius;
        out.segments.push_back(g);
    }
    constexpr size_t runLength = 8;
    for (size_t first = 0; first < out.segments.size(); first += runLength) {
        Run run{ first, std::min(out.segments.size(), first + runLength), {}, 0.f };
        for (size_t i = run.first; i < run.last; ++i) run.mid = run.mid + out.segments[i].mid * (1.f / (run.last - run.first));
        for (size_t i = run.first; i < run.last; ++i) run.reach = std::max(run.reach, length(out.segments[i].mid - run.mid) + out.segments[i].reach);
        out.runs.push_back(run);
    }
}

std::vector<Compiled> compile(const SdfModel& model)
{
    std::vector<Compiled> result;
    for (const auto& part : model.parts) {
        Compiled c;
        c.op = part.op;
        c.blend = part.blend;
        c.kind = part.kind;
        c.lo = { kFar, kFar, kFar };
        c.hi = { -kFar, -kFar, -kFar };
        auto grow = [&](const Vec& p, float r) {
            for (int a = 0; a < 3; ++a) { c.lo[a] = std::min(c.lo[a], p[a] - r); c.hi[a] = std::max(c.hi[a], p[a] + r); }
        };
        if (part.kind == SdfKind::Ellipsoid) {
            c.center = part.center;
            c.radii = part.radii;
            rotationAxes(part.rotation, c.axis);
            Vec half{};
            for (int a = 0; a < 3; ++a) {
                float sum = 0.f;
                for (int k = 0; k < 3; ++k) sum += std::pow(c.axis[k][a] * part.radii[k], 2.f);
                half[a] = std::sqrt(sum);
            }
            c.lo = part.center - half;
            c.hi = part.center + half;
        }
        else {
            compileTube(part, c);
            for (const auto& g : c.segments) {
                grow(g.a, std::max({ g.top[0], g.bottom[0], g.sideR[0] }));
                grow(g.a + g.ab, std::max({ g.top[1], g.bottom[1], g.sideR[1] }));
            }
        }
        result.push_back(c);
        if (part.mirror != SdfMirror::None) {
            Compiled m = std::move(c);
            m.flip = static_cast<int>(part.mirror) - 1;
            const float lo = m.lo[m.flip];
            m.lo[m.flip] = -m.hi[m.flip];
            m.hi[m.flip] = -lo;
            result.push_back(std::move(m));
        }
    }
    return result;
}

float partDistance(const Compiled& c, Vec p)
{
    if (c.flip >= 0) p[c.flip] = -p[c.flip];
    if (c.kind == SdfKind::Ellipsoid) {
        const Vec d = p - c.center;
        const Vec q{ dot(d, c.axis[0]) / c.radii[0], dot(d, c.axis[1]) / c.radii[1], dot(d, c.axis[2]) / c.radii[2] };
        const float k0 = length(q);
        const float k1 = length({ q[0] / c.radii[0], q[1] / c.radii[1], q[2] / c.radii[2] });
        return k1 > 1e-6f ? k0 * (k0 - 1.f) / k1 : -std::min({ c.radii[0], c.radii[1], c.radii[2] });
    }
    float best = std::numeric_limits<float>::max();
    // Nothing inside a sphere of this centre and reach can be nearer than what was already found.
    const auto skip = [&](const Vec& mid, float reach) {
        if (best == std::numeric_limits<float>::max()) return false;
        const Vec toMid = p - mid;
        const float limit = best + reach * 1.15f;
        return limit <= 0.f || dot(toMid, toMid) > limit * limit;
    };
    for (const auto& run : c.runs) {
        if (skip(run.mid, run.reach)) continue;
        for (size_t i = run.first; i < run.last; ++i) {
            const Segment& g = c.segments[i];
            if (skip(g.mid, g.reach)) continue;
            const float h = std::clamp(dot(p - g.a, g.ab) * g.inverseLength2, 0.f, 1.f);
            const Vec q = p - (g.a + g.ab * h);
            // Farther from the axis than the best plus the widest radius (with room for the approximation): not nearer.
            if (best < std::numeric_limits<float>::max()) {
                const float outer = best + g.radius * 1.25f;
                if (outer <= 0.f || dot(q, q) > outer * outer) continue;
            }
            best = std::min(best, elliptic(dot(q, g.up), dot(q, g.side), dot(q, g.t),
                g.top[0] + (g.top[1] - g.top[0]) * h, g.bottom[0] + (g.bottom[1] - g.bottom[0]) * h,
                g.sideR[0] + (g.sideR[1] - g.sideR[0]) * h));
        }
    }
    return best;
}

float boundDistance(const Compiled& c, const Vec& p)
{
    float sum = 0.f;
    for (int a = 0; a < 3; ++a) {
        const float d = std::max({ c.lo[a] - p[a], 0.f, p[a] - c.hi[a] });
        sum += d * d;
    }
    return std::sqrt(sum);
}

float evaluate(const std::vector<Compiled>& parts, const Vec& p)
{
    float d = kFar;
    for (const auto& c : parts) {
        if (c.op == SdfOp::Add) {
            if (boundDistance(c, p) < d + c.blend) d = smoothMin(d, partDistance(c, p), c.blend);
        }
        else if (boundDistance(c, p) < c.blend - d) {
            d = -smoothMin(-d, partDistance(c, p), c.blend);
        }
    }
    return d;
}

bool samePart(const SdfPart& a, const SdfPart& b)
{
    if (a.id != b.id || a.kind != b.kind || a.op != b.op || a.mirror != b.mirror || a.blend != b.blend || a.center != b.center ||
        a.radii != b.radii || a.rotation != b.rotation || a.sections.size() != b.sections.size())
        return false;
    for (size_t i = 0; i < a.sections.size(); ++i) {
        const auto &x = a.sections[i], &y = b.sections[i];
        if (x.id != y.id || x.center != y.center || x.top != y.top || x.bottom != y.bottom || x.side != y.side) return false;
    }
    return true;
}

bool sameModel(const SdfModel& a, const SdfModel& b)
{
    return a.resolution == b.resolution && a.nextId == b.nextId && a.nextSectionId == b.nextSectionId &&
        a.parts.size() == b.parts.size() && std::equal(a.parts.begin(), a.parts.end(), b.parts.begin(), samePart);
}

// Runs `work(i)` for i in 0..count-1 on all cores.
template <typename Work>
void parallelFor(int count, const Work& work)
{
    const int threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, count > 0 ? count : 1);
    std::atomic<int> next{ 0 };
    auto run = [&] { for (int i = next++; i < count; i = next++) work(i); };
    std::vector<std::thread> pool;
    for (int i = 1; i < threads; ++i) pool.emplace_back(run);
    run();
    for (auto& t : pool) t.join();
}

// A cell face with its two diagonals on opposite sides, or a cell whose only inside (or outside) samples are two opposite corners, makes
// marching cubes leave a non-manifold surface. Such samples are moved inside until none are left (RexGen's SurfaceNets does the same).
void removeAmbiguities(std::vector<float>& field, const std::array<int, 3>& n, float inside)
{
    const size_t sx = 1, sy = size_t(n[0]), sz = size_t(n[0]) * n[1];
    bool changed = true;
    for (int pass = 0; changed && pass < 40; ++pass) {
        changed = false;
        const auto fill = [&](size_t i) { field[i] = inside; changed = true; };
        const auto face = [&](size_t o, size_t u, size_t v) {
            const bool a = field[o] > 0.f, b = field[o + u] > 0.f, c = field[o + v] > 0.f, d = field[o + u + v] > 0.f;
            if (a == d && b == c && a != b) fill(a ? o + u : o);
        };
        for (int z = 0; z + 1 < n[2]; ++z)
            for (int y = 0; y + 1 < n[1]; ++y)
                for (int x = 0; x + 1 < n[0]; ++x) {
                    const size_t o = size_t((z * n[1] + y) * n[0] + x);
                    int mask = 0, count = 0;
                    for (int c = 0; c < 8; ++c)
                        if (field[o + (c & 1) * sx + (c >> 1 & 1) * sy + (c >> 2) * sz] > 0.f) { mask |= 1 << c; ++count; }
                    if (count == 0 || count == 8) continue;
                    face(o, sx, sy);
                    face(o, sy, sz);
                    face(o, sz, sx);
                    face(o + sz, sx, sy);
                    face(o + sx, sy, sz);
                    face(o + sy, sz, sx);
                    if (count != 2 && count != 6) continue;
                    const int pair = count == 2 ? mask : ~mask & 255;
                    for (int c = 0; c < 4; ++c)
                        if (pair == ((1 << c) | (1 << (7 - c)))) {
                            const int join = c ^ 1; // join the two corners along x
                            fill(o + (join & 1) * sx + (join >> 1 & 1) * sy + (join >> 2) * sz);
                        }
                }
    }
}

} // namespace

bool validateSdf(const SdfModel& m, std::string& error)
{
    auto bad = [&](const char* text) { error = text; return false; };
    if (m.parts.size() > kSdfMaxParts) return bad("an sdf model has at most 256 parts");
    if (m.resolution < kSdfMinResolution || m.resolution > kSdfMaxResolution) return bad("sdf resolution must be 16..512");
    if (m.nextId <= 0 || m.nextId == std::numeric_limits<int>::max() || m.nextSectionId <= 0 || m.nextSectionId == std::numeric_limits<int>::max())
        return bad("sdf id budget exhausted");
    std::set<int> parts, sections;
    for (const auto& p : m.parts) {
        if (p.id <= 0 || p.id >= m.nextId || !parts.insert(p.id).second) return bad("invalid sdf part id");
        if (p.kind != SdfKind::Ellipsoid && p.kind != SdfKind::Tube) return bad("invalid sdf part kind");
        if (p.op != SdfOp::Add && p.op != SdfOp::Subtract) return bad("invalid sdf operation");
        if (static_cast<int>(p.mirror) < 0 || static_cast<int>(p.mirror) > 3) return bad("invalid sdf mirror");
        if (!std::isfinite(p.blend) || p.blend < 0.f || p.blend > 100.f) return bad("sdf blend must be 0..100");
        if (p.kind == SdfKind::Ellipsoid) {
            if (!p.sections.empty()) return bad("an ellipsoid has no sections");
            if (!finiteCenter(p.center)) return bad("invalid sdf center");
            for (float r : p.radii) if (!radiusOk(r)) return bad("sdf radii must be 0.001..10000");
            for (float r : p.rotation) if (!std::isfinite(r)) return bad("invalid sdf rotation");
        }
        else {
            if (p.sections.size() < 2) return bad("a tube needs at least two sections");
            for (const auto& s : p.sections) {
                if (s.id <= 0 || s.id >= m.nextSectionId || !sections.insert(s.id).second) return bad("invalid sdf section id");
                if (!finiteCenter(s.center)) return bad("invalid sdf center");
                if (!radiusOk(s.top) || !radiusOk(s.bottom) || !radiusOk(s.side)) return bad("sdf radii must be 0.001..10000");
            }
        }
    }
    if (sections.size() > kSdfMaxSections) return bad("an sdf model has at most 2048 sections");
    error.clear();
    return true;
}

bool editSdf(const SdfModel& model, const SdfEdit& edit, SdfModel& output, SdfEditResult& result, std::string& error, bool* notFound)
{
    if (notFound) *notFound = false;
    auto missing = [&](const char* text) { if (notFound) *notFound = true; error = text; return false; };
    auto bad = [&](const char* text) { error = text; return false; };
    SdfModel next = model;
    SdfEditResult made;

    const auto part = std::find_if(next.parts.begin(), next.parts.end(), [&](const SdfPart& p) { return p.id == edit.partId; });
    const bool needsPart = edit.op != SdfEditOp::AddPart && edit.op != SdfEditOp::Quality;
    if (needsPart && part == next.parts.end()) return missing("no such part");
    if (needsPart) made.partId = part->id;

    const auto takeSectionId = [&] { return next.nextSectionId < std::numeric_limits<int>::max() ? next.nextSectionId++ : next.nextSectionId; };

    switch (edit.op) {
    case SdfEditOp::AddPart: {
        SdfPart p = edit.part;
        if (next.nextId == std::numeric_limits<int>::max() || p.sections.size() > kSdfMaxSections) return bad("sdf id budget exhausted");
        p.id = made.partId = next.nextId++;
        for (auto& s : p.sections) s.id = takeSectionId();
        if (p.kind == SdfKind::Tube) {
            const SdfPart unused;
            p.center = unused.center; p.radii = unused.radii; p.rotation = unused.rotation;
            if (!p.sections.empty()) made.sectionId = p.sections.front().id;
        }
        next.parts.push_back(std::move(p));
        break;
    }
    case SdfEditOp::SetPart: {
        if (part->kind == SdfKind::Tube && (edit.fields & (SdfFieldCenter | SdfFieldRadii | SdfFieldRotation)))
            return bad("a tube is shaped by its sections");
        if (edit.fields & SdfFieldOp) part->op = edit.part.op;
        if (edit.fields & SdfFieldMirror) part->mirror = edit.part.mirror;
        if (edit.fields & SdfFieldBlend) part->blend = edit.part.blend;
        if (edit.fields & SdfFieldCenter) part->center = edit.part.center;
        if (edit.fields & SdfFieldRadii) part->radii = edit.part.radii;
        if (edit.fields & SdfFieldRotation) part->rotation = edit.part.rotation;
        break;
    }
    case SdfEditOp::RemovePart:
        next.parts.erase(part);
        break;
    case SdfEditOp::DuplicatePart: {
        if (next.nextId == std::numeric_limits<int>::max()) return bad("sdf id budget exhausted");
        SdfPart copy = *part;
        copy.id = made.partId = next.nextId++;
        if (copy.kind == SdfKind::Ellipsoid) copy.center = copy.center + edit.part.center;
        for (auto& s : copy.sections) { s.id = takeSectionId(); s.center = s.center + edit.part.center; }
        if (!copy.sections.empty()) made.sectionId = copy.sections.front().id;
        next.parts.insert(part + 1, std::move(copy));
        break;
    }
    case SdfEditOp::MovePart: {
        if (edit.index < 0 || edit.index >= static_cast<int>(next.parts.size())) return bad("invalid sdf part position");
        SdfPart moved = *part;
        next.parts.erase(part);
        next.parts.insert(next.parts.begin() + edit.index, std::move(moved));
        break;
    }
    case SdfEditOp::AddSection: {
        if (part->kind != SdfKind::Tube) return bad("only a tube has sections");
        auto after = part->sections.end();
        if (edit.sectionId != 0) {
            after = std::find_if(part->sections.begin(), part->sections.end(), [&](const SdfSection& s) { return s.id == edit.sectionId; });
            if (after == part->sections.end()) return missing("no such section");
            ++after;
        }
        SdfSection s = edit.section;
        s.id = made.sectionId = takeSectionId();
        part->sections.insert(after, s);
        break;
    }
    case SdfEditOp::SetSection:
    case SdfEditOp::RemoveSection: {
        const auto section = std::find_if(part->sections.begin(), part->sections.end(), [&](const SdfSection& s) { return s.id == edit.sectionId; });
        if (section == part->sections.end()) return missing("no such section");
        made.sectionId = section->id;
        if (edit.op == SdfEditOp::RemoveSection) {
            if (part->sections.size() <= 2) return bad("a tube needs at least two sections");
            part->sections.erase(section);
            break;
        }
        if (edit.fields & SdfFieldCenter) section->center = edit.section.center;
        if (edit.fields & SdfFieldTop) section->top = edit.section.top;
        if (edit.fields & SdfFieldBottom) section->bottom = edit.section.bottom;
        if (edit.fields & SdfFieldSide) section->side = edit.section.side;
        break;
    }
    case SdfEditOp::Quality:
        next.resolution = edit.resolution;
        break;
    default:
        return bad("unknown sdf edit");
    }

    if (!validateSdf(next, error)) return false;
    made.changed = !sameModel(next, model);
    output = std::move(next);
    result = made;
    return true;
}

bool sampleSdf(const SdfModel& model, const float* points, size_t count, float* values, std::string& error)
{
    if (!validateSdf(model, error)) return false;
    const auto parts = compile(model);
    for (size_t i = 0; i < count; ++i) {
        const Vec p{ points[i * 3], points[i * 3 + 1], points[i * 3 + 2] };
        values[i] = evaluate(parts, p);
    }
    return true;
}

void pickSdf(const SdfModel& model, const Vec& origin, const Vec& direction, int& partId, int& sectionId)
{
    partId = sectionId = 0;
    const float a = dot(direction, direction);
    if (a < 1e-12f) return;
    float best = std::numeric_limits<float>::max();
    auto test = [&](const Vec& center, float size, int part, int section) {
        const Vec d = origin - center;
        const float b = dot(d, direction);
        const float radius = std::max(.02f, size * .2f);
        const float disc = b * b - a * (dot(d, d) - radius * radius);
        if (disc < 0.f) return;
        const float t = (-b - std::sqrt(disc)) / a;
        if (t >= 0.f && t < best) { best = t; partId = part; sectionId = section; }
    };
    for (const auto& p : model.parts) {
        if (p.kind == SdfKind::Ellipsoid) test(p.center, std::min({ p.radii[0], p.radii[1], p.radii[2] }), p.id, 0);
        for (const auto& s : p.sections) test(s.center, std::min({ s.top, s.bottom, s.side }), p.id, s.id);
    }
}

bool buildSdfSurface(const SdfModel& model, Graphics::MeshData& output, std::string& error, int resolution, const std::function<bool()>& cancelled)
{
    if (!validateSdf(model, error)) return false;
    const int res = resolution ? resolution : model.resolution;
    if (res < kSdfMinResolution || res > kSdfMaxResolution) { error = "invalid generation resolution"; return false; }

    const auto parts = compile(model);
    Vec lo{ kFar, kFar, kFar }, hi{ -kFar, -kFar, -kFar };
    bool any = false;
    for (const auto& c : parts) {
        if (c.op != SdfOp::Add) continue;
        any = true;
        for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], c.lo[a] - c.blend * .25f); hi[a] = std::max(hi[a], c.hi[a] + c.blend * .25f); }
    }
    if (!any) { output = {}; error.clear(); return true; }

    const float extent = std::max({ hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2] });
    const float step = extent / static_cast<float>(res);
    std::array<int, 3> n;
    for (int a = 0; a < 3; ++a) { n[a] = static_cast<int>(std::ceil((hi[a] - lo[a]) / step)) + 3; lo[a] -= step; }
    const size_t samples = size_t(n[0]) * n[1] * n[2];
    if (samples > kSdfMaxSamples) { error = "sdf generation budget exceeded; reduce the resolution"; return false; }

    // Samples keep away from zero: a vertex that falls onto a lattice point would collapse triangles and open the surface.
    const float nearest = step * .01f;
    // A block far from the surface takes the value of its centre.
    constexpr int block = 6;
    const std::array<int, 3> blocks{ (n[0] + block - 1) / block, (n[1] + block - 1) / block, (n[2] + block - 1) / block };
    std::vector<float> field(samples); // inside positive, as the mesher wants it
    std::atomic<bool> stop{ false };
    parallelFor(blocks[0] * blocks[1] * blocks[2], [&](int b) {
        if (stop.load(std::memory_order_relaxed)) return;
        if (cancelled && cancelled()) { stop = true; return; }
        const int first[3] = { b % blocks[0] * block, b / blocks[0] % blocks[1] * block, b / blocks[0] / blocks[1] * block };
        int last[3];
        Vec center, half;
        for (int a = 0; a < 3; ++a) {
            last[a] = std::min(n[a], first[a] + block);
            half[a] = (last[a] - 1 - first[a]) * step * .5f;
            center[a] = lo[a] + first[a] * step + half[a];
        }
        const float middle = evaluate(parts, center);
        const bool far = std::abs(middle) > length(half) * 2.f + step * 2.f;
        for (int z = first[2]; z < last[2]; ++z)
            for (int y = first[1]; y < last[1]; ++y)
                for (int x = first[0]; x < last[0]; ++x) {
                    float d = far ? middle : evaluate(parts, { lo[0] + x * step, lo[1] + y * step, lo[2] + z * step });
                    // The border stays outside, so that the surface closes.
                    if (x == 0 || y == 0 || z == 0 || x == n[0] - 1 || y == n[1] - 1 || z == n[2] - 1) d = std::max(d, nearest);
                    field[size_t((z * n[1] + y) * n[0] + x)] = std::abs(d) >= nearest ? -d : d > 0.f ? -nearest : nearest;
                }
    });
    if (stop) { error = "cancelled"; return false; }
    removeAmbiguities(field, n, nearest);
    if (cancelled && cancelled()) { error = "cancelled"; return false; }

    // The table's order faces outward; the normals are filled afterwards, on all cores.
    const auto unused = [](const Vec&) { return Vec{}; };
    Graphics::MeshData mesh;
    if (!marchIsoSurface(n, lo, step, field, 0.f, extent, unused, kSdfMaxTriangles * 3,
            "sdf triangle budget exceeded; reduce the resolution", cancelled, mesh, error, false))
        return false;
    const float h = step * .25f;
    constexpr int chunk = 512;
    const int count = static_cast<int>(mesh.vertices.size());
    parallelFor((count + chunk - 1) / chunk, [&](int c) {
        if (stop.load(std::memory_order_relaxed)) return;
        if (cancelled && cancelled()) { stop = true; return; }
        for (int v = c * chunk; v < std::min(count, (c + 1) * chunk); ++v) {
            auto& vertex = mesh.vertices[v];
            const Vec p{ vertex.pos[0], vertex.pos[1], vertex.pos[2] };
            Vec g;
            for (int a = 0; a < 3; ++a) {
                Vec plus = p, minus = p;
                plus[a] += h; minus[a] -= h;
                g[a] = evaluate(parts, plus) - evaluate(parts, minus);
            }
            const Vec normal = length(g) > 1e-12f ? normalized(g) : Vec{ 0.f, 1.f, 0.f };
            for (int a = 0; a < 3; ++a) vertex.nrm[a] = normal[a];
        }
    });
    if (stop) { error = "cancelled"; return false; }
    output = std::move(mesh);
    error.clear();
    return true;
}

} // namespace Phantom::Volume
