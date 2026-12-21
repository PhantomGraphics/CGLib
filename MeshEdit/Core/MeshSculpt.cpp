#include "MeshSculpt.h"
#include "TriangleBvh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace Phantom::MeshEdit {
namespace {

using Math::Vector3df;
using Math::Vector3dd;
using Cell = std::array<int, 3>;

bool finite(const Vector3df& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

Vector3df unit(const Vector3dd& v)
{
    const double length = glm::length(v);
    return length > 0.0 && std::isfinite(length) ? Vector3df(v / length) : Vector3df(0.f);
}

Vector3df position(const EditableVertex& v)
{
    return {v.pos[0], v.pos[1], v.pos[2]};
}

uint32_t vertexIndex(const EditableMesh& mesh, uint32_t id)
{
    return static_cast<uint32_t>(mesh.findVertex(id) - mesh.vertices.data());
}

template<class T>
void sortUnique(std::vector<T>& list)
{
    std::sort(list.begin(), list.end());
    list.erase(std::unique(list.begin(), list.end()), list.end());
}

struct SurfaceFace {
    uint32_t id;
    uint32_t count;
    std::array<uint32_t, 4> vertices{};
    uint32_t firstTriangle;
};

std::vector<SurfaceFace> indexFaces(const EditableMesh& mesh)
{
    std::vector<SurfaceFace> faces;
    faces.reserve(mesh.faces.size());
    uint32_t triangle = 0;
    for (const auto& face : mesh.faces) {
        SurfaceFace indexed{face.id, static_cast<uint32_t>(face.loop.size()), {}, triangle};
        for (uint32_t i = 0; i < indexed.count; ++i)
            indexed.vertices[i] = vertexIndex(mesh, face.loop[i].vertex);
        triangle += indexed.count - 2;
        faces.push_back(indexed);
    }
    return faces;
}

Vector3dd areaNormal(const SurfaceFace& face, std::span<const Vector3df> positions)
{
    const Vector3dd a(positions[face.vertices[0]]);
    const Vector3dd c = Vector3dd(positions[face.vertices[2]]) - a;
    auto normal = glm::cross(Vector3dd(positions[face.vertices[1]]) - a, c);
    if (face.count == 4)
        normal += glm::cross(c, Vector3dd(positions[face.vertices[3]]) - a);
    return normal;
}

} // namespace

struct SculptSurface::State {
    std::vector<Vector3df> positions, normals, grabStart;
    std::vector<uint32_t> grabbed;
    bool grabbing = false;

    std::vector<SurfaceFace> faces;
    std::vector<std::vector<uint32_t>> incident, neighbors;
    std::vector<Vector3dd> faceNormals;
    std::vector<detail::WorldTriangle> triangles;
    detail::TriBvh bvh;

    std::map<Cell, std::vector<uint32_t>> grid;
    std::vector<size_t> gridSlots;
    Vector3dd gridOrigin{0.0};
    double cellSize = 1.0;

    Cell cell(const Vector3dd& point) const
    {
        Cell result;
        for (int axis = 0; axis < 3; ++axis) {
            const double coordinate = std::floor((point[axis] - gridOrigin[axis]) / cellSize);
            result[axis] = static_cast<int>(std::clamp(coordinate, -1.0e9, 1.0e9));
        }
        return result;
    }

    void moveInGrid(uint32_t index, const Vector3df& from, const Vector3df& to)
    {
        const Cell oldCell = cell(Vector3dd(from));
        const Cell newCell = cell(Vector3dd(to));
        if (oldCell == newCell) return;
        auto bucket = grid.find(oldCell);
        auto& items = bucket->second;
        items[gridSlots[index]] = items.back();
        gridSlots[items.back()] = gridSlots[index];
        items.pop_back();
        if (items.empty()) grid.erase(bucket);
        auto& destination = grid[newCell];
        gridSlots[index] = destination.size();
        destination.push_back(index);
    }

    template<class Visitor>
    void within(const Vector3dd& center, double radius, Visitor visit) const
    {
        const auto& points = grabbing ? grabStart : positions;
        const auto test = [&](uint32_t index) {
            const Vector3dd delta = Vector3dd(points[index]) - center;
            const double distance = glm::dot(delta, delta);
            if (distance < radius * radius) visit(index, std::sqrt(distance) / radius);
        };
        const auto lo = cell(center - radius);
        const auto hi = cell(center + radius);
        double cells = 1.0;
        for (int axis = 0; axis < 3; ++axis)
            cells *= double(hi[axis]) - lo[axis] + 1.0;
        if (cells > grid.size()) {
            for (uint32_t i = 0; i < points.size(); ++i) test(i);
            return;
        }
        for (int x = lo[0]; x <= hi[0]; ++x)
            for (int y = lo[1]; y <= hi[1]; ++y)
                for (int z = lo[2]; z <= hi[2]; ++z)
                    if (const auto it = grid.find({x, y, z}); it != grid.end())
                        for (uint32_t index : it->second) test(index);
    }

    void updateFace(uint32_t index)
    {
        const auto& face = faces[index];
        faceNormals[index] = areaNormal(face, positions);
        for (uint32_t i = 1; i + 1 < face.count; ++i)
            triangles[face.firstTriangle + i - 1] = {
                positions[face.vertices[0]], positions[face.vertices[i]], positions[face.vertices[i + 1]], face.id};
    }

    void updateNormal(uint32_t vertex)
    {
        Vector3dd normal(0.0);
        for (uint32_t face : incident[vertex]) normal += faceNormals[face];
        normals[vertex] = unit(normal);
    }

    void refresh(std::span<const uint32_t> changed)
    {
        std::vector<uint32_t> dirtyFaces, dirtyVertices, dirtyTriangles;
        for (uint32_t vertex : changed)
            dirtyFaces.insert(dirtyFaces.end(), incident[vertex].begin(), incident[vertex].end());
        sortUnique(dirtyFaces);
        for (uint32_t index : dirtyFaces) {
            const auto& face = faces[index];
            updateFace(index);
            dirtyVertices.insert(dirtyVertices.end(), face.vertices.begin(), face.vertices.begin() + face.count);
            for (uint32_t i = 0; i < face.count - 2; ++i)
                dirtyTriangles.push_back(face.firstTriangle + i);
        }
        sortUnique(dirtyVertices);
        for (uint32_t vertex : dirtyVertices) updateNormal(vertex);
        bvh.refit(dirtyTriangles);
    }
};

SculptSurface::SculptSurface(const EditableMesh& mesh) : state(std::make_unique<State>())
{
    auto& s = *state;
    s.faces = indexFaces(mesh);
    s.positions.reserve(mesh.vertices.size());
    for (const auto& vertex : mesh.vertices) s.positions.push_back(position(vertex));
    s.normals.resize(s.positions.size());
    s.incident.resize(s.positions.size());
    s.neighbors.resize(s.positions.size());
    s.faceNormals.resize(s.faces.size());
    if (!s.faces.empty()) {
        const auto& last = s.faces.back();
        s.triangles.resize(last.firstTriangle + last.count - 2);
    }
    for (uint32_t i = 0; i < s.faces.size(); ++i) {
        const auto& face = s.faces[i];
        s.updateFace(i);
        for (uint32_t j = 0; j < face.count; ++j) {
            const auto vertex = face.vertices[j];
            s.incident[vertex].push_back(i);
            s.neighbors[vertex].push_back(face.vertices[(j + 1) % face.count]);
            s.neighbors[vertex].push_back(face.vertices[(j + face.count - 1) % face.count]);
        }
    }
    if (!s.positions.empty()) {
        auto lo = Vector3dd(s.positions.front());
        auto hi = lo;
        for (const auto& p : s.positions) {
            lo = glm::min(lo, Vector3dd(p));
            hi = glm::max(hi, Vector3dd(p));
        }
        s.gridOrigin = lo;
        const auto extent = hi - lo;
        const double longest = std::max({extent.x, extent.y, extent.z});
        if (longest > 0.0) s.cellSize = longest / std::cbrt(double(s.positions.size()));
    }
    s.gridSlots.resize(s.positions.size());
    for (uint32_t i = 0; i < s.positions.size(); ++i) {
        sortUnique(s.neighbors[i]);
        s.updateNormal(i);
        auto& bucket = s.grid[s.cell(Vector3dd(s.positions[i]))];
        s.gridSlots[i] = bucket.size();
        bucket.push_back(i);
    }
    s.bvh.build(s.triangles, true);
}

SculptSurface::~SculptSurface() = default;
std::span<const Vector3df> SculptSurface::positions() const { return state->positions; }
std::span<const Vector3df> SculptSurface::normals() const { return state->normals; }

std::optional<SculptHit> SculptSurface::raycast(const Vector3df& origin, const Vector3df& direction) const
{
    const auto ray = unit(Vector3dd(direction));
    if (!finite(origin) || ray == Vector3df(0.f)) return {};
    float distance;
    uint32_t face, triangle;
    if (!state->bvh.closest(origin, ray, 0.f, std::numeric_limits<float>::max(), distance, face, false, &triangle))
        return {};
    const auto& t = state->triangles[triangle];
    return SculptHit{face, distance, origin + ray * distance,
                     unit(glm::cross(Vector3dd(t.b) - Vector3dd(t.a), Vector3dd(t.c) - Vector3dd(t.a)))};
}

void SculptSurface::beginGrab()
{
    endGrab();
    state->grabStart = state->positions;
    state->grabbing = true;
}

void SculptSurface::endGrab()
{
    auto& s = *state;
    for (uint32_t index : s.grabbed) s.moveInGrid(index, s.grabStart[index], s.positions[index]);
    s.grabbed.clear();
    s.grabStart.clear();
    s.grabbing = false;
}

bool SculptSurface::dab(const SculptDab& dab, std::span<const float> mask, std::vector<uint32_t>& changed)
{
    changed.clear();
    auto& s = *state;
    if (!finite(dab.center) || !finite(dab.displacement) || !std::isfinite(dab.radius) || dab.radius <= 0.f ||
        !std::isfinite(dab.strength) || (!mask.empty() && mask.size() != s.positions.size()) ||
        dab.falloff < Falloff::Smooth || dab.falloff > Falloff::Constant ||
        dab.brush < SculptBrush::Grab || dab.brush > SculptBrush::Smooth ||
        (dab.brush == SculptBrush::Grab) != s.grabbing ||
        (dab.brush == SculptBrush::Smooth && (dab.strength < 0.f || dab.strength > 1.f)))
        return false;
    if (!std::all_of(mask.begin(), mask.end(), [](float v) { return v >= 0.f && v <= 1.f; }))
        return false;

    const Vector3dd center(dab.center);
    Vector3dd planeNormal(0.0), reflectedCenter = center;
    if (dab.mirrorPlane) {
        const auto& [normal, offset] = *dab.mirrorPlane;
        if (!finite(normal) || !std::isfinite(offset) ||
            std::abs(glm::length(Vector3dd(normal)) - 1.0) > 1e-5) return false;
        planeNormal = glm::normalize(Vector3dd(normal));
        reflectedCenter -= 2.0 * (glm::dot(center, planeNormal) - offset) * planeNormal;
    }
    const auto reflect = [&](const Vector3dd& direction) {
        return direction - 2.0 * glm::dot(direction, planeNormal) * planeNormal;
    };

    std::map<uint32_t, std::array<double, 2>> weights;
    const auto collect = [&](const Vector3dd& location, size_t side) {
        s.within(location, dab.radius, [&](uint32_t index, double distance) {
            const float protection = mask.empty() ? 0.f : mask[index];
            const double weight = falloffWeight(dab.falloff, distance) * (1.0 - protection);
            if (weight > 0.0) weights[index][side] = weight;
        });
    };
    collect(center, 0);
    if (dab.mirrorPlane) collect(reflectedCenter, 1);
    for (uint32_t index : s.grabbed) weights.try_emplace(index);

    Vector3dd direction(dab.displacement);
    if (dab.brush == SculptBrush::Draw) {
        Vector3dd sums[2]{Vector3dd(0.0), Vector3dd(0.0)};
        for (const auto& [index, weight] : weights)
            for (size_t side = 0; side < 2; ++side)
                sums[side] += weight[side] * Vector3dd(s.normals[index]);
        direction = Vector3dd(unit(sums[0] + reflect(sums[1])));
    }
    const Vector3dd reflectedDirection = reflect(direction);
    std::vector<std::pair<uint32_t, Vector3df>> updates;
    std::vector<uint32_t> grabbed;
    for (const auto& [index, weight] : weights) {
        const auto& base = s.grabbing ? s.grabStart[index] : s.positions[index];
        const double influence = std::max(weight[0], weight[1]);
        Vector3dd delta(0.0);
        if (dab.brush == SculptBrush::Smooth) {
            const auto& neighbors = s.neighbors[index];
            if (neighbors.empty()) continue;
            for (uint32_t neighbor : neighbors) delta += Vector3dd(s.positions[neighbor]) - Vector3dd(base);
            delta *= influence / double(neighbors.size());
        } else if (influence > 0.0) {
            // Overlapping dabs blend directions and apply at most one dab's strength.
            delta = (direction * weight[0] + reflectedDirection * weight[1]) *
                    (influence / (weight[0] + weight[1]));
        }
        const Vector3df result(Vector3dd(base) + delta * double(dab.strength));
        if (!finite(result)) return false;
        if (s.grabbing && result != base) grabbed.push_back(index);
        if (result != s.positions[index]) updates.emplace_back(index, result);
    }

    for (const auto& [index, result] : updates) {
        if (!s.grabbing) s.moveInGrid(index, s.positions[index], result);
        s.positions[index] = result;
        changed.push_back(index);
    }
    s.grabbed = std::move(grabbed);
    s.refresh(changed);
    return true;
}

bool withPositions(const EditableMesh& source, std::span<const Vector3df> positions,
                   EditableMesh& out, std::string* error)
{
    if (positions.size() != source.vertices.size()) {
        if (error) *error = "Position count does not match the source mesh";
        return false;
    }
    EditableMesh result = source;
    std::vector<bool> moved(positions.size());
    for (size_t i = 0; i < positions.size(); ++i) {
        moved[i] = position(source.vertices[i]) != positions[i];
        for (int k = 0; k < 3; ++k) result.vertices[i].pos[k] = positions[i][k];
    }
    if (!result.validateGeometry(error)) return false;

    // Group equal stored normals at each vertex so a UV split can stay smooth while
    // distinct normals across a hard edge remain distinct. Flat corners stay derived.
    using NormalKey = std::array<float, 3>;
    std::vector<bool> dirty(positions.size());
    const auto faces = indexFaces(source);
    for (const auto& face : faces) {
        const auto end = face.vertices.begin() + face.count;
        if (std::any_of(face.vertices.begin(), end, [&](uint32_t i) { return moved[i]; }))
            for (auto i = face.vertices.begin(); i != end; ++i) dirty[*i] = true;
    }
    using NormalGroup = std::pair<Vector3dd, std::vector<EditableCorner*>>;
    std::map<std::pair<uint32_t, NormalKey>, NormalGroup> groups;
    for (size_t f = 0; f < faces.size(); ++f) {
        const auto& face = faces[f];
        const auto normal = areaNormal(face, positions);
        for (uint32_t i = 0; i < face.count; ++i) {
            auto& corner = result.faces[f].loop[i];
            if (!corner.hasNormal || !dirty[face.vertices[i]]) continue;
            const NormalKey key{corner.normal[0], corner.normal[1], corner.normal[2]};
            auto& group = groups.try_emplace({face.vertices[i], key}, Vector3dd(0.0),
                                             std::vector<EditableCorner*>{}).first->second;
            group.first += normal;
            group.second.push_back(&corner);
        }
    }
    for (const auto& [key, group] : groups) {
        const auto normal = unit(group.first);
        if (normal == Vector3df(0.f)) continue;
        for (auto* corner : group.second)
            for (int k = 0; k < 3; ++k) corner->normal[k] = normal[k];
    }

    result.revision = nextEditableRevision();
    out = std::move(result);
    return true;
}

}
