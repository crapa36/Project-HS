#pragma once
#include <hs/core/types.hpp>
#include <array>
#include <cstdint>
#include "../../../../../Content/Shaders/vfx_emitter_abi.hlsli"

namespace hs
{
#define HS_VFX_ENTRY(name) name,
enum class VfxEmitterMotion : std::uint32_t { HS_VFX_MOTIONS(HS_VFX_ENTRY) };
enum class VfxLayer : std::uint8_t { HS_VFX_LAYERS(HS_VFX_ENTRY) };
#undef HS_VFX_ENTRY
#define HS_VFX_ENTRY(name) + 1
inline constexpr std::size_t kVfxLayerCount = 0 HS_VFX_LAYERS(HS_VFX_ENTRY);
#undef HS_VFX_ENTRY
#define HS_VFX_ENTRY(name) name,
enum class VfxSymbol : std::uint8_t { HS_VFX_SYMBOLS(HS_VFX_ENTRY) };
#undef HS_VFX_ENTRY
#define HS_VFX_ENTRY(name, layer) name,
enum class VfxEmitterMaterial : std::uint32_t { HS_VFX_MATERIALS(HS_VFX_ENTRY) };
#undef HS_VFX_ENTRY

[[nodiscard]] constexpr VfxLayer LayerOf(VfxEmitterMaterial material) noexcept
{
#define HS_VFX_ENTRY(name, layer) VfxLayer::layer,
    constexpr std::array layers{HS_VFX_MATERIALS(HS_VFX_ENTRY)};
#undef HS_VFX_ENTRY
    return layers[static_cast<std::size_t>(material)];
}

namespace vfx_emitter_fields
{
using Float = float;
using Float3 = hs::Float3;
using Float4 = std::array<float, 4>;
using Uint = std::uint32_t;
using Motion = VfxEmitterMotion;
using Material = VfxEmitterMaterial;
}
#define HS_VFX_FIELD(type, name) vfx_emitter_fields::type name{};
struct VfxEmitterInput
{
    HS_VFX_EMITTER_FIELDS(HS_VFX_FIELD)
};
#undef HS_VFX_FIELD
static_assert(sizeof(VfxEmitterInput) == 128);
}
