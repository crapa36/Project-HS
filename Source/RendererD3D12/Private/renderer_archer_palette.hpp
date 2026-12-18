#pragma once

#include "renderer_impl.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace hs
{
// Archer poses resolve through the original snapshot ordinal. An archer the
// snapshot did not pose takes the first snapshot archer's pose.
struct ArcherPoseLookup
{
    std::span<const std::uint32_t> ordered_source_indices;
    std::span<const std::uint32_t> original_source_ordinals;
    std::span<const AnimationPoseRef *const> poses_by_source;
    AnimationPoseRef fallback{};
    [[nodiscard]] const AnimationPoseRef &operator()(std::size_t ordered) const;
};

struct ArcherPaletteInputs
{
    std::span<const CharacterClipHeader> clips;
    std::span<const CharacterLocalTransform> transforms;
    std::span<const render_data::PackedCharacterTransform> packed_transforms;
    std::span<const std::uint16_t> parents;
    std::span<const std::array<float, 16>> inverse_bind_matrices;
    std::span<const float> upper_body_weights;
    std::span<const SkinnedVertex> support_vertices;
    const render_data::AnimationDescriptor *compiled_animation{};
    std::span<const render_data::PackedCharacterTransform> named_packed_transforms;
    const render_data::CharacterAnimationExtensionData &named_animations;
    std::uint32_t bone_count{};
    float ground_offset{};
    const ArcherPoseLookup &poses;
    std::span<const RenderInstance> instances;
    std::size_t first{}, count{};
    // count palettes of bone_count matrices each.
    std::span<std::byte> destination;
};

struct ArcherPalettes
{
    // Cache entry behind each uploaded palette slot.
    std::vector<std::size_t> sources;
    // Upload slot per ordered instance; UINT32_MAX outside the archer range.
    std::vector<std::uint32_t> slots;
};

// Instances sharing a pose sample key share one uploaded palette. New samples
// append to cache, so callers keep cache indices, never entry addresses.
[[nodiscard]] Result PrepareArcherPalettes(const ArcherPaletteInputs &inputs,
    std::vector<PreparedArcherPalette> &cache, ArcherPalettes &palettes);
} // namespace hs
