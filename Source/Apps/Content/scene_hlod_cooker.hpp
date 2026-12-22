#pragma once

#include "geometry_cooker.hpp"
#include <hs/render_data/render_snapshot_values.hpp>
#include <hs/render_data/scene_hlod.hpp>

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hs::geometry_content
{
struct SceneHlodCookMember
{
    RenderInstance instance;
    std::uint64_t object_id{};
};

struct SceneHlodCookSource
{
    AssetId asset_id{};
    std::string logical_id;
    const render_data::GeometryData *geometry{};
    std::span<const std::string> material_products;
    const render_data::GeometryData *coarse_geometry{};
};

struct SceneHlodCookOptions
{
    std::uint32_t objects_per_leaf{4}, children_per_group{4};
    float reduction_ratio{0.5f};
    std::uint32_t max_page_triangles{4096};
    std::uint32_t max_group_pages{32};
    std::uint64_t error_refinement_budget{4096};
    std::uint32_t error_worker_count{};
    GeometryErrorCheckMode error_checks{GeometryErrorCheckMode::Normal};
};

struct CookedSceneHlod
{
    render_data::SceneHlod scene;
    std::vector<render_data::GeometryData> pages;
};

[[nodiscard]] CookedSceneHlod CookSceneHlod(
    AssetId scene_asset_id, std::uint32_t layout_abi,
    const std::array<std::byte, 32> &layout_digest,
    std::span<const SceneHlodCookMember> members,
    std::span<const SceneHlodCookSource> sources,
    std::string_view logical_page_prefix,
    SceneHlodCookOptions options = {});
}
