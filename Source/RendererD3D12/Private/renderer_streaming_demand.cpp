#include "renderer_streaming_demand.hpp"

#include <hs/render_data/static_shadow.hpp>
#include <hs/render_data/terrain_source_constants.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <span>
#include <vector>

namespace hs
{
Result BuildStreamingDemandViews(const FrameConstants &constants,
    DirectX::FXMMATRIX camera_view_projection, const DirectX::XMFLOAT4X4 &camera_view,
    std::uint32_t count, StreamingDemandViews &views)
{
    const auto store_planes = [&](std::size_t index, DirectX::CXMMATRIX matrix) {
        const auto columns = DirectX::XMMatrixTranspose(matrix);
        const DirectX::XMVECTOR planes[]{
            DirectX::XMVectorAdd(columns.r[3], columns.r[0]),
            DirectX::XMVectorSubtract(columns.r[3], columns.r[0]),
            DirectX::XMVectorAdd(columns.r[3], columns.r[1]),
            DirectX::XMVectorSubtract(columns.r[3], columns.r[1]),
            columns.r[2], DirectX::XMVectorSubtract(columns.r[3], columns.r[2])};
        for (std::size_t plane = 0; plane < 6; ++plane)
            DirectX::XMStoreFloat4(&views.planes[index][plane], DirectX::XMPlaneNormalize(planes[plane]));
        // Reverse-Z near plane: directional caster demand extends toward the light.
        if (index != 0) views.planes[index][5] = {0, 0, 0, 1};
    };
    store_planes(0, camera_view_projection);
    for (std::size_t cascade = 0; cascade + 1 < count; ++cascade)
        store_planes(cascade + 1, DirectX::XMMatrixTranspose(
            DirectX::XMLoadFloat4x4(&constants.shadow_view_projection[cascade])));
    for (std::size_t consumer = 0; consumer < count; ++consumer)
        views.views[consumer] = PrepareGeometryDemandView(views.planes[consumer], camera_view.m,
            constants.lod_projection.x, constants.lod_options.z);
    for (std::size_t consumer = 0; consumer < count; ++consumer)
        for (std::size_t plane = 0; plane < 6; ++plane)
        {
            const auto &p = views.planes[consumer][plane];
            const float length = std::sqrt((p.x * p.x + p.y * p.y) + p.z * p.z);
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                !std::isfinite(p.w) || !std::isfinite(length))
                return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                    "Cluster refinement requires finite active frustum planes.");
            views.plane_lengths[plane][consumer] = length;
        }
    views.count = count;
    return Result::Success();
}

void WriteClusterDemandViews(const StreamingDemandViews &views, const FrameConstants &constants,
    std::span<const std::uint32_t> material_parameter_bases, bool mesh_shader_enabled,
    std::span<ClusterCutInput> cluster_inputs, std::span<GpuHlodView> hlod_views)
{
    const DirectX::XMFLOAT4 origin_near{constants.camera_time.x, constants.camera_time.y,
        constants.camera_time.z, constants.lod_options.z};
    const float projection_scale[]{constants.lod_projection.x, constants.lod_projection.y,
        constants.lod_projection.z, constants.lod_projection.w};
    for (std::size_t ordinal = 0; ordinal < cluster_inputs.size(); ++ordinal)
    {
        auto &cut = cluster_inputs[ordinal].constants;
        cut.camera_origin_near = {origin_near.x, origin_near.y, origin_near.z, origin_near.w};
        cut.view_right = {constants.lod_view_right.x, constants.lod_view_right.y, constants.lod_view_right.z, 0};
        cut.view_up = {constants.lod_view_up.x, constants.lod_view_up.y, constants.lod_view_up.z, 0};
        cut.view_forward = {constants.lod_view_forward.x, constants.lod_view_forward.y,
            constants.lod_view_forward.z, 0};
        cut.projection_scale = {projection_scale[0], projection_scale[1], projection_scale[2], projection_scale[3]};
        cut.error_tolerance.fill(constants.lod_options.x);
        cut.geometry_frontend_flags = mesh_shader_enabled ? render_data::kGeometryMeshEligible : 0u;
        cut.material_word = (material_parameter_bases[render_data::EnvironmentGeometryMaterialOrdinal(ordinal)] << 1u) | 1u;
        cut.active_view_mask = views.ActiveMask();
        for (std::size_t consumer = 0; consumer < views.count; ++consumer)
            for (std::size_t plane = 0; plane < 6; ++plane)
            {
                const auto &p = views.planes[consumer][plane];
                cut.frustum_planes[consumer][plane] = {p.x, p.y, p.z, p.w};
                cut.frustum_plane_lengths[plane][consumer] = views.plane_lengths[plane][consumer];
            }
    }
    if (hlod_views.empty()) return;
    for (std::size_t index = 0; index < views.count; ++index)
    {
        auto &hlod = hlod_views[index];
        hlod.origin_near = origin_near;
        hlod.forward = constants.lod_view_forward;
        hlod.frustum_planes = views.planes[index];
        hlod.error_policy = {projection_scale[index], constants.lod_options.x, 0.15f, index == 0 ? 0.0f : 1.0f};
    }
}

Result UpdatePreferredTextures(PreferredTextureSet &preferred,
    const std::shared_ptr<const StaticRenderScene> &static_scene, const StaticStreamingSource &static_source,
    std::span<const RenderInstance> instances, std::span<const TextureStreamId> material_texture_ids,
    RendererTextureStreaming &textures)
{
    bool changed = !preferred.initialized || preferred.scene != static_scene ||
        (static_scene && preferred.foliage_density != static_source.foliage_density);
    if (changed)
    {
        preferred.scene = static_scene;
        preferred.foliage_density = static_source.foliage_density;
        preferred.materials.fill(false);
        preferred.materials[kTerrainMaterialOrdinal] = static_scene && static_source.ground_present;
        if (static_scene)
            for (std::uint32_t ordinal = 0; ordinal < preferred.materials.size(); ++ordinal)
                if (static_source.environment_ranges[render_data::EnvironmentGeometryPage(ordinal, 0)].second != 0)
                    preferred.materials[render_data::EnvironmentGeometryMaterialOrdinal(ordinal)] = true;
        preferred.initialized = true;
    }
    for (const auto &source : instances)
    {
        if ((source.mesh == RenderMesh::Ground || source.mesh == RenderMesh::DirtPatch) &&
            !preferred.materials[kTerrainMaterialOrdinal])
        {
            preferred.materials[kTerrainMaterialOrdinal] = true;
            changed = true;
        }
        if (!render_data::IsEnvironmentMesh(source.mesh)) continue;
        const auto material = render_data::EnvironmentGeometryMaterialOrdinal(
            render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant));
        if (!preferred.materials[material])
        {
            preferred.materials[material] = true;
            changed = true;
        }
    }
    if (!changed) return Result::Success();
    std::array<TextureStreamId, kEnvironmentMaterialNames.size() * render_data::kMaterialTextureSlots> preferred_ids{};
    std::size_t preferred_count{};
    for (std::size_t material = 0; material < preferred.materials.size(); ++material)
    {
        if (!preferred.materials[material]) continue;
        for (std::uint32_t slot = 0; slot < render_data::kMaterialTextureSlots; ++slot)
            if (const auto id = material_texture_ids[material * render_data::kMaterialTextureSlots + slot])
                preferred_ids[preferred_count++] = id;
    }
    if (auto updated = textures.SetPreferredWorkingSet(std::span{preferred_ids.data(), preferred_count}); !updated)
    {
        preferred.initialized = false;
        return updated;
    }
    return Result::Success();
}

EnvironmentGeometryDemand AccumulateEnvironmentGeometryDemand(const EnvironmentGeometryDemandInputs &inputs)
{
    EnvironmentGeometryDemand demand;
    auto &geometry_demand = demand.error;
    const auto &constants = inputs.constants;
    const auto &planes = inputs.views.planes;
    const auto count = inputs.views.count;
    const auto view = DirectX::XMLoadFloat4x4(&inputs.camera_view);
    const float shadow_demand_projection[]{constants.lod_projection.y,
        constants.lod_projection.z, constants.lod_projection.w};
    const auto coarse_geometric_error = [&](std::size_t ordinal) {
        return inputs.meshes[render_data::EnvironmentGeometryPage(static_cast<std::uint32_t>(ordinal), 1)]
            .metadata.geometric_error;
    };
    const auto accumulate = [&](std::size_t ordinal, float center_x, float center_y,
        float center_z, float scale, bool wind, float variant_radius, float coarse_error,
        std::uint32_t consumers, std::uint32_t inside_consumers) {
        const auto deformation = wind ? inputs.wind_radius : 0.0f;
        const auto radius = variant_radius * scale + deformation;
        const auto error = coarse_error * scale + 2.0f * deformation;
        for (std::size_t consumer = 0; consumer < count; ++consumer)
        {
            if ((consumers & (1u << consumer)) == 0) continue;
            const float shadow_error = consumer == 0 ? 0.0f
                : error * shadow_demand_projection[consumer - 1];
            // A shadow view cannot raise the per-catalog maximum after a
            // larger visible instance/view has already supplied its demand.
            if (consumer != 0 && shadow_error <= geometry_demand[ordinal]) continue;
            bool visible = true;
            if ((inside_consumers & (1u << consumer)) == 0)
                for (const auto &plane : planes[consumer])
                    visible = visible && center_x * plane.x + center_y * plane.y +
                        center_z * plane.z + plane.w >= -radius;
            if (!visible) continue;
            float projected_error{};
            if (consumer == 0)
            {
                DirectX::XMFLOAT3 view_center{};
                DirectX::XMStoreFloat3(&view_center, DirectX::XMVector3Transform(
                    DirectX::XMVectorSet(center_x, center_y, center_z, 1), view));
                const auto distance = view_center.z - radius - error;
                if (distance <= constants.lod_options.z)
                    projected_error = constants.lod_options.x * 2.0f;
                else
                {
                    const auto safe_distance = std::max(distance, constants.lod_options.z);
                    const auto rho = std::hypot(std::abs(view_center.x) + radius + error,
                                                std::abs(view_center.y) + radius + error) / safe_distance;
                    projected_error = error * constants.lod_projection.x *
                        std::sqrt(1.0f + rho * rho) / safe_distance;
                }
            }
            else
            {
                projected_error = shadow_error;
            }
            geometry_demand[ordinal] = std::max(geometry_demand[ordinal], projected_error);
        }
    };
    const auto all_consumers = inputs.views.ActiveMask();
    for (const auto &source : inputs.instances)
    {
        if (!render_data::IsEnvironmentMesh(source.mesh)) continue;
        const auto ordinal = render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant);
        const auto scale = std::max({std::abs(source.scale.x), std::abs(source.scale.y),
                                     std::abs(source.scale.z)});
        accumulate(ordinal, source.position.x, source.position.y, source.position.z, scale,
            render_data::HasEnvironmentWind(source.mesh, source.environment_variant),
            inputs.variant_radii[ordinal], coarse_geometric_error(ordinal), all_consumers, 0);
    }
    for (std::size_t ordinal = 0; ordinal < inputs.cluster_active.size(); ++ordinal)
    {
        if (inputs.cluster_active[ordinal]) continue;
        const auto variant_radius = inputs.variant_radii[ordinal];
        const auto coarse_error = coarse_geometric_error(ordinal);
        for (const auto &cell : inputs.static_source.cells[ordinal])
        {
            const float deformation = cell.any_wind ? inputs.wind_radius : 0.0f;
            const float radius = variant_radius * cell.max_scale + deformation;
            const float error = coarse_error * cell.max_scale + 2.0f * deformation;
            std::uint32_t consumers{}, inside_consumers{};
            for (std::size_t consumer = 0; consumer < count; ++consumer)
            {
                const double upper = consumer == 0
                    ? GeometryDemandCellErrorUpperBound(cell, radius, error, inputs.views.views[consumer])
                    : error * shadow_demand_projection[consumer - 1];
                if (upper <= geometry_demand[ordinal]) continue;
                const auto visibility = ClassifyGeometryDemandCell(cell, radius, inputs.views.views[consumer]);
                if (visibility == GeometryDemandCellVisibility::Outside) continue;
                consumers |= 1u << consumer;
                if (visibility == GeometryDemandCellVisibility::Inside) inside_consumers |= 1u << consumer;
            }
            if (!consumers) continue;
            // Cells only prune work; the original float calculation still chooses the exact priority.
            for (const auto &point : cell.points)
                accumulate(ordinal, point.position[0], point.position[1], point.position[2], point.scale,
                    point.wind, variant_radius, coarse_error, consumers, inside_consumers);
        }
    }
    if (inputs.virtual_shadow_pages)
        for (std::uint32_t ordinal = 0; ordinal < geometry_demand.size(); ++ordinal)
        {
            if (render_data::EnvironmentShadowLod(ordinal) != 0 ||
                inputs.static_source.environment_ranges[render_data::EnvironmentGeometryPage(ordinal, 0)].second == 0) continue;
            demand.shadow_page[ordinal] = true;
            const auto coarse_error = coarse_geometric_error(ordinal);
            for (const auto &cell : inputs.static_source.cells[ordinal])
                geometry_demand[ordinal] = std::max(geometry_demand[ordinal],
                    (coarse_error * cell.max_scale + (cell.any_wind ? 2.0f * inputs.wind_radius : 0.0f)) *
                        shadow_demand_projection[0]);
        }
    return demand;
}

void DemandMaterialTextures(const MaterialTextureDemandInputs &inputs, RendererTextureStreaming &textures)
{
    const auto &constants = inputs.constants;
    const auto &planes = inputs.views.planes;
    const auto count = inputs.views.count;
    const auto material_texture = [&](std::uint32_t material, std::uint32_t slot) {
        return inputs.material_texture_ids[material * render_data::kMaterialTextureSlots + slot];
    };
    const auto material_needs_demand = [&](std::uint32_t material) {
        for (std::uint32_t slot = 0; slot < render_data::kMaterialTextureSlots; ++slot)
            if (textures.NeedsCpuDemand(material_texture(material, slot))) return true;
        return false;
    };
    const bool terrain_needs_demand = material_needs_demand(kTerrainMaterialOrdinal);
    // Bound the minor ground-space pixel footprint through the unjittered view.
    float terrain_footprint = std::numeric_limits<float>::infinity();
    if (terrain_needs_demand && !inputs.grid_floor_probe && inputs.environment_textures_ready)
    {
        const auto inverse = DirectX::XMLoadFloat4x4(&constants.inverse_unjittered_view_projection);
        const auto eye = DirectX::XMLoadFloat3(&inputs.eye);
        const float camera_height = inputs.eye.y;
        const auto ground_point = [&](float u, float v, DirectX::XMFLOAT3 &point) {
            const auto near_point = DirectX::XMVector3TransformCoord(
                DirectX::XMVectorSet(u * 2 - 1, 1 - v * 2, 1, 1), inverse);
            DirectX::XMFLOAT3 direction{};
            DirectX::XMStoreFloat3(&direction, DirectX::XMVectorSubtract(near_point, eye));
            if (direction.y >= 0.0f || camera_height <= 0.0f) return false;
            const auto scale = -camera_height / direction.y;
            point = {direction.x * scale, 0, direction.z * scale};
            return std::isfinite(point.x) && std::isfinite(point.z) &&
                   std::hypot(point.x, point.z) <= 500.0f;
        };
        for (const auto v : {0.1f, 0.5f, 0.9f})
            for (const auto u : {0.1f, 0.5f, 0.9f})
            {
                DirectX::XMFLOAT3 p{}, dx{}, dy{};
                if (!ground_point(u, v, p) || !ground_point(u + 1.0f / inputs.render_width, v, dx) ||
                    !ground_point(u, v + 1.0f / inputs.render_height, dy)) continue;
                const auto footprint = ConservativeGroundTextureFootprint(
                    double(dx.x)-p.x,double(dx.z)-p.z,double(dy.x)-p.x,double(dy.z)-p.z);
                terrain_footprint = std::min(terrain_footprint, footprint);
            }
    }
    const auto demand_material = [&](std::uint32_t material, std::uint32_t priority) {
        for (std::uint32_t slot = 0; slot < render_data::kMaterialTextureSlots; ++slot)
        {
            const auto id = material_texture(material, slot);
            if (textures.NeedsCpuDemand(id)) textures.Demand(id, 0, priority, inputs.package);
        }
    };
    std::array<bool, kEnvironmentMaterialNames.size()> environment_material_requested{};
    for (std::size_t material = 0; material < environment_material_requested.size(); ++material)
        environment_material_requested[material] = !material_needs_demand(
            render_data::EnvironmentGeometryMaterialOrdinal(static_cast<std::uint32_t>(material)));
    const auto demand_environment_material = [&](const RenderInstance &source, bool visible) {
        if (!render_data::IsEnvironmentMesh(source.mesh)) return;
        const auto ordinal = render_data::EnvironmentGeometryOrdinal(source.mesh, source.environment_variant);
        if (environment_material_requested[ordinal]) return;
        const auto radius = inputs.variant_radii[ordinal] *
            std::max({std::abs(source.scale.x), std::abs(source.scale.y), std::abs(source.scale.z)}) +
            (render_data::HasEnvironmentWind(source.mesh, source.environment_variant) ? inputs.wind_radius : 0.0f);
        for (std::size_t consumer = 0; consumer < count; ++consumer)
        {
            if (visible) break;
            bool in_view = true;
            for (const auto &plane : planes[consumer])
                in_view = in_view && source.position.x * plane.x + source.position.y * plane.y +
                    source.position.z * plane.z + plane.w >= -radius;
            visible = visible || in_view;
        }
        if (!visible) return;
        environment_material_requested[ordinal] = true;
        // Geometry has no authored UV density. Software conservatively requests
        // the finest allowed mip for actual visible owners; raster hardware
        // demand comes from real samples.
        demand_material(render_data::EnvironmentGeometryMaterialOrdinal(ordinal),
            std::bit_cast<UINT>(std::max(inputs.geometry.error[ordinal], 1.0f)));
    };
    for (const auto &source : inputs.instances) demand_environment_material(source, false);
    for (std::size_t ordinal = 0; ordinal < environment_material_requested.size(); ++ordinal)
    {
        for (const auto &cell : inputs.static_source.cells[ordinal])
        {
            if (environment_material_requested[ordinal]) break;
            bool inside = false, partial = false;
            const float radius = inputs.variant_radii[ordinal] * cell.max_scale +
                (cell.any_wind ? inputs.wind_radius : 0.0f);
            for (std::size_t consumer = 0; consumer < count; ++consumer)
            {
                const auto visibility = ClassifyGeometryDemandCell(cell, radius, inputs.views.views[consumer]);
                inside |= visibility == GeometryDemandCellVisibility::Inside;
                partial |= visibility == GeometryDemandCellVisibility::Partial;
                if (inside) break;
            }
            if (inside)
                demand_environment_material(inputs.static_source.instances[cell.points.front().instance], true);
            else if (partial)
                for (const auto &point : cell.points)
                {
                    demand_environment_material(inputs.static_source.instances[point.instance], false);
                    if (environment_material_requested[ordinal]) break;
                }
        }
    }
    // Shadow casters can be outside the active camera/CSM views. Their opacity
    // textures still have real VSM/local-shadow consumers even with CSM disabled.
    for (const auto &texture : inputs.shadow_opacity_textures)
    {
        if ((texture.materials & inputs.shadow_opacity_materials).none()) continue;
        if (textures.NeedsCpuDemand(texture.id))
            textures.Demand(texture.id, 0, std::bit_cast<UINT>(1.0f), inputs.package);
    }
    if (!inputs.grid_floor_probe && std::isfinite(terrain_footprint) && terrain_footprint>0.0f)
    {
        constexpr auto smallest_tile=*std::min_element(render_data::kTerrainSourceMetersPerTile.begin(),
            render_data::kTerrainSourceMetersPerTile.end());
        const auto priority=static_cast<float>(std::min(1.0/double(terrain_footprint),
            double(std::numeric_limits<float>::max())));
        for (std::uint32_t slot = 0; slot < render_data::kMaterialTextureSlots; ++slot)
        {
            const auto id = material_texture(kTerrainMaterialOrdinal, slot);
            if (!textures.NeedsCpuDemand(id)) continue;
            const auto logical = textures.View(id).logical_description;
            const auto rho = std::max(static_cast<float>(logical.width) * terrain_footprint / smallest_tile, 1.0f);
            textures.Demand(id, static_cast<std::uint32_t>(std::floor(std::log2(rho))),
                std::bit_cast<UINT>(priority), inputs.package);
        }
    }
    else if (!inputs.grid_floor_probe && terrain_needs_demand && inputs.terrain_preferred)
        // Sparse probe rays can all miss a narrow visible ground strip.
        // Without a measured footprint retain the conservative source demand.
        demand_material(kTerrainMaterialOrdinal, std::bit_cast<UINT>(1.0f));
}
} // namespace hs
