#pragma once

#include "renderer_impl.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace hs
{
struct ArcherPoseLookup
{
    std::span<const std::uint32_t> ordered_source_indices;
    std::span<const std::uint32_t> original_source_ordinals;
    std::span<const AnimationPoseRef *const> poses_by_source;
    AnimationPoseRef fallback{};
    [[nodiscard]] const AnimationPoseRef &operator()(std::size_t ordered) const;
};

struct ArcherRig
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
    const render_data::CharacterAnimationExtensionData *named_animations{};
    std::uint32_t bone_count{};
    float ground_offset{};
};

struct ArcherPaletteInputs
{
    const ArcherRig &rig;
    const ArcherPoseLookup &poses;
    std::span<const RenderInstance> instances;
    std::size_t first{}, count{};
    std::span<std::byte> destination;
};

struct ArcherPalettes
{
    std::vector<std::size_t> sources;
    std::vector<std::uint32_t> slots;
};

// A null pose samples the clip named by the instance.
[[nodiscard]] Result SampleArcherSkin(const ArcherRig &rig, const RenderInstance &instance,
    const AnimationPoseRef *pose, std::span<DirectX::XMFLOAT4X4> output);
[[nodiscard]] Result PrepareArcherPalettes(const ArcherPaletteInputs &inputs,
    std::vector<PreparedArcherPalette> &cache, ArcherPalettes &palettes);
}
