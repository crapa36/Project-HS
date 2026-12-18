#include "world_transport_scene.hpp"

#include "../AssetPipeline/action.hpp"
#include "../Content/arena_layout_payload.hpp"

#include <hs/presentation/environment_layout.hpp>
#include <hs/render_data/render_snapshot_storage.hpp>

#include <stdexcept>
#include <string>
#include <utility>

namespace hs::app
{
std::shared_ptr<const StaticRenderScene> WorldTransportScene(
    const SelectedGeneration &generation, std::uint64_t seed)
{
    std::filesystem::path layout_path;
    const auto required = generation.Require("game-data/arena-layout", layout_path);
    if (!required) throw std::runtime_error(std::string(required.Message()));
    const auto arena = content::DecodeArenaLayoutPayload(asset_pipeline::ReadBytes(layout_path));
    auto layout = BuildEnvironmentLayout(arena.half_extent, arena.boundary,
        std::span(arena.obstacles).first(arena.obstacle_count), arena.props, seed);
    if (layout.eligible_static_members.empty())
        throw std::runtime_error("production arena has no HLOD eligible static members");
    auto scene = std::make_unique<StaticRenderSceneStorage>();
    scene->content_generation_id = generation.id;
    scene->scene_asset_id = MakeAssetId("render/hlod/arena.shl1");
    scene->layout_abi = layout.abi;
    scene->eligible_layout_digest = layout.eligible_digest;
    for (const auto &member : layout.eligible_static_members)
        scene->eligible_static_members.push_back({member.stable_id, member.object_id, member.instance_index});
    scene->instances = std::move(layout.instances);
    return FreezeStaticRenderScene(std::move(scene));
}
}
