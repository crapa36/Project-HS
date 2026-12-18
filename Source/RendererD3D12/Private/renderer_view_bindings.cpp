#include "renderer_view_bindings.hpp"

#include <iterator>

namespace hs
{
namespace
{
constexpr DXGI_FORMAT kHdrColorFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

D3D12_GPU_DESCRIPTOR_HANDLE Offset(D3D12_GPU_DESCRIPTOR_HANDLE table, std::uint32_t count, UINT stride)
{
    table.ptr += static_cast<UINT64>(count) * stride;
    return table;
}
} // namespace

D3D12_CPU_DESCRIPTOR_HANDLE FrameCpuDescriptor(const ViewDescriptorHeaps &heaps, std::uint32_t offset)
{
    auto handle = heaps.srv_cpu_heap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += (static_cast<SIZE_T>(heaps.frame_slot) * kTextureDescriptorCount + offset) * heaps.srv_stride;
    return handle;
}

void WriteTextureDescriptor(const ViewDescriptorHeaps &heaps, std::uint32_t offset, ID3D12Resource *resource,
    DXGI_FORMAT format)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    heaps.device->CreateShaderResourceView(resource, &view, FrameCpuDescriptor(heaps, offset));
}

void CopyFrameDescriptors(const ViewDescriptorHeaps &heaps, std::uint32_t offset,
    std::span<const D3D12_CPU_DESCRIPTOR_HANDLE> sources)
{
    auto destination = FrameCpuDescriptor(heaps, offset);
    for (const auto source : sources)
    {
        heaps.device->CopyDescriptorsSimple(1, destination, source, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        destination.ptr += heaps.srv_stride;
    }
}

void WriteSurfaceDescriptors(const ViewDescriptorHeaps &heaps, const SurfaceDescriptorResources &surface)
{
    for (const auto offset : {0u, kToneMapInputDescriptorOffset, kFxaaInputDescriptorOffset})
    {
        WriteTextureDescriptor(heaps, offset, surface.base, DXGI_FORMAT_R8G8B8A8_UNORM);
        WriteTextureDescriptor(heaps, offset + 1u, surface.normal, DXGI_FORMAT_R16G16_SNORM);
    }
    WriteTextureDescriptor(heaps, kPostTextureDescriptorCount + kCharacterDescriptorCount +
        kMonsterPbrDescriptorCount + kEnvironmentDescriptorCount - 2u, surface.material, DXGI_FORMAT_R8G8B8A8_UNORM);
}

ViewDescriptorTables WriteViewDescriptorTables(const ViewDescriptorHeaps &heaps, const ViewDescriptorInputs &inputs)
{
    const auto stride = heaps.srv_stride;
    const auto view_skin_cpu = FrameCpuDescriptor(heaps, kViewSkinDescriptorOffset);
    const ViewRawBuffer view_skin_buffers[]{inputs.previous_scene, inputs.view_skins, inputs.contact_map,
        inputs.ribbon_history};
    for (std::uint32_t entry = 0; entry < std::size(view_skin_buffers); ++entry)
    {
        const auto &buffer = view_skin_buffers[entry];
        D3D12_SHADER_RESOURCE_VIEW_DESC descriptor{};
        descriptor.Format = DXGI_FORMAT_R32_TYPELESS;
        descriptor.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        descriptor.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        descriptor.Buffer.FirstElement = buffer.offset / 4u;
        descriptor.Buffer.NumElements = static_cast<UINT>(buffer.bytes / 4u);
        descriptor.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        auto destination = view_skin_cpu;
        destination.ptr += entry * stride;
        heaps.device->CreateShaderResourceView(buffer.resource, &descriptor, destination);
    }
    auto view_skin_source = view_skin_cpu;
    view_skin_source.ptr += stride;
    auto ribbon_skin_destination = view_skin_cpu;
    ribbon_skin_destination.ptr += 4u * stride;
    heaps.device->CopyDescriptorsSimple(2, ribbon_skin_destination, view_skin_source,
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    WriteTextureDescriptor(heaps, kTemporalTextureDescriptorOffset, inputs.temporal_read, kHdrColorFormat);
    WriteTextureDescriptor(heaps, kTemporalTextureDescriptorOffset + 1u, inputs.temporal_write, kHdrColorFormat);

    auto sampler = heaps.sampler_heap->GetGPUDescriptorHandleForHeapStart();
    sampler.ptr += static_cast<UINT64>(heaps.frame_slot) * 2 * heaps.sampler_stride;
    const auto texture = Offset(heaps.srv_heap->GetGPUDescriptorHandleForHeapStart(),
        heaps.frame_slot * kTextureDescriptorCount, stride);
    const auto scene_skin = Offset(texture, kViewSkinDescriptorOffset, stride);
    const auto character = Offset(texture, kPostTextureDescriptorCount, stride);
    return {
        .heaps{heaps.srv_heap, heaps.sampler_heap},
        .sampler = sampler,
        .texture = texture,
        .scene_skin = scene_skin,
        .ribbon_skin = Offset(scene_skin, 3u, stride),
        // Share the frame-transient SRV layout used by descriptor creation. The
        // preceding environment table can grow without shifting this binding.
        .distortion = Offset(texture, kVfxDistortionDescriptorOffset, stride),
        .decal = Offset(texture, kVfxDistortionDescriptorOffset + 3u, stride),
        .bloom = Offset(texture, kBloomTextureDescriptorOffset, stride),
        .history_read = Offset(texture, kTemporalTextureDescriptorOffset, stride),
        .history_write = Offset(texture, kTemporalTextureDescriptorOffset + 1u, stride),
        .hero = Offset(texture, kLayeredTranslucencyDescriptorOffset, stride),
        .character = character,
        .curve = Offset(character, kCharacterDescriptorCount + kMonsterPbrDescriptorCount +
            kEnvironmentDescriptorCount + kVfxGradientDescriptorCount + 3u, stride),
    };
}

D3D12_GPU_DESCRIPTOR_HANDLE WriteAlternateTextureTable(const ViewDescriptorHeaps &heaps, std::uint32_t offset,
    ID3D12Resource *input)
{
    WriteTextureDescriptor(heaps, offset + 8u, input, kHdrColorFormat); // t10 (PostB) in the t2..t11 table.
    return Offset(heaps.srv_heap->GetGPUDescriptorHandleForHeapStart(),
        heaps.frame_slot * kTextureDescriptorCount + offset, heaps.srv_stride);
}

void BindGraphicsRoots(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings)
{
    const auto &tables = bindings.tables;
    list->SetGraphicsRootSignature(bindings.root_signature);
    list->SetDescriptorHeaps(static_cast<UINT>(tables.heaps.size()), tables.heaps.data());
    list->SetGraphicsRootDescriptorTable(0, tables.sampler);
    const std::array<UINT, 2> draw_defaults{0u, kDefaultSceneDrawMaterial};
    list->SetGraphicsRoot32BitConstants(6, 2, draw_defaults.data(), 0);
    list->SetGraphicsRootDescriptorTable(5, tables.texture);
    list->SetGraphicsRootDescriptorTable(13, tables.character);
    list->SetGraphicsRootDescriptorTable(19, tables.scene_skin);
    list->SetGraphicsRootDescriptorTable(24, tables.curve);
    list->SetGraphicsRootDescriptorTable(26, tables.distortion);
    list->SetGraphicsRootDescriptorTable(29, tables.decal);
    list->SetGraphicsRootDescriptorTable(30, tables.bloom);
    list->SetGraphicsRootDescriptorTable(32, tables.history_read);
    list->SetGraphicsRootDescriptorTable(33, tables.history_write);
    list->SetGraphicsRootDescriptorTable(36, tables.hero);
    list->SetGraphicsRootConstantBufferView(15, bindings.frame_constants);
    list->SetGraphicsRootShaderResourceView(25, bindings.ground_gaps);
    list->SetGraphicsRootShaderResourceView(28, bindings.decals);
}

void BindGraphics(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings)
{
    BindGraphicsRoots(list, bindings);
    list->RSSetViewports(1, &bindings.viewport);
    list->RSSetScissorRects(1, &bindings.scissor);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

void BindCompute(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings)
{
    const auto &tables = bindings.tables;
    list->SetComputeRootSignature(bindings.root_signature);
    list->SetComputeRootConstantBufferView(15, bindings.frame_constants);
    list->SetDescriptorHeaps(static_cast<UINT>(tables.heaps.size()), tables.heaps.data());
    list->SetComputeRootDescriptorTable(0, tables.sampler);
    list->SetComputeRootDescriptorTable(19, tables.scene_skin);
    list->SetComputeRootDescriptorTable(32, tables.history_read);
    const std::array<UINT, 2> defaults{};
    list->SetComputeRoot32BitConstants(6, 2, defaults.data(), 0);
}

void BindSurfaceCompute(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings)
{
    BindCompute(list, bindings);
    list->SetComputeRootDescriptorTable(13, bindings.tables.character);
    list->SetComputeRootDescriptorTable(26, bindings.tables.distortion);
    list->SetComputeRootShaderResourceView(18, bindings.previous_skin_vertices
        ? bindings.previous_skin_vertices : bindings.frame_constants);
    list->SetComputeRootShaderResourceView(20, bindings.skin_vertices
        ? bindings.skin_vertices : bindings.frame_constants);
}

void BindSceneDeformationRoots(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings,
    bool cached_skin_enabled, bool history_enabled)
{
    const bool cached_skin = cached_skin_enabled && bindings.skin_vertices;
    const auto current = cached_skin ? bindings.skin_vertices : bindings.rest_vertices;
    const auto previous = cached_skin && history_enabled && bindings.previous_skin_vertices
        ? bindings.previous_skin_vertices : current;
    list->SetGraphicsRootShaderResourceView(18, previous);
    list->SetGraphicsRootDescriptorTable(19, bindings.tables.scene_skin);
    list->SetGraphicsRootShaderResourceView(20, current);
}

void DrawFullscreen(ID3D12GraphicsCommandList *list, ID3D12PipelineState *pipeline,
    D3D12_CPU_DESCRIPTOR_HANDLE target, D3D12_GPU_DESCRIPTOR_HANDLE input_table)
{
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    list->SetPipelineState(pipeline);
    list->SetGraphicsRootDescriptorTable(5, input_table);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}
} // namespace hs
