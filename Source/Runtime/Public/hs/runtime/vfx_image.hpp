#pragma once
#include <hs/render_data/vfx_entity_surface_input.hpp>
#include <hs/render_data/vfx_frame_input.hpp>
#include <hs/render_data/vfx_screen_input.hpp>
#include <algorithm>
#include <span>

// The cooked effect catalog: what gameplay may ask for, and the few effects that are data instead of code.
// Records are written and read verbatim, so every field is fixed-width and no record has padding.
namespace hs
{
enum class VfxInputMode : std::uint32_t { Event, Persistent };
struct VfxEffectRecord
{
    std::uint64_t effect_id{};
    VfxEffectHandle handle{}; // One-based row of this effect.
    VfxInputMode input_mode{};
    VfxPayloadKind payload_kind{};
    float seconds{};          // Zero while a gameplay owner decides the length.

    [[nodiscard]] bool Timed() const noexcept { return seconds > 0.0f; }
};
struct VfxScreenRecipe
{
    VfxEffectHandle effect_handle{};
    std::uint32_t gradient_row{};
    VfxScreenShape shape{};
    float start{}, end{1}; // Part of the effect's life in which this overlay shows.
    Float3 rgb{};
    float alpha{}, hdr{}, center_clear{}, edge_power{};
};
struct VfxEntitySurfaceRecipe
{
    VfxEffectHandle effect_handle{};
    std::uint32_t gradient_row{};
    VfxEntitySurfaceShape shape{};
    VfxEntitySurfaceDirection direction{};
    std::uint32_t min_quality{};
    std::uint32_t outlives_body{}; // Drawn on a retained copy after gameplay removed the body.
    float start{}, end{1};
    Float3 rgb{};
    float alpha{}, hdr{}, noise_scale{}, edge_width{};
};
struct VfxEffectLookupRecord { std::uint64_t effect_id{}; VfxEffectHandle handle{}; };

// Borrowed immutable tables; the backing storage lives as long as the process.
struct VfxImage
{
    std::span<const VfxEffectRecord> effects;
    std::span<const VfxScreenRecipe> screen_recipes;
    std::span<const VfxEntitySurfaceRecipe> entity_surface_recipes;
    std::span<const VfxEffectLookupRecord> effect_lookup_by_id;

    [[nodiscard]] const VfxEffectRecord *Effect(VfxEffectHandle handle) const noexcept
    {
        return handle != 0 && handle <= effects.size() ? &effects[handle - 1] : nullptr;
    }
    [[nodiscard]] const VfxEffectRecord *FindEffect(std::uint64_t effect_id) const noexcept
    {
        const auto found = std::ranges::lower_bound(effect_lookup_by_id, effect_id, {}, &VfxEffectLookupRecord::effect_id);
        return found != effect_lookup_by_id.end() && found->effect_id == effect_id ? Effect(found->handle) : nullptr;
    }
    [[nodiscard]] bool IsScreenEffect(VfxEffectHandle handle) const noexcept
    {
        return std::ranges::contains(screen_recipes, handle, &VfxScreenRecipe::effect_handle);
    }
    [[nodiscard]] const VfxEntitySurfaceRecipe *FindEntitySurface(VfxEffectHandle handle) const noexcept
    {
        const auto found = std::ranges::find(entity_surface_recipes, handle, &VfxEntitySurfaceRecipe::effect_handle);
        return found == entity_surface_recipes.end() ? nullptr : &*found;
    }
};
}
