#include "renderer_frame_stages.hpp"

#include "renderer_frame_draw.hpp"
#include "renderer_vfx_upload.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <numbers>

#if defined(HS_DEVELOPMENT_TOOLS)
#include <imgui.h>
#include <imgui_impl_dx12.h>
#endif

namespace hs
{
Result PrepareFrameUi(const FrameSetup &setup, FrameTimings &timings, FrameUi &ui)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto frame_slot = setup.frame_slot;
    timings.cpu.scene_prepare_us = timings.early_scene_prepare_us + timings.clock.Stage();
    ui.redraw = !owned_view.ui_draw_content[frame_slot] ||
        owned_view.ui_draw_content[frame_slot] != setup.input.ui_draw_content;
    if (ui.redraw)
        if (auto result = renderer.PrepareUiDraw(owned_view, frame_slot, setup.input.ui_draw_content); !result)
            return result;
    timings.cpu.ui_us = timings.clock.Stage();
    return Result::Success();
}

Result PrepareViewConstants(const FrameSetup &setup, FrameLights &lights, const FrameHistory &history,
    FrameCamera &camera, FrameConstants &constants, const FrameUploadLayout &frame_upload, FramePost &post,
    FrameUi &ui)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    const auto frame_slot = setup.frame_slot;
    const auto near_plane = setup.view_input.near_plane;
    const auto far_plane = setup.view_input.far_plane;
    const auto &snapshot = setup.input.snapshots.current;
    const auto &vfx = setup.input.vfx;
    const auto &primary_sun = lights.primary_sun;
    const float vertical_fov_radians = DirectX::XMConvertToRadians(view_input.camera.vertical_fov_degrees);
    std::ranges::copy(vfx.emitters, reinterpret_cast<VfxEmitterInput *>(frame.mapped + frame_upload.emitter_data_offset));
    PackVfxBatches(vfx.emitters, reinterpret_cast<VfxElementBatch *>(frame.mapped + frame_upload.vfx_batch_offset));
    camera.view = DirectX::XMMatrixLookAtLH(camera.eye, camera.target, camera.up);
    const bool grid_aa_disabled = renderer.config.grid_floor_probe &&
                                  renderer.config.grid_floor_disable_aa;
    post.temporal_enabled = renderer.config.temporal_reconstruction &&
                                  !grid_aa_disabled;
    post.reconstruction = post.temporal_enabled && owned_view.reconstruction_provider &&
        owned_view.reconstruction_provider->Initialized();
    camera.projection = DirectX::XMMatrixPerspectiveFovLH(
        vertical_fov_radians,
        static_cast<float>(owned_view.render_width) / static_cast<float>(owned_view.render_height), far_plane,
        near_plane);
    camera.jitter = ViewJitter(owned_view.frame_number, owned_view.render_width,
        owned_view.render_height, post.temporal_enabled);
    camera.jitter_translation = DirectX::XMMatrixTranslation(camera.jitter.x, camera.jitter.y, 0.0f);
    const auto clip_matrix = camera.view * camera.projection * camera.jitter_translation;
    camera.relative_view = DirectX::XMMatrixTranslationFromVector(camera.eye) * camera.view;
    camera.relative_clip = DirectX::XMMatrixTranslationFromVector(camera.eye) * clip_matrix;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (renderer.config.devtools_visible)
    {
        DevToolsPanelInputs panel{.devtools = setup.input.devtools, .graph = renderer.graph, .allocator = *renderer.allocator,
            .tick = snapshot.header.tick, .checksum = snapshot.header.checksum,
            .instance_count = snapshot.instances.size(),
            .ui_model_count = setup.input.ui_draw_content->models.size()};
        DirectX::XMStoreFloat4x4(&panel.label_view_projection, camera.view * camera.projection);
        ui.command = DrawDevToolsPanel(panel, ui.preview);
    }
    ui.devtools_draw_data = renderer.config.devtools_visible ? ImGui::GetDrawData() : nullptr;
#endif
    DirectX::XMStoreFloat4x4(&constants.view_projection,
                             DirectX::XMMatrixTranspose(clip_matrix));
    constants.previous_view_projection = (owned_view.temporal_history_valid || owned_view.hzb_history_valid)
        ? owned_view.previous_view_projection : constants.view_projection;
    const auto camera_delta = std::hypot(
        double(camera.position.x) - owned_view.temporal_previous_eye.x,
        double(camera.position.y) - owned_view.temporal_previous_eye.y,
        double(camera.position.z) - owned_view.temporal_previous_eye.z);
    if ((owned_view.temporal_history_valid || owned_view.hzb_history_valid) &&
        (camera_delta > std::max(2.0f, camera.distance * 0.25f) ||
         std::abs(view_input.camera.vertical_fov_degrees - owned_view.temporal_previous_fov) > 1.0f))
    {
        owned_view.temporal_history_valid = false;
        owned_view.hzb_history_valid = false;
    }
    constants.temporal_options = {post.temporal_enabled ? 1.0f : 0.0f,
                                   owned_view.temporal_history_valid ? 1.0f : 0.0f,
                                   far_plane, near_plane};
    DirectX::XMStoreFloat4x4(&constants.inverse_view_projection,
        DirectX::XMMatrixInverse(nullptr, camera.relative_clip));
    camera.relative_inverse_view_projection = constants.inverse_view_projection;
    DirectX::XMStoreFloat4x4(&constants.current_unjittered_view_projection, camera.view * camera.projection);
    if (owned_view.temporal_history_valid || owned_view.hzb_history_valid)
        constants.previous_unjittered_view_projection = owned_view.previous_unjittered_view_projection;
    else constants.previous_unjittered_view_projection = constants.current_unjittered_view_projection;
    constants.previous_instance_unjittered_view_projection = history.instances
        ? owned_view.previous_unjittered_view_projection : constants.current_unjittered_view_projection;
    constants.surface_view_origin = {camera.position.x, camera.position.y,
        camera.position.z, (owned_view.temporal_history_valid || owned_view.hzb_history_valid) ? 1.0f : 0.0f};
    constants.surface_jitter_uv = {camera.jitter.x * 0.5f, -camera.jitter.y * 0.5f,
        owned_view.temporal_history_valid ? owned_view.previous_jitter_uv.x : camera.jitter.x * 0.5f,
        owned_view.temporal_history_valid ? owned_view.previous_jitter_uv.y : -camera.jitter.y * 0.5f};
    DirectX::XMStoreFloat4x4(&camera.lod_view, camera.view);
    DirectX::XMStoreFloat4x4(&camera.lod_projection, camera.projection);
    constants.lod_view_right = {camera.lod_view._11, camera.lod_view._21, camera.lod_view._31, 0};
    constants.lod_view_up = {camera.lod_view._12, camera.lod_view._22, camera.lod_view._32, 0};
    constants.lod_view_forward = {camera.lod_view._13, camera.lod_view._23, camera.lod_view._33, 0};
    const auto lod_shadow_pixels = static_cast<float>(CsmShadowResolution(renderer.config.shadow_resolution));
    const auto shadow_distance = renderer.config.shadow_distance_m;
    const std::array cascade_extents{shadow_distance * kShadowCascadeExtentRatios[0],
                                     shadow_distance * kShadowCascadeExtentRatios[1],
                                     shadow_distance * kShadowCascadeExtentRatios[2]};
    constants.lod_projection = {
        0.5f * std::max(owned_view.width * std::abs(camera.lod_projection._11),
                        owned_view.height * std::abs(camera.lod_projection._22)),
        lod_shadow_pixels / cascade_extents[0], lod_shadow_pixels / cascade_extents[1],
        lod_shadow_pixels / cascade_extents[2]};
    constants.lod_options = {renderer.QualityProfileFor(renderer.config.geometry_quality).geometry_screen_error_px,
                             0.15f, 0.1f, 0.0f};
    if (history.new_session) ++owned_view.lod_session_epoch;
    constants.lod_clock = {static_cast<UINT>(owned_view.frame_number + 1),
        owned_view.lod_session_epoch,
        (owned_view.temporal_history_valid || owned_view.hzb_history_valid) ? 1u : 0u,
        (renderer.config.grid_floor_probe ? HS_FRAME_GRID_FLOOR_PROBE : 0u) |
            (grid_aa_disabled ? HS_FRAME_GRID_AA_DISABLED : 0u)};
    renderer.FillMaterialFrameConstants(constants);
    post.color_grading = owned_view.hdr_post.HasActiveGrade();
    constants.output_size = {static_cast<float>(owned_view.width), static_cast<float>(owned_view.height),
                             1.0f / owned_view.width, 1.0f / owned_view.height};
    constants.post_options = {renderer.config.bloom_strength, 0.0f,
                              post.color_grading ? 1.0f : 0.0f, renderer.config.sharpening};
    constants.display_options = {owned_view.display_state.hdr_active ? 1.0f : 0.0f,
        owned_view.display_state.paper_white_nits, owned_view.display_state.peak_nits, 0};
#if defined(HS_DEVELOPMENT_TOOLS)
    constants.display_options.w = ui.devtools_draw_data && !renderer.sdk_presentation.IsEnabled() ? 1.0f : 0.0f;
#endif
    DirectX::XMStoreFloat4x4(&constants.inverse_unjittered_view_projection,
                            DirectX::XMMatrixInverse(nullptr, camera.view * camera.projection));
    owned_view.sdk_camera = MakeSdkCamera({.view = camera.view, .projection = camera.projection, .previous = owned_view.sdk_camera,
        .current_unjittered_view_projection = constants.current_unjittered_view_projection,
        .previous_unjittered_view_projection = constants.previous_unjittered_view_projection,
        .position = camera.position,
        .jitter_pixels = {constants.surface_jitter_uv.x * owned_view.render_width,
                          constants.surface_jitter_uv.y * owned_view.render_height},
        .near_plane = near_plane, .far_plane = far_plane, .vertical_fov_radians = vertical_fov_radians,
        .delta_seconds = setup.delta_seconds, .reset_history = !owned_view.temporal_history_valid || history.new_session});
    if (renderer.native_input_phase == NativeInputPhase::Idle)
        owned_view.sdk_frame_identity = {renderer.active_render_package_id, renderer.active_render_package_id, 0};
    DirectX::XMStoreFloat4(&constants.camera_time, camera.eye);
    constants.camera_time.w =
        static_cast<float>(snapshot.header.simulation_time.count()) / 1'000'000'000.0f;
    lights.sun = primary_sun ? *primary_sun : LightView{{-0.4f, -0.8f, 0.3f}, 0, {1, 1, 1}};
    constants.light_direction_intensity = {lights.sun.direction.x, lights.sun.direction.y,
                                             lights.sun.direction.z, lights.sun.quantity / kRgbReferenceLumensPerWatt};
    constants.light_color = {lights.sun.color.x, lights.sun.color.y, lights.sun.color.z, 1.0f};
    constants.screen_size = {
        static_cast<float>(owned_view.render_width), static_cast<float>(owned_view.render_height),
        1.0f / static_cast<float>(owned_view.render_width),
        1.0f / static_cast<float>(owned_view.render_height)};
    DirectX::XMFLOAT3 camera_forward;
    DirectX::XMStoreFloat3(&camera_forward, camera.direction);
    constants.camera_forward_softness = {camera_forward.x, camera_forward.y,
                                          camera_forward.z, 0.35f};
    constants.render_options = {0.0f, renderer.config.bloom ? 1.0f : 0.0f, 0.0f, 0.0f};
    constants.character_surface_options = {renderer.archer_material_count, 0, 0, 0};
    constants.meadow_terrain = {
        renderer.terrain_frame_has_meadow[frame_slot] ? renderer.terrain_frame_section_counts[frame_slot] : 0u, 0, 0, 0};
    return Result::Success();
}

Result PrepareVfxLights(const FrameSetup &setup, FrameTimings &timings, FrameLights &lights,
    const FrameCamera &camera)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    const auto &view_input = setup.view_input;
    const auto near_plane = setup.view_input.near_plane;
    const auto far_plane = setup.view_input.far_plane;
    const auto &vfx = setup.input.vfx;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto local_vfx_prepare_start = timings.clock.Now();
    const auto vfx_graphics_quality = renderer.last_applied_graphics_request_available
        ? renderer.last_applied_graphics_request.particle_quality : renderer.config.requested_graphics
            ? renderer.config.requested_graphics->particle_quality : renderer.config.vfx_quality == VfxQuality::Low
                ? GraphicsQuality::Low : renderer.config.vfx_quality == VfxQuality::Medium
                    ? GraphicsQuality::Medium : GraphicsQuality::High;
    const auto &vfx_quality_profile = renderer.QualityProfileFor(vfx_graphics_quality);
    const float vfx_tangent_y = std::tan(DirectX::XMConvertToRadians(view_input.camera.vertical_fov_degrees) * .5f);
    const float vfx_tangent_x = vfx_tangent_y * static_cast<float>(owned_view.render_width) / owned_view.render_height;
    const VfxViewCull vfx_cull{
        .view = camera.view,
        .near_plane = near_plane,
        .far_plane = far_plane,
        .tangent_x = vfx_tangent_x,
        .tangent_y = vfx_tangent_y,
        .plane_x_scale = std::sqrt(1.0f + vfx_tangent_x * vfx_tangent_x),
        .plane_y_scale = std::sqrt(1.0f + vfx_tangent_y * vfx_tangent_y),
    };
    AppendVfxLights({
            .cull = vfx_cull,
            .sources = vfx.lights,
            .scene_lights = lights.scene,
            .limit = static_cast<UINT>(std::floor(renderer.config.vfx_light_count *
                vfx_quality_profile.vfx_light_fraction)),
            .revision = owned_view.frame_number + 1,
        }, prepared_scene.light_candidates, prepared_scene.view_lights, prepared_scene.transient_light_ids);
    if (!prepared_scene.view_lights.empty()) lights.scene = prepared_scene.view_lights;
    timings.cpu.local_vfx_prepare_us = timings.clock.Since(local_vfx_prepare_start);
    return Result::Success();
}

Result PrepareCharacterConstants(const FrameSetup &setup, FrameTimings &timings, const FrameHistory &history,
    FrameConstants &constants, const FrameScene &scene, FrameInstances &instances,
    const FrameUploadLayout &frame_upload)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto &view_input = setup.view_input;
    const auto &snapshot = setup.input.snapshots.current;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    const auto &instance_ranges = prepared_scene.order->ranges;
    const auto &static_scene = scene.static_scene;
    for (std::size_t asset = 0; asset < renderer.monster_assets.size(); ++asset)
    {
        const auto &monster = renderer.monster_assets[asset];
        constants.monster_asset_meta[asset] = {monster.skin_offset, monster.bone_count, 0, 0};
        for (std::size_t clip = 0; clip < monster.clip_meta.size(); ++clip)
            constants.monster_clip_meta[asset][clip] = monster.clip_meta[clip];
    }
    instances.archer_pose = {.ordered_source_indices = prepared_scene.ordered_source_indices,
        .original_source_ordinals = prepared_scene.original_source_ordinals, .poses_by_source = prepared_scene.poses_by_source};
    if (const auto source = std::ranges::find(snapshot.instances, RenderMesh::Archer,
                                             &RenderInstance::mesh);
        source != snapshot.instances.end())
    {
        const auto source_index = static_cast<std::uint32_t>(source - snapshot.instances.begin());
        if (const auto *selected = prepared_scene.poses_by_source[source_index]) instances.archer_pose.fallback = *selected;
    }
    const auto palette_prepare_start = timings.clock.Now();
    const auto archer_rig = renderer.ArcherRigView();
    if (auto prepared = PrepareArcherPalettes({
            .rig = archer_rig, .poses = instances.archer_pose, .instances = render_instances,
            .first = scene.archer_range.first, .count = scene.archer_range.second,
            .destination = {frame.mapped + frame_upload.archer_palette_data_offset, frame_upload.archer_palette_bytes}},
            renderer.prepared_archer_palettes, instances.archer_palettes); !prepared)
        return prepared;
    timings.cpu.palette_prepare_us = timings.clock.Since(palette_prepare_start);
    const auto monster_begin = instance_ranges[kInstanceMonsterBucketBegin].first;
    instances.grass_contact = WriteGrassContactConstants({
        .player = scene.archer_range.second ? &render_instances[scene.archer_range.first] : nullptr,
        .monsters = std::span(render_instances).subspan(monster_begin,
            instance_ranges[kInstanceProjectileBucket].first - monster_begin),
        .previous_benders = owned_view.previous_grass_benders, .previous_state = owned_view.previous_grass_state,
        .previous_reset = history.new_session || view_input.camera_cut || !history.instances ||
            constants.surface_view_origin.w < 0.5f || (static_scene && history.scene_lease_changed),
        .ripples = snapshot.ripples, .simulation_time = snapshot.header.simulation_time,
        .contact_time = renderer.contact_time, .contact_position = renderer.contact_position,
        .player_ground_offset = renderer.archer_ground_offset,
        .new_session = history.scene_new_session, .main_view = view_input.id == kMainRenderViewId}, constants);
    return Result::Success();
}

Result PrepareFrameDescriptors(const FrameSetup &setup, const FrameHistory &history, const FrameScene &scene,
    const FrameInstances &instances, const FrameUploadLayout &frame_upload, FrameDescriptors &descriptors,
    FramePost &post)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    const bool use_visibility = setup.use_visibility;
    const auto &static_scene = scene.static_scene;
    auto &static_draws = *scene.static_draws;
    auto &dynamic_scene = instances.current->scene;
    const auto &view_bindings = descriptors.bindings;
    const auto &view_heaps = descriptors.heaps;
    descriptors.viewport = {0.0f, 0.0f, static_cast<float>(owned_view.render_width),
        static_cast<float>(owned_view.render_height), 0.0f, 1.0f};
    descriptors.scissor = {0, 0, static_cast<LONG>(owned_view.render_width), static_cast<LONG>(owned_view.render_height)};
    descriptors.output_viewport = {0.0f, 0.0f, static_cast<float>(owned_view.width),
        static_cast<float>(owned_view.height), 0.0f, 1.0f};
    descriptors.output_scissor = {0, 0, static_cast<LONG>(owned_view.width), static_cast<LONG>(owned_view.height)};
    const auto rtv_start = renderer.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    descriptors.render_target_stride = renderer.rtv_stride;
    descriptors.render_targets = {rtv_start.ptr +
        static_cast<SIZE_T>(kFrameCount + frame_slot * kRtvBankStride) * renderer.rtv_stride};
    descriptors.back_buffer_rtv = {rtv_start.ptr + static_cast<SIZE_T>(setup.output_index) * renderer.rtv_stride};
    descriptors.surface_rtvs = {
        descriptors.RenderTarget(kGBufferBaseRtv), descriptors.RenderTarget(kGBufferNormalRtv), descriptors.RenderTarget(kGBufferMetadataRtv), descriptors.RenderTarget(kGBufferMaterialRtv),
        descriptors.RenderTarget(kGBufferMotionRtv), descriptors.RenderTarget(kSurfaceHistoryRtvOffset),
        descriptors.RenderTarget(kMaterialSidecarRtvOffset),
        descriptors.RenderTarget(kMaterialSidecarRtvOffset + 1)};
    descriptors.surface_target_count = 6u + renderer.material_sidecar_layout.plane_count;
    descriptors.temporal_read_index = owned_view.temporal_read_index;
    descriptors.temporal_write_index = descriptors.temporal_read_index ^ 1u;
    renderer.WriteViewDescriptors(owned_view, frame_slot, descriptors.temporal_read_index);
    descriptors.heaps = {
        .device = renderer.device.Get(),
        .srv_heap = renderer.srv_gpu_heap.Get(),
        .srv_cpu_heap = renderer.srv_cpu_heap.Get(),
        .sampler_heap = renderer.sampler_heap.Get(),
        .srv_stride = renderer.srv_stride,
        .sampler_stride = renderer.sampler_stride,
        .frame_slot = frame_slot,
    };
    static_assert(kDisabledVolumetricConstantsOffset >= sizeof(FrameConstants));
    static_assert(kDisabledVolumetricConstantsOffset + kDisabledVolumetricConstantsSize <= kInstanceDataOffset);
    std::memset(frame.mapped + kDisabledVolumetricConstantsOffset, 0, kDisabledVolumetricConstantsSize);
    descriptors.upload_address = frame.upload.resource->GetGPUVirtualAddress();
    const D3D12_CONSTANT_BUFFER_VIEW_DESC disabled_volumetric_cbv{
        descriptors.upload_address + kDisabledVolumetricConstantsOffset,
        kDisabledVolumetricConstantsSize};
    const auto volumetric_cbv = FrameCpuDescriptor(view_heaps, kVolumetricDescriptorOffset);
    renderer.device->CreateConstantBufferView(&disabled_volumetric_cbv, volumetric_cbv);
    descriptors.initialize_temporal_targets = owned_view.targets.temporal_history[0].resource &&
        !owned_view.temporal_targets_initialized;
    descriptors.dsv = owned_view.depth_heap->GetCPUDescriptorHandleForHeapStart();
    descriptors.readonly_dsv = descriptors.dsv;
    descriptors.readonly_dsv.ptr += 2 * renderer.dsv_stride;
    const auto &previous_scene = instances.reads_previous_scene
        ? history.instances->scene : dynamic_scene;
    descriptors.bindings = {
        .root_signature = renderer.root_signature.Get(),
        .tables = WriteViewDescriptorTables(view_heaps, {
            .previous_scene = {previous_scene.resource.Get(), 0, ResourceWidth(previous_scene)},
            .view_skins = {frame.upload.resource.Get(), frame_upload.view_skin_data_offset,
                frame_upload.view_skin_slot_capacity * sizeof(GpuSceneSkinEntry)},
            .contact_map = {renderer.contact_map.resource.Get(), 0, ResourceWidth(renderer.contact_map)},
            .temporal_read = owned_view.temporal_history_valid
                ? owned_view.targets.temporal_history[descriptors.temporal_read_index].resource.Get() : nullptr,
            .temporal_write = owned_view.targets.temporal_history[descriptors.temporal_write_index].resource.Get(),
        }),
        .frame_constants = descriptors.upload_address,
        .rest_vertices = renderer.archer_geometry.storage.resource->GetGPUVirtualAddress(),
        .previous_skin_vertices = history.skin_valid
            ? history.skin->skin_cache_vertices.resource->GetGPUVirtualAddress() : 0,
        .skin_vertices = instances.skinned
            ? frame.skin_cache_vertices.resource->GetGPUVirtualAddress() : 0,
        .viewport = descriptors.viewport,
        .scissor = descriptors.scissor,
    };
    post.tone_map_input = view_bindings.tables.texture;
    if (!renderer.config.bloom)
        post.tone_map_input = WriteAlternateTextureTable(view_heaps, kToneMapInputDescriptorOffset,
            owned_view.targets.temporal_history[descriptors.temporal_write_index].resource.Get());
    post.fxaa_input = WriteAlternateTextureTable(view_heaps, kFxaaInputDescriptorOffset,
        owned_view.targets.post_a.resource.Get());

    descriptors.static_ref_resource = static_scene && renderer.static_gpu_scene &&
        renderer.static_gpu_scene->refs
        ? renderer.static_gpu_scene->refs->storage.resource.Get() : frame.upload.resource.Get();
    if (use_visibility)
        if (auto result = renderer.WriteVisibilityDescriptors(owned_view, frame_slot,
                static_scene && renderer.static_gpu_scene
                    ? renderer.static_gpu_scene->instances.resource.Get()
                    : dynamic_scene.resource.Get(),
                dynamic_scene.resource.Get(), descriptors.static_ref_resource, 0,
                static_cast<std::uint32_t>(static_draws.refs.size()), frame_upload.dynamic_ref_data_offset,
                static_cast<std::uint32_t>(frame.dynamic_draw_refs_scratch.size())); !result) return result;
    return Result::Success();
}
}
