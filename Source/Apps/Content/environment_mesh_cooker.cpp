#include "environment_mesh_cooker.hpp"
#include "surface_remesh.hpp"
#include "../AssetPipeline/action.hpp"
#include <hs/core/cooked_format.hpp>
#include <hs/render_data/material_schema.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hs::content
{
namespace
{
using std::round;
#include "../../../Content/Shaders/grass_plant_abi.hlsli"
constexpr std::uint32_t kMagic = 0x4d455348;
constexpr std::uint32_t kSourceMagic = 0x534d5348, kSourceVersion = 2, kLodCount = render_data::kEnvironmentGeometryLodCount;
struct CanopyGrid
{
    static constexpr int side = 24;
    struct Direction
    {
        double tilt_x{}, tilt_z{};
        std::array<double,2> lower{INFINITY, INFINITY}, upper{-INFINITY, -INFINITY}, scale{};
        std::array<float, side * side> top_y{};

        std::array<double,2> Project(const std::array<float,3> &p) const
        {
            return {p[0] - tilt_x * p[1], p[2] - tilt_z * p[1]};
        }
        std::array<float,2> Cell(const std::array<float,3> &p) const
        {
            auto q = Project(p);
            for (unsigned i = 0; i < 2; ++i)
                q[i] = std::clamp(1.0 + (q[i] - lower[i]) * scale[i], 0.0, double(side - 1));
            return {static_cast<float>(q[0]), static_cast<float>(q[1])};
        }
    };
    std::array<Direction, 5> directions{{{0,0}, {.7,0}, {-.7,0}, {0,.7}, {0,-.7}}};
    std::array<float,3> crown_min{}, crown_max{};

    void BendNormal(SkinnedVertex &v) const
    {
        constexpr float weight = 0.65f;
        std::array<float,3> out{}, n{};
        for (int i = 0; i < 3; ++i)
        {
            const float half = std::max(0.5f * (crown_max[i] - crown_min[i]), 1e-3f);
            out[i] = (v.position[i] - 0.5f * (crown_max[i] + crown_min[i])) / half;
        }
        const float out_len = std::sqrt(out[0]*out[0] + out[1]*out[1] + out[2]*out[2]);
        if (out_len < 1e-4f) return;
        for (int i = 0; i < 3; ++i) n[i] = v.normal[i] + weight / (1.0f - weight) * out[i] / out_len;
        const float n_len = std::sqrt(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]);
        if (n_len < 1e-4f) return;
        for (int i = 0; i < 3; ++i) v.normal[i] = n[i] / n_len;
        const float t_dot = v.tangent[0]*v.normal[0] + v.tangent[1]*v.normal[1] + v.tangent[2]*v.normal[2];
        std::array<float,3> t{};
        for (int i = 0; i < 3; ++i) t[i] = v.tangent[i] - v.normal[i] * t_dot;
        const float t_len = std::sqrt(t[0]*t[0] + t[1]*t[1] + t[2]*t[2]);
        if (t_len < 1e-4f) return;
        for (int i = 0; i < 3; ++i) v.tangent[i] = t[i] / t_len;
    }

    void Build(std::span<const SkinnedVertex> vertices)
    {
        crown_min.fill(std::numeric_limits<float>::infinity());
        crown_max.fill(-std::numeric_limits<float>::infinity());
        for (const auto &v : vertices)
            for (int i = 0; i < 3; ++i)
            {
                crown_min[i] = std::min(crown_min[i], v.position[i]);
                crown_max[i] = std::max(crown_max[i], v.position[i]);
            }
        for (auto &d : directions)
        {
            for (const auto &v : vertices)
            {
                const auto q = d.Project(v.position);
                for (unsigned i = 0; i < 2; ++i)
                {
                    d.lower[i] = std::min(d.lower[i], q[i]);
                    d.upper[i] = std::max(d.upper[i], q[i]);
                }
            }
            for (unsigned i = 0; i < 2; ++i)
                d.scale[i] = (side - 3) / std::max(d.upper[i] - d.lower[i], 1e-5);
            d.top_y.fill(-std::numeric_limits<float>::infinity());
            for (const auto &v : vertices)
            {
                const auto [x, z] = d.Cell(v.position);
                auto &top = d.top_y[std::lround(z) * side + std::lround(x)];
                top = std::max(top, v.position[1]);
            }
        }
    }

    float Occlusion(const std::array<float,3> &p) const
    {
        float openness{};
        for (const auto &d : directions)
        {
            const auto [gx, gz] = d.Cell(p);
            const auto x0 = static_cast<int>(gx), z0 = static_cast<int>(gz);
            const auto x1 = std::min(x0+1, side-1), z1 = std::min(z0+1, side-1);
            const auto tx = gx-x0, tz = gz-z0;
            float directional{};
            for (int iz=0; iz<2; ++iz) for (int ix=0; ix<2; ++ix)
            {
                const auto cx = ix ? x1 : x0, cz = iz ? z1 : z0;
                const auto top = d.top_y[cz*side+cx];
                const auto cell_open = std::isfinite(top)
                    ? std::clamp(1.0f-(top-p[1]-.12f)/1.15f, .18f, 1.0f) : 1.0f;
                directional += cell_open * (ix ? tx : 1-tx) * (iz ? tz : 1-tz);
            }
            openness += directional;
        }
        return std::clamp(1.0f - openness / directions.size(), 0.0f, 1.0f);
    }
};

void StoreGrassPlants(std::span<SkinnedVertex> vertices)
{
    std::map<std::array<float,3>, std::size_t> welded;
    std::vector<std::size_t> parent(vertices.size());
    const auto find = [&](std::size_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    for (std::size_t i = 0; i < vertices.size(); ++i)
    {
        parent[i] = welded.try_emplace(vertices[i].position, i).first->second;
        if (i % 3 != 0) parent[find(i)] = find(i - i % 3);
    }
    struct Piece { std::array<float,3> center{}, root{0, INFINITY, 0}; float count{}; };
    std::map<std::size_t, Piece> pieces;
    for (std::size_t i = 0; i < vertices.size(); ++i)
    {
        auto &piece = pieces[find(i)];
        if (vertices[i].position[1] < piece.root[1]) piece.root = vertices[i].position;
        for (int j = 0; j < 3; ++j) piece.center[j] += vertices[i].position[j];
        ++piece.count;
    }
    for (auto &[id, piece] : pieces)
        for (auto &value : piece.center) value /= piece.count;
    const auto grounded = [](const Piece &piece) { return piece.root[1] < 0.05f; };
    std::vector<std::pair<std::array<float,3>, const Piece *>> stems;
    for (const auto &[position, first] : welded)
        if (const auto &piece = pieces.at(find(first)); grounded(piece)) stems.emplace_back(position, &piece);
    std::map<std::size_t, const Piece *> plants;
    for (const auto &[id, piece] : pieces)
    {
        auto &plant = plants[id] = &piece;
        if (grounded(piece)) continue;
        float nearest = INFINITY;
        for (const auto &[position, stem] : stems)
        {
            float distance{};
            for (int j = 0; j < 3; ++j)
            {
                const float d = position[j] - piece.center[j];
                distance += d * d;
            }
            if (distance < nearest) { nearest = distance; plant = stem; }
        }
    }
    for (std::size_t i = 0; i < vertices.size(); ++i)
        for (int j = 0; j < 4; ++j)
        {
            const auto &plant = *plants.at(find(i));
            const float stored = GrassPlantStored((j < 2 ? plant.center : plant.root)[j % 2 * 2]);
            if (stored < 1.0f || stored > 2047.0f) throw std::runtime_error("Grass plant outside its patch.");
            vertices[i].bone_indices[j] = static_cast<std::uint16_t>(stored);
        }
}

using Position = std::array<float, 3>;

struct MeshPieces
{
    std::vector<std::vector<std::uint32_t>> vertices;
    std::vector<Position> centers, roots;
};

MeshPieces FindPieces(std::span<const Position> positions, std::span<const std::uint32_t> indices)
{
    std::vector<std::uint32_t> parent(positions.size());
    std::map<Position, std::uint32_t> welded;
    const auto find = [&](std::uint32_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    for (std::uint32_t i = 0; i < positions.size(); ++i) parent[i] = welded.try_emplace(positions[i], i).first->second;
    for (std::size_t i = 0; i < indices.size(); i += 3)
        for (std::size_t k = 1; k < 3; ++k) parent[find(indices[i + k])] = find(indices[i]);
    MeshPieces pieces;
    std::map<std::uint32_t, std::size_t> piece_of;
    std::vector<bool> seen(positions.size());
    for (const auto index : indices)
    {
        const auto [entry, added] = piece_of.try_emplace(find(index), pieces.vertices.size());
        if (added) pieces.vertices.emplace_back();
        if (!seen[index]) { seen[index] = true; pieces.vertices[entry->second].push_back(index); }
    }
    for (const auto &piece : pieces.vertices)
    {
        std::set<Position> unique;
        for (const auto vertex : piece) unique.insert(positions[vertex]);
        Position center{}, root{};
        float low = INFINITY, rooted = 0.0f;
        for (const auto &p : unique)
        {
            for (int j = 0; j < 3; ++j) center[j] += p[j] / static_cast<float>(unique.size());
            low = std::min(low, p[1]);
        }
        for (const auto &p : unique)
            if (p[1] <= low + 1e-3f)
            {
                for (int j = 0; j < 3; ++j) root[j] += p[j];
                ++rooted;
            }
        for (auto &value : root) value /= rooted;
        pieces.centers.push_back(center);
        pieces.roots.push_back(root);
    }
    return pieces;
}

std::vector<Position> LodMorph(std::span<const Position> fine, std::span<const std::uint32_t> fine_indices,
    std::span<const Position> coarse, std::span<const std::uint32_t> coarse_indices)
{
    const auto a = FindPieces(fine, fine_indices), b = FindPieces(coarse, coarse_indices);
    constexpr auto none = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> match(b.vertices.size(), none);
    std::vector<bool> used(a.vertices.size());
    for (const float reach : {1e-3f, 0.2f})
        for (std::size_t j = 0; j < b.vertices.size(); ++j)
        {
            if (match[j] != none) continue;
            float best = reach * reach;
            for (std::size_t i = 0; i < a.vertices.size(); ++i)
            {
                if (used[i] || a.vertices[i].size() != b.vertices[j].size()) continue;
                float distance{};
                for (int k = 0; k < 3; ++k) distance += (a.centers[i][k] - b.centers[j][k]) * (a.centers[i][k] - b.centers[j][k]);
                if (distance < best) { best = distance; match[j] = i; }
            }
            if (match[j] != none) used[match[j]] = true;
        }
    std::vector<Position> morph(fine.size());
    const auto offset = [&](std::uint32_t vertex, const Position &target) {
        for (int k = 0; k < 3; ++k)
        {
            morph[vertex][k] = target[k] - fine[vertex][k];
            if (std::abs(morph[vertex][k]) > HS_LOD_MORPH_REACH) throw std::runtime_error("LOD morph exceeds its reach.");
        }
    };
    for (std::size_t j = 0; j < b.vertices.size(); ++j)
        if (match[j] != none)
            for (std::size_t n = 0; n < b.vertices[j].size(); ++n)
                offset(a.vertices[match[j]][n], coarse[b.vertices[j][n]]);
    for (std::size_t i = 0; i < a.vertices.size(); ++i)
        if (!used[i])
            for (const auto vertex : a.vertices[i]) offset(vertex, a.roots[i]);
    return morph;
}


std::array<Surface, kLodCount> ReadMeshSource(const std::filesystem::path &path, const std::string &name)
{
    std::ifstream stream(asset_pipeline::NativeFilePath(path), std::ios::binary);
    if (!stream) throw std::runtime_error("Cannot open environment mesh source: " + name);
    std::array<std::uint32_t, 3> header{};
    std::array<std::array<std::uint32_t, 2>, kLodCount> counts{};
    stream.read(reinterpret_cast<char *>(header.data()), sizeof(header));
    const auto [magic, version, lod_count] = header;
    if (!stream || magic != kSourceMagic || version != kSourceVersion || lod_count != kLodCount)
        throw std::runtime_error("Invalid environment mesh source header: " + name);
    stream.read(reinterpret_cast<char *>(counts.data()), sizeof(counts));
    if (!stream || std::ranges::any_of(counts, [](const auto &count) {
            const auto [vertex_count, index_count] = count;
            return vertex_count == 0 || vertex_count > 3'000'000 || index_count == 0 || index_count % 3 != 0 ||
                   index_count > 3'000'000;
        }))
        throw std::runtime_error("Invalid environment mesh source LOD counts: " + name);
    constexpr std::array atlas1_names{"fence_broken", "fence_splitrail", "sack_tied", "fallen_log", "rock_mossy", "waypost", "haystack", "spent_fire", "log_fresh", "log_rotten", "pine_field", "birch_field"};
    const bool atlas1 = std::ranges::find(atlas1_names, name) != atlas1_names.end();
    const int material_count = atlas1 ? 2 : name.starts_with("leaf_") ? 18 :
                               name.starts_with("grass_") ? 30 :
                               name.starts_with("trunk_") ? 3 :
                               name.starts_with("rock_") ? 4 : 1;
    std::array<Surface, kLodCount> lods;
    for (std::uint32_t lod = 0; lod < kLodCount; ++lod)
    {
        const auto [vertex_count, index_count] = counts[lod];
        auto &source = lods[lod];
        std::vector<std::array<float, 13>> records(vertex_count);
        source.indices.resize(index_count);
        stream.read(reinterpret_cast<char *>(records.data()), static_cast<std::streamsize>(records.size() * sizeof(records[0])));
        stream.read(reinterpret_cast<char *>(source.indices.data()), static_cast<std::streamsize>(index_count * sizeof(std::uint32_t)));
        if (!stream) throw std::runtime_error("Environment mesh source size does not match its header: " + name);
        source.vertices.reserve(vertex_count);
        for (const auto &values : records)
        {
            if (!std::ranges::all_of(values, [](float value) { return std::isfinite(value); }))
                throw std::runtime_error("Nonfinite environment vertex: " + name);
            const auto norm = [&](int offset) {
                return values[offset]*values[offset] + values[offset+1]*values[offset+1] + values[offset+2]*values[offset+2];
            };
            const auto dot = values[3]*values[8]+values[4]*values[9]+values[5]*values[10];
            if (std::abs(norm(3)-1.0f) > 0.02f || std::abs(norm(8)-1.0f) > 0.02f ||
                std::abs(dot) > 0.02f || std::abs(std::abs(values[11])-1.0f) > 0.001f ||
                values[12] != std::floor(values[12]) || values[12] < 0 || values[12] >= material_count)
                throw std::runtime_error("Invalid environment normal, tangent, or material: " + name);
            if ((name.starts_with("leaf_") || name.starts_with("grass_")) && (values[6] < 0 || values[6] > 1 || values[7] < 0 || values[7] > 1))
                throw std::runtime_error("Foliage UV outside local 0..1 rectangle: " + name);
            SkinnedVertex vertex{};
            std::copy_n(values.begin(), 3, vertex.position.begin());
            std::copy_n(values.begin()+3, 3, vertex.normal.begin());
            std::copy_n(values.begin()+6, 2, vertex.uv.begin());
            std::copy_n(values.begin()+8, 4, vertex.tangent.begin());
            vertex.material_index = static_cast<std::uint16_t>(values[12]);
            source.vertices.push_back(vertex);
        }
        if (std::ranges::any_of(source.indices, [&](std::uint32_t index) { return index >= vertex_count; }))
            throw std::runtime_error("Invalid environment index range: " + name);
    }
    if (stream.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("Environment mesh source size does not match its header: " + name);
    return lods;
}

std::vector<Position> Positions(std::span<const SkinnedVertex> vertices)
{
    std::vector<Position> positions;
    positions.reserve(vertices.size());
    for (const auto &vertex : vertices) positions.push_back(vertex.position);
    return positions;
}

// Bodies whose surface has no loops to follow. Everything else is authored as strips and rings that already fit its shape.
constexpr std::array<std::string_view, 6> kSolidBodies{"rock_0", "rock_1", "rock_2", "rock_3", "sack_tied", "stump_roots"};
constexpr double kThinnestSolid = 0.1; // Metres. Ropes and splinters on a solid body stay authored.
// Errors are shares of the body's thickness, so a sack keeps the folds a boulder may lose.
constexpr std::array<RemeshLimits, kLodCount> kSolidLimits{{
    {.surface_error = 0.0035, .line_error = 0.007, .crease_cosine = 0.97, .largest_edge = 3.0},
    {.surface_error = 0.007, .line_error = 0.02, .crease_cosine = 0.90, .largest_edge = 4.5},
    {.surface_error = 0.01, .line_error = 0.04, .crease_cosine = 0.80, .largest_edge = 7.0}}};

Position FaceCross(const SkinnedVertex &a, const SkinnedVertex &b, const SkinnedVertex &c)
{
    Position u{}, v{};
    for (int j=0; j<3; ++j) { u[j]=b.position[j]-a.position[j]; v[j]=c.position[j]-a.position[j]; }
    return {u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]};
}
float DoubleAreaSquared(const SkinnedVertex &a, const SkinnedVertex &b, const SkinnedVertex &c)
{
    const auto cross = FaceCross(a, b, c);
    return cross[0]*cross[0]+cross[1]*cross[1]+cross[2]*cross[2];
}
constexpr float kDegenerateDoubleAreaSquared = 1e-16f;

float MetresPerTextureUnit(const Surface &mesh)
{
    double surface{}, texture{};
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3)
    {
        const auto &a = mesh.vertices[mesh.indices[i]], &b = mesh.vertices[mesh.indices[i + 1]], &c = mesh.vertices[mesh.indices[i + 2]];
        surface += std::sqrt(DoubleAreaSquared(a, b, c));
        texture += std::abs((b.uv[0]-a.uv[0])*(c.uv[1]-a.uv[1]) - (b.uv[1]-a.uv[1])*(c.uv[0]-a.uv[0]));
    }
    return static_cast<float>(std::sqrt(surface / std::max(texture, 1e-12)));
}

std::vector<Surface> SplitPieces(const Surface &mesh)
{
    const auto pieces = FindPieces(Positions(mesh.vertices), mesh.indices).vertices;
    std::vector<std::pair<std::size_t, std::uint32_t>> place(mesh.vertices.size());
    std::vector<Surface> result(pieces.size());
    for (std::size_t piece = 0; piece < pieces.size(); ++piece)
        for (const auto vertex : pieces[piece])
        {
            place[vertex] = {piece, static_cast<std::uint32_t>(result[piece].vertices.size())};
            result[piece].vertices.push_back(mesh.vertices[vertex]);
        }
    for (const auto index : mesh.indices) result[place[index].first].indices.push_back(place[index].second);
    return result;
}

// Smallest extent of a piece along its own axes. A rope ring is as thick as the rope.
double Thickness(std::span<const SkinnedVertex> piece)
{
    std::array<double, 3> mean{};
    for (const auto &v : piece) for (int k = 0; k < 3; ++k) mean[k] += v.position[k] / static_cast<double>(piece.size());
    std::array<std::array<double, 3>, 3> spread{};
    for (const auto &v : piece)
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                spread[i][j] += (v.position[i] - mean[i]) * (v.position[j] - mean[j]);
    const auto take_longest_axis = [&] {
        std::array<double, 3> axis{1.0, 0.7, 0.4};
        for (int step = 0; step < 64; ++step)
        {
            std::array<double, 3> next{};
            for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) next[i] += spread[i][j] * axis[j];
            const double length = std::hypot(next[0], next[1], next[2]);
            if (length < 1e-18) break;
            for (int i = 0; i < 3; ++i) axis[i] = next[i] / length;
        }
        double along{};
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) along += axis[i] * spread[i][j] * axis[j];
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) spread[i][j] -= along * axis[i] * axis[j];
        return axis;
    };
    const auto a = take_longest_axis(), b = take_longest_axis();
    const std::array thin{a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
    double low = INFINITY, high = -INFINITY;
    for (const auto &v : piece)
    {
        const double reach = v.position[0] * thin[0] + v.position[1] * thin[1] + v.position[2] * thin[2];
        low = std::min(low, reach);
        high = std::max(high, reach);
    }
    return high - low;
}

// Every LOD of a solid piece is rebuilt from LOD 0, the only level that is free of decimation folds.
void RemeshSolids(std::array<Surface, kLodCount> &lods)
{
    const auto master = lods[0];
    const double texture_scale = MetresPerTextureUnit(master);
    for (std::uint32_t lod = 0; lod < kLodCount; ++lod)
    {
        Surface result;
        const auto append = [&](const Surface &source, bool solid) {
            for (const auto &piece : SplitPieces(source))
            {
                const double thickness = Thickness(piece.vertices);
                if ((thickness >= kThinnestSolid) != solid) continue;
                if (solid)
                {
                    auto limits = kSolidLimits[lod];
                    limits.surface_error *= thickness;
                    limits.line_error *= thickness;
                    limits.metres_per_texture_unit = texture_scale;
                    RemeshPiece(piece.vertices, piece.indices, limits, result);
                    continue;
                }
                const auto first = static_cast<std::uint32_t>(result.vertices.size());
                result.vertices.insert(result.vertices.end(), piece.vertices.begin(), piece.vertices.end());
                for (const auto index : piece.indices) result.indices.push_back(first + index);
            }
        };
        append(master, true);
        append(lods[lod], false);
        lods[lod] = std::move(result);
    }
}
}

std::vector<std::string> EnvironmentMeshProducts(std::string_view mesh)
{
    std::vector<std::string> names;
    for (std::uint32_t lod = 0; lod < kLodCount; ++lod)
        names.push_back("environment_" + std::string(mesh) + (lod ? "_lod" + std::to_string(lod) : "") + ".meshbin");
    return names;
}

void CookEnvironmentMesh(const std::filesystem::path &source, std::string_view mesh,
                         const std::filesystem::path &output_directory)
{
    const std::string name(mesh);
    if (std::ranges::find(render_data::kEnvironmentMaterialNames, name) == render_data::kEnvironmentMaterialNames.end())
        throw std::runtime_error("Unknown environment mesh: " + name);
    auto lods = ReadMeshSource(source, name);
    if (std::ranges::find(kSolidBodies, name) != kSolidBodies.end()) RemeshSolids(lods);
    const auto products = EnvironmentMeshProducts(name);
    const bool leaf = name.starts_with("leaf_"), grass = name.starts_with("grass_");
    CanopyGrid grid;
    if (leaf) grid.Build(lods[0].vertices);
    for (std::uint32_t lod = 0; lod < kLodCount; ++lod)
    {
        auto &[vertices, indices] = lods[lod];
        if (leaf)
            for (auto &vertex : vertices)
            {
                const auto occlusion = grid.Occlusion(vertex.position);
                vertex.bone_weights[0] = occlusion;
                vertex.bone_weights[1] = 1.0f - occlusion;
                grid.BendNormal(vertex);
            }
        if (grass && lod + 1 < kLodCount)
        {
            const auto &coarse = lods[lod + 1];
            const auto morph = LodMorph(Positions(vertices), indices, Positions(coarse.vertices), coarse.indices);
            for (std::size_t i = 0; i < vertices.size(); ++i)
            {
                auto &vertex = vertices[i];
                for (int k = 0; k < 3; ++k) vertex.bone_weights[k + 1] = LodMorphStored(morph[i][k]);
                vertex.bone_weights[0] = 1.0f - vertex.bone_weights[1] - vertex.bone_weights[2] - vertex.bone_weights[3];
            }
        }
        std::vector<SkinnedVertex> expanded;
        expanded.reserve(indices.size());
        for (const auto index : indices) expanded.push_back(vertices[index]);
        for (std::size_t i = 0; i < expanded.size(); i += 3)
        {
            const auto &a = expanded[i]; const auto &b = expanded[i+1]; const auto &c = expanded[i+2];
            if (DoubleAreaSquared(a, b, c) <= kDegenerateDoubleAreaSquared ||
                a.material_index != b.material_index || a.material_index != c.material_index)
                throw std::runtime_error("Degenerate triangle or mixed triangle materials: " + products[lod]);
        }
        if (grass || name.starts_with("flower_") || name.starts_with("clover_") || name.starts_with("shrub_"))
            StoreGrassPlants(expanded);
        const std::array<std::uint32_t,4> header{kMagic,1,static_cast<std::uint32_t>(expanded.size()),sizeof(SkinnedVertex)};
        std::ofstream file(asset_pipeline::NativeFilePath(output_directory / products[lod]), std::ios::binary);
        file.write(reinterpret_cast<const char *>(header.data()), sizeof(header));
        file.write(reinterpret_cast<const char *>(expanded.data()), static_cast<std::streamsize>(expanded.size()*sizeof(SkinnedVertex)));
        file.close();
        if (!file) throw std::runtime_error("Cannot write environment mesh: " + products[lod]);
    }
}
}
