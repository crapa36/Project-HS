#pragma once
#include <hs/runtime/vfx_image.hpp>
#include <hs/core/result.hpp>
#include <cstddef>
#include <vector>

namespace hs
{
struct VfxImageData
{
    std::vector<VfxEffectRecord> effects;
    std::vector<VfxScreenRecipe> screen_recipes;
    std::vector<VfxEntitySurfaceRecipe> entity_surface_recipes;
    std::vector<VfxEffectLookupRecord> effect_lookup_by_id; // Derived when decoding.
    VfxImage View() const && = delete;
    [[nodiscard]] VfxImage View() const & noexcept
    {
        return {effects, screen_recipes, entity_surface_recipes, effect_lookup_by_id};
    }
};
[[nodiscard]] std::vector<std::byte> EncodeVfxImage(const VfxImageData &image);
// The cooker owns the content contract and the caller has verified the digest, so this checks only the format.
// Failure leaves output unchanged; successful decoding owns all view storage.
[[nodiscard]] Result DecodeVfxImage(std::span<const std::byte> bytes, VfxImageData &output);
}
