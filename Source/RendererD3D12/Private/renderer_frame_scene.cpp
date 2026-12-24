#include "renderer_frame_scene.hpp"

#include "renderer_frame_stages.hpp"
#include "renderer_frame_visibility.hpp"
#include "renderer_geometry_demand.hpp"
#include "renderer_grass_benders.hpp"
#include "renderer_instance_order.hpp"
#include "renderer_quality.hpp"
#include "renderer_scene_sample.hpp"
#include "renderer_skin_ranges.hpp"
#include "renderer_vfx_upload.hpp"
#include "visibility_encoding.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <ranges>

namespace hs
{
namespace
{
float ComputeMonsterVerticalOffset(const MonsterAsset &asset, CharacterAnimationClip clip,
    float normalized_time, float scale_y) noexcept
{
    float offset = asset.ground_offset * scale_y;
    const auto clip_index = static_cast<std::size_t>(clip);
    if (!asset.interval_lookup_valid || clip_index >= asset.clip_meta.size() ||
        !std::isfinite(normalized_time) || !std::isfinite(scale_y) || scale_y <= 0.0f)
        return offset;
    const auto meta = asset.clip_meta[clip_index];
    if (meta.y == 0u) return offset;
    const float frame_pos = std::clamp(normalized_time, 0.0f, 1.0f) * static_cast<float>(meta.y - 1u);
    const auto f0 = std::min(static_cast<std::uint32_t>(std::floor(frame_pos)), meta.y - 1u);
    const auto f1 = std::min(f0 + 1u, meta.y - 1u);
    const float frac = frame_pos - static_cast<float>(f0);
    const auto *b0 = asset.IntervalBound(0, clip, f0);
    const auto *b1 = asset.IntervalBound(0, clip, f1);
    if (b0 && b1)
    {
        const float interp_min_y = b0->minimum[1] + (b1->minimum[1] - b0->minimum[1]) * frac;
        const float sink = -(interp_min_y + asset.ground_offset);
        if (sink > 0.0f) offset += sink * scale_y;
    }
    return offset;
}

using SkinCullVec = std::array<double, 3>;

double SkinCullDot(SkinCullVec a, SkinCullVec b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

SkinCullVec SkinCullCross(SkinCullVec a, SkinCullVec b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

struct SkinCullView
{
    SkinCullVec eye{}, target{}, forward{}, right{}, vertical{};
    double tangent_x{}, tangent_y{}, side_x{}, side_y{}, near_plane{}, far_plane{};
    bool valid{};
};

struct SkinCullViews
{
    static constexpr std::size_t kInlineCapacity = 4;
    std::array<SkinCullView, kInlineCapacity> inline_views{};
    std::size_t inline_count{};
    std::vector<SkinCullView> overflow_views;
    SkinCullVec sun_right{}, sun_vertical{};
    bool views_valid{}, sun_valid{};

    void Reserve(std::size_t count)
    {
        if (count > kInlineCapacity) overflow_views.reserve(count);
    }

    SkinCullView &EmplaceView()
    {
        if (overflow_views.empty() && inline_count < kInlineCapacity)
            return inline_views[inline_count++];
        if (overflow_views.empty() && inline_count == kInlineCapacity)
        {
            overflow_views.assign(inline_views.begin(), inline_views.end());
            inline_count = 0;
        }
        return overflow_views.emplace_back();
    }

    std::span<const SkinCullView> Views() const noexcept
    {
        return overflow_views.empty()
            ? std::span<const SkinCullView>(inline_views.data(), inline_count)
            : std::span<const SkinCullView>(overflow_views);
    }
};

SkinCullViews PrepareSkinCullViews(const SkinCullInputs &inputs)
{
    SkinCullViews cull;
    cull.views_valid = true;
    cull.Reserve(inputs.views.size());
    for (const auto &consumer : inputs.views)
    {
        auto &basis = cull.EmplaceView();
        basis.near_plane = consumer.near_plane;
        basis.far_plane = consumer.far_plane;
        if (consumer.render_active.width == 0 || consumer.render_active.height == 0 ||
            !std::isfinite(consumer.near_plane) || !std::isfinite(consumer.far_plane) ||
            consumer.near_plane <= 0 || consumer.far_plane <= consumer.near_plane)
        {
            basis.valid = false;
            cull.views_valid = false;
            continue;
        }
        basis.eye = {consumer.camera.position.x, consumer.camera.position.y, consumer.camera.position.z};
        basis.target = {consumer.camera.target.x, consumer.camera.target.y, consumer.camera.target.z};
        const SkinCullVec up{consumer.camera.up.x, consumer.camera.up.y, consumer.camera.up.z};
        basis.forward = {basis.target[0] - basis.eye[0], basis.target[1] - basis.eye[1],
            basis.target[2] - basis.eye[2]};
        const double forward_length = std::sqrt(SkinCullDot(basis.forward, basis.forward));
        if (!std::isfinite(forward_length) || forward_length <= 0)
        {
            basis.valid = false;
            cull.views_valid = false;
            continue;
        }
        for (auto &value : basis.forward) value /= forward_length;
        basis.right = SkinCullCross(up, basis.forward);
        const double right_length = std::sqrt(SkinCullDot(basis.right, basis.right));
        if (!std::isfinite(right_length) || right_length <= 0)
        {
            basis.valid = false;
            cull.views_valid = false;
            continue;
        }
        for (auto &value : basis.right) value /= right_length;
        basis.vertical = SkinCullCross(basis.forward, basis.right);
        basis.tangent_y = std::tan(double(consumer.camera.vertical_fov_degrees) * std::numbers::pi / 360.0);
        basis.tangent_x = basis.tangent_y * double(consumer.render_active.width) /
            double(consumer.render_active.height);
        basis.valid = std::isfinite(basis.tangent_x) && std::isfinite(basis.tangent_y) &&
            basis.tangent_x > 0 && basis.tangent_y > 0;
        basis.side_x = std::hypot(1.0, basis.tangent_x);
        basis.side_y = std::hypot(1.0, basis.tangent_y);
        cull.views_valid &= basis.valid;
    }
    SkinCullVec sun{inputs.sun_direction.x, inputs.sun_direction.y, inputs.sun_direction.z};
    const double sun_length = std::sqrt(SkinCullDot(sun, sun));
    cull.sun_valid = std::isfinite(sun_length) && sun_length > 0;
    if (cull.sun_valid)
    {
        for (auto &value : sun) value /= sun_length;
        const SkinCullVec sun_up = std::abs(sun[1]) > 0.99 ? SkinCullVec{0, 0, 1} : SkinCullVec{0, 1, 0};
        cull.sun_right = SkinCullCross(sun_up, sun);
        const double sun_right_length = std::sqrt(SkinCullDot(cull.sun_right, cull.sun_right));
        cull.sun_valid = std::isfinite(sun_right_length) && sun_right_length > 0;
        if (cull.sun_valid)
        {
            for (auto &value : cull.sun_right) value /= sun_right_length;
            cull.sun_vertical = SkinCullCross(sun, cull.sun_right);
        }
    }
    return cull;
}

bool IntersectsSkinCullViews(const SkinCullInputs &inputs, const SkinCullViews &cull, Float3 center,
    float vertical_offset, float radius)
{
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z) ||
        !std::isfinite(radius) || inputs.views.empty() ||
        !std::isfinite(inputs.shadow_distance) || inputs.shadow_distance <= 0) return true;
    if (!cull.views_valid) return true;
    for (const auto &basis : cull.Views())
    {
        const SkinCullVec point{center.x, double(center.y) + vertical_offset, center.z};
        const SkinCullVec delta{point[0] - basis.eye[0], point[1] - basis.eye[1], point[2] - basis.eye[2]};
        const double depth = SkinCullDot(delta, basis.forward);
        const double x = SkinCullDot(delta, basis.right), y = SkinCullDot(delta, basis.vertical);
        const double safe_radius = double(radius) + 2.0 + 0.0001 * std::sqrt(SkinCullDot(delta, delta));
        if (!std::isfinite(safe_radius)) return true;
        const bool camera_outside = depth + safe_radius < basis.near_plane ||
            depth - safe_radius > basis.far_plane ||
            std::abs(x) > depth * basis.tangent_x + safe_radius * basis.side_x ||
            std::abs(y) > depth * basis.tangent_y + safe_radius * basis.side_y;
        if (!camera_outside) return true;
        if (!cull.sun_valid) return true;
        const SkinCullVec shadow_delta{point[0] - basis.target[0], point[1] - basis.target[1],
            point[2] - basis.target[2]};
        const double half_extent = double(inputs.shadow_distance) * 0.5 + safe_radius + 2.0 +
            double(inputs.shadow_distance) / inputs.csm_resolution;
        if (!std::isfinite(half_extent) || half_extent <= 0 ||
            (std::abs(SkinCullDot(shadow_delta, cull.sun_right)) <= half_extent &&
             std::abs(SkinCullDot(shadow_delta, cull.sun_vertical)) <= half_extent))
            return true;
    }
    const SkinCullVec world_center{center.x, double(center.y) + vertical_offset, center.z};
    for (const auto &light : inputs.local_shadow_consumers)
    {
        const double distance = std::hypot(world_center[0] - light.center[0],
            world_center[1] - light.center[1], world_center[2] - light.center[2]);
        if (!std::isfinite(distance) || distance <= light.far_plane + radius + light.emitter_bound)
            return true;
    }
    return false;
}

constexpr std::size_t AlignUpload(std::size_t offset)
{
    return (offset + 255u) & ~std::size_t{255u};
}
}

float PackSurfaceSlope(Float2 slope) noexcept
{
    if (slope.x == 0.0f && slope.y == 0.0f) return 0.0f;
    const auto pack_axis = [](float v) noexcept -> std::uint32_t {
        const float clamped = std::clamp(v, -2.0f, 2.0f);
        return static_cast<std::uint32_t>(
            std::clamp(static_cast<int>(std::lround(clamped * 8000.0f)) + 16000, 0, 32000));
    };
    return std::bit_cast<float>(pack_axis(slope.x) | (pack_axis(slope.y) << 16u));
}

GrassContactFrame WriteGrassContactConstants(const GrassContactInputs &inputs, FrameConstants &constants)
{
    const auto grass_benders = SelectGrassBenders(inputs.player, inputs.monsters);
    const std::uint32_t actor_count = grass_benders.count;
    for (std::size_t index = 0; index < actor_count; ++index)
    {
        const auto &actor = *grass_benders.instances[index];
        const auto radius = (index == 0u ? 0.5f : 0.65f) * std::max(std::abs(actor.scale.x), std::abs(actor.scale.z));
        const float torso_factor = index == 0u ? 0.95f
            : (actor.mesh <= RenderMesh::MonsterSuicide ? 0.45f : 0.85f);
        const float torso_y = actor.position.y + torso_factor * std::max(std::abs(actor.scale.y), 0.5f);
        constants.grass_benders[index] = {actor.position.x, torso_y, actor.position.z, std::max(radius, 0.1f)};
    }
    constants.grass_bender_count = {actor_count, 0, 0, 0};
    constants.previous_grass_benders = inputs.previous_benders;
    constants.previous_grass_state = inputs.previous_state;
    if (inputs.previous_reset) constants.previous_grass_state.z = 0.0f;
    const auto current_grass_grid = BuildGrassBenderGrid(std::span{constants.grass_benders}.first(actor_count));
    const auto previous_grass_count = constants.previous_grass_state.z > 0.5f
        ? std::min(32u, static_cast<std::uint32_t>(constants.previous_grass_state.y)) : 0u;
    const auto previous_grass_grid = BuildGrassBenderGrid(
        std::span{constants.previous_grass_benders}.first(previous_grass_count));
    const auto store_grass_grid = [](const GrassBenderGrid &grid,
        DirectX::XMFLOAT4 &descriptor, std::array<DirectX::XMUINT4, 16> &masks) {
        descriptor = {grid.world_to_cell.x, grid.world_to_cell.y, grid.world_to_cell.z, grid.world_to_cell.w};
        for (std::size_t i = 0; i != masks.size(); ++i)
            masks[i] = {grid.masks[i][0], grid.masks[i][1], grid.masks[i][2], grid.masks[i][3]};
    };
    store_grass_grid(current_grass_grid, constants.grass_bender_grid, constants.grass_bender_masks);
    store_grass_grid(previous_grass_grid, constants.previous_grass_bender_grid, constants.previous_grass_bender_masks);
    const auto ripples = CollectRipples(inputs.ripples, inputs.simulation_time);
    std::ranges::transform(ripples.ripples, constants.ripples.begin(),
        [](const Float4 &ripple) { return DirectX::XMFLOAT4{ripple.x, ripple.y, ripple.z, ripple.w}; });
    store_grass_grid(ripples.grid, constants.ripple_grid, constants.ripple_masks);
    GrassContactFrame frame{
        .contact_restart = inputs.new_session || !inputs.contact_time || inputs.simulation_time < *inputs.contact_time};
    frame.advance_contact = inputs.player && inputs.main_view;
    constants.contact_window = {0, 0, 0, static_cast<std::int32_t>(ripples.count)};
    if (inputs.player && (inputs.main_view || !frame.contact_restart))
    {
        const auto &player = *inputs.player;
        const float step = frame.contact_restart ? 0.0f : std::min(.1f,
            std::chrono::duration<float>(inputs.simulation_time - *inputs.contact_time).count());
        Float2 travel{};
        if (step > 0.0f)
        {
            travel = {player.position.x - inputs.contact_position.x, player.position.z - inputs.contact_position.y};
            const float distance = std::hypot(travel.x, travel.y);
            const float follow = distance > 1e-5f ? std::min(1.0f, distance / step / 1.5f) / distance : 0.0f;
            travel = {travel.x * follow, travel.y * follow};
        }
        constexpr float kGrassCellMetres = .1f;
        constants.contact_body = {player.position.x, player.position.y, player.position.z, player.yaw};
        constants.contact_scale = {player.scale.x, player.scale.y, player.scale.z, inputs.player_ground_offset};
        constants.contact_step = {travel.x, travel.y,
            std::chrono::duration<float>(inputs.simulation_time).count(), step};
        constants.contact_window.x = static_cast<std::int32_t>(std::floor(player.position.x / kGrassCellMetres));
        constants.contact_window.y = static_cast<std::int32_t>(std::floor(player.position.z / kGrassCellMetres));
        constants.contact_window.z = 1;
    }
    constexpr float kMaximumWindLean = 0.141f, kMaximumTrampledReach = 0.84f;
    const float grass_horizontal_radius = kMaximumWindLean + (actor_count ? kMaximumTrampledReach : 0.0f);
    frame.visibility_radius = std::hypot(grass_horizontal_radius, 0.25f);
    return frame;
}

void CollectMonsterProjections(const MonsterProjectionInputs &inputs, std::vector<MonsterProjection> &projections)
{
    projections.clear();
    for (std::size_t source_index = 0; source_index < inputs.instances.size(); ++source_index)
    {
        const auto &source = inputs.instances[source_index];
        if (!IsMonsterMesh(source.mesh)) continue;
        const auto &asset = inputs.assets[static_cast<std::size_t>(source.mesh) -
            static_cast<std::size_t>(RenderMesh::MonsterMelee)];
        if (asset.geometry_lods.size() < 2 || asset.geometry_lods.size() > 3 ||
            !asset.interval_lookup_valid ||
            asset.deformation_flags != render_data::kMonsterBoundsPositionEnclosure) continue;
        const auto *pose = inputs.poses_by_source[inputs.original_source_ordinals[source_index]];
        if (source.animation_clip_id.value != 0 ||
            (pose && (pose->secondary_weight != 0.0f || pose->upper_body_weight != 0.0f)))
            continue;
        const auto clip = pose ? pose->clip : CharacterAnimationClip::Idle;
        const float time = pose ? pose->normalized_time : 0.0f;
        const auto clip_index = static_cast<std::size_t>(clip);
        if (clip_index >= asset.clip_meta.size() || !std::isfinite(time) ||
            !std::isfinite(source.scale.x) || !std::isfinite(source.scale.y) ||
            !std::isfinite(source.scale.z)) continue;
        const auto meta = asset.clip_meta[clip_index];
        if (meta.y == 0 || meta.w != asset.bone_count || asset.bone_count == 0 ||
            meta.x % asset.bone_count != 0) continue;
        const auto frame_position = std::clamp(time, 0.0f, 1.0f) * float(meta.y - 1u);
        const auto frame_index = std::min(static_cast<std::uint32_t>(std::floor(frame_position)), meta.y - 1u);
        const auto &extent = asset.interval_maximum_extent;
        const bool bounds_qualified = asset.IntervalBound(0, clip, frame_index) != nullptr;
        const double world_scale = std::max({std::abs(double(source.scale.x)),
            std::abs(double(source.scale.y)), std::abs(double(source.scale.z))});
        const double radius = std::hypot(extent[0] * std::abs(double(source.scale.x)),
            extent[1] * std::abs(double(source.scale.y)),
            extent[2] * std::abs(double(source.scale.z))) * 1.0011 + 0.001;
        const MonsterLodWorldSphere sphere{{source.position.x,
            source.position.y + ComputeMonsterVerticalOffset(asset, clip, time, source.scale.y),
            source.position.z}, radius, bounds_qualified};
        auto projection = PrepareMonsterLodProjection(sphere, inputs.consumers);
        if (!std::isfinite(world_scale) || world_scale <= 0) projection.valid = false;
        projections.push_back({projection, world_scale, source_index});
    }
}

void SelectMonsterLods(const MonsterLodSelectionInputs &inputs, std::span<std::uint16_t> selected_lods)
{
    std::array<std::uint32_t, 6> resident_masks{};
    for (std::size_t family = 0; family < resident_masks.size(); ++family)
    {
        const auto &asset = inputs.assets[family];
        auto &mask = resident_masks[family];
        mask = 1u;
        for (std::size_t lod = 1; lod < asset.geometry_lods.size() && lod <= 2; ++lod)
        {
            const auto &page = inputs.reduced_geometry[family][lod - 1u];
            const auto &expected = asset.geometry_lods[lod];
            if (page.page_slot == kMonsterReducedGeometryPage + family * 2u + lod - 1u &&
                page.storage.resource && page.residency && inputs.residency.Contains(page.residency) &&
                page.generation != 0 && page.metadata.lod == lod &&
                page.metadata.error_method_abi == expected.error_method_abi &&
                page.vertex_count == expected.vertex_count && page.index_count == expected.index_count &&
                page.source_asset.value != 0)
                mask |= 1u << lod;
        }
    }
    for (const auto &prepared : inputs.projections)
    {
        const auto source_index = prepared.source_index;
        const auto &source = inputs.instances[source_index];
        const auto family = static_cast<std::size_t>(source.mesh) -
            static_cast<std::size_t>(RenderMesh::MonsterMelee);
        const auto &asset = inputs.assets[family];
        auto projection = prepared.projection;
        const double world_scale = prepared.world_scale;
        auto selected = SelectMonsterLod(asset.geometry_lods, resident_masks[family],
            static_cast<float>(world_scale), projection);
        const auto key = MakeRenderSceneInstanceKey(source.stable_id, inputs.original_source_ordinals[source_index]);
        if (selected && inputs.previous_skin)
        {
            std::uint16_t previous_lod{};
            if (const auto *previous = inputs.previous_skin->Find(key))
                for (std::uint16_t lod = 1; lod < asset.geometry_lods.size(); ++lod)
                {
                    const auto &page = inputs.reduced_geometry[family][lod - 1u];
                    if (previous->geometry_identity == ((std::uint64_t(page.generation) << 32u) | page.page_slot))
                        previous_lod = lod;
                }
            if (selected > previous_lod)
            {
                projection.maximum_normalized_projection *= 1.25;
                selected = SelectMonsterLod(asset.geometry_lods, resident_masks[family],
                    static_cast<float>(world_scale), projection);
            }
        }
        selected_lods[source_index] = selected;
    }
}

Result PrepareDynamicSkins(const DynamicSkinInputs &inputs, SkinCache &history,
    DynamicSkinRows &rows, std::span<GpuInstance> gpu_instances, SkinVertexRanges &ranges)
{
    history.BeginFrame(inputs.history_reset);
    static_assert(sizeof(Vertex) == 76 && SkinVertexRanges::kVertexBytes == 36);
    const auto instance_count = inputs.instances.size();
    rows.offsets.assign(instance_count, 0);
    rows.previous_offsets.assign(instance_count, 0);
    rows.vertex_counts.assign(instance_count, 0);
    rows.geometry_ids.assign(instance_count, 0);
    rows.pose_flags.assign(instance_count, 0);
    rows.pose_times.assign(instance_count, 1.0f);
    rows.history.assign(instance_count, 0);
    rows.cooked_bounds.assign(instance_count, 0);
    rows.needed.assign(instance_count, 0);
    rows.canonical_inputs.resize(instance_count);
    rows.slots.assign(instance_count, std::numeric_limits<std::uint32_t>::max());
    const auto cull_views = PrepareSkinCullViews(inputs.cull);
    for (std::size_t index = 0; index < instance_count; ++index)
    {
        const auto &source = inputs.instances[index];
        const auto source_index = inputs.ordered_source_indices[index];
        const bool environment = render_data::IsEnvironmentMesh(source.mesh);
        auto position = source.position;
        auto yaw_value = source.yaw;
        auto vertical_offset = environment ? 0.0f : source.mesh == RenderMesh::Archer
                                         ? inputs.archer_ground_offset * source.scale.y
                                         : IsMonsterMesh(source.mesh)
                                             ? inputs.monster_assets[static_cast<std::size_t>(
                                                   static_cast<std::uint32_t>(source.mesh) -
                                                   static_cast<std::uint32_t>(RenderMesh::MonsterMelee))]
                                                   .ground_offset * source.scale.y
                                             : source.scale.y * 0.5f;
        const auto mesh = PackGpuInstanceMesh(source.mesh, source.environment_variant);
        float animation_time = UsesTerrainSection(source.mesh)
            ? std::bit_cast<float>(DynamicTerrainSectionIndex(inputs.terrain_sections,
                  inputs.static_terrain_section_count, source_index, source))
            : (source.mesh == RenderMesh::Grass || source.mesh == RenderMesh::GroundDetail
                          ? PackSurfaceSlope(source.surface_slope) : 0.0f);
        const AnimationPoseRef *skin_pose = nullptr;
        RenderPoseKey pose_key{};
        if (source.mesh == RenderMesh::Archer) skin_pose = &inputs.archer_pose(index);
        if (IsMonsterMesh(source.mesh))
            skin_pose = inputs.poses_by_source[inputs.original_source_ordinals[source_index]];
        float conservative_radius = 1.0f;
        if (environment)
        {
            conservative_radius =
                inputs.environment_variant_radii[render_data::EnvironmentGeometryOrdinal(
                    source.mesh, source.environment_variant)] *
                std::max({std::abs(source.scale.x), std::abs(source.scale.y),
                          std::abs(source.scale.z)});
        }
        else if (source.mesh == RenderMesh::Archer || IsMonsterMesh(source.mesh))
        {
            const auto key = MakeRenderSceneInstanceKey(
                source.stable_id, inputs.original_source_ordinals[source_index]);
            const auto skin = history.Resolve(
                key, source, skin_pose,
                source.mesh == RenderMesh::Archer ? 1.75f : 1.5f);
            pose_key = skin.current_pose;
            conservative_radius = skin.conservative_radius;
            const auto monster_family = static_cast<std::uint32_t>(source.mesh) -
                static_cast<std::uint32_t>(RenderMesh::MonsterMelee);
            const auto selected_lod = inputs.ordered_lods[index];
            const GeometryPageGpu *skin_geometry = source.mesh == RenderMesh::Archer
                ? &inputs.archer_geometry
                : selected_lod == 0 ? static_cast<const GeometryPageGpu *>(&inputs.monster_assets[monster_family])
                : &inputs.monster_reduced_geometry[monster_family][selected_lod - 1u];
            const auto vertex_count = skin_geometry->vertex_count;
            const auto geometry_identity = (std::uint64_t(skin_geometry->generation) << 32u) | skin_geometry->page_slot;
            rows.geometry_ids[index] = geometry_identity;
            if (IsMonsterMesh(source.mesh))
            {
                rows.pose_flags[index] =
                    static_cast<std::uint32_t>(skin.current_clip) << kInstanceMeshVariantShift;
                rows.pose_times[index] = skin.current_time;
                const auto &asset = inputs.monster_assets[monster_family];
                vertical_offset = ComputeMonsterVerticalOffset(
                    asset, skin.current_clip, skin.current_time, source.scale.y);
                const auto clip = static_cast<std::size_t>(skin.current_clip);
                if (asset.deformation_flags == render_data::kMonsterBoundsPositionEnclosure &&
                    source.animation_clip_id.value == 0 &&
                    (!skin_pose || (skin_pose->secondary_weight == 0.0f &&
                        skin_pose->upper_body_weight == 0.0f)) &&
                    selected_lod < asset.geometry_lods.size() &&
                    (asset.geometry_lods[selected_lod].flags & render_data::kGeometryFlagSkinned) != 0 &&
                    asset.geometry_lods[selected_lod].vertex_count == skin_geometry->vertex_count &&
                    clip < asset.clip_meta.size() &&
                    std::isfinite(skin.current_time) &&
                    std::isfinite(source.scale.x) && std::isfinite(source.scale.y) &&
                    std::isfinite(source.scale.z))
                {
                    const auto meta = asset.clip_meta[clip];
                    if (meta.y != 0)
                    {
                        const auto frame_position = std::clamp(skin.current_time, 0.0f, 1.0f) *
                            static_cast<float>(meta.y - 1u);
                        const auto frame_index = std::min(static_cast<std::uint32_t>(std::floor(frame_position)), meta.y - 1u);
                        const auto *bound = asset.IntervalBound(selected_lod, skin.current_clip, frame_index);
                        if (bound)
                        {
                            std::array<double, 3> extent{};
                            const std::array<double, 3> scale{source.scale.x, source.scale.y, source.scale.z};
                            for (std::size_t axis = 0; axis < 3; ++axis)
                            {
                                extent[axis] = std::max(std::abs(double(bound->minimum[axis])),
                                    std::abs(double(bound->maximum[axis]))) *
                                    std::abs(scale[axis]);
                            }
                            const double radius = std::hypot(extent[0], extent[1], extent[2]) * 1.0011 + 0.001;
                            if (std::isfinite(radius) && radius < FLT_MAX / 2)
                            {
                                conservative_radius = std::max(conservative_radius,
                                    std::nextafter(static_cast<float>(radius), FLT_MAX));
                                rows.cooked_bounds[index] = 1;
                            }
                        }
                    }
                }
            }
            const bool attached_skin_consumer = source.stable_id != 0 &&
                std::ranges::binary_search(inputs.attachment_ids, source.stable_id);
            const bool needed = !rows.cooked_bounds[index] || inputs.non_view_consumer ||
                attached_skin_consumer ||
                IntersectsSkinCullViews(inputs.cull, cull_views, position, vertical_offset, conservative_radius);
#ifndef NDEBUG
            if (!needed)
                assert(IsMonsterMesh(source.mesh) && rows.cooked_bounds[index] &&
                    !inputs.non_view_consumer && !attached_skin_consumer);
#endif
            if (needed)
            {
                rows.needed[index] = 1;
                SkinVertexRange range;
                const bool has_range = ranges.Resolve(key, vertex_count, range, geometry_identity);
                if (vertex_count >= (1u << 20u))
                    return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                        "Skin cache vertex range exceeds shader addressing.");
                if (!has_range)
                    return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                        "Skin cache vertex range conflicts with its instance.");
                rows.offsets[index] = range.offset;
                rows.vertex_counts[index] = range.count;
                const auto *previous_range = inputs.previous_ranges ? inputs.previous_ranges->Find(key) : nullptr;
                rows.history[index] = skin.history_valid && previous_range &&
                    previous_range->count == vertex_count &&
                    previous_range->geometry_identity == geometry_identity &&
                    SkinVertexRangeFits(previous_range->offset, vertex_count, inputs.previous_vertex_stride,
                        inputs.previous_vertex_bytes) ? 1u : 0u;
                if (rows.history[index])
                    rows.previous_offsets[index] = previous_range->offset;
            }
        }
        else pose_key = MakeRenderPoseKey(source, nullptr);
        gpu_instances[index] = {{position.x, position.y + vertical_offset, position.z,
                                 conservative_radius},
                                {source.scale.x, source.scale.y, source.scale.z, 1.0f},
                                source.color_rgba,
                                mesh,
                                yaw_value,
                                animation_time};
        rows.canonical_inputs[index] = {
            pose_key, MakeRenderContentKey(source),
            rows.geometry_ids[index], source.revisions.transform,
            source.revisions.material, source.status_visual_mask};
    }
    return Result::Success();
}

Result ReconcileDynamicScene(const DynamicSceneReconcileInputs &inputs, PersistentGpuSceneSlots &slots,
    DynamicSkinRows &rows, std::span<GpuStaticDrawRef> draw_refs, DynamicSceneReconcile &reconcile)
{
    slots.BeginFrame(inputs.new_session);
    const auto &previous = inputs.previous_identities;
    for (std::size_t index = 0; index < inputs.instances.size(); ++index)
    {
        const auto &source = inputs.instances[index];
        const auto environment = render_data::IsEnvironmentMesh(source.mesh);
        const auto monster = IsMonsterMesh(source.mesh);
        const auto skinned = rows.needed[index] != 0;
        GpuSceneMetadata scene_metadata{
            source.asset_id.value,
            source.material_id.value,
            std::numeric_limits<std::uint32_t>::max(),
            skinned ? render_data::kDrawCachedSkin : 0u,
            0u,
            inputs.entity_surfaces.InstancePayload(source.stable_id),
            rows.offsets[index], rows.previous_offsets[index],
            SkinVertexRanges::kVertexBytes,
            inputs.previous_skin_vertex_stride};
        GpuSceneSkinEntry view_skin{
            scene_metadata.skin_index, scene_metadata.skin_flags,
            scene_metadata.skin_vertex_offset, scene_metadata.previous_skin_vertex_offset,
            scene_metadata.skin_vertex_stride, scene_metadata.previous_skin_vertex_stride};
        scene_metadata.previous_skin_vertex_offset = 0;
        scene_metadata.previous_skin_vertex_stride = SkinVertexRanges::kVertexBytes;
        const auto &current_instance = inputs.gpu_instances[index];
        const auto slot = slots.Upsert(
            MakeRenderSceneInstanceKey(source.stable_id,
                inputs.original_source_ordinals[inputs.ordered_source_indices[index]]),
            current_instance, scene_metadata, rows.canonical_inputs[index]);
        if (slot.conflict)
            return Result::Failure(
                ErrorCode::InvalidState, "hs_renderer_d3d12",
                "A stable render instance produced conflicting persistent GPU payloads.");
        view_skin.skin_index = skinned ? slot.index : std::numeric_limits<std::uint32_t>::max();
        std::memcpy(inputs.view_skins + slot.index * sizeof(GpuSceneSkinEntry), &view_skin, sizeof(view_skin));
        if (skinned)
        {
            rows.slots[index] = slot.index;
            reconcile.have_skinned_instances = true;
        }
        const bool continuous_motion = slot.index < previous.size() &&
            previous[slot.index].generation == slot.generation &&
            previous[slot.index].motion_epoch == source.motion_epoch;
        auto draw_flags = environment ? 0u : rows.pose_flags[index];
        if (skinned) draw_flags |= render_data::kDrawCachedSkin;
        if (rows.cooked_bounds[index]) draw_flags |= render_data::kDrawCookedSkinBounds;
        if (render_data::HasEnvironmentWind(source.mesh, source.environment_variant) && continuous_motion &&
            previous[slot.index].mesh == current_instance.mesh)
            draw_flags |= render_data::kDrawWindHistory;
        if (skinned && rows.history[index] && continuous_motion)
            draw_flags |= render_data::kDrawCachedSkinHistory;
        draw_refs[index] = {
            slot.index,
            draw_flags,
            environment ? 1.0f : (monster ? rows.pose_times[index] : 1.0f),
            slot.generation};
        reconcile.reads_previous_instance_scene |=
            (draw_flags & (render_data::kDrawCachedSkinHistory | render_data::kDrawWindHistory)) != 0;
    }
    slots.EndFrame();
    return Result::Success();
}

Result BuildStaticDrawData(const StaticDrawInputs &inputs, StaticDrawData &draws)
{
    std::array<std::vector<GpuStaticDrawRef>, kEnvironmentVisibilityBucketCount> static_environment_buckets;
    std::array<std::vector<GeometryDemandPoint>, kEnvironmentMaterialNames.size()> demand_points;
    std::vector<GpuStaticDrawRef> static_ground_bucket;
    for (std::size_t index = 0; index < inputs.instances.size(); ++index)
    {
        const auto &source = inputs.instances[index];
        const auto instance_index = static_cast<std::uint32_t>(index);
        if (render_data::IsEnvironmentMesh(source.mesh))
        {
            if (!RetainDecorativeFoliage(source, index, inputs.foliage_density)) continue;
            const std::size_t ordinal = render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant);
            const auto base = ordinal * 3;
            static_environment_buckets[base].push_back({instance_index, 0, 1.0f, inputs.generation});
            demand_points[ordinal].push_back({{source.position.x, source.position.y, source.position.z},
                std::max({std::abs(source.scale.x), std::abs(source.scale.y), std::abs(source.scale.z)}),
                instance_index, render_data::HasEnvironmentWind(source.mesh, source.environment_variant)});
        }
        else if (source.mesh == RenderMesh::Ground || source.mesh == RenderMesh::DirtPatch)
            static_ground_bucket.push_back({instance_index, 0, 1.0f, inputs.generation});
        else
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                                   "Unsupported mesh in static scene.");
    }
    for (std::size_t asset = 0; asset < static_environment_buckets.size(); asset += 3)
    {
        const auto &bucket = static_environment_buckets[asset];
        const auto begin = draws.refs.size();
        draws.refs.insert(draws.refs.end(), bucket.begin(), bucket.end());
        for (std::size_t lod = 0; lod < 3; ++lod)
            draws.ranges[asset + lod] = {begin, bucket.size()};
        draws.geometry_demand_cells[EnvironmentBucketOrdinal(asset)] = BuildGeometryDemandCells(demand_points[EnvironmentBucketOrdinal(asset)]);
    }
    draws.ground_range = {draws.refs.size(), static_ground_bucket.size()};
    draws.refs.insert(draws.refs.end(), static_ground_bucket.begin(), static_ground_bucket.end());
    draws.leaf_count = draws.refs.size();
    draws.shadow_bases.resize(draws.leaf_count);
    draws.shadow_keys.reserve(draws.leaf_count);
    for (const auto &reference : draws.refs)
    {
        const auto &source = inputs.instances[reference.instance_index];
        draws.shadow_keys.emplace_back(true, source.stable_id,
            source.stable_id == 0 ? reference.instance_index + 1u : 0u);
    }
    draws.foliage_density = inputs.foliage_density;
    draws.valid = true;
    return Result::Success();
}

VfxLayerBatches PackVfxBatches(std::span<const VfxEmitterInput> emitters, VfxElementBatch *batches)
{
    VfxLayerBatches layers{};
    std::uint32_t written{};
    std::size_t emitter{};
    for (std::size_t layer = 0; layer < kVfxLayerCount; ++layer)
    {
        VfxElementBatch open;
        for (; emitter < emitters.size() && std::to_underlying(LayerOf(emitters[emitter].material)) == layer; ++emitter)
        {
            for (std::uint32_t element = 0; element < emitters[emitter].count;)
            {
                if (open.count == 0) open = {static_cast<std::uint32_t>(emitter), element, 0};
                const auto taken = std::min(HS_VFX_BATCH_ELEMENTS - open.count, emitters[emitter].count - element);
                open.count += taken;
                element += taken;
                if (open.count < HS_VFX_BATCH_ELEMENTS) continue;
                if (batches) batches[written] = open;
                ++written;
                open = {};
            }
        }
        if (open.count != 0)
        {
            if (batches) batches[written] = open;
            ++written;
        }
        layers[layer + 1] = written;
    }
    return layers;
}

Result PlanFrameUpload(const FrameUploadInputs &inputs, FrameUploadLayout &layout)
{
    constexpr auto kSizeMax = std::numeric_limits<std::size_t>::max();
    // Reconciling the scene can append one slot per instance to those already allocated.
    const auto scene_slots = inputs.instance_count + inputs.dynamic_slot_count;
    if (scene_slots >
        (kSizeMax - kInstanceDataOffset - sizeof(GpuSceneTableHeader) - 255u - inputs.entity_surface_bytes) /
            kGpuSceneSlotPayloadBytes)
        return Result::Failure(
            ErrorCode::InvalidArgument, "hs_renderer_d3d12",
            "Dynamic split GPU scene staging size overflow.");
    layout.dynamic_scene_staging_capacity =
        sizeof(GpuSceneTableHeader) + kGpuSceneSlotPayloadBytes * scene_slots + inputs.entity_surface_bytes;
    layout.emitter_data_offset = AlignUpload(kInstanceDataOffset + layout.dynamic_scene_staging_capacity);
    if (inputs.emitters.size() > (kSizeMax - layout.emitter_data_offset) / sizeof(VfxEmitterInput))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", "Too many VFX emitters.");
    layout.vfx_layer_batches = PackVfxBatches(inputs.emitters, nullptr);
    layout.vfx_batch_offset = AlignUpload(layout.emitter_data_offset +
        sizeof(VfxEmitterInput) * std::max<std::size_t>(inputs.emitters.size(), 1));
    layout.dynamic_ref_data_offset = AlignUpload(layout.vfx_batch_offset +
        sizeof(VfxElementBatch) * std::max<std::size_t>(layout.vfx_layer_batches.back(), 1));
    if (inputs.instance_count > std::numeric_limits<UINT>::max() ||
        inputs.instance_count > (kSizeMax - layout.dynamic_ref_data_offset) / sizeof(GpuStaticDrawRef))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Dynamic draw reference overflow.");
    layout.visibility_range_offset = AlignUpload(layout.dynamic_ref_data_offset +
        sizeof(GpuStaticDrawRef) * std::max<std::size_t>(inputs.instance_count, 1));
    layout.dynamic_visibility_range_offset = layout.visibility_range_offset + sizeof(VisibilityRanges::static_ranges);
    layout.retest_visibility_range_offset =
        layout.dynamic_visibility_range_offset + sizeof(VisibilityRanges::dynamic_ranges);
    layout.archer_palette_data_offset =
        AlignUpload(layout.retest_visibility_range_offset + sizeof(VisibilityRanges::static_ranges));
    if ((inputs.archer_instance_count != 0 && inputs.archer_bone_count == 0) ||
        inputs.archer_bone_count > kMaxCharacterBones ||
        inputs.archer_bone_count > kSizeMax / sizeof(DirectX::XMFLOAT4X4))
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "Archer skeleton exceeds the frame palette ABI.");
    layout.archer_palette_stride =
        static_cast<std::size_t>(inputs.archer_bone_count) * sizeof(DirectX::XMFLOAT4X4);
    if (inputs.archer_instance_count > 0 &&
        layout.archer_palette_stride > kSizeMax / inputs.archer_instance_count)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Archer palette upload size overflow.");
    const auto archer_palette_bytes = layout.archer_palette_bytes =
        layout.archer_palette_stride * inputs.archer_instance_count;
    if (archer_palette_bytes > kSizeMax - 255u ||
        layout.archer_palette_data_offset > kSizeMax - archer_palette_bytes - 255u)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Archer palette upload range overflow.");
    layout.view_skin_data_offset = AlignUpload(layout.archer_palette_data_offset + archer_palette_bytes);
    layout.view_skin_slot_capacity = std::max<std::size_t>(1, inputs.dynamic_slot_count + inputs.instance_count);
    if (layout.view_skin_slot_capacity > UINT32_MAX / sizeof(GpuSceneSkinEntry) ||
        layout.view_skin_data_offset > kSizeMax - layout.view_skin_slot_capacity * sizeof(GpuSceneSkinEntry))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "View skin upload range exceeds its byte-address ABI.");
    layout.required_upload_size =
        layout.view_skin_data_offset + layout.view_skin_slot_capacity * sizeof(GpuSceneSkinEntry);
    return Result::Success();
}

namespace
{
std::size_t EnvironmentMeshIndex(const RenderInstance &source)
{
    return render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant);
}

bool UsesAuthoredMaterial(const RenderInstance &source)
{
    return render_data::IsEnvironmentMesh(source.mesh) || source.mesh == RenderMesh::Ground ||
        source.mesh == RenderMesh::DirtPatch;
}

bool UsesMaskedMaterial(const RendererImpl &renderer, const RenderInstance &source)
{
    return render_data::IsEnvironmentMesh(source.mesh) &&
        renderer.environment_material_variants[render_data::EnvironmentGeometryMaterialOrdinal(
            static_cast<std::uint32_t>(EnvironmentMeshIndex(source)))] ==
            render_data::EnvironmentMaterialVariant::MaskedTwoSided;
}
}

Result PrepareFrameSources(const FrameSetup &setup, FrameTimings &timings, FrameLights &lights)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto &view_input = setup.view_input;
    const auto &vfx = setup.input.vfx;
    const auto &primary_sun = lights.primary_sun;
    auto &prepared_scene = renderer.prepared_scene_package;
    auto &prepared_instances = prepared_scene.instances;
    prepared_scene.poses_by_source.assign(prepared_instances.size(), nullptr);
    for (const auto &pose : setup.input.snapshots.current.poses)
        if (pose.instance_index < setup.input.snapshots.current.instances.size())
            prepared_scene.poses_by_source[pose.instance_index] = &pose;
    const auto retained_vfx_start = timings.clock.Now();
    for (std::size_t index = setup.input.snapshots.current.instances.size(); index < prepared_instances.size(); ++index)
    {
        const auto found = std::ranges::find_if(vfx.entity_surfaces, [&](const auto &command) {
            return command.has_retained_instance &&
                command.render_instance_id == prepared_instances[index].stable_id;
        });
        if (found != vfx.entity_surfaces.end() && found->has_retained_animation_pose)
            prepared_scene.poses_by_source[index] = &found->retained_animation_pose;
    }
    timings.cpu.retained_vfx_us = timings.clock.Since(retained_vfx_start);
    auto &original_ordinals = prepared_scene.original_source_ordinals;
    original_ordinals.resize(prepared_instances.size());
    for (std::size_t index = 0; index < original_ordinals.size(); ++index)
        original_ordinals[index] = static_cast<std::uint32_t>(index);
    prepared_scene.dynamic_terrain.clear();
    for (std::size_t index = 0; index < prepared_instances.size(); ++index)
    {
        auto &source = prepared_instances[index];
        PopulateRenderInstanceIdentity(source);
        if (UsesTerrainSection(source.mesh))
            if (auto r = renderer.AppendDynamicTerrainSection(index, source); !r) return r;
    }
    prepared_scene.view_lights.clear();
    lights.scene = setup.input.snapshots.current.lights;
    prepared_scene.transient_light_ids.clear();
    for (const auto &candidate : lights.scene)
        if (candidate.type == LightType::Directional && (candidate.shadow_flags & kLightShadowRequested) != 0 &&
            (!lights.primary_sun || candidate.stable_id < lights.primary_sun->stable_id)) lights.primary_sun = candidate;
    const double lod_shadow_distance = renderer.config.shadow_distance_m;
    const std::array<double, 3> lod_cascade_extents{
        lod_shadow_distance * double(kShadowCascadeExtentRatios[0]),
        lod_shadow_distance * double(kShadowCascadeExtentRatios[1]),
        lod_shadow_distance * double(kShadowCascadeExtentRatios[2])};
    const double lod_shadow_resolution = CsmShadowResolution(renderer.config.shadow_resolution);
    const auto vsm_extents = VirtualShadowClipmapExtents(renderer.config.shadow_distance_m, view_input.far_plane);
    const double vsm_half_texels = 0.5 * kVirtualShadowInner * std::max(owned_view.virtual_shadows.ActiveVirtualSide(), 1u);
    const bool vsm_active = owned_view.virtual_shadows.AllocatedBytes() != 0;
    const bool local_shadows_active = owned_view.local_shadows.AllocatedBytes() != 0;
    auto &vsm_windows = prepared_scene.vsm_windows;
    auto &csm_windows = prepared_scene.csm_windows;
    vsm_windows.clear();
    csm_windows.clear();
    if (primary_sun)
    {
        const DirectX::XMFLOAT3 sun_direction{primary_sun->direction.x, primary_sun->direction.y,
            primary_sun->direction.z};
        if (vsm_active)
            CollectVsmLodWindows(setup.views, sun_direction, renderer.config.shadow_distance_m,
                [&](ViewId id) -> const VirtualShadowSystem & { return renderer.owned_views.at(id.value)->virtual_shadows; },
                vsm_windows);
        else
            CollectCsmLodWindows(setup.views, sun_direction, renderer.config.shadow_distance_m,
                CsmShadowResolution(renderer.config.shadow_resolution), csm_windows);
    }
    const MonsterLodProjectionInputs monster_projection_inputs{
        setup.views,
        lights.scene,
        {lod_cascade_extents[0] / lod_shadow_resolution,
         lod_cascade_extents[1] / lod_shadow_resolution,
         lod_cascade_extents[2] / lod_shadow_resolution},
        {vsm_extents[0] / vsm_half_texels, vsm_extents[1] / vsm_half_texels, vsm_extents[2] / vsm_half_texels},
        renderer.QualityProfileFor(renderer.config.geometry_quality).geometry_screen_error_px,
        renderer.QualityProfileFor(renderer.config.shadow_quality).local_shadow_resolution,
        primary_sun && !vsm_active, primary_sun && vsm_active, local_shadows_active,
        true, true, vsm_windows, csm_windows};
    const auto monster_consumers = PrepareMonsterLodConsumers(monster_projection_inputs,
        [&](ViewId id) { return renderer.owned_views.at(id.value)->state.output_extent; });
    prepared_scene.monster_lod_consumers_valid = monster_consumers.baseline.valid;
    prepared_scene.vsm_skin_consumer = vsm_active;
    prepared_scene.local_shadow_consumers = monster_consumers.local_lights;
    CollectMonsterProjections({.instances = prepared_scene.instances, .poses_by_source = prepared_scene.poses_by_source,
        .original_source_ordinals = prepared_scene.original_source_ordinals, .assets = renderer.monster_assets,
        .consumers = monster_consumers}, prepared_scene.monster_projections);
    timings.early_scene_prepare_us = timings.clock.Stage();
    return Result::Success();
}

Result OrderFrameInstances(const FrameSetup &setup, FrameHistory &history, FrameCamera &camera)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto &view_input = setup.view_input;
    const auto &snapshot = setup.input.snapshots.current;
    const auto &vfx = setup.input.vfx;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto foliage_density = renderer.QualityProfileFor(renderer.config.foliage_quality).foliage_density;
    history.scene_new_session = snapshot.header.session_id != renderer.render_session_id;
    history.new_session = history.scene_new_session || snapshot.header.session_id != owned_view.view_session_id;
    const auto *last_sample = owned_view.previous_instances.get();
    const bool clock_discontinuity = last_sample &&
        (last_sample->clock_epoch != snapshot.header.clock.epoch ||
         last_sample->clock_mode != snapshot.header.clock.mode ||
         snapshot.header.simulation_time < last_sample->simulation_time);
    history.motion_reset = history.new_session || clock_discontinuity;
    if (history.motion_reset)
    {
        owned_view.temporal_history_valid = false;
        owned_view.hzb_history_valid = false;
        owned_view.previous_submission_valid = false;
    }
    if (!prepared_scene.entity_surfaces.Bytes().empty() &&
        (renderer.material_surface_layouts[kAuthoredMaterialNames.size() + 6].varying_mask & 16u) == 0)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Boss surface effects require the actual monster emission sidecar.");
    const auto camera_vector = [](Float3 p) {
        return DirectX::XMVectorSet(p.x, p.y, p.z, 1);
    };
    camera.eye = camera_vector(view_input.camera.position);
    camera.target = camera_vector(view_input.camera.target);
    camera.distance = DirectX::XMVectorGetX(
        DirectX::XMVector3Length(DirectX::XMVectorSubtract(camera.target, camera.eye)));
    camera.direction = DirectX::XMVector3Normalize(DirectX::XMVectorSubtract(camera.target, camera.eye));
    camera.up = DirectX::XMVectorSet(view_input.camera.up.x, view_input.camera.up.y, view_input.camera.up.z, 0);
    DirectX::XMStoreFloat3(&camera.position, camera.eye);
    const auto &canonical_instances = prepared_scene.instances;
    auto &selected_monster_lods = prepared_scene.selected_lods;
    selected_monster_lods.assign(canonical_instances.size(), 0);
    SelectMonsterLods({.projections = prepared_scene.monster_projections, .instances = canonical_instances,
        .original_source_ordinals = prepared_scene.original_source_ordinals, .assets = renderer.monster_assets,
        .reduced_geometry = renderer.monster_reduced_geometry, .residency = renderer.residency,
        .previous_skin = renderer.canonical_skin_current ? &renderer.canonical_skin_current->vertex_ranges : nullptr},
        selected_monster_lods);
    auto &ordered_instances = prepared_scene.ordered_instances;
    ordered_instances.clear();
    ordered_instances.reserve(canonical_instances.size());
    prepared_scene.ordered_source_indices.reserve(canonical_instances.size());
    auto &lod_order = prepared_scene.order;
    lod_order = BuildRenderInstanceOrderWithMonsterLods(
        canonical_instances, selected_monster_lods, foliage_density, prepared_scene.ordered_source_indices,
        prepared_scene.order_scratch, prepared_scene.original_source_ordinals);
    if (!lod_order) return Result::Failure(ErrorCode::InvalidState,
        "hs_renderer_d3d12", "Monster LOD draw order is invalid.");
    prepared_scene.ordered_lods.clear();
    prepared_scene.ordered_lods.reserve(prepared_scene.ordered_source_indices.size());
    for (const auto source_index : prepared_scene.ordered_source_indices)
    {
        ordered_instances.push_back(canonical_instances[source_index]);
        prepared_scene.ordered_lods.push_back(selected_monster_lods[source_index]);
    }
    auto &attachment_ids = prepared_scene.skin_attachment_ids;
    attachment_ids.clear();
    attachment_ids.reserve(vfx.entity_surfaces.size());
    for (const auto &effect : vfx.entity_surfaces)
        if (effect.render_instance_id) attachment_ids.push_back(effect.render_instance_id);
    std::ranges::sort(attachment_ids);
    attachment_ids.erase(std::unique(attachment_ids.begin(), attachment_ids.end()), attachment_ids.end());
    return Result::Success();
}

Result PrepareStaticScene(const FrameSetup &setup, FrameHistory &history, FrameScene &scene)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    const auto &snapshot = setup.input.snapshots.current;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    const auto foliage_density = renderer.QualityProfileFor(renderer.config.foliage_quality).foliage_density;
    const auto &static_scene = scene.static_scene;
    scene.static_scene = snapshot.static_scene;
    if (auto prepared = renderer.PrepareTerrainPages(static_scene, frame_slot); !prepared) return prepared;
    if (auto prepared = renderer.PrepareHlodStaticScene(static_scene, scene.hlod_instances); !prepared) return prepared;
    history.scene_lease_changed = owned_view.scene_lease != static_scene;
    history.view_scene_changed = owned_view.frame_number != 0 && history.scene_lease_changed;
    if (history.view_scene_changed)
    {
        owned_view.hzb_history_valid = false; owned_view.temporal_history_valid = false;
        owned_view.ambient_occlusion.ResetHistory(); owned_view.screen_reflections.ResetHistory();
        owned_view.volumetrics.ResetHistory();
    }
    if (static_scene)
    {
        const bool replace_static_scene = !renderer.static_gpu_scene || renderer.static_gpu_scene->source != static_scene;
        if (replace_static_scene && renderer.next_static_instance_generation == UINT32_MAX)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12", "Static instance generation exhausted.");
        const auto static_generation = replace_static_scene ? renderer.next_static_instance_generation++
            : renderer.static_gpu_scene->instance_generation;
        if (static_scene->instances.size() > std::numeric_limits<std::uint32_t>::max())
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                                   "Static scene instance index overflow.");
        const bool rebuild_draws = replace_static_scene || !renderer.static_gpu_scene->draws.valid ||
            renderer.static_gpu_scene->draws.foliage_density != foliage_density;
        std::optional<StaticDrawData> rebuilt_draws;
        if (rebuild_draws)
            if (auto built = BuildStaticDrawData({.instances = static_scene->instances,
                    .generation = static_generation, .foliage_density = foliage_density},
                    rebuilt_draws.emplace()); !built)
                return built;
        if (!renderer.static_gpu_scene || renderer.static_gpu_scene->source != static_scene)
        {
            if (renderer.static_gpu_scene)
            {
                owned_view.hzb_history_valid = false;
                owned_view.temporal_history_valid = false;
            }
            auto next = std::make_shared<RendererImpl::StaticGpuScene>();
            next->source = static_scene;
            next->instance_generation = static_generation;
            const auto static_slot_count = static_scene->instances.size() + scene.hlod_instances.size();
            if (!BuildGpuSceneTableLayout(
                    std::max<std::size_t>(static_slot_count, 1),
                    static_slot_count, next->layout))
                return Result::Failure(
                    ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                    "Static split GPU scene table size overflow.");
            const auto bytes = next->layout.total_bytes;
            D3D12MA::ALLOCATION_DESC allocation{};
            allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
            if (auto created = renderer.CreateAllocation(next->instances, allocation,
                    BufferDescription(bytes), D3D12_RESOURCE_STATE_COPY_DEST); !created)
                return created;
            allocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
            if (auto created = renderer.CreateAllocation(next->upload, allocation,
                    BufferDescription(bytes), D3D12_RESOURCE_STATE_GENERIC_READ); !created)
                return created;
            std::byte *mapped{};
            D3D12_RANGE no_read{};
            const auto map_result = next->upload.resource->Map(
                0, &no_read, reinterpret_cast<void **>(&mapped));
            if (FAILED(map_result)) return HResultFailure("Map static scene upload", map_result);
            std::memcpy(mapped, &next->layout.header, sizeof(next->layout.header));
            for (std::size_t index = 0; index < static_slot_count; ++index)
            {
                const auto &source = index < static_scene->instances.size() ? static_scene->instances[index]
                    : scene.hlod_instances[index - static_scene->instances.size()];
                if (index < static_scene->instances.size())
                {
                    next->has_authored_material |= UsesAuthoredMaterial(source);
                    next->has_masked_material |= UsesMaskedMaterial(renderer, source);
                }
                const auto environment = render_data::IsEnvironmentMesh(source.mesh);
                const float vertical_offset = environment ? 0.0f : source.scale.y * 0.5f;
                const auto mesh = PackGpuInstanceMesh(source.mesh, source.environment_variant);
                const auto seed = UsesTerrainSection(source.mesh)
                    ? std::bit_cast<float>(renderer.StaticTerrainSectionIndex(index, source))
                    : (source.mesh == RenderMesh::Grass || source.mesh == RenderMesh::GroundDetail
                          ? PackSurfaceSlope(source.surface_slope) : 0.0f);
                const float radius = environment
                    ? renderer.environment_variant_radii[EnvironmentMeshIndex(source)] *
                        std::max({std::abs(source.scale.x), std::abs(source.scale.y),
                                  std::abs(source.scale.z)})
                    : 0.0f;
                const GpuInstance gpu_instance{
                    {source.position.x, source.position.y + vertical_offset,
                     source.position.z, radius},
                    {source.scale.x, source.scale.y, source.scale.z, 1.0f},
                    source.color_rgba, mesh, source.yaw, seed};
                const auto slot = static_cast<std::uint32_t>(index);
                const auto serialized = SerializeGpuSceneSlot(
                    slot, gpu_instance,
                    {source.asset_id.value, source.material_id.value,
                     std::numeric_limits<std::uint32_t>::max(), 0u, static_generation, 0u});
                const auto &header = next->layout.header;
                std::memcpy(mapped + header.instance_offset +
                                index * sizeof(GpuSceneInstanceEntry),
                            &serialized.instance, sizeof(serialized.instance));
                std::memcpy(mapped + header.transform_offset +
                                index * sizeof(GpuSceneTransformEntry),
                            &serialized.transform, sizeof(serialized.transform));
                std::memcpy(mapped + header.mesh_offset +
                                index * sizeof(GpuSceneMeshEntry),
                            &serialized.mesh, sizeof(serialized.mesh));
                std::memcpy(mapped + header.material_offset +
                                index * sizeof(GpuSceneMaterialEntry),
                            &serialized.material, sizeof(serialized.material));
                std::memcpy(mapped + header.bounds_offset +
                                index * sizeof(GpuSceneBoundsEntry),
                            &serialized.bounds, sizeof(serialized.bounds));
                std::memcpy(mapped + header.skin_offset +
                                index * sizeof(GpuSceneSkinEntry),
                            &serialized.skin, sizeof(serialized.skin));
            }
            next->upload.resource->Unmap(0, nullptr);
            if (renderer.static_gpu_scene)
                renderer.retired_static_gpu_scenes.push_back(std::move(renderer.static_gpu_scene));
            renderer.static_gpu_scene = std::move(next);
        }
        if (rebuild_draws)
        {
            renderer.static_gpu_scene->draws = std::move(*rebuilt_draws);
            renderer.static_gpu_scene->refs_dirty = true;
        }
    }
    if (static_scene && renderer.static_gpu_scene)
        if (auto prepared = renderer.PrepareLodStateBuffer(renderer.static_gpu_scene->lod_states,
                renderer.static_gpu_scene->layout.header.capacity); !prepared) return prepared;
    scene.static_draws = static_scene ? &renderer.static_gpu_scene->draws : &scene.empty_static_draws.emplace();
    scene.authored_materials = (static_scene && renderer.static_gpu_scene->has_authored_material) ||
        std::ranges::any_of(render_instances, UsesAuthoredMaterial);
    scene.masked_materials = (static_scene && renderer.static_gpu_scene->has_masked_material) ||
        std::ranges::any_of(render_instances, [&](const auto &source) { return UsesMaskedMaterial(renderer, source); });
    return Result::Success();
}

Result PlanSceneRanges(const FrameSetup &setup, FrameScene &scene, FrameGeometry &geometry)
{
    auto &renderer = setup.renderer;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &instance_ranges = prepared_scene.order->ranges;
    auto &static_draws = *scene.static_draws;
    for (std::size_t asset = 0; asset < static_draws.ranges.size(); asset += 3)
    {
        const auto [begin, count] = static_draws.ranges[asset];
        const auto ordinal = EnvironmentBucketOrdinal(asset);
        scene.cluster_active[ordinal] = !renderer.geometry_material_domains[asset].translucent &&
            ordinal < render_data::kMeadowGeometryBegin && renderer.ClusterHierarchyReady(static_cast<std::uint32_t>(ordinal));
        if (!scene.cluster_active[ordinal]) continue;
        const auto &catalog = renderer.cluster_runtime->catalogs[ordinal];
        const std::array<std::uint32_t, 3> catalog_key{catalog.group_base, catalog.group_count, catalog.first_root};
        auto &candidates = static_draws.candidates[ordinal];
        if (!static_draws.candidates_valid[ordinal] || static_draws.candidate_catalogs[ordinal] != catalog_key)
        {
            auto next_candidates = std::make_shared<std::vector<GpuClusterCandidate>>();
            next_candidates->reserve(count);
            const auto mesh = static_cast<std::uint32_t>(render_data::EnvironmentMeshForOrdinal(static_cast<std::uint32_t>(ordinal)));
            for (std::size_t index = begin; index < begin + count; ++index)
            {
                const auto &reference = static_draws.refs[index];
                next_candidates->push_back({reference.instance_index, reference.instance_generation,
                    static_cast<std::uint32_t>(ordinal), 15u, catalog.group_base, catalog.group_count,
                    mesh, 0u, 0.0f, reference.mesh_flags, catalog.first_root, 0u});
            }
            candidates = std::move(next_candidates);
            static_draws.candidate_catalogs[ordinal] = catalog_key;
            static_draws.candidates_valid[ordinal] = true;
        }
        scene.cluster_inputs[ordinal].candidates = candidates;
        scene.cluster_inputs[ordinal].max_instance_count = static_cast<std::uint32_t>(candidates->size());
        scene.cluster_inputs[ordinal].constants.raster_record_base = UINT32_MAX;
    }
    if (static_draws.refs.size() > std::numeric_limits<std::uint32_t>::max())
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Static draw reference index overflow.");
    for (std::size_t asset = 0; asset < scene.environment_ranges.size(); asset += 3)
    {
        for (std::size_t lod = 0; lod < 3; ++lod)
            scene.environment_ranges[asset + lod] =
                instance_ranges[kInstanceEnvironmentBucketBegin + EnvironmentBucketOrdinal(asset)];
    }
    const auto &monster_lod_ranges = prepared_scene.order->monster_lod_ranges;
    const auto actor_range = [&](std::size_t bucket) {
        return instance_ranges[bucket].second != 0 ? instance_ranges[bucket]
            : std::pair<std::size_t, std::size_t>{};
    };
    scene.archer_range = actor_range(kInstanceArcherBucket);
    scene.projectile_range = actor_range(kInstanceProjectileBucket);
    for (std::size_t asset = 0; asset < 6; ++asset)
    {
        scene.monster_ranges[asset] = monster_lod_ranges[asset * 3];
        scene.monster_ranges[6 + asset * 2] = monster_lod_ranges[asset * 3 + 1];
        scene.monster_ranges[7 + asset * 2] = monster_lod_ranges[asset * 3 + 2];
    }
    if (auto built = BuildVisibilityRanges({.static_environment = static_draws.ranges,
            .cluster_active = scene.cluster_active, .dynamic_environment = scene.environment_ranges,
            .archer = scene.archer_range, .archer_index_count = renderer.archer_geometry.index_count,
            .monster_buckets = scene.monster_ranges, .monster_assets = renderer.monster_assets,
            .monster_reduced_geometry = renderer.monster_reduced_geometry,
            .material_domains = renderer.geometry_material_domains}, geometry.visibility); !built)
        return built;
    return Result::Success();
}

Result PrepareStaticDrawRefs(const FrameSetup &setup, const FrameScene &scene)
{
    auto &renderer = setup.renderer;
    const auto frame_slot = setup.frame_slot;
    const auto &static_scene = scene.static_scene;
    auto &static_draws = *scene.static_draws;
    bool hlod_refs_changed{};
    const auto prepared_hlod_refs = renderer.PrepareHlodFrame(frame_slot,
        static_draws.refs, hlod_refs_changed);
    if (static_scene && renderer.static_gpu_scene && hlod_refs_changed)
        renderer.static_gpu_scene->refs_dirty = true;
    if (!prepared_hlod_refs) return prepared_hlod_refs;
    if (static_draws.refs.size() > std::numeric_limits<UINT>::max() ||
        static_draws.refs.size() > std::numeric_limits<std::size_t>::max() /
            sizeof(GpuStaticDrawRef))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
            "Static draw reference overflow.");
    if (static_scene && renderer.static_gpu_scene &&
        (renderer.static_gpu_scene->refs_dirty || !renderer.static_gpu_scene->refs))
    {
        using RefTable = RendererImpl::StaticGpuScene::RefTable;
        auto next = std::make_shared<RefTable>();
        next->cpu = std::make_shared<const std::vector<GpuStaticDrawRef>>(static_draws.refs);
        const auto bytes = std::max<std::size_t>(sizeof(GpuStaticDrawRef),
            static_draws.refs.size() * sizeof(GpuStaticDrawRef));
        D3D12MA::ALLOCATION_DESC allocation{};
        allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        if (auto created = renderer.CreateAllocation(next->storage, allocation,
                BufferDescription(bytes), D3D12_RESOURCE_STATE_COPY_DEST); !created) return created;
        allocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
        if (auto created = renderer.CreateAllocation(next->upload, allocation,
                BufferDescription(bytes), D3D12_RESOURCE_STATE_GENERIC_READ); !created) return created;
        void *mapped{};
        const D3D12_RANGE no_read{};
        const auto result = next->upload.resource->Map(0, &no_read, &mapped);
        if (FAILED(result)) return HResultFailure("Map static draw refs", result);
        std::memset(mapped, 0, bytes);
        if (!static_draws.refs.empty())
            std::memcpy(mapped, static_draws.refs.data(),
                static_draws.refs.size() * sizeof(GpuStaticDrawRef));
        next->upload.resource->Unmap(0, nullptr);
        if (renderer.static_gpu_scene->refs)
            renderer.static_gpu_scene->retired_refs.push_back(std::move(renderer.static_gpu_scene->refs));
        renderer.static_gpu_scene->refs = std::move(next);
        renderer.static_gpu_scene->refs_dirty = false;
    }
    if (static_scene && renderer.static_gpu_scene && renderer.static_gpu_scene->refs)
        if (auto certified = renderer.static_gpu_scene->refs->storage.EnsureNativeContract(
                renderer.device.Get()); !certified) return certified;
    return Result::Success();
}

Result PrepareFrameSkins(const FrameSetup &setup, FrameTimings &timings, const FrameLights &lights,
    FrameHistory &history, FrameConstants &constants, FrameInstances &instances)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    const auto shadow_distance = renderer.config.shadow_distance_m;
    const auto skin_prepare_start = timings.clock.Now();
    constants.skin_cache_options = {};
    history.skin = !history.motion_reset && !view_input.camera_cut
        ? owned_view.previous_skin_deformation.get() : nullptr;
    history.skin_valid = history.skin && history.skin->skin_cache_valid &&
        history.skin->skin_cache_vertices.resource;
    const auto previous_skin_vertex_stride = history.skin_valid
        ? history.skin->vertex_stride : SkinVertexRanges::kVertexBytes;
    frame.next_draw_instances_scratch.resize(render_instances.size());
    const SkinCullInputs skin_cull{.views = setup.views, .sun_direction = lights.sun.direction,
        .shadow_distance = shadow_distance,
        .csm_resolution = CsmShadowResolution(renderer.config.shadow_resolution),
        .local_shadow_consumers = prepared_scene.local_shadow_consumers};
    if (auto prepared = PrepareDynamicSkins({
            .instances = render_instances, .ordered_source_indices = prepared_scene.ordered_source_indices,
            .original_source_ordinals = prepared_scene.original_source_ordinals,
            .ordered_lods = prepared_scene.ordered_lods, .attachment_ids = prepared_scene.skin_attachment_ids,
            .poses_by_source = prepared_scene.poses_by_source, .archer_pose = instances.archer_pose,
            .terrain_sections = prepared_scene.dynamic_terrain,
            .static_terrain_section_count = renderer.static_terrain_source_indices.size(),
            .monster_assets = renderer.monster_assets, .monster_reduced_geometry = renderer.monster_reduced_geometry,
            .archer_geometry = renderer.archer_geometry,
            .environment_variant_radii = renderer.environment_variant_radii,
            .archer_ground_offset = renderer.archer_ground_offset,
            .previous_ranges = history.skin_valid ? &history.skin->vertex_ranges : nullptr,
            .previous_vertex_stride = previous_skin_vertex_stride,
            .previous_vertex_bytes = history.skin_valid
                ? ResourceWidth(history.skin->skin_cache_vertices) : 0u,
            .history_reset = history.motion_reset,
            .non_view_consumer = !prepared_scene.monster_lod_consumers_valid || prepared_scene.vsm_skin_consumer,
            .cull = skin_cull},
            owned_view.skin_history, frame.dynamic_skin_scratch, frame.next_draw_instances_scratch,
            instances.skin_ranges); !prepared)
        return prepared;
    timings.cpu.skin_prepare_us = timings.clock.Since(skin_prepare_start);
    return Result::Success();
}

Result ReconcileFrameInstances(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    const FrameScene &scene, FrameInstances &instances, const FrameUploadLayout &frame_upload)
{
    auto &renderer = setup.renderer;
    auto &frame = setup.frame;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    const auto &static_scene = scene.static_scene;
    auto &static_draws = *scene.static_draws;
    const auto previous_skin_vertex_stride = history.skin_valid
        ? history.skin->vertex_stride : SkinVertexRanges::kVertexBytes;
    const auto scene_reconcile_start = timings.clock.Now();
    frame.dynamic_draw_refs_scratch.resize(render_instances.size());
    frame.static_input_refs = static_scene && renderer.static_gpu_scene && renderer.static_gpu_scene->refs
        ? renderer.static_gpu_scene->refs->cpu : nullptr;
    frame.dynamic_input_ref_offset = frame_upload.dynamic_ref_data_offset;
    frame.static_input_ref_count = static_cast<std::uint32_t>(static_draws.refs.size());
    frame.dynamic_input_ref_count = static_cast<std::uint32_t>(frame.dynamic_draw_refs_scratch.size());
    DynamicSceneReconcile reconcile;
    if (auto reconciled = ReconcileDynamicScene({
            .instances = render_instances, .gpu_instances = frame.next_draw_instances_scratch,
            .ordered_source_indices = prepared_scene.ordered_source_indices,
            .original_source_ordinals = prepared_scene.original_source_ordinals,
            .entity_surfaces = prepared_scene.entity_surfaces,
            .previous_identities = history.instances
                ? std::span<const InstanceHistory>(history.instances->identities)
                : std::span<const InstanceHistory>{},
            .previous_skin_vertex_stride = previous_skin_vertex_stride,
            .view_skins = frame.mapped + frame_upload.view_skin_data_offset,
            .new_session = history.scene_new_session},
            renderer.dynamic_scene_slots, frame.dynamic_skin_scratch, frame.dynamic_draw_refs_scratch, reconcile); !reconciled)
        return reconciled;
    instances.skinned = reconcile.have_skinned_instances;
    instances.reads_previous_scene = reconcile.reads_previous_instance_scene;
    const auto current_scene_instances = renderer.dynamic_scene_slots.Instances();
    const auto current_scene_metadata = renderer.dynamic_scene_slots.Metadata();
    const auto completed_instances = renderer.graph_queue_executor.Completed();
    auto reusable = std::ranges::find_if(renderer.instance_history_frames,
        [&](const auto &owner) {
            return owner.use_count() == 1 &&
                (!owner->device || owner->device == renderer.device.Get()) &&
                owner->scene.graph_completion.IsSatisfiedBy(completed_instances);
        });
    if (reusable == renderer.instance_history_frames.end())
    {
        instances.current = std::make_shared<RendererImpl::SubmittedInstanceFrame>();
        renderer.instance_history_frames.push_back(instances.current);
    }
    else instances.current = *reusable;
    auto &identities = instances.current->identities;
    identities.resize(current_scene_metadata.size());
    for (std::size_t slot = 0; slot < identities.size(); ++slot)
        identities[slot] = {current_scene_metadata[slot].generation,
            slot < current_scene_instances.size() ? current_scene_instances[slot].mesh : 0u, 0};
    for (std::size_t index = 0; index < frame.dynamic_draw_refs_scratch.size(); ++index)
        identities[frame.dynamic_draw_refs_scratch[index].instance_index].motion_epoch = render_instances[index].motion_epoch;
    instances.separate_previous_scene = instances.reads_previous_scene &&
        history.instances != instances.current;
    timings.cpu.scene_reconcile_us = timings.clock.Since(scene_reconcile_start);
    return Result::Success();
}
}
