#pragma once

#include "renderer_impl.hpp"

#include <array>
#include <cstdint>
#include <span>

namespace hs
{
constexpr UINT kDefaultSceneDrawMaterial = 0u;

// CPU-heap writes reach shaders through PublishFrameDescriptors, which copies
// this frame slot's table to the shader-visible heap before graph execution.
struct ViewDescriptorHeaps
{
    ID3D12Device *device{};
    ID3D12DescriptorHeap *srv_heap{};
    ID3D12DescriptorHeap *srv_cpu_heap{};
    ID3D12DescriptorHeap *sampler_heap{};
    UINT srv_stride{};
    std::uint32_t sampler_stride{};
    std::uint32_t frame_slot{};
};

struct ViewRawBuffer
{
    ID3D12Resource *resource{};
    std::uint64_t offset{};
    std::uint64_t bytes{};
};

struct ViewDescriptorInputs
{
    ViewRawBuffer previous_scene;
    ViewRawBuffer view_skins;
    ViewRawBuffer contact_map;
    ViewRawBuffer ribbon_history;
    // Null when the temporal history is invalid.
    ID3D12Resource *temporal_read{};
    ID3D12Resource *temporal_write{};
};

struct ViewDescriptorTables
{
    std::array<ID3D12DescriptorHeap *, 2> heaps{};
    D3D12_GPU_DESCRIPTOR_HANDLE sampler{};
    D3D12_GPU_DESCRIPTOR_HANDLE texture{};
    D3D12_GPU_DESCRIPTOR_HANDLE scene_skin{};
    D3D12_GPU_DESCRIPTOR_HANDLE ribbon_skin{};
    D3D12_GPU_DESCRIPTOR_HANDLE distortion{};
    D3D12_GPU_DESCRIPTOR_HANDLE decal{};
    D3D12_GPU_DESCRIPTOR_HANDLE bloom{};
    D3D12_GPU_DESCRIPTOR_HANDLE history_read{};
    D3D12_GPU_DESCRIPTOR_HANDLE history_write{};
    D3D12_GPU_DESCRIPTOR_HANDLE hero{};
    D3D12_GPU_DESCRIPTOR_HANDLE character{};
    D3D12_GPU_DESCRIPTOR_HANDLE curve{};
};

[[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE FrameCpuDescriptor(const ViewDescriptorHeaps &heaps, std::uint32_t offset);
void WriteTextureDescriptor(const ViewDescriptorHeaps &heaps, std::uint32_t offset, ID3D12Resource *resource,
    DXGI_FORMAT format);
// Copies a service's SRV run into consecutive frame-table slots from offset.
void CopyFrameDescriptors(const ViewDescriptorHeaps &heaps, std::uint32_t offset,
    std::span<const D3D12_CPU_DESCRIPTOR_HANDLE> sources);

struct SurfaceDescriptorResources
{
    ID3D12Resource *base{};
    ID3D12Resource *normal{};
    ID3D12Resource *material{};
};

// Every waited bank publishes the current Surface packet. Empty frames
// restore original inputs instead of retaining an earlier decal export.
void WriteSurfaceDescriptors(const ViewDescriptorHeaps &heaps, const SurfaceDescriptorResources &surface);

[[nodiscard]] ViewDescriptorTables WriteViewDescriptorTables(const ViewDescriptorHeaps &heaps,
    const ViewDescriptorInputs &inputs);

// Copies the texture table at offset with t10 replaced by input.
[[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE WriteAlternateTextureTable(const ViewDescriptorHeaps &heaps,
    std::uint32_t offset, ID3D12Resource *input);

struct ViewRootBindings
{
    ID3D12RootSignature *root_signature{};
    ViewDescriptorTables tables;
    D3D12_GPU_VIRTUAL_ADDRESS frame_constants{};
    D3D12_GPU_VIRTUAL_ADDRESS ground_gaps{};
    D3D12_GPU_VIRTUAL_ADDRESS decals{};
    D3D12_GPU_VIRTUAL_ADDRESS rest_vertices{};
    // Zero when the previous skin cache is invalid.
    D3D12_GPU_VIRTUAL_ADDRESS previous_skin_vertices{};
    // Zero when the view has no skinned instances.
    D3D12_GPU_VIRTUAL_ADDRESS skin_vertices{};
    D3D12_VIEWPORT viewport{};
    D3D12_RECT scissor{};
};

void BindGraphicsRoots(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings);
void BindGraphics(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings);
void BindCompute(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings);
void BindSurfaceCompute(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings);
// Scene and ribbon shaders share roots 18..20: rebind after a signature change
// or the last ribbon draw. Static-only draws disable the skin cache and read the
// resident undeformed vertices instead of unrelated upload data.
void BindSceneDeformationRoots(ID3D12GraphicsCommandList *list, const ViewRootBindings &bindings,
    bool cached_skin_enabled, bool history_enabled);
void DrawFullscreen(ID3D12GraphicsCommandList *list, ID3D12PipelineState *pipeline,
    D3D12_CPU_DESCRIPTOR_HANDLE target, D3D12_GPU_DESCRIPTOR_HANDLE input_table);
} // namespace hs
