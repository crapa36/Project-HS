#include "renderer_frame_scene.hpp"

#include "renderer_frame_visibility.hpp"
#include "renderer_geometry_demand.hpp"
#include "renderer_grass_benders.hpp"
#include "renderer_instance_order.hpp"
#include "renderer_quality.hpp"
#include "renderer_scene_sample.hpp"
#include "renderer_skin_ranges.hpp"
#include "renderer_vfx_upload.hpp"
#include "vfx_ribbon_gpu.hpp"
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
        // Without virtual shadows this view still records three CSM cuts.
        // Their largest snapped square can admit offscreen casters; ignore
        // the light-space depth limit here to keep this test conservative.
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
} // namespace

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
        // Grass around a monster lies down a little beyond its body, so it never grows through the rim.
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
            // Grass follows a walking body fully, a shifting one only a little.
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
    // HsDeformGrass lays the tallest blade, .88 m, flat on the ground.
    const float grass_horizontal_radius = 0.095f * std::sqrt(1.0f + 0.7f * 0.7f) + (actor_count ? 0.84f : 0.0f);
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
        // All certified clip rows enclose the current and last submitted poses.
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
        draws.geometry_demand_cells[asset / 3] = BuildGeometryDemandCells(demand_points[asset / 3]);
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

Result PlanFrameUpload(const FrameUploadInputs &inputs, FrameUploadLayout &layout)
{
    constexpr auto kSizeMax = std::numeric_limits<std::size_t>::max();
    if (inputs.instance_count >
        (kSizeMax - kInstanceDataOffset - sizeof(GpuSceneTableHeader) - 255u - inputs.entity_surface_bytes) /
            kGpuSceneSlotPayloadBytes)
        return Result::Failure(
            ErrorCode::InvalidArgument, "hs_renderer_d3d12",
            "Dynamic split GPU scene staging size overflow.");
    layout.dynamic_scene_staging_capacity =
        sizeof(GpuSceneTableHeader) + kGpuSceneSlotPayloadBytes * inputs.instance_count + inputs.entity_surface_bytes;
    layout.particle_spawn_data_offset = AlignUpload(kInstanceDataOffset + layout.dynamic_scene_staging_capacity);
    layout.particle_owner_data_offset = AlignUpload(layout.particle_spawn_data_offset +
        sizeof(GpuParticleSpawnCommand) * std::max<std::size_t>(inputs.particle_spawn_count, 1));
    layout.ground_ring_data_offset =
        AlignUpload(layout.particle_owner_data_offset + sizeof(std::uint32_t) * kParticleCount);
    layout.flash_data_offset = AlignUpload(layout.ground_ring_data_offset +
        sizeof(GpuParticleSpawnCommand) * std::max<std::size_t>(inputs.ground_spawns.size(), 1));
    if (inputs.ground_spawns.size() > std::numeric_limits<UINT>::max() ||
        std::max<std::size_t>(inputs.ground_spawns.size(), 1) >
            (kSizeMax - layout.ground_ring_data_offset) / sizeof(GpuParticleSpawnCommand))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Too many authored ground rings for frame upload.");
    if (inputs.flash_spawn_count > std::numeric_limits<UINT>::max() ||
        std::max<std::size_t>(inputs.flash_spawn_count, 1) >
            (kSizeMax - layout.flash_data_offset) / sizeof(GpuParticleSpawnCommand))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Too many authored flashes for frame upload.");
    layout.owner_mesh_data_offset = AlignUpload(layout.flash_data_offset +
        sizeof(GpuParticleSpawnCommand) * std::max<std::size_t>(inputs.flash_spawn_count, 1));
    if (inputs.owner_mesh_count > std::numeric_limits<UINT>::max() ||
        std::max<std::size_t>(inputs.owner_mesh_count, 1) >
            (kSizeMax - layout.owner_mesh_data_offset) / sizeof(GpuParticleSpawnCommand))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", "Too many owner mesh commands.");
    layout.ribbon_update_offset = AlignUpload(layout.owner_mesh_data_offset +
        sizeof(GpuParticleSpawnCommand) * std::max<std::size_t>(inputs.owner_mesh_count, 1));
    layout.ribbon_output_offset = AlignUpload(layout.ribbon_update_offset +
        sizeof(GpuRibbonSourceUpdate) * std::max<std::size_t>(inputs.ribbon_update_count, 1));
    layout.ground_gap_offset = AlignUpload(layout.ribbon_output_offset +
        sizeof(GpuRibbonOutput) * std::max<std::size_t>(inputs.ribbon_output_count, 1));
    auto &gap_count = layout.ground_gap_count;
    for (const auto &spawn : inputs.ground_spawns)
    {
        if (spawn.geometry.GapCount() > std::numeric_limits<UINT>::max() - gap_count)
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", "Ground gap index overflow.");
        gap_count += spawn.geometry.GapCount();
    }
    for (const auto &distortion : inputs.distortions)
    {
        if (distortion.shape != VfxDistortionShape::GappedAnnulus) continue;
        if (distortion.GapCount() > std::numeric_limits<UINT>::max() - gap_count)
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", "Distortion gap index overflow.");
        gap_count += distortion.GapCount();
    }
    if (std::max<std::size_t>(gap_count, 1) > (kSizeMax - layout.ground_gap_offset) / sizeof(float))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12", "Ground gap upload overflow.");
    layout.distortion_data_offset =
        AlignUpload(layout.ground_gap_offset + sizeof(float) * std::max<std::size_t>(gap_count, 1));
    layout.decal_data_offset = AlignUpload(layout.distortion_data_offset + sizeof(GpuDistortion) * kMaxDistortions);
    if (inputs.fresnel_count > kMaxFresnelShells)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "Too many Fresnel shell commands.");
    layout.fresnel_data_offset = AlignUpload(layout.decal_data_offset + sizeof(GpuDecal) * kMaxDecals);
    layout.dynamic_ref_data_offset =
        AlignUpload(layout.fresnel_data_offset + sizeof(GpuFresnelShell) * kMaxFresnelShells);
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
    // Slot reconciliation can append at most one slot per instance.
    layout.view_skin_slot_capacity = std::max<std::size_t>(1, inputs.dynamic_slot_count + inputs.instance_count);
    if (layout.view_skin_slot_capacity > UINT32_MAX / sizeof(GpuSceneSkinEntry) ||
        layout.view_skin_data_offset > kSizeMax - layout.view_skin_slot_capacity * sizeof(GpuSceneSkinEntry))
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "View skin upload range exceeds its byte-address ABI.");
    layout.required_upload_size =
        layout.view_skin_data_offset + layout.view_skin_slot_capacity * sizeof(GpuSceneSkinEntry);
    return Result::Success();
}
} // namespace hs
