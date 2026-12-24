#include "surface_remesh.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <utility>

namespace hs::content
{
namespace
{
// Curvature-adaptive isotropic remeshing: Botsch and Kobbelt 2004, with the sizing field of Dunyach et al. 2013.
// The source is the densest wanted level, so edges are only merged, flipped and relaxed, never split.
constexpr int kPasses = 8;
// The sharpest edge at a vertex overstates its curvature. Every merge is still held to the surface error itself.
constexpr double kCurvatureSlack = 7.0;
constexpr double kSizeGrowth = 0.35;          // Edge length gained per metre away from detail.
constexpr double kShortEdge = 0.8, kLongEdge = 4.0 / 3.0; // Of the wanted length.
constexpr double kSteepestTurn = 0.7;         // Cosine a triangle may turn in one merge.
constexpr double kSameTexture = 1e-4;
constexpr double kPoorShape = 0.35;           // An equilateral triangle has shape 1.
constexpr double kFlatPairCosine = 0.97;      // Only nearly coplanar pairs may swap their diagonal.
constexpr double kSteadyFacing = 0.94;        // Cosine a triangle may turn while its vertices are relaxed.
constexpr double kRelaxation = 0.7;

struct Vec3 { double x{}, y{}, z{}; };
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x+b.x, a.y+b.y, a.z+b.z}; }
Vec3 operator-(Vec3 a, Vec3 b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }
Vec3 operator*(Vec3 a, double s) { return {a.x*s, a.y*s, a.z*s}; }
double Dot(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
Vec3 Cross(Vec3 a, Vec3 b) { return {a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x}; }
double Length(Vec3 a) { return std::sqrt(Dot(a, a)); }
Vec3 Unit(Vec3 a) { return a * (1.0 / std::max(Length(a), 1e-30)); }
Vec3 Load(std::span<const float> v) { return {v[0], v[1], v[2]}; }
void Store(Vec3 v, std::span<float> out)
{
    out[0] = static_cast<float>(v.x);
    out[1] = static_cast<float>(v.y);
    out[2] = static_cast<float>(v.z);
}

using Corners = std::array<Vec3, 3>;
Vec3 FaceNormal(const Corners &p) { return Cross(p[1] - p[0], p[2] - p[0]); }
double Shape(const Corners &p)
{
    const auto a = p[1] - p[0], b = p[2] - p[1], c = p[0] - p[2];
    return 2.0 * std::sqrt(3.0) * Length(FaceNormal(p)) / std::max(Dot(a, a) + Dot(b, b) + Dot(c, c), 1e-30);
}

// Barycentric weights of the point of the triangle closest to `p`.
std::array<double, 3> ClosestWeights(Vec3 p, const Corners &t)
{
    const auto ab = t[1] - t[0], ac = t[2] - t[0], ap = p - t[0];
    const double d1 = Dot(ab, ap), d2 = Dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return {1, 0, 0};
    const auto bp = p - t[1];
    const double d3 = Dot(ab, bp), d4 = Dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return {0, 1, 0};
    const double vc = d1*d4 - d3*d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) { const double v = d1 / (d1 - d3); return {1 - v, v, 0}; }
    const auto cp = p - t[2];
    const double d5 = Dot(ab, cp), d6 = Dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return {0, 0, 1};
    const double vb = d5*d2 - d1*d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) { const double w = d2 / (d2 - d6); return {1 - w, 0, w}; }
    const double va = d3*d6 - d5*d4;
    if (va <= 0 && d4 >= d3 && d5 >= d6)
    {
        const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return {0, 1 - w, w};
    }
    const double scale = 1.0 / (va + vb + vc);
    return {va * scale, vb * scale, vc * scale};
}
Vec3 Blend(const Corners &t, const std::array<double, 3> &w) { return t[0]*w[0] + t[1]*w[1] + t[2]*w[2]; }

struct Triangle
{
    std::array<std::uint32_t, 3> points{};  // Shared by every triangle that touches the position.
    std::array<std::uint32_t, 3> corners{}; // Shared only while normal, texture and material continue.
    bool alive = true;

    int Find(std::uint32_t point) const
    {
        for (int k = 0; k < 3; ++k) if (points[k] == point) return k;
        return -1;
    }
};
enum class Mobility { Free, AlongLine, Fixed };
struct Point
{
    Vec3 position{};
    double size{}; // Wanted edge length.
    Mobility mobility = Mobility::Free;
    std::uint32_t source{};
    std::vector<std::uint32_t> triangles;
};
using Edge = std::pair<std::uint32_t, std::uint32_t>;
Edge MakeEdge(std::uint32_t a, std::uint32_t b) { return std::minmax(a, b); }

struct Mesh
{
    std::vector<Point> points;
    std::vector<SkinnedVertex> corners;
    std::vector<Triangle> triangles;
    std::set<Edge> lines;

    Corners Positions(const Triangle &t) const
    {
        return {points[t.points[0]].position, points[t.points[1]].position, points[t.points[2]].position};
    }
    std::vector<std::uint32_t> Around(Edge edge) const
    {
        std::vector<std::uint32_t> result;
        for (const auto t : points[edge.first].triangles)
            if (triangles[t].Find(edge.second) >= 0) result.push_back(t);
        return result;
    }
    std::set<std::uint32_t> Neighbours(std::uint32_t point) const
    {
        std::set<std::uint32_t> result;
        for (const auto t : points[point].triangles)
            for (const auto other : triangles[t].points) if (other != point) result.insert(other);
        return result;
    }
    std::set<Edge> Edges() const
    {
        std::set<Edge> result;
        for (const auto &t : triangles)
            if (t.alive) for (int k = 0; k < 3; ++k) result.insert(MakeEdge(t.points[k], t.points[(k + 1) % 3]));
        return result;
    }
    double EdgeLength(Edge e) const { return Length(points[e.first].position - points[e.second].position); }
    double WantedLength(Edge e) const { return std::min(points[e.first].size, points[e.second].size); }
};

bool Continues(const SkinnedVertex &a, const SkinnedVertex &b, double crease_cosine)
{
    return a.material_index == b.material_index && a.tangent[3] == b.tangent[3] &&
           std::hypot(a.uv[0] - b.uv[0], a.uv[1] - b.uv[1]) < kSameTexture && Dot(Load(a.normal), Load(b.normal)) > crease_cosine;
}

Mesh Weld(std::span<const SkinnedVertex> vertices, std::span<const std::uint32_t> indices, double crease_cosine)
{
    Mesh mesh;
    std::map<std::array<float, 3>, std::uint32_t> point_ids;
    std::vector<std::vector<std::uint32_t>> corners_at;
    for (std::size_t i = 0; i < indices.size(); i += 3)
    {
        Triangle triangle;
        for (int k = 0; k < 3; ++k)
        {
            const auto &v = vertices[indices[i + k]];
            const auto [point, new_point] = point_ids.try_emplace(v.position, static_cast<std::uint32_t>(mesh.points.size()));
            if (new_point)
            {
                mesh.points.push_back({.position = Load(v.position)});
                corners_at.emplace_back();
            }
            auto &corners = corners_at[point->second];
            auto corner = std::ranges::find_if(corners, [&](std::uint32_t id) { return Continues(mesh.corners[id], v, crease_cosine); });
            if (corner == corners.end())
            {
                corner = corners.insert(corner, static_cast<std::uint32_t>(mesh.corners.size()));
                mesh.corners.push_back(v);
            }
            triangle.points[k] = point->second;
            triangle.corners[k] = *corner;
        }
        const auto id = static_cast<std::uint32_t>(mesh.triangles.size());
        for (const auto point : triangle.points)
        {
            mesh.points[point].triangles.push_back(id);
            mesh.points[point].source = id;
        }
        mesh.triangles.push_back(triangle);
    }
    return mesh;
}

void FindLines(Mesh &mesh)
{
    std::vector<int> line_ends(mesh.points.size());
    for (const auto edge : mesh.Edges())
    {
        const auto around = mesh.Around(edge);
        bool line = around.size() != 2;
        if (!line)
        {
            const auto &a = mesh.triangles[around[0]], &b = mesh.triangles[around[1]];
            for (const auto point : {edge.first, edge.second})
                line |= a.corners[a.Find(point)] != b.corners[b.Find(point)];
        }
        if (!line) continue;
        mesh.lines.insert(edge);
        ++line_ends[edge.first];
        ++line_ends[edge.second];
        if (around.size() > 2)
            for (const auto point : {edge.first, edge.second}) mesh.points[point].mobility = Mobility::Fixed;
    }
    for (std::size_t i = 0; i < mesh.points.size(); ++i)
    {
        auto &point = mesh.points[i];
        if (line_ends[i] == 0 || point.mobility == Mobility::Fixed) continue;
        point.mobility = line_ends[i] == 2 ? Mobility::AlongLine : Mobility::Fixed;
    }
}

void FindSizes(Mesh &mesh, const RemeshLimits &limits)
{
    const auto edges = mesh.Edges();
    std::vector<double> lengths;
    for (const auto edge : edges) lengths.push_back(mesh.EdgeLength(edge));
    std::ranges::nth_element(lengths, lengths.begin() + static_cast<std::ptrdiff_t>(lengths.size() / 2));
    const double largest = limits.largest_edge * lengths[lengths.size() / 2];
    std::vector<double> curvature(mesh.points.size());
    for (const auto &t : mesh.triangles)
        for (int k = 0; k < 3; ++k)
        {
            const int next = (k + 1) % 3;
            const auto turn = Load(mesh.corners[t.corners[k]].normal) - Load(mesh.corners[t.corners[next]].normal);
            const double bend = Length(turn) / std::max(mesh.EdgeLength({t.points[k], t.points[next]}), 1e-9);
            for (const auto point : {t.points[k], t.points[next]}) curvature[point] = std::max(curvature[point], bend);
        }
    for (std::size_t i = 0; i < mesh.points.size(); ++i)
    {
        const double chord = kCurvatureSlack * 6.0 * limits.surface_error / std::max(curvature[i], 1e-9) - 3.0 * limits.surface_error * limits.surface_error;
        mesh.points[i].size = std::min(largest, std::sqrt(std::max(chord, limits.surface_error * limits.surface_error)));
    }
    for (bool changed = true; changed;)
    {
        changed = false;
        for (const auto edge : edges)
        {
            const double reach = kSizeGrowth * mesh.EdgeLength(edge);
            for (const auto &[near, far] : {edge, Edge{edge.second, edge.first}})
                if (mesh.points[far].size > mesh.points[near].size + reach + 1e-9)
                {
                    mesh.points[far].size = mesh.points[near].size + reach;
                    changed = true;
                }
        }
    }
}

class Remesher
{
public:
    Remesher(Mesh mesh, const RemeshLimits &limits) : source_(std::move(mesh)), mesh_(source_), limits_(limits) {}

    Mesh Run()
    {
        for (int pass = 0; pass < kPasses; ++pass)
        {
            MergeShortEdges();
            FlipDiagonals();
            Relax();
        }
        return std::move(mesh_);
    }

private:
    void MergeShortEdges()
    {
        std::vector<std::pair<double, Edge>> candidates;
        for (const auto edge : mesh_.Edges())
            if (const double ratio = mesh_.EdgeLength(edge) / mesh_.WantedLength(edge); ratio < kShortEdge)
                candidates.emplace_back(ratio, edge);
        std::ranges::sort(candidates);
        for (const auto &[ratio, edge] : candidates)
        {
            if (mesh_.points[edge.first].triangles.empty() || mesh_.points[edge.second].triangles.empty() ||
                mesh_.Around(edge).empty() || mesh_.EdgeLength(edge) >= kShortEdge * mesh_.WantedLength(edge)) continue;
            // Keep the vertex that is tied to a line, else the one with more detail around it.
            const auto &a = mesh_.points[edge.first], &b = mesh_.points[edge.second];
            const bool keep_second = std::pair{b.mobility, -b.size} > std::pair{a.mobility, -a.size};
            const auto kept = keep_second ? edge.second : edge.first, removed = keep_second ? edge.first : edge.second;
            if (!Merge(removed, kept) && a.mobility == b.mobility) Merge(kept, removed);
        }
    }

    bool Merge(std::uint32_t removed, std::uint32_t kept)
    {
        auto &gone = mesh_.points[removed];
        const auto &target = mesh_.points[kept];
        const auto edge = MakeEdge(removed, kept);
        if (gone.mobility == Mobility::Fixed || (gone.mobility == Mobility::AlongLine && !mesh_.lines.contains(edge))) return false;
        const auto closing = mesh_.Around(edge);
        const auto ring = mesh_.Neighbours(removed), other_ring = mesh_.Neighbours(kept);
        std::vector<std::uint32_t> shared;
        std::ranges::set_intersection(ring, other_ring, std::back_inserter(shared));
        if (closing.size() > 2 || shared.size() != closing.size()) return false;

        std::map<std::uint32_t, std::uint32_t> corner_after;
        for (const auto id : closing)
        {
            const auto &t = mesh_.triangles[id];
            const auto [entry, added] = corner_after.try_emplace(t.corners[t.Find(removed)], t.corners[t.Find(kept)]);
            if (!added && entry->second != t.corners[t.Find(kept)]) return false;
        }
        double distance = INFINITY;
        for (const auto id : gone.triangles)
        {
            const auto &t = mesh_.triangles[id];
            if (t.Find(kept) >= 0) continue;
            const int k = t.Find(removed);
            if (!corner_after.contains(t.corners[k])) return false;
            const auto before = mesh_.Positions(t);
            auto after = before;
            after[k] = target.position;
            const auto normal = FaceNormal(after);
            if (Dot(Unit(normal), Unit(FaceNormal(before))) < kSteepestTurn || Shape(after) < std::min(kPoorShape, Shape(before))) return false;
            for (const int side : {(k + 1) % 3, (k + 2) % 3})
            {
                const double limit = kLongEdge * std::min(target.size, mesh_.points[t.points[side]].size);
                if (Length(after[side] - target.position) > std::max(limit, Length(after[side] - gone.position))) return false;
            }
            distance = std::min(distance, Length(Blend(after, ClosestWeights(gone.position, after)) - gone.position));
        }
        if (distance > limits_.surface_error) return false;
        if (gone.mobility == Mobility::AlongLine && !LineStays(removed, kept, corner_after)) return false;

        for (const auto id : closing)
        {
            mesh_.triangles[id].alive = false;
            for (const auto point : mesh_.triangles[id].points)
                if (point != removed) std::erase(mesh_.points[point].triangles, id);
        }
        for (const auto id : gone.triangles)
        {
            auto &t = mesh_.triangles[id];
            if (!t.alive) continue;
            const int k = t.Find(removed);
            t.points[k] = kept;
            t.corners[k] = corner_after.at(t.corners[k]);
            mesh_.points[kept].triangles.push_back(id);
        }
        for (const auto other : ring)
            if (mesh_.lines.erase(MakeEdge(removed, other)) && other != kept) mesh_.lines.insert(MakeEdge(kept, other));
        gone.triangles.clear();
        return true;
    }

    // The removed vertex must lie on the longer line that replaces it, in space, texture and shading.
    bool LineStays(std::uint32_t removed, std::uint32_t kept, const std::map<std::uint32_t, std::uint32_t> &corner_after) const
    {
        const auto position = mesh_.points[removed].position, start = mesh_.points[kept].position;
        for (const auto id : mesh_.points[removed].triangles)
        {
            const auto &t = mesh_.triangles[id];
            for (const auto next : t.points)
            {
                if (next == removed || next == kept || !mesh_.lines.contains(MakeEdge(removed, next))) continue;
                const auto line = mesh_.points[next].position - start;
                const double along = std::clamp(Dot(position - start, line) / std::max(Dot(line, line), 1e-30), 0.0, 1.0);
                if (Length(start + line * along - position) > limits_.line_error) return false;
                const auto corner = t.corners[t.Find(removed)];
                const auto &old = mesh_.corners[corner], &a = mesh_.corners[corner_after.at(corner)], &b = mesh_.corners[t.corners[t.Find(next)]];
                const double u = std::lerp(a.uv[0], b.uv[0], along) - old.uv[0], v = std::lerp(a.uv[1], b.uv[1], along) - old.uv[1];
                if (std::hypot(u, v) * limits_.metres_per_texture_unit > limits_.line_error) return false;
                const auto normal = Unit(Load(a.normal) * (1.0 - along) + Load(b.normal) * along);
                if (Dot(normal, Load(old.normal)) < limits_.crease_cosine) return false;
            }
        }
        return true;
    }

    void FlipDiagonals()
    {
        for (const auto edge : mesh_.Edges())
        {
            if (mesh_.lines.contains(edge)) continue;
            const auto around = mesh_.Around(edge);
            if (around.size() != 2) continue;
            auto &first = mesh_.triangles[around[0]], &second = mesh_.triangles[around[1]];
            const int k = OppositeCorner(first, edge), m = OppositeCorner(second, edge);
            const auto from = first.points[k], to = second.points[m];
            if (from == to || !mesh_.Around(MakeEdge(from, to)).empty()) continue;
            Triangle left = first, right = second;
            left.points[(k + 2) % 3] = to;
            left.corners[(k + 2) % 3] = second.corners[m];
            right.points[(m + 2) % 3] = from;
            right.corners[(m + 2) % 3] = first.corners[k];
            const auto a = mesh_.Positions(first), b = mesh_.Positions(second), c = mesh_.Positions(left), d = mesh_.Positions(right);
            const auto facing = Unit(FaceNormal(a) + FaceNormal(b));
            if (Dot(Unit(FaceNormal(a)), Unit(FaceNormal(b))) < kFlatPairCosine || Dot(Unit(FaceNormal(c)), facing) < kFlatPairCosine ||
                Dot(Unit(FaceNormal(d)), facing) < kFlatPairCosine || std::min(Shape(c), Shape(d)) < std::min(Shape(a), Shape(b)) + 0.02) continue;
            std::erase(mesh_.points[first.points[(k + 2) % 3]].triangles, around[0]);
            std::erase(mesh_.points[second.points[(m + 2) % 3]].triangles, around[1]);
            mesh_.points[to].triangles.push_back(around[0]);
            mesh_.points[from].triangles.push_back(around[1]);
            first = left;
            second = right;
        }
    }
    static int OppositeCorner(const Triangle &t, Edge edge)
    {
        for (int k = 0; k < 3; ++k) if (t.points[k] != edge.first && t.points[k] != edge.second) return k;
        return 0;
    }

    void Relax()
    {
        for (std::uint32_t id = 0; id < mesh_.points.size(); ++id)
        {
            auto &point = mesh_.points[id];
            if (point.mobility != Mobility::Free || point.triangles.empty()) continue;
            Vec3 centre{}, normal{};
            double total{};
            for (const auto t : point.triangles)
            {
                const auto &triangle = mesh_.triangles[t];
                const auto p = mesh_.Positions(triangle);
                const auto area = FaceNormal(p);
                double size{};
                for (const auto corner : triangle.points) size += mesh_.points[corner].size / 3.0;
                const double weight = Length(area) / (size * size); // Triangles of the wanted size pull equally.
                centre = centre + (p[0] + p[1] + p[2]) * (weight / 3.0);
                normal = normal + area;
                total += weight;
            }
            if (total <= 0) continue;
            normal = Unit(normal);
            const auto step = centre * (1.0 / total) - point.position;
            const auto place = Project(point.position + (step - normal * Dot(step, normal)) * kRelaxation, point.source);
            if (!Fits(id, place.position)) continue;
            point.position = place.position;
            point.source = place.triangle;
            point.size = place.size;
            const auto &t = mesh_.triangles[point.triangles.front()];
            mesh_.corners[t.corners[t.Find(id)]] = place.vertex;
        }
    }
    bool Fits(std::uint32_t id, Vec3 position) const
    {
        for (const auto t : mesh_.points[id].triangles)
        {
            const auto before = mesh_.Positions(mesh_.triangles[t]);
            auto after = before;
            after[mesh_.triangles[t].Find(id)] = position;
            if (Dot(Unit(FaceNormal(before)), Unit(FaceNormal(after))) < kSteadyFacing ||
                Shape(after) < std::min(kPoorShape, Shape(before))) return false;
        }
        return true;
    }

    struct Place
    {
        Vec3 position{};
        std::uint32_t triangle{};
        double size{};
        SkinnedVertex vertex{};
    };
    // Walks over the source surface to the nearest point, never across a line.
    Place Project(Vec3 position, std::uint32_t triangle) const
    {
        const auto closest = [&](std::uint32_t id) {
            const auto corners = source_.Positions(source_.triangles[id]);
            const auto weights = ClosestWeights(position, corners);
            return std::pair{Length(Blend(corners, weights) - position), weights};
        };
        auto best = closest(triangle);
        for (bool moved = true; moved;)
        {
            moved = false;
            const auto current = source_.triangles[triangle];
            for (int k = 0; k < 3; ++k)
            {
                const auto edge = MakeEdge(current.points[k], current.points[(k + 1) % 3]);
                if (source_.lines.contains(edge)) continue;
                for (const auto next : source_.Around(edge))
                    if (const auto found = closest(next); found.first < best.first - 1e-9)
                    {
                        best = found;
                        triangle = next;
                        moved = true;
                    }
            }
        }
        const auto &t = source_.triangles[triangle];
        const auto &weights = best.second;
        Place place{.position = Blend(source_.Positions(t), weights), .triangle = triangle, .vertex = source_.corners[t.corners[0]]};
        Vec3 normal{}, tangent{};
        place.vertex.uv = {};
        for (int k = 0; k < 3; ++k)
        {
            const auto &corner = source_.corners[t.corners[k]];
            place.size += source_.points[t.points[k]].size * weights[k];
            normal = normal + Load(corner.normal) * weights[k];
            tangent = tangent + Load(std::span(corner.tangent).first(3)) * weights[k];
            for (int axis = 0; axis < 2; ++axis) place.vertex.uv[axis] += static_cast<float>(corner.uv[axis] * weights[k]);
        }
        normal = Unit(normal);
        Store(place.position, place.vertex.position);
        Store(normal, place.vertex.normal);
        Store(Unit(tangent - normal * Dot(normal, tangent)), std::span(place.vertex.tangent).first(3));
        return place;
    }

    const Mesh source_;
    Mesh mesh_;
    RemeshLimits limits_;
};
}

void RemeshPiece(std::span<const SkinnedVertex> vertices, std::span<const std::uint32_t> indices,
                 const RemeshLimits &limits, Surface &result)
{
    auto mesh = Weld(vertices, indices, limits.crease_cosine);
    FindLines(mesh);
    FindSizes(mesh, limits);
    mesh = Remesher(std::move(mesh), limits).Run();
    std::map<std::uint32_t, std::uint32_t> written;
    for (const auto &t : mesh.triangles)
    {
        if (!t.alive) continue;
        for (const auto corner : t.corners)
        {
            const auto [entry, added] = written.try_emplace(corner, static_cast<std::uint32_t>(result.vertices.size()));
            if (added) result.vertices.push_back(mesh.corners[corner]);
            result.indices.push_back(entry->second);
        }
    }
}
}
