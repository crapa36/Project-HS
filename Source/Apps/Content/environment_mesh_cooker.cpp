#include "environment_mesh_cooker.hpp"
#include "../AssetPipeline/action.hpp"
#include <hs/core/cooked_format.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>

namespace hs::content
{
namespace
{
// Little-endian meshbin: uint32 magic (HSEM), version, vertex count, stride;
// followed by triangle-expanded SkinnedVertex records (76 bytes each).
constexpr std::uint32_t kMagic = 0x4d455348;
constexpr std::array names{"trunk_0", "trunk_1", "trunk_2", "leaf_0", "leaf_1",
    "leaf_2", "rock_0", "rock_1", "rock_2", "rock_3", "grass_0", "grass_1",
    "grass_2", "grass_3", "flower_daisy", "flower_buttercup", "flower_violet", "clover_patch",
    "ground_leaves", "twig_cluster", "fence_short",
    "shrub_low", "stump_roots", "crate_intact", "crate_broken", "barrel_intact", "barrel_broken", "cart_broken", "fence_broken", "fence_splitrail", "sack_tied", "fallen_log", "rock_mossy", "waypost", "wicker_basket", "haystack", "spent_fire", "trailing_vine", "log_fresh", "log_rotten", "pine_field", "birch_field", "meadow_ground", "meadow_water"};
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

    // Crown-volume normal transfer (SpeedTree/UE foliage practice): bend each
    // card normal toward the outward direction of the crown ellipsoid so light
    // reads as one rounded mass instead of per-card noise.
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
            // Leave the outermost columns open beyond the sampled crown.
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

void CookMeshFile(const std::filesystem::path &path, const std::filesystem::path &output,
                  std::set<std::string> &found)
{
    std::ifstream stream(asset_pipeline::NativeFilePath(path));
    if (!stream) throw std::runtime_error("Cannot open environment mesh source: " + path.string());
    auto root = nlohmann::json::parse(stream);
    if (root.at("version") != 1 || !root.at("meshes").is_array())
        throw std::runtime_error("Invalid environment mesh source: " + path.string());
    auto &meshes = root.at("meshes").get_ref<nlohmann::json::array_t &>();
    // Build crown visibility once from validated LOD0 positions, regardless of source order.
    std::stable_partition(meshes.begin(), meshes.end(), [](const nlohmann::json &entry) {
        const auto &name = entry.at("name").get_ref<const std::string &>();
        return name == "leaf_0" || name == "leaf_1" || name == "leaf_2";
    });
    std::array<CanopyGrid, 3> canopy_grids;
    for (const auto &entry : meshes)
    {
        const auto &name = entry.at("name").get_ref<const std::string&>();
        std::vector<SkinnedVertex> mesh_vertices;
        auto base_name = name;
        if (base_name.ends_with("_lod1") || base_name.ends_with("_lod2")) base_name.resize(base_name.size()-5);
        if (std::ranges::find(names, base_name) == names.end() || !found.insert(name).second)
            throw std::runtime_error("Unknown or duplicate environment mesh: " + name);
        const auto &vertices = entry.at("vertices");
        const auto indices = entry.find("indices");
        const bool indexed = indices != entry.end();
        if (!vertices.is_array() || vertices.empty() || vertices.size() > 3'000'000 ||
            (!indexed && vertices.size() % 3 != 0))
            throw std::runtime_error("Invalid environment triangle count: " + name);
        if (indexed && (!indices->is_array() || indices->empty() || indices->size() % 3 != 0 || indices->size() > 3'000'000))
            throw std::runtime_error("Invalid environment index count: " + name);
        mesh_vertices.reserve(vertices.size());
        constexpr std::array atlas1_names{"fence_broken", "fence_splitrail", "sack_tied", "fallen_log", "rock_mossy", "waypost", "haystack", "spent_fire", "log_fresh", "log_rotten", "pine_field", "birch_field"};
        const bool atlas1 = std::ranges::find(atlas1_names, base_name) != atlas1_names.end();
        const int material_count = atlas1 ? 2 : name.starts_with("leaf_") ? 18 :
                                   name.starts_with("grass_") ? 30 :
                                   name.starts_with("trunk_") ? 3 :
                                   name.starts_with("rock_") ? 4 : 1;
        for (const auto &record : vertices)
        {
            if (!record.is_array() || record.size() != 13)
                throw std::runtime_error("Environment vertex must contain 13 values: " + name);
            // Check the indexed source value before float32 conversion can round a fraction to an integer.
            if (indexed)
            {
                if (!record[12].is_number())
                    throw std::runtime_error("Invalid indexed environment material: " + name);
                const auto material = record[12].get<double>();
                if (!std::isfinite(material) || material != std::floor(material) || material < 0 || material >= material_count)
                    throw std::runtime_error("Invalid indexed environment material: " + name);
            }
            std::array<float, 13> values{};
            for (std::size_t i = 0; i < values.size(); ++i)
            {
                values[i] = record[i].get<float>();
                if (!std::isfinite(values[i])) throw std::runtime_error("Nonfinite environment vertex: " + name);
            }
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
            mesh_vertices.push_back(vertex);
        }
        if (base_name.starts_with("leaf_") && base_name.size() == 6)
        {
            const auto tree = static_cast<std::size_t>(base_name.back() - '0');
            auto &grid = canopy_grids[tree];
            if (name == base_name) grid.Build(mesh_vertices);
            else if (!found.contains(base_name))
                throw std::runtime_error("Missing canopy base mesh: " + base_name);
            for (auto &vertex : mesh_vertices)
            {
                const auto occlusion = grid.Occlusion(vertex.position);
                vertex.bone_weights[0] = occlusion;
                vertex.bone_weights[1] = 1.0f - occlusion;
                grid.BendNormal(vertex);
            }
        }
        if (indexed)
        {
            // Source-only compression: retain the existing expanded meshbin/GPU ABI and exact triangle order.
            const auto source_vertices = std::move(mesh_vertices);
            mesh_vertices.clear();
            mesh_vertices.reserve(indices->size());
            for (const auto &index : *indices)
            {
                if (!index.is_number_integer() ||
                    (!index.is_number_unsigned() && index.get<std::int64_t>() < 0))
                    throw std::runtime_error("Invalid environment index: " + name);
                const auto source_index = index.get<std::uint64_t>();
                if (source_index >= source_vertices.size())
                    throw std::runtime_error("Invalid environment index range: " + name);
                mesh_vertices.push_back(source_vertices[static_cast<std::size_t>(source_index)]);
            }
        }
        for (std::size_t i = 0; i < mesh_vertices.size(); i += 3)
        {
            const auto &a = mesh_vertices[i]; const auto &b = mesh_vertices[i+1]; const auto &c = mesh_vertices[i+2];
            std::array<float,3> u{}, v{}, cross{};
            for (int j=0; j<3; ++j) { u[j]=b.position[j]-a.position[j]; v[j]=c.position[j]-a.position[j]; }
            cross = {u[1]*v[2]-u[2]*v[1],u[2]*v[0]-u[0]*v[2],u[0]*v[1]-u[1]*v[0]};
            if (cross[0]*cross[0]+cross[1]*cross[1]+cross[2]*cross[2] <= 1e-16f ||
                a.material_index != b.material_index || a.material_index != c.material_index)
                throw std::runtime_error("Degenerate triangle or mixed triangle materials: " + name);
        }
        const std::array<std::uint32_t,4> header{kMagic,1,static_cast<std::uint32_t>(mesh_vertices.size()),sizeof(SkinnedVertex)};
        std::ofstream file(asset_pipeline::NativeFilePath(output / ("environment_" + name + ".meshbin")), std::ios::binary);
        file.write(reinterpret_cast<const char *>(header.data()), sizeof(header));
        file.write(reinterpret_cast<const char *>(mesh_vertices.data()), static_cast<std::streamsize>(mesh_vertices.size()*sizeof(SkinnedVertex)));
        file.close();
        if (!file) throw std::runtime_error("Cannot write environment mesh: " + name);
    }
}
}

std::vector<std::string> EnvironmentMeshProductNames()
{
    std::vector<std::string> products;
    for (const auto *name : names) for (const auto *lod : {"", "_lod1", "_lod2"})
        products.push_back("environment_" + std::string(name) + lod + ".meshbin");
    return products;
}

void CookEnvironmentMeshes(const std::filesystem::path &source_json, const std::filesystem::path &output)
{
    std::filesystem::create_directories(asset_pipeline::NativeFilePath(output));
    std::set<std::string> found;
    CookMeshFile(source_json, output, found);
    CookMeshFile(source_json.parent_path() / "meadow_surface_meshes.json", output, found);
    if (found.size() != names.size() * 3)
        throw std::runtime_error("Environment mesh source must contain all catalogued LOD meshes.");
}
}
