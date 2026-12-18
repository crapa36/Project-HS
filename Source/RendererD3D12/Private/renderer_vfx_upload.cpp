#include "renderer_vfx_upload.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <string_view>

namespace hs
{
void CollectParticleSpawns(std::span<const ParticleSpawnCommand> spawns,
    std::span<const VfxLineSpawnCommand> lines, std::span<const VfxRibbonSourceInput> ribbon_sources,
    std::vector<ParticleSpawnCommand> &collected)
{
    collected.clear();
    collected.reserve(spawns.size());
    for (const auto &spawn : spawns)
        if (spawn.count != 0) collected.push_back(spawn);
    for (const auto &line : lines)
    {
        if (std::ranges::any_of(ribbon_sources, [&](const VfxRibbonSourceInput &source) {
            return source.analytic && source.owner_id == line.sequence;
        })) continue;
        const auto dx = line.end.x - line.start.x;
        const auto dz = line.end.z - line.start.z;
        const auto length = std::hypot(dx, dz);
        if (length <= 0.0001f) continue;
        ParticleSpawnCommand command;
        command.sequence = line.sequence;
        command.tick = line.tick;
        command.position = {(line.start.x + line.end.x) * 0.5f, 0.035f,
                            (line.start.z + line.end.z) * 0.5f};
        command.shape = ParticleShape::Line;
        command.velocity_mode = ParticleVelocity::Direction;
        command.facing = ParticleFacing::Ground;
        command.renderer = VfxRenderer::Segment;
        command.primitive = line.primitive;
        command.sprite = line.sprite;
        command.frame_columns = line.frame_columns;
        command.frame_rows = line.frame_rows;
        command.shape_extent = {length * 0.5f, 0.0f, 0.0f};
        command.direction = {dx / length, 0.0f, dz / length};
        command.speed_min = command.speed_max = 0.001f;
        command.lifetime_min = command.lifetime_max = line.lifetime;
        command.start_color = command.end_color = line.color;
        command.start_size_min = command.start_size_max = line.width * 2.5f;
        command.end_size_min = command.end_size_max = line.width * 2.5f;
        command.stretch = length / std::max(line.width * 5.0f, 0.001f);
        command.rotation_min = command.rotation_max = 0.0f;
        command.uv_repeat = line.uv_repeat;
        command.scroll_speed = line.scroll_speed;
        command.count = 1;
        command.seed = static_cast<std::uint32_t>(line.sequence);
        collected.push_back(command);
    }
}

Result WriteTypedVfxCommands(const TypedVfxInputs &inputs, TypedVfxCounts &counts)
{
    std::uint32_t owner_mesh_count{};
    for (const auto &source : inputs.meshes)
    {
        const auto &recipe = inputs.mesh_recipes[source.recipe_index];
        auto &target_mesh = inputs.mesh_destination[owner_mesh_count++];
        target_mesh = {};
        target_mesh.position_lifetime_min = {
            std::lerp(source.previous_position.x, source.position.x, inputs.interpolation),
            std::lerp(source.previous_position.y, source.position.y, inputs.interpolation),
            std::lerp(source.previous_position.z, source.position.z, inputs.interpolation), 0};
        target_mesh.direction_lifetime_max = {source.velocity.x, source.velocity.y, source.velocity.z, 0};
        const float transverse = source.radius / inputs.mesh_transverse_radii[recipe.mesh_index - 1];
        target_mesh.shape_extent_speed_min = {transverse, transverse, 2.0f * source.radius, 0};
        target_mesh.start_color = {recipe.color.x, recipe.color.y, recipe.color.z, recipe.color.w};
        target_mesh.size_range.y = recipe.hdr;
        target_mesh.rotation_range.x = recipe.fresnel;
        target_mesh.rotation_range.y = recipe.head_to_tail_ratio;
        target_mesh.rotation_range.z = recipe.shell_thickness;
        const auto bounds = inputs.mesh_longitudinal_bounds[recipe.mesh_index - 1];
        if (recipe.head_to_tail_ratio > 0 && (bounds.y <= bounds.x || bounds.y >= bounds.z))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                "Authored head ratio requires the actual interior widest mesh ring.");
        target_mesh.end_color = {bounds.x, bounds.y, bounds.z, 0};
        target_mesh.metadata.x = recipe.mesh_index;
        target_mesh.metadata.y = recipe.gradient_row;
    }
    std::array<std::uint32_t, 2> flash_write_indices{0, inputs.additive_flash_count};
    for (const auto &source : inputs.flashes)
    {
        const auto &appearance = source.appearance.get();
        auto &flash = inputs.flash_destination[flash_write_indices[appearance.oit ? 1u : 0u]++];
        flash = {};
        const float attachment_alpha = source.interpolate_owner_position ? inputs.interpolation : 1.0f;
        // Avoid touching unused burst history (including caller sentinel values).
        const auto previous_position = source.interpolate_owner_position ? source.previous_position : source.position;
        flash.position_lifetime_min = {
            std::lerp(previous_position.x, source.position.x, attachment_alpha),
            std::lerp(previous_position.y, source.position.y, attachment_alpha),
            std::lerp(previous_position.z, source.position.z, attachment_alpha),
            appearance.ground_base_anchor ? 1.0f : 0.0f};
        flash.start_color = {appearance.color.x, appearance.color.y,
                             appearance.color.z, appearance.color.w};
        flash.size_range.x = source.size;
        flash.size_range.y = appearance.hdr;
        flash.size_range.z = source.normalized_age;
        flash.metadata.y = appearance.gradient_row;
        flash.metadata.x = static_cast<std::uint32_t>(source.shape);
        flash.metadata.z = source.curve_row;
        flash.metadata.w = source.mask_slice;
        flash.direction_lifetime_max = {source.direction.x, source.direction.y, source.direction.z, source.lifetime};
        flash.shape_extent_speed_min = {appearance.aspect, source.mask_strength, static_cast<float>(source.stable_seed & 65535u), source.opacity_scale};
        flash.end_color = {source.initial_offset.x, source.initial_offset.y, source.initial_offset.z, source.drag};
        flash.speed_cone_gravity_stretch = {source.initial_velocity.x, source.initial_velocity.y, source.initial_velocity.z, source.orbit_radius};
        flash.rotation_range = {source.orbit_phase, source.orbit_rate, appearance.domain_warp,
            source.shape == VfxImpactShape::Flame ? appearance.procedural_flow_speed : source.motion_strength};
        flash.modes = {appearance.fbm_octaves, appearance.smoke_first_frame, appearance.smoke_frame_count, std::bit_cast<std::uint32_t>(appearance.smoke_fps)};
    }
    auto *ground_rings = inputs.ground_scratch.data();
    std::uint32_t ground_ring_count{};
    std::uint32_t ground_add_count{};
    std::uint32_t gap_write_index{};
    inputs.gaps[0] = 0.0f;
    for (const auto &input : inputs.ground)
    {
        const auto &source = input.command;
        const auto &geometry = input.geometry;
        const bool line = geometry.shape == VfxGroundShape::LineBorder ||
                          geometry.shape == VfxGroundShape::LineHatch;
        const bool cone = geometry.shape == VfxGroundShape::ConeBorder ||
                          geometry.shape == VfxGroundShape::ConeHatch;
        const bool safe_sector = geometry.shape == VfxGroundShape::SafeSectorMarker;
        const bool hex = geometry.shape == VfxGroundShape::HexConstellation;
        const bool cross_ring = geometry.shape == VfxGroundShape::CrossRing;
        const bool broken_hex = geometry.shape == VfxGroundShape::BrokenHex;
        const bool axial_fracture = geometry.shape == VfxGroundShape::AxialFracture;
        const bool repeating_chevron = geometry.shape == VfxGroundShape::RepeatingChevron;
        const bool broken_crown = geometry.shape == VfxGroundShape::BrokenCrown;
        const bool closed_crown = geometry.shape == VfxGroundShape::ClosedCrownRing;
        const bool state_ring = geometry.shape == VfxGroundShape::StateRing;
        const bool polar_rune = geometry.shape == VfxGroundShape::PolarRune;
        const bool authored_additive_shape = cross_ring || broken_hex || axial_fracture ||
            repeating_chevron || broken_crown || closed_crown;
        const bool circle_preview = geometry.shape == VfxGroundShape::CirclePreviewBorder || geometry.shape == VfxGroundShape::CirclePreviewTicks;
        const bool preview = circle_preview || geometry.shape == VfxGroundShape::RingGapsPreviewBorder || geometry.shape == VfxGroundShape::RingGapsTicks;
        const bool annulus = preview || geometry.shape == VfxGroundShape::RingGapsBorder || geometry.shape == VfxGroundShape::RingGapsFill;
        const bool boss_signature = input.additive && geometry.animation_phase == 1.0f &&
            (geometry.shape == VfxGroundShape::Circle ||
             geometry.shape == VfxGroundShape::ConeBorder ||
             geometry.shape == VfxGroundShape::RingGapsBorder);
        const float authored_radius = geometry.outer_radius;
        const float authored_edge = geometry.edge_width;
        auto &gpu_ring = input.additive
            ? ground_rings[inputs.ground.size() - ++ground_add_count]
            : ground_rings[ground_ring_count++];
        gpu_ring = {};
        gpu_ring.position_lifetime_min = {source.position.x, source.position.y,
                                          source.position.z, 0.0f};
        gpu_ring.speed_cone_gravity_stretch.w = source.stretch;
        gpu_ring.start_color = {source.start_color.x, source.start_color.y,
                                source.start_color.z, source.start_color.w};
        gpu_ring.size_range.x = source.start_size_min;
        gpu_ring.size_range.y = input.hdr;
        gpu_ring.metadata.x = static_cast<std::uint32_t>(source.primitive);
        gpu_ring.metadata.y = input.gradient_row;
        gpu_ring.rotation_range = {input.motion.rate_hz, input.motion.amplitude,
                                   input.motion.inset_fraction, 0.0f};
        if (line || cone)
        {
            gpu_ring.metadata.z = static_cast<std::uint32_t>(geometry.shape);
            gpu_ring.direction_lifetime_max = {geometry.direction.x, 0.0f, geometry.direction.z, 0.0f};
            gpu_ring.shape_extent_speed_min = {cone ? geometry.range : geometry.half_width,
                                              cone ? geometry.half_angle_radians : geometry.half_length,
                                              geometry.edge_width, 0.0f};
            gpu_ring.speed_cone_gravity_stretch = {geometry.spacing, geometry.scroll, 0.0f, 0.0f};
        }
        if (safe_sector)
        {
            gpu_ring.metadata.z = static_cast<std::uint32_t>(geometry.shape);
            gpu_ring.direction_lifetime_max = {geometry.direction.x, 0, geometry.direction.z, 0};
            gpu_ring.shape_extent_speed_min = {geometry.inner_radius, geometry.outer_radius, geometry.edge_width, geometry.half_angle_radians};
            gpu_ring.end_color = {0, geometry.animation_phase, 0, 0};
            gpu_ring.modes.x = geometry.spokes;
            gpu_ring.modes.y = geometry.rings;
        }
        if (hex)
        {
            gpu_ring.metadata.z = static_cast<std::uint32_t>(geometry.shape);
            gpu_ring.shape_extent_speed_min = {0.0f, geometry.outer_radius,
                                               geometry.edge_width, geometry.mask_strength};
            gpu_ring.end_color = {geometry.progress, geometry.animation_phase, 0.0f, 0.0f};
            gpu_ring.modes.x = geometry.spokes;
            gpu_ring.modes.y = geometry.mask_slice;
        }
        if (state_ring)
        {
            gpu_ring.metadata.z = static_cast<std::uint32_t>(geometry.shape);
            gpu_ring.shape_extent_speed_min = {geometry.inner_radius,
                geometry.outer_radius, geometry.edge_width, 0.0f};
            gpu_ring.end_color = {geometry.progress, geometry.animation_phase, 0.0f, 0.0f};
            gpu_ring.modes.x = geometry.spokes;
            gpu_ring.modes.y = geometry.rings;
        }
        if (polar_rune)
        {
            gpu_ring.metadata.z = static_cast<std::uint32_t>(geometry.shape);
            gpu_ring.shape_extent_speed_min = {geometry.inner_radius,
                geometry.outer_radius, geometry.edge_width, geometry.mask_strength};
            gpu_ring.end_color = {geometry.progress, geometry.animation_phase,
                geometry.mask_slice == 0xffffffffu ? 0.0f : static_cast<float>(geometry.mask_slice + 1), 0.0f};
            gpu_ring.modes.x = geometry.spokes;
            gpu_ring.modes.y = geometry.rings;
        }
        if (authored_additive_shape)
        {
            gpu_ring.metadata.z = static_cast<std::uint32_t>(geometry.shape);
            gpu_ring.shape_extent_speed_min = {
                broken_crown ? geometry.inner_radius :
                    (axial_fracture ? authored_radius :
                     repeating_chevron ? geometry.half_width : 0.0f),
                axial_fracture ? geometry.range :
                    (repeating_chevron ? geometry.half_length : authored_radius),
                authored_edge,
                broken_hex ? geometry.gap_half_angle_radians :
                    (repeating_chevron ? geometry.spacing : 0.0f)};
            gpu_ring.end_color = {geometry.progress, geometry.animation_phase, 0.0f, 0.0f};
            if (axial_fracture || repeating_chevron)
                gpu_ring.direction_lifetime_max = {geometry.direction.x, 0.0f,
                                                     geometry.direction.z, 0.0f};
            if (repeating_chevron) gpu_ring.modes.x = geometry.spokes;
        }
        if (annulus)
        {
            gpu_ring.metadata.z = static_cast<std::uint32_t>(geometry.shape);
            gpu_ring.shape_extent_speed_min = {geometry.inner_radius, geometry.outer_radius,
                geometry.edge_width, geometry.gap_half_angle_radians};
            if (preview) gpu_ring.end_color = {geometry.progress, geometry.animation_phase,
                std::bit_cast<float>(geometry.tick_count), 0.0f};
            gpu_ring.modes.x = gap_write_index;
            gpu_ring.modes.y = static_cast<std::uint32_t>(geometry.GapCount());
            for (std::uint32_t index = 0; index < geometry.GapCount(); ++index)
                inputs.gaps[gap_write_index++] = geometry.GapAngleRadians(index, inputs.ground_gap_angles);
        }
        if (boss_signature)
        {
            gpu_ring.end_color = {geometry.progress, 1.0f, 0.0f, 0.0f};
            if (geometry.shape == VfxGroundShape::Circle)
                gpu_ring.speed_cone_gravity_stretch.w =
                    geometry.outer_radius / source.start_size_min;
        }
    }
    const auto ground_quad_end = std::partition(ground_rings, ground_rings + ground_ring_count,
        [](const GpuParticleSpawnCommand &command) {
            return !((command.metadata.z == 5u || command.metadata.z == 6u) &&
                command.shape_extent_speed_min.x > command.shape_extent_speed_min.y * 0.45f);
        });
    if (!inputs.ground.empty())
        std::memcpy(inputs.ground_destination.data(), ground_rings,
                    inputs.ground.size() * sizeof(GpuParticleSpawnCommand));
    counts = {
        .owner_mesh_count = owner_mesh_count,
        .ground_ring_count = ground_ring_count,
        .ground_add_count = ground_add_count,
        .ground_quad_count = static_cast<std::uint32_t>(ground_quad_end - ground_rings),
        .gap_write_index = gap_write_index,
    };
    return Result::Success();
}

ParticleUploadCounts PackParticleSpawns(const ParticleUploadInputs &inputs)
{
    const auto capacity = static_cast<std::uint32_t>(inputs.owners.size());
    ParticleUploadCounts counts;
    for (const auto &source : inputs.spawns)
    {
        // Public commands were admitted once; local commands keep mesh_index=0 and authored_ballistic=false.
        if (source.authored_ballistic && (inputs.stateful_target < source.authored_birth_tick ||
            (inputs.stateful_target == source.authored_birth_tick && source.authored_birth_fraction > 0))) continue;
        if (counts.particle_count == capacity) break;
        const auto age = source.authored_ballistic
            ? (static_cast<float>(inputs.stateful_target - source.authored_birth_tick) - source.authored_birth_fraction) / 60.0f
            : static_cast<float>(std::max(0.0, inputs.native_display_tick - static_cast<double>(source.tick)) / 60.0);
        if (age >= source.lifetime_max || source.count == 0) continue;
        const auto count = std::min(source.count, capacity - counts.particle_count);
        auto &target_spawn = inputs.destination[counts.spawn_count++];
        target_spawn = {};
        if (source.authored_ballistic)
        {
            target_spawn.current_velocity_drag = {source.authored_initial_velocity.x, source.authored_initial_velocity.y, source.authored_initial_velocity.z, source.authored_drag};
            target_spawn.collision_material = {source.authored_bounce, source.authored_ground_y, source.authored_collision_radius, source.authored_hdr};
            target_spawn.authored = {1u, std::bit_cast<std::uint32_t>(source.authored_birth_fraction), static_cast<std::uint32_t>(source.authored_birth_tick), source.authored_gradient_row};
        }
        target_spawn.position_lifetime_min = {source.position.x, source.position.y,
                                              source.position.z, source.lifetime_min};
        target_spawn.direction_lifetime_max = {source.direction.x, source.direction.y,
                                               source.direction.z, source.lifetime_max};
        target_spawn.shape_extent_speed_min = {source.shape_extent.x, source.shape_extent.y,
                                               source.shape_extent.z, source.speed_min};
        target_spawn.speed_cone_gravity_stretch = {source.speed_max, source.cone_radians,
                                                   source.gravity, source.stretch};
        target_spawn.start_color = {source.start_color.x, source.start_color.y,
                                    source.start_color.z, source.start_color.w};
        target_spawn.end_color = {source.end_color.x, source.end_color.y,
                                  source.end_color.z, source.end_color.w};
        target_spawn.size_range = {source.start_size_min, source.start_size_max,
                                   source.end_size_min, source.end_size_max};
        target_spawn.rotation_range = source.renderer == VfxRenderer::Segment
            ? DirectX::XMFLOAT4{source.uv_repeat, source.uv_repeat,
                                source.scroll_speed, source.scroll_speed}
            : DirectX::XMFLOAT4{source.rotation_min, source.rotation_max,
                                source.angular_velocity_min,
                                source.angular_velocity_max};
        const auto sprite_metadata = static_cast<std::uint32_t>(source.sprite) |
                                     (static_cast<std::uint32_t>(source.frame_columns) << 16u) |
                                     (static_cast<std::uint32_t>(source.frame_rows) << 24u);
        const auto visual_metadata = static_cast<std::uint32_t>(source.facing) |
                                     (static_cast<std::uint32_t>(source.renderer) << 8u) |
                                     (static_cast<std::uint32_t>(source.primitive) << 16u) |
                                     (static_cast<std::uint32_t>(source.mesh_index) << 24u);
        target_spawn.modes = {static_cast<std::uint32_t>(source.shape),
                              static_cast<std::uint32_t>(source.velocity_mode),
                              visual_metadata,
                              sprite_metadata};
        target_spawn.metadata = {count, source.seed, counts.particle_count,
                                 std::bit_cast<std::uint32_t>(age)};
        std::fill_n(inputs.owners.data() + counts.particle_count, count, counts.spawn_count - 1);
        counts.particle_count += count;
    }
    return counts;
}

void AppendVfxLights(const VfxLightInputs &inputs, std::vector<VfxLightCandidate> &candidates,
    std::vector<LightView> &owned_lights, std::vector<std::uint64_t> &transient_ids)
{
    const auto &cull = inputs.cull;
    candidates.clear();
    for (const auto &source : inputs.sources)
    {
        if (inputs.limit == 0 || source.intensity == 0) continue;
        const auto world = DirectX::XMVectorSet(source.position.x, source.position.y, source.position.z, 1);
        DirectX::XMFLOAT3 view_position;
        DirectX::XMStoreFloat3(&view_position, DirectX::XMVector3TransformCoord(world, cull.view));
        bool on_screen = view_position.z + source.radius > cull.near_plane && view_position.z - source.radius < cull.far_plane;
        const float distance = std::max(view_position.z, cull.near_plane);
        // Sphere distance to each slanted frustum plane, not a box at center depth.
        if (std::abs(view_position.x) - view_position.z * cull.tangent_x > source.radius * cull.plane_x_scale ||
            std::abs(view_position.y) - view_position.z * cull.tangent_y > source.radius * cull.plane_y_scale) on_screen = false;
        candidates.push_back({&source, on_screen ? std::min(1.0f, source.radius * source.radius / (distance * distance)) : 0.0f});
    }
    const auto prefix = candidates.begin() + static_cast<std::ptrdiff_t>(
        std::min<std::size_t>(candidates.size(), inputs.limit));
    std::partial_sort(candidates.begin(), prefix, candidates.end(), [](const auto &a, const auto &b) {
        if (a.source->importance != b.source->importance) return a.source->importance > b.source->importance;
        if (a.area != b.area) return a.area > b.area;
        return a.source->stable_id < b.source->stable_id;
    });
    for (const auto &candidate : candidates)
    {
        const auto &source = *candidate.source;
        if (transient_ids.size() >= inputs.limit) break;
        LightView point;
        constexpr char prefix_text[] = "vfx/light/";
        std::array<char, 30> stable_id_text{};
        std::copy_n(prefix_text, sizeof(prefix_text) - 1, stable_id_text.begin());
        const auto converted = std::to_chars(stable_id_text.data() + sizeof(prefix_text) - 1,
            stable_id_text.data() + stable_id_text.size(), source.stable_id);
        point.stable_id = MakeAssetId(std::string_view(stable_id_text.data(),
            static_cast<std::size_t>(converted.ptr - stable_id_text.data()))).value;
        point.type = LightType::Point;
        point.unit = LightUnit::RadiantIntensity;
        point.position = source.position;
        point.range = source.radius;
        point.color = source.linear_rgb;
        point.quantity = source.intensity;
        point.legacy_attenuation = true;
        point.revision = inputs.revision;
        if (owned_lights.empty())
            owned_lights.assign(inputs.scene_lights.begin(), inputs.scene_lights.end());
        transient_ids.push_back(point.stable_id);
        owned_lights.push_back(point);
    }
}

std::uint32_t WriteVfxDistortions(const VfxDistortionInputs &inputs,
    std::vector<VfxDistortionCandidate> &candidates, std::uint32_t &gap_write_index)
{
    const auto &cull = inputs.cull;
    candidates.clear();
    for (const auto &source : inputs.sources)
    {
        if (inputs.limit == 0 || source.alpha == 0 || source.strength == 0) continue;
        DirectX::XMFLOAT3 center;
        DirectX::XMStoreFloat3(&center, DirectX::XMVector3TransformCoord(DirectX::XMVectorSet(source.position.x, source.position.y, source.position.z, 1), cull.view));
        const float radius = source.radius;
        if (center.z + radius <= cull.near_plane || center.z - radius >= cull.far_plane) continue;
        if (std::abs(center.x) - center.z * cull.tangent_x > radius * cull.plane_x_scale ||
            std::abs(center.y) - center.z * cull.tangent_y > radius * cull.plane_y_scale) continue;
        const float distance = std::max(center.z - radius, cull.near_plane);
        const float area = std::min(1.0f, 3.14159265f * radius * radius / (4 * distance * distance * cull.tangent_x * cull.tangent_y));
        if (area > inputs.coverage_limit) continue;
        candidates.push_back({&source, area});
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const auto &a, const auto &b) {
        if (a.source->importance != b.source->importance) return a.source->importance > b.source->importance;
        if (a.area != b.area) return a.area > b.area;
        if (a.source->stable_id != b.source->stable_id) return a.source->stable_id < b.source->stable_id;
        return a.source->stable_seed < b.source->stable_seed;
    });
    std::uint32_t count{};
    float covered_area{};
    for (const auto &candidate : candidates)
    {
        if (count >= inputs.limit) break;
        const auto &source = *candidate.source;
        if (covered_area + candidate.area > inputs.coverage_limit) continue;
        auto &gpu = inputs.destination[count++];
        gpu.position_radius = {source.position.x, source.position.y, source.position.z, source.radius};
        gpu.direction_strength = {source.direction.x, source.direction.y, source.direction.z, source.strength};
        gpu.phase_alpha_shape_seed = {source.normalized_age, source.alpha, static_cast<float>(source.shape), static_cast<float>(source.stable_seed & 0xffffu)};
        gpu.geometry = {source.inner_radius,
                        DirectX::XMConvertToRadians(source.half_angle_degrees),
                        DirectX::XMConvertToRadians(source.gap_half_width_degrees), 0.0f};
        gpu.gap_range = {gap_write_index, static_cast<UINT>(source.GapCount()), 0, 0};
        for (std::uint32_t index = 0; index < source.GapCount(); ++index)
            inputs.gaps[gap_write_index++] = DirectX::XMConvertToRadians(
                source.GapAngleDegrees(index, inputs.gap_angles));
        covered_area += candidate.area;
    }
    return count;
}

std::uint32_t WriteVfxDecals(const VfxDecalInputs &inputs)
{
    const auto &cull = inputs.cull;
    VfxDecalCandidates candidates(inputs.limit);
    for (const auto &source : inputs.sources)
    {
        if (inputs.limit == 0 || source.alpha == 0) continue;
        // Ground-only projector slab follows its source anchor, including elevated death events.
        DirectX::XMFLOAT3 center;
        DirectX::XMStoreFloat3(&center, DirectX::XMVector3TransformCoord(DirectX::XMVectorSet(source.position.x, source.position.y - .375f, source.position.z, 1), cull.view));
        const float radius = std::hypot(source.radius, 1.625f);
        if (center.z + radius <= cull.near_plane || center.z - radius >= cull.far_plane ||
            std::abs(center.x) - center.z * cull.tangent_x > radius * cull.plane_x_scale ||
            std::abs(center.y) - center.z * cull.tangent_y > radius * cull.plane_y_scale) continue;
        const float distance = std::max(center.z, cull.near_plane);
        candidates.Add({&source, std::min(1.0f, source.radius * source.radius / (distance * distance))});
    }
    std::uint32_t count{};
    for (const auto &candidate : candidates.Sorted())
    {
        const auto &source = *candidate.source;
        if (count >= inputs.limit) break;
        auto &gpu = inputs.destination[count++];
        std::uint32_t hash = source.stable_seed * 747796405u + 2891336453u;
        hash = (hash ^ (hash >> 16)) * 2246822519u;
        const float angle = std::atan2(source.direction.z, source.direction.x) + static_cast<float>(hash & 0x00ffffffu) * (6.283185307f / 16777216.0f);
        gpu.position_radius = {source.position.x, source.position.y, source.position.z, source.radius};
        gpu.axis_alpha_age = {std::cos(angle), std::sin(angle), source.alpha, source.normalized_age};
        gpu.color_hdr = {source.linear_rgb.x, source.linear_rgb.y, source.linear_rgb.z, source.hdr};
        gpu.fracture = {source.edge_glow, static_cast<float>(source.voronoi_cells), 0, 0};
        gpu.slab = {source.position.y - 2.0f, source.position.y + 1.25f, 0, 0};
        gpu.metadata = {source.gradient_row, source.texture_slice, static_cast<std::uint32_t>(source.kind), source.stable_seed};
    }
    return count;
}
} // namespace hs
