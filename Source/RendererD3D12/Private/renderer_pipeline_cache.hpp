#pragma once

#include <hs/core/result.hpp>
#include <d3d12.h>
#include <dxgi.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>

namespace hs
{
#if defined(HS_DEVELOPMENT_TOOLS)
struct RendererPsoCacheStats;
#endif

class RendererPipelineCache
{
  public:
    RendererPipelineCache();
    ~RendererPipelineCache();
    RendererPipelineCache(const RendererPipelineCache &)=delete;
    RendererPipelineCache &operator=(const RendererPipelineCache &)=delete;
    [[nodiscard]] Result Initialize(ID3D12Device *device,IDXGIAdapter *adapter,
        std::filesystem::path cache_directory,bool capture_timings=false);
    [[nodiscard]] Result RegisterRootSignature(ID3D12RootSignature *root,
        std::span<const std::byte> serialized);
    [[nodiscard]] Result RegisterShaderOwner(std::span<const std::byte> shader,
        std::string_view expected_digest,bool bytes_already_verified);
    void ClearShaderOwners() noexcept;
    [[nodiscard]] HRESULT CreateGraphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC *description,
        REFIID iid,void **output);
    [[nodiscard]] HRESULT CreateCompute(const D3D12_COMPUTE_PIPELINE_STATE_DESC *description,
        REFIID iid,void **output);
    [[nodiscard]] HRESULT CreateMesh(ID3D12Device2 *device,
        const D3D12_GRAPHICS_PIPELINE_STATE_DESC &graphics,D3D12_SHADER_BYTECODE mesh_shader,
        ID3D12PipelineState **output);
    [[nodiscard]] Result Flush();
    void Reset() noexcept;
#if defined(HS_DEVELOPMENT_TOOLS)
    [[nodiscard]] RendererPsoCacheStats Stats() const;
#endif
  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
