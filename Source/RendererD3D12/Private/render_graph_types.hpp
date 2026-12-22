#pragma once

#include <cstdint>

namespace hs
{
enum class Access : std::uint8_t
{
    Undefined,
    Common,
    ShaderRead,
    ComputeRead,
    RenderTarget,
    DepthRead,
    DepthWrite,
    UnorderedRead,
    UnorderedWrite,
    CopySource,
    CopyDest,
    VertexBuffer,
    IndexBuffer,
    VertexShaderRead,
    IndirectArgs,
    Present,
    DepthShaderRead,
    AllShaderRead,
    ShadingRateSource,
    ConstantBuffer,
};

enum class ResourceKind : std::uint8_t
{
    Texture,
    Buffer,
};

struct ResourceHandle
{
    std::uint32_t value{};
    ResourceKind kind{};

    [[nodiscard]] bool operator==(const ResourceHandle &) const noexcept = default;
    [[nodiscard]] explicit operator bool() const noexcept { return value != 0; }
};

using TextureHandle = ResourceHandle;
using BufferHandle = ResourceHandle;

struct ResourceVersion
{
    ResourceHandle resource{};
    std::uint32_t ordinal{};

    [[nodiscard]] bool operator==(const ResourceVersion &) const noexcept = default;
};
}
