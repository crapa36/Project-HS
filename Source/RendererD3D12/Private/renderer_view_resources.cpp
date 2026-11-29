#include "renderer_impl.hpp"
#include <hs/render_data/render_package.hpp>

#include <array>
#include <cstring>
#include <utility>

namespace hs
{
Result D3D12Renderer::Impl::PrepareViewTargets(OptionTargets &targets,
                                             std::uint32_t capacity_width,
                                             std::uint32_t capacity_height,
                                             std::uint32_t output_width,
                                             std::uint32_t output_height,
                                             bool native_resolve)
{
    if (!capacity_width || !capacity_height || !output_width || !output_height)
        return Result::Failure(ErrorCode::InvalidArgument, "hs_renderer_d3d12",
                               "View target extents must be nonzero.");
    for (const auto format : {DXGI_FORMAT_R16G16_SNORM, DXGI_FORMAT_R32_UINT,
                              DXGI_FORMAT_R32G32_UINT,
                              DXGI_FORMAT_R16G16B16A16_FLOAT})
    {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format};
        const auto queried = device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,
                                                         &support, sizeof(support));
        if (FAILED(queried)) return HResultFailure("Query view target format", queried);
        const auto required = D3D12_FORMAT_SUPPORT1_RENDER_TARGET |
                              D3D12_FORMAT_SUPPORT1_SHADER_LOAD;
        if ((support.Support1 & required) != required)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Selected temporal view target format is unsupported.");
    }

    D3D12MA::ALLOCATION_DESC allocation{};
    allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
    const auto create = [&](AllocationResource &resource, DXGI_FORMAT format,
                             std::uint32_t target_width,
                             std::uint32_t target_height) -> Result {
        D3D12_RESOURCE_DESC description{};
        description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        description.Width = target_width;
        description.Height = target_height;
        description.DepthOrArraySize = description.MipLevels = 1;
        description.Format = format;
        description.SampleDesc.Count = 1;
        description.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CLEAR_VALUE clear{};
        clear.Format = format;
        return CreateAllocation(resource, allocation, description,
                                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear);
    };
    if (native_resolve)
    {
    for (auto &history : targets.temporal_normal_history)
        if (auto result = create(history, DXGI_FORMAT_R16G16_SNORM,
                                  output_width, output_height); !result)
            return result;
    for (auto &history : targets.temporal_material_history)
        if (auto result = create(history, DXGI_FORMAT_R32G32_UINT,
                                  output_width, output_height); !result)
            return result;
    }
    if (auto result = create(targets.display_linear, DXGI_FORMAT_R16G16B16A16_FLOAT,
                              output_width, output_height); !result)
        return result;
    return create(targets.composite_hdr, DXGI_FORMAT_R16G16B16A16_FLOAT,
                   capacity_width, capacity_height);
}

Result D3D12Renderer::Impl::PrepareExposureResources(OwnedView &owner)
{
    AllocationResource value, initial;
    D3D12MA::ALLOCATION_DESC allocation{};
    allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
    if (auto result = CreateAllocation(value, allocation, BufferDescription(2 * sizeof(float)),
            D3D12_RESOURCE_STATE_COPY_DEST); !result) return result;
    allocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
    constexpr std::array initial_values{1.0f, 1.0f};
    if (auto result = CreateAllocation(initial, allocation,
            BufferDescription(sizeof(initial_values)), D3D12_RESOURCE_STATE_GENERIC_READ); !result)
        return result;
    void *mapped{};
    const D3D12_RANGE no_read{};
    const auto map_result = initial.resource->Map(0, &no_read, &mapped);
    if (FAILED(map_result)) return HResultFailure("Map initial exposure upload", map_result);
    std::memcpy(mapped, initial_values.data(), sizeof(initial_values));
    const D3D12_RANGE written{0, sizeof(initial_values)};
    initial.resource->Unmap(0, &written);

    using std::swap;
    swap(owner.exposure_value, value);
    swap(owner.initial_exposure, initial);
    owner.exposure_initialized = false;
    // The first frame graph copies the immutable upload into the value. No
    // command submission or blocking startup upload occurs in resource creation.
    return Result::Success();
}

void D3D12Renderer::Impl::WriteViewDescriptors(OwnedView &owner, std::uint32_t frame,
                                              std::uint32_t read_history) noexcept
{
    // Both guide targets have stable RTV slots; read/write indices select the
    // shader history and the frame's target bindings independently.
    auto shadow_null = srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    shadow_null.ptr += (static_cast<SIZE_T>(frame) * kTextureDescriptorCount + kVirtualShadowDescriptorOffset) * srv_stride;
    for (UINT index = 0; index < kVirtualShadowDescriptorCount; ++index)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (index == VirtualShadowGraphicsSrvStaticBank || index == VirtualShadowGraphicsSrvDynamicBank ||
            index == VirtualShadowGraphicsSrvRootStatic || index == VirtualShadowGraphicsSrvRootDynamic)
        {
            view.Format = DXGI_FORMAT_R32_FLOAT;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Texture2D.MipLevels = 1;
        }
        else
        {
            view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            view.Buffer.NumElements = index == VirtualShadowGraphicsSrvMetadata ? sizeof(VirtualShadowConstants) / 4 : 1;
            if (index == VirtualShadowGraphicsSrvMetadata) { view.Format = DXGI_FORMAT_R32_TYPELESS; view.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW; }
            else view.Buffer.StructureByteStride = 32;
        }
        device->CreateShaderResourceView(nullptr, &view, shadow_null);
        shadow_null.ptr += srv_stride;
    }
    auto hlod_null = srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    hlod_null.ptr += (static_cast<SIZE_T>(frame) * kTextureDescriptorCount + kHlodDescriptorOffset) * srv_stride;
    for (UINT index = 0; index != 2; ++index)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        view.Buffer.NumElements = 1;
        view.Buffer.StructureByteStride = 16;
        device->CreateShaderResourceView(nullptr, &view, hlod_null);
        hlod_null.ptr += srv_stride;
    }
    auto local_probe_null = srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    local_probe_null.ptr += (static_cast<SIZE_T>(frame) * kTextureDescriptorCount + kLocalProbeDescriptorOffset) * srv_stride;
    for (UINT index = 0; index != kLocalProbeSrvCount; ++index)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Format = index == 3 ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT;
        if (index < 2) { view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY; view.TextureCubeArray.MipLevels = 1; view.TextureCubeArray.NumCubes = 1; }
        else if (index == 3) { view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY; view.Texture2DArray.MipLevels = 1; view.Texture2DArray.ArraySize = 6; }
        else
        {
            view.Format = DXGI_FORMAT_UNKNOWN; view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            view.Buffer.NumElements = 1; view.Buffer.StructureByteStride = index == 2 ? 16 : 128;
        }
        device->CreateShaderResourceView(nullptr, &view, local_probe_null);
        local_probe_null.ptr += srv_stride;
    }
    auto local_shadow_null = srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    local_shadow_null.ptr += (static_cast<SIZE_T>(frame) * kTextureDescriptorCount + kLocalShadowDescriptorOffset) * srv_stride;
    for (UINT index = 0; index < kLocalShadowDescriptorCount; ++index)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (index == LocalShadowSrvStaticBank || index == LocalShadowSrvDynamicBank)
        {
            view.Format = DXGI_FORMAT_R32_FLOAT;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Texture2D.MipLevels = 1;
        }
        else
        {
            view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            if (index == LocalShadowSrvMetadata || index == LocalShadowSrvRecords)
            {
                view.Format = DXGI_FORMAT_R32_TYPELESS;
                view.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
                view.Buffer.NumElements = static_cast<UINT>((index == LocalShadowSrvMetadata
                    ? sizeof(LocalShadowMetadata) : sizeof(GpuLocalShadowRecord)) / 4);
            }
            else
            {
                view.Buffer.NumElements = 1;
                view.Buffer.StructureByteStride = HS_LOCAL_SHADOW_DRAW_BYTES;
            }
        }
        device->CreateShaderResourceView(nullptr, &view, local_shadow_null);
        local_shadow_null.ptr += srv_stride;
    }
    auto rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(kFrameCount + frame * kRtvBankStride + kViewRtvOffset) * rtv_stride;
    const auto create_rtv = [&](ID3D12Resource *resource, DXGI_FORMAT format) {
        D3D12_RENDER_TARGET_VIEW_DESC view{};
        view.Format = format;
        view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        device->CreateRenderTargetView(resource, &view, rtv);
        rtv.ptr += rtv_stride;
    };
    for (auto &history : owner.targets.temporal_normal_history)
        create_rtv(history.resource.Get(), DXGI_FORMAT_R16G16_SNORM);
    for (auto &history : owner.targets.temporal_material_history)
        create_rtv(history.resource.Get(), DXGI_FORMAT_R32G32_UINT);
    create_rtv(owner.targets.composite_hdr.resource.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    create_rtv(owner.targets.display_linear.resource.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);

    auto descriptor = srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    descriptor.ptr += (static_cast<SIZE_T>(frame) * kTextureDescriptorCount +
                       kViewDescriptorOffset) * srv_stride;
    const auto create_texture_srv = [&](ID3D12Resource *resource, DXGI_FORMAT format) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = format;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(resource, &view, descriptor);
        descriptor.ptr += srv_stride;
    };
    create_texture_srv(owner.targets.temporal_normal_history[read_history].resource.Get(), DXGI_FORMAT_R16G16_SNORM);
    create_texture_srv(owner.targets.temporal_material_history[read_history].resource.Get(), DXGI_FORMAT_R32G32_UINT);
    create_texture_srv(owner.targets.composite_hdr.resource.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    create_texture_srv(owner.targets.display_linear.resource.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);

    D3D12_SHADER_RESOURCE_VIEW_DESC exposure_srv{};
    exposure_srv.Format = DXGI_FORMAT_UNKNOWN;
    exposure_srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    exposure_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    exposure_srv.Buffer.NumElements = 2;
    exposure_srv.Buffer.StructureByteStride = sizeof(float);
    device->CreateShaderResourceView(owner.exposure_value.resource.Get(),
                                     &exposure_srv, descriptor);
    descriptor.ptr += srv_stride;
    create_texture_srv(nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);
    create_texture_srv(nullptr, DXGI_FORMAT_R16_FLOAT);
    InitializeFrameSamplerDescriptors(frame);
}

Result D3D12Renderer::Impl::PrepareDecalSurface(const RendererConfig &candidate_config,
    ViewExtent capacity, bool admitted_work, DecalSurfaceCandidate &candidate) const
{
    // Prepare produces a candidate independently; the selected OwnedView takes
    // ownership when it commits the candidate after its own completion checks.
    return DecalSurfaceSystem{}.Prepare(device.Get(), allocator, root_signature.Get(), pipeline_cache, capacity, kFrameCount,
        admitted_work, [&](std::string_view name, std::vector<std::byte> &bytes) {
            if (candidate_config.packed_content && name == "decal_surface_cs.dxil")
            {
                for (const auto &material : candidate_config.packed_materials)
                {
                    if (material.kind != render_data::MaterialKind::Decal) continue;
                    const auto program = std::ranges::find(material.programs, render_data::MaterialProgramKind::DecalSurfaceCS,
                        &render_data::MaterialProgramDescriptor::kind);
                    if (program != material.programs.end() && program->product_id == "render/shader/decal_surface_cs.dxil")
                    {
                        StartupOperationScope timing(RendererStartupOperation::CheckedBinaryRead);
                        return ReadRendererMaterialProgram(candidate_config, *program, bytes);
                    }
                }
                return Result::Failure(ErrorCode::InvalidState, "RendererPack", "Missing declared decal Surface program.");
            }
            RendererAssetSource path;
            if (auto r = ResolveRendererAsset(candidate_config, "render/shader/" + std::string(name), path); !r) return r;
            return ReadBinary(path, bytes);
        }, candidate);
}


void D3D12Renderer::Impl::InvalidateCanonicalDeformationAfterCompletion() noexcept
{
#if defined(HS_DEVELOPMENT_TOOLS)
    for (auto &[id, view] : owned_views)
    {
        view->hdr_capture_source.Reset();
        view->hdr_capture_valid = false;
    }
#endif
    for (auto &[id, view] : owned_views)
    {
        if (id == active_view_id.value) continue;
        view->previous_skin_deformation.reset();
        view->previous_instances.reset();
        view->skin_history.Clear();
    }
    canonical_skin_current.reset();
    canonical_instance_current.reset();
    canonical_skin_frames.clear();
    for (auto &frame : frames) frame.skin_cache_valid = false;
}

Result D3D12Renderer::Impl::ResetOwnedViewAfterCompletion(OwnedView &view)
{
    view.last_history_frame_slot = UINT32_MAX;
    ResetClusterViewResources(view.cluster_view);
    if (view.reconstruction_provider)
        if (auto r = view.reconstruction_provider->ResetAfterCompletion(); !r) return r;
    if (auto r = view.ambient_occlusion.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.adaptive_shading.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.subsurface.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.screen_reflections.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = RetireLayeredTranslucency(view.translucency); !r) return r;
    if (auto r = view.hdr_post.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.screen_overlay.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.virtual_shadows.Commit(VirtualShadowCandidate{}, graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.local_shadows.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.volumetrics.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.light_list.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.decal_surface.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    if (auto r = view.reconstruction_guides.ResetAfterCompletion(graph_queue_executor.Completed()); !r) return r;
    return Result::Success();
}

Result D3D12Renderer::Impl::ResetOwnedViewsAfterCompletion()
{
    for (auto &[id, view] : owned_views)
        if (auto r = ResetOwnedViewAfterCompletion(*view); !r) return r;
    for (auto &candidate : unresolved_view_candidates)
        if (auto r = ResetOwnedViewAfterCompletion(*candidate); !r) return r;
    unresolved_view_candidates.clear();
    owned_views.clear();
    timing_previous_source_endpoints.clear();
    return Result::Success();
}
} // namespace hs
