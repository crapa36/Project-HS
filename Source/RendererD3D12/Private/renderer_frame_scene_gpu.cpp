#include "renderer_frame_stages.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>

namespace hs
{
namespace
{
constexpr std::uint32_t kGeometryStreamUploadPassId = 0x47454F50u;
constexpr std::size_t kSkinBoundStride = sizeof(float) * 4;
}

Result ReserveSkinCache(const FrameSetup &setup, FrameTimings &timings, FrameInstances &instances)
{
    auto &renderer = setup.renderer;
    auto &frame = setup.frame;
    timings.scene_gpu_start = timings.clock.Now();
    timings.scene_lap = timings.scene_gpu_start;
    instances.slot_count = renderer.dynamic_scene_slots.SlotCount();
    const auto completed_skin = renderer.graph_queue_executor.Completed();
    std::erase_if(renderer.canonical_skin_frames, [&](const auto &lease) {
        return lease.use_count() == 1 && lease->skin_cache_use_completion.IsSatisfiedBy(completed_skin);
    });
    const bool leased_skin_slot = std::ranges::any_of(renderer.canonical_skin_frames,
        [&](const auto &lease) {
            return (lease.use_count() > 1 || !lease->skin_cache_use_completion.IsSatisfiedBy(completed_skin)) &&
                lease->skin_cache_vertices.resource.Get() == frame.skin_cache_vertices.resource.Get();
        });
    if (instances.skinned)
        renderer.canonical_skin_frames.reserve(renderer.canonical_skin_frames.size() + 1);
    if (instances.skinned)
    {
        const auto required_skin_vertices = instances.skin_ranges.VertexCount();
        if (leased_skin_slot || !frame.skin_cache_vertices.resource ||
            frame.skin_cache_vertex_capacity < required_skin_vertices)
        {
            const auto capacity = std::min<std::size_t>(SkinVertexRanges::kMaxVertices,
                required_skin_vertices + std::max<std::size_t>(required_skin_vertices / 4, 256));
            AllocationResource next_skin_buffer;
            D3D12MA::ALLOCATION_DESC allocation{};
            allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
            if (auto created = renderer.CreateAllocation(
                    next_skin_buffer, allocation,
                    BufferDescription(capacity * SkinVertexRanges::kVertexBytes,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                !created)
                return created;
            frame.skin_cache_vertices = std::move(next_skin_buffer);
            frame.skin_cache_vertex_capacity = capacity;
            frame.skin_cache_vertex_read = false;
            frame.skin_cache_valid = false;
        }
        if (leased_skin_slot || !frame.skin_cache_bounds.resource ||
            frame.skin_cache_bound_capacity < instances.slot_count)
        {
            const auto capacity = std::max<std::size_t>(instances.slot_count + instances.slot_count / 4, 256);
            AllocationResource next_skin_bounds;
            D3D12MA::ALLOCATION_DESC allocation{};
            allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
            if (auto created = renderer.CreateAllocation(
                    next_skin_bounds, allocation,
                    BufferDescription(capacity * kSkinBoundStride,
                                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                !created)
                return created;
            frame.skin_cache_bounds = std::move(next_skin_bounds);
            frame.skin_cache_bound_capacity = capacity;
            frame.skin_cache_bounds_read = false;
            frame.skin_cache_valid = false;
        }
    }
    if (instances.skinned)
    {
        instances.staged_skin = std::make_shared<RendererImpl::CanonicalSkinFrame>();
        auto &canonical = *instances.staged_skin;
        canonical.skin_cache_vertices = RendererImpl::RetainViewAllocation(frame.skin_cache_vertices);
        canonical.skin_cache_bounds = RendererImpl::RetainViewAllocation(frame.skin_cache_bounds);
        canonical.skin_cache_vertex_capacity = frame.skin_cache_vertex_capacity;
        canonical.skin_cache_bound_capacity = frame.skin_cache_bound_capacity;
        canonical.vertex_stride = SkinVertexRanges::kVertexBytes;
        canonical.vertex_ranges = std::move(instances.skin_ranges);
    }
    return Result::Success();
}

Result ReserveDynamicScene(const FrameSetup &setup, FrameTimings &timings, FrameConstants &constants,
    FrameInstances &instances)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &prepared_scene = renderer.prepared_scene_package;
    auto &dynamic_scene = instances.current->scene;
    std::size_t dynamic_scene_capacity =
        std::max<std::size_t>(instances.current->capacity, 256);
    while (dynamic_scene_capacity < instances.slot_count)
    {
        if (dynamic_scene_capacity > std::numeric_limits<std::size_t>::max() / 2)
            return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                                   "Dynamic instance buffer size overflow.");
        dynamic_scene_capacity *= 2;
    }
    if (!BuildGpuSceneTableLayout(
            dynamic_scene_capacity, instances.slot_count, instances.scene_layout, prepared_scene.entity_surfaces.Bytes().size()))
        return Result::Failure(
            ErrorCode::InvalidArgument, "hs_renderer_d3d12",
            "Dynamic split GPU scene table size overflow.");
    constants.scene_table_bounds = {
        static_cast<std::uint32_t>(instances.scene_layout.total_bytes), 0u, 0u, 0u};
    if (instances.slot_count > instances.current->capacity ||
        !dynamic_scene.resource ||
        ResourceWidth(dynamic_scene) < instances.scene_layout.total_bytes)
    {
        AllocationResource next_buffer;
        D3D12MA::ALLOCATION_DESC allocation{};
        allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
        if (auto created = renderer.CreateAllocation(
                next_buffer, allocation,
                BufferDescription(instances.scene_layout.total_bytes),
                D3D12_RESOURCE_STATE_COPY_DEST);
            !created) return created;
        dynamic_scene = std::move(next_buffer);
        instances.current->capacity = dynamic_scene_capacity;
        instances.current->device = renderer.device.Get();
        instances.current->initialized = false;
        instances.current->uploaded_revision = 0;
    }
    if (auto prepared = renderer.PrepareLodStateBuffer(
            owned_view.dynamic_lod_states, dynamic_scene_capacity); !prepared) return prepared;

    owned_view.scratch_dynamic_scene_copy_regions.clear();
    instances.scene_address =
        dynamic_scene.resource->GetGPUVirtualAddress();
    timings.cpu.scene_skin_prepare_us = timings.clock.Lap(timings.scene_lap);
    return Result::Success();
}

Result PlanDynamicSceneUpload(const FrameSetup &setup, FrameTimings &timings, const FrameScene &scene,
    FrameInstances &instances, const FrameUploadLayout &frame_upload, FrameUploads &uploads)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &static_scene = scene.static_scene;
    const auto persistent_instances = renderer.dynamic_scene_slots.Instances();
    const auto persistent_metadata = renderer.dynamic_scene_slots.Metadata();
    owned_view.scratch_dynamic_scene_copy_regions.clear();
    std::size_t dynamic_scene_staging_bytes{};
    const bool upload_dynamic_header =
        !instances.current->initialized ||
        instances.slot_count != instances.current->slot_count;
    if (upload_dynamic_header)
    {
        std::memcpy(frame.mapped + kInstanceDataOffset,
                    &instances.scene_layout.header,
                    sizeof(instances.scene_layout.header));
        owned_view.scratch_dynamic_scene_copy_regions.push_back(
            {0, sizeof(instances.scene_layout.header), 0});
        dynamic_scene_staging_bytes = sizeof(instances.scene_layout.header);
    }
    auto &serialized = frame.scene_serialization_scratch;
    serialized.resize(instances.slot_count);
    const auto uploaded_scene_revision = instances.current->uploaded_revision;
    renderer.dynamic_scene_slots.CollectDirtyRangesSince(
        uploaded_scene_revision, frame.scene_dirty_scratch, frame.scene_channel_dirty_scratch);
    for (const auto &range : frame.scene_dirty_scratch)
    {
        for (std::size_t index = 0; index < range.count; ++index)
        {
            const auto slot = range.begin + index;
            serialized[slot] = SerializeGpuSceneSlot(
                static_cast<std::uint32_t>(slot),
                persistent_instances[slot], persistent_metadata[slot]);
        }
    }
    const auto append_entries =
        [&](GpuSceneChannel channel, std::size_t destination_base, std::size_t stride, auto member) {
            const auto &ranges = frame.scene_channel_dirty_scratch[static_cast<std::size_t>(channel)];
            for (const auto &range : ranges)
            {
                const auto staging_offset = dynamic_scene_staging_bytes;
                for (std::size_t index = 0; index < range.count; ++index)
                {
                    const auto &entry = serialized[range.begin + index].*member;
                    std::memcpy(
                        frame.mapped + kInstanceDataOffset +
                            dynamic_scene_staging_bytes,
                        &entry, stride);
                    dynamic_scene_staging_bytes += stride;
                }
                owned_view.scratch_dynamic_scene_copy_regions.push_back(
                    {destination_base + range.begin * stride,
                     range.count * stride, staging_offset});
#if defined(HS_DEVELOPMENT_TOOLS)
#endif
            }
        };
    const auto &header = instances.scene_layout.header;
    append_entries(GpuSceneChannel::Instance, header.instance_offset, sizeof(GpuSceneInstanceEntry),
                       &GpuSceneSerializedSlot::instance);
    append_entries(GpuSceneChannel::Transform, header.transform_offset, sizeof(GpuSceneTransformEntry),
                       &GpuSceneSerializedSlot::transform);
    append_entries(GpuSceneChannel::Mesh, header.mesh_offset, sizeof(GpuSceneMeshEntry),
                       &GpuSceneSerializedSlot::mesh);
    append_entries(GpuSceneChannel::Material, header.material_offset, sizeof(GpuSceneMaterialEntry),
                       &GpuSceneSerializedSlot::material);
    append_entries(GpuSceneChannel::Bounds, header.bounds_offset, sizeof(GpuSceneBoundsEntry),
                       &GpuSceneSerializedSlot::bounds);
    append_entries(GpuSceneChannel::Skin, header.skin_offset, sizeof(GpuSceneSkinEntry),
                       &GpuSceneSerializedSlot::skin);
    const bool upload_entity_surface_data = !prepared_scene.entity_surfaces.Bytes().empty();
    if (upload_entity_surface_data)
    {
        const auto bytes = prepared_scene.entity_surfaces.Bytes();
        std::memcpy(frame.mapped + kInstanceDataOffset + dynamic_scene_staging_bytes,
                    bytes.data(), bytes.size());
        owned_view.scratch_dynamic_scene_copy_regions.push_back(
            {instances.scene_layout.entity_surface_offset, bytes.size(), dynamic_scene_staging_bytes});
        dynamic_scene_staging_bytes += bytes.size();
    }
    if (dynamic_scene_staging_bytes > frame_upload.dynamic_scene_staging_capacity)
        return Result::Failure(
            ErrorCode::InvalidState, "hs_renderer_d3d12",
            "Dynamic split GPU scene staging exceeded its reserved frame-upload range.");
    if (!frame.dynamic_draw_refs_scratch.empty())
        std::memcpy(frame.mapped + frame_upload.dynamic_ref_data_offset, frame.dynamic_draw_refs_scratch.data(),
                    frame.dynamic_draw_refs_scratch.size() * sizeof(GpuStaticDrawRef));

    timings.cpu.scene_upload_plan_us = timings.clock.Lap(timings.scene_lap);
    timings.cpu.scene_gpu_prepare_us = timings.clock.Since(timings.scene_gpu_start);
    uploads.static_scene = static_scene && renderer.static_gpu_scene &&
                                      !renderer.static_gpu_scene->submitted;
    uploads.static_refs = static_scene && renderer.static_gpu_scene &&
        renderer.static_gpu_scene->refs && !renderer.static_gpu_scene->refs->submitted;
    uploads.dynamic_scene =
        upload_dynamic_header || !frame.scene_dirty_scratch.empty() || upload_entity_surface_data;
    uploads.environment_geometry =
        std::ranges::any_of(renderer.environment_geometry_streams,
                           [](const auto &stream) { return stream.upload_pending; });
    return Result::Success();
}

Result AddSceneUploadPasses(const FrameSetup &setup, const FrameInstances &instances, const FrameUploads &uploads,
    FrameResources &resources, FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    const auto frame_slot = setup.frame_slot;
    auto &dynamic_scene = instances.current->scene;
    auto &dynamic_lod_state = owned_view.dynamic_lod_states;
    auto *static_lod_state = resources.static_lod_state;
    const bool has_geometry_draw_records = !frame.geometry_draw_records_cpu.empty();
    const bool needs_scene_upload_pass = has_geometry_draw_records || uploads.dynamic_scene ||
        uploads.static_scene || uploads.static_refs ||
        uploads.environment_geometry || resources.initialize_dynamic_lod || resources.initialize_static_lod ||
        resources.dynamic_lod_prefix || resources.static_lod_prefix;
    if (needs_scene_upload_pass)
    {
        auto upload_pass = renderer.graph.AddPass(0, kRenderPassNames[0],
            QueueHint::Direct);
        if (resources.initialize_dynamic_lod)
            versions.dynamic_lod = upload_pass.Write(versions.dynamic_lod, Access::CopyDest);
        if (resources.initialize_static_lod)
            versions.static_lod = upload_pass.Write(versions.static_lod, Access::CopyDest);
        if (resources.dynamic_lod_prefix)
            upload_pass.Read(renderer.graph.Version(resources.dynamic_lod_prefix), Access::CopySource);
        if (resources.static_lod_prefix)
            upload_pass.Read(renderer.graph.Version(resources.static_lod_prefix), Access::CopySource);
        if (has_geometry_draw_records)
            versions.geometry_records = upload_pass.Write(versions.geometry_records, Access::CopyDest);
        if (uploads.dynamic_scene)
            versions.dynamic_instances = upload_pass.ReadWrite(versions.dynamic_instances, Access::CopyDest);
        if (uploads.static_scene)
            versions.static_instances = upload_pass.Write(versions.static_instances, Access::CopyDest);
        if (uploads.static_refs)
            versions.static_refs = upload_pass.Write(versions.static_refs, Access::CopyDest);
        upload_pass.SetExecute([&renderer, &owned_view, &frame, frame_slot, &dynamic_scene, &dynamic_lod_state, static_lod_state, &uploads, &resources, has_geometry_draw_records](RenderPassContext &context) {
            auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            const auto initialize_lod = [&](GpuLodStateBuffer &state) {
                list->CopyBufferRegion(state.states.resource.Get(), 0, state.zero_upload.resource.Get(),
                    0, state.capacity * kGpuLodStateBytesPerSlot);
                if (state.prefix_source.resource)
                    list->CopyBufferRegion(state.states.resource.Get(), 0, state.prefix_source.resource.Get(),
                        0, state.prefix_bytes);
            };
            if (resources.initialize_dynamic_lod) initialize_lod(dynamic_lod_state);
            if (resources.initialize_static_lod) initialize_lod(*static_lod_state);
            if (has_geometry_draw_records)
                if (auto result = renderer.UploadGeometryDrawRecords(list, frame_slot); !result)
                    throw std::runtime_error(std::string(result.Message()));
            if (uploads.static_scene)
            {
                const auto bytes = renderer.static_gpu_scene->layout.total_bytes;
                if (bytes != 0)
                    list->CopyBufferRegion(
                        renderer.static_gpu_scene->instances.resource.Get(), 0,
                        renderer.static_gpu_scene->upload.resource.Get(), 0, bytes);
            }
            if (uploads.static_refs)
            {
                const auto &refs = *renderer.static_gpu_scene->refs;
                list->CopyBufferRegion(refs.storage.resource.Get(), 0,
                    refs.upload.resource.Get(), 0,
                    std::max<std::size_t>(sizeof(GpuStaticDrawRef),
                        refs.cpu->size() * sizeof(GpuStaticDrawRef)));
            }
            for (const auto &region : owned_view.scratch_dynamic_scene_copy_regions)
            {
                list->CopyBufferRegion(
                    dynamic_scene.resource.Get(),
                    region.destination_offset,
                    frame.upload.resource.Get(),
                    kInstanceDataOffset + region.staging_offset,
                    region.byte_count);
            }
        });
        if (uploads.environment_geometry)
        {
            auto geometry_pass = renderer.graph.AddPass(kGeometryStreamUploadPassId, "GeometryStreamUpload", QueueHint::Copy);
            for (auto &upload : resources.geometry_uploads)
                upload.version = geometry_pass.Write(upload.version, Access::CopyDest);
            geometry_pass.SetExecute([&renderer, &resources](RenderPassContext &context) {
                auto *list = static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
                for (const auto &upload : resources.geometry_uploads)
                {
                    const auto &stream = *upload.stream;
                    renderer.RecordGeometryPageUpload(list, stream.candidate, stream.upload);
                }
            });
        }
    }
    return Result::Success();
}

Result AddSkinCachePass(const FrameSetup &setup, const FrameScene &scene, const FrameInstances &instances,
    const FrameUploadLayout &frame_upload, const FrameDescriptors &descriptors, const FrameResources &resources,
    FrameVersions &versions)
{
    auto &renderer = setup.renderer;
    auto &owned_view = setup.owned_view;
    auto &frame = setup.frame;
    auto &prepared_scene = renderer.prepared_scene_package;
    const auto &render_instances = prepared_scene.ordered_instances;
    const auto &view_bindings = descriptors.bindings;
    const auto &grass_contact = instances.grass_contact;
    auto &skin_dispatches = owned_view.scratch_skin_dispatches;
    skin_dispatches.clear();
    UINT64 contact_body_vertices{};
    if (instances.skinned)
    {
        skin_dispatches.reserve(owned_view.skin_history.ActiveCount());
        for (std::size_t index = 0; index < render_instances.size(); ++index)
        {
            const auto slot = frame.dynamic_skin_scratch.slots[index];
            if (slot == std::numeric_limits<std::uint32_t>::max()) continue;
            const auto mesh = render_instances[index].mesh;
            const auto archer = mesh == RenderMesh::Archer;
            const auto asset = static_cast<std::size_t>(static_cast<std::uint32_t>(mesh) -
                static_cast<std::uint32_t>(RenderMesh::MonsterMelee));
            if (!archer && asset >= renderer.monster_assets.size())
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "Skinned instance has no monster geometry asset.");
            if (index >= prepared_scene.ordered_lods.size() || prepared_scene.ordered_lods[index] >= 3)
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "Skinned instance LOD order is invalid.");
            const auto lod = prepared_scene.ordered_lods[index];
            const GeometryPageGpu &geometry = archer ? renderer.archer_geometry
                : lod == 0 ? static_cast<const GeometryPageGpu &>(renderer.monster_assets[asset])
                : renderer.monster_reduced_geometry[asset][lod - 1u];
            const auto vertex_count = frame.dynamic_skin_scratch.vertex_counts[index];
            if (!geometry.storage.resource || vertex_count == 0 || vertex_count != geometry.vertex_count ||
                frame.dynamic_skin_scratch.geometry_ids[index] !=
                    ((std::uint64_t(geometry.generation) << 32u) | geometry.page_slot))
                return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                    "Skinned instance has no complete geometry source.");
            if (index == scene.archer_range.first)
                contact_body_vertices = static_cast<UINT64>(frame.dynamic_skin_scratch.offsets[index]) * SkinVertexRanges::kVertexBytes;
            const auto clip = (frame.dynamic_skin_scratch.pose_flags[index] >> kInstanceMeshVariantShift) & 0x0fu;
            const auto palette = archer
                ? descriptors.upload_address + frame_upload.archer_palette_data_offset +
                    static_cast<UINT64>(instances.archer_palettes.slots[index]) * frame_upload.archer_palette_stride
                : renderer.monster_skin_matrices.resource->GetGPUVirtualAddress();
            skin_dispatches.push_back({geometry.storage.resource->GetGPUVirtualAddress(), palette,
                static_cast<UINT64>(frame.dynamic_skin_scratch.offsets[index]) * SkinVertexRanges::kVertexBytes,
                static_cast<UINT64>(slot) * kSkinBoundStride, vertex_count,
                {static_cast<UINT>(static_cast<std::uint32_t>(mesh) & 0xffu) |
                    static_cast<UINT>(clip << 8u) | static_cast<UINT>(vertex_count << 12u),
                    std::bit_cast<UINT>(frame.dynamic_skin_scratch.pose_times[index])},
                frame.dynamic_skin_scratch.cooked_bounds[index] == 0});
        }
        auto skin_cache_pass = renderer.graph.AddPass(22, kRenderPassNames[22],
            QueueHint::Direct);
        DeclareGeometryPageReads(skin_cache_pass, resources.geometry_pages, true);
        versions.skin_cache = skin_cache_pass.Write(versions.skin_cache, Access::UnorderedWrite);
        versions.skin_bounds = skin_cache_pass.Write(versions.skin_bounds, Access::UnorderedWrite);
        versions.contact_map = skin_cache_pass.ReadWrite(versions.contact_map, Access::UnorderedWrite);
        skin_cache_pass.SetExecute([&renderer, &frame, &view_bindings, &grass_contact, &resources, contact_body_vertices, &skin_dispatches](RenderPassContext &context) {
            auto *list =
                static_cast<ID3D12GraphicsCommandList *>(context.NativeCommandList());
            BindCompute(list, view_bindings);
            list->SetPipelineState(renderer.skin_cache_pipeline.Get());
            const auto skin_vertices_base = frame.skin_cache_vertices.resource
                ? frame.skin_cache_vertices.resource->GetGPUVirtualAddress() : D3D12_GPU_VIRTUAL_ADDRESS{};
            bool skin_roots_bound = false;
            D3D12_GPU_VIRTUAL_ADDRESS bound_source{}, bound_palette{};
            for (const auto &dispatch : skin_dispatches)
            {
                if (!skin_roots_bound || dispatch.source != bound_source)
                    list->SetComputeRootShaderResourceView(16, bound_source = dispatch.source);
                if (!skin_roots_bound || dispatch.palette != bound_palette)
                    list->SetComputeRootShaderResourceView(17, bound_palette = dispatch.palette);
                skin_roots_bound = true;
                list->SetComputeRootUnorderedAccessView(
                    3, skin_vertices_base + dispatch.output);
                list->SetComputeRoot32BitConstants(
                    6, static_cast<UINT>(dispatch.constants.size()), dispatch.constants.data(), 0);
                list->Dispatch((dispatch.vertex_count + 63u) / 64u, 1, 1);
            }
            context.UavBarrier(resources.skin_cache);
            list->SetPipelineState(renderer.skin_bounds_pipeline.Get());
            const auto skin_bounds_base = frame.skin_cache_bounds.resource
                ? frame.skin_cache_bounds.resource->GetGPUVirtualAddress() : D3D12_GPU_VIRTUAL_ADDRESS{};
            for (const auto &dispatch : skin_dispatches)
            {
                if (!dispatch.reduce_bounds) continue;
                list->SetComputeRootUnorderedAccessView(3, skin_vertices_base + dispatch.output);
                list->SetComputeRootUnorderedAccessView(21, skin_bounds_base + dispatch.bounds);
                list->SetComputeRoot32BitConstants(
                    6, static_cast<UINT>(dispatch.constants.size()),
                    dispatch.constants.data(), 0);
                list->Dispatch(1, 1, 1);
            }
            if (!grass_contact.advance_contact) return;
            const auto &body = renderer.archer_geometry;
            list->SetComputeRootShaderResourceView(16, body.index_view.BufferLocation);
            list->SetComputeRootUnorderedAccessView(3, skin_vertices_base + contact_body_vertices);
            list->SetComputeRootUnorderedAccessView(22, renderer.contact_map.resource->GetGPUVirtualAddress());
            const std::uint32_t first_word = grass_contact.contact_restart ? 0u : RendererImpl::kContactBodyFirstWord;
            list->SetPipelineState(renderer.contact_clear_pipeline.Get());
            list->SetComputeRoot32BitConstant(6, first_word, 0);
            list->Dispatch((RendererImpl::kContactMapWords - first_word) / 256u, 1, 1);
            context.UavBarrier(resources.contact_map);
            list->SetPipelineState(renderer.contact_project_pipeline.Get());
            const auto triangles = body.index_count / 3u;
            list->SetComputeRoot32BitConstant(6, triangles, 0);
            list->Dispatch((triangles + 63u) / 64u, 1, 1);
            context.UavBarrier(resources.contact_map);
            list->SetPipelineState(renderer.contact_soil_pipeline.Get());
            list->Dispatch(32, 32, 1);
            list->SetPipelineState(renderer.contact_grass_pipeline.Get());
            list->Dispatch(64, 64, 1);
        });
    }
    return Result::Success();
}
}
