#include "world_transport_scene.hpp"
#include <hs/render_data/render_snapshot_storage.hpp>

#if defined(HS_OFFLINE_PROBE_BAKER)
#include "../AssetPipeline/action.hpp"
#include "../Content/arena_layout_payload.hpp"
#endif
#include <hs/presentation/environment_layout.hpp>

#include <stdexcept>
#include <string>
#include <utility>

namespace hs::app
{
#if defined(HS_OFFLINE_PROBE_BAKER)
std::shared_ptr<const StaticRenderScene> WorldTransportScene(
    const SelectedGeneration &generation, std::uint64_t seed)
{
    std::filesystem::path layout_path;
    const auto required = generation.Require("game-data/arena-layout", layout_path);
    if (!required) throw std::runtime_error(std::string(required.Message()));
    const auto layout = content::DecodeArenaLayoutPayload(asset_pipeline::ReadBytes(layout_path));
    return WorldTransportScene(layout.half_extent, layout.boundary,
        std::span(layout.obstacles).first(layout.obstacle_count), generation.id, seed);
}
#endif

std::shared_ptr<const StaticRenderScene> WorldTransportScene(
    float half_extent, const ArenaBoundary &boundary,
    std::span<const ArenaObstacle2D> obstacles, std::string_view content_id,
    std::uint64_t seed)
{
    auto layout = BuildEnvironmentLayout(half_extent, boundary, obstacles, seed);
    if (layout.eligible_static_members.empty())
        throw std::runtime_error("production arena has no HLOD eligible static members");
    auto scene = std::make_unique<StaticRenderSceneStorage>();
    scene->content_generation_id = std::string(content_id);
    scene->scene_asset_id = MakeAssetId("render/hlod/arena.shl1");
    scene->layout_abi = layout.abi;
    scene->eligible_layout_digest = layout.eligible_digest;
    for (const auto &member : layout.eligible_static_members)
        scene->eligible_static_members.push_back({member.stable_id, member.object_id, member.instance_index});
    scene->instances = std::move(layout.instances);
    return FreezeStaticRenderScene(std::move(scene));
}
}
