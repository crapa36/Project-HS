#include "renderer_archer_palette.hpp"

#include "renderer_named_animation.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

namespace hs
{
namespace
{
float EasedWeight(float weight)
{
    const auto clamped = std::clamp(weight, 0.0f, 1.0f);
    return clamped * clamped * (3.0f - 2.0f * clamped);
}

CharacterLocalTransform BlendTransform(const CharacterLocalTransform &first,
                                       const CharacterLocalTransform &second, float weight)
{
    CharacterLocalTransform output;
    for (std::size_t axis = 0; axis < 3; ++axis)
    {
        output.translation[axis] = std::lerp(first.translation[axis], second.translation[axis], weight);
        output.scale[axis] = std::lerp(first.scale[axis], second.scale[axis], weight);
    }
    auto first_rotation = DirectX::XMQuaternionNormalize(DirectX::XMVectorSet(
        first.rotation[0], first.rotation[1], first.rotation[2], first.rotation[3]));
    auto second_rotation = DirectX::XMQuaternionNormalize(DirectX::XMVectorSet(
        second.rotation[0], second.rotation[1], second.rotation[2], second.rotation[3]));
    if (DirectX::XMVectorGetX(DirectX::XMQuaternionDot(first_rotation, second_rotation)) < 0.0f)
        second_rotation = DirectX::XMVectorNegate(second_rotation);
    DirectX::XMFLOAT4 rotation;
    DirectX::XMStoreFloat4(&rotation, DirectX::XMQuaternionNormalize(
        DirectX::XMQuaternionSlerp(first_rotation, second_rotation, weight)));
    output.rotation = {rotation.x, rotation.y, rotation.z, rotation.w};
    return output;
}

struct LegacyClipFrames
{
    std::uint32_t first_transform_base;
    std::uint32_t second_transform_base;
    float fraction;
};

std::optional<LegacyClipFrames> FindLegacyClipFrames(const ArcherPaletteInputs &rig,
    CharacterAnimationClip clip, float time)
{
    const auto found = std::ranges::find(rig.clips, clip, &CharacterClipHeader::clip);
    if (found == rig.clips.end()) return std::nullopt;
    const auto normalized = found->looping ? time - std::floor(time) : std::clamp(time, 0.0f, 1.0f);
    const auto frame_position = normalized * static_cast<float>(found->frame_count - 1);
    const auto first_frame = static_cast<std::uint32_t>(frame_position);
    const auto second_frame = std::min(first_frame + 1, found->frame_count - 1);
    return LegacyClipFrames{found->first_transform + first_frame * rig.bone_count,
                            found->first_transform + second_frame * rig.bone_count,
                            frame_position - static_cast<float>(first_frame)};
}

CharacterLocalTransform SampleLegacyClip(const ArcherPaletteInputs &rig, const LegacyClipFrames &frames,
    std::uint32_t bone_index)
{
    const auto first_index = frames.first_transform_base + bone_index;
    const auto second_index = frames.second_transform_base + bone_index;
    const auto first = rig.packed_transforms.empty() ? rig.transforms[first_index]
        : rig.packed_transforms[first_index].Value();
    const auto second = rig.packed_transforms.empty() ? rig.transforms[second_index]
        : rig.packed_transforms[second_index].Value();
    return BlendTransform(first, second, frames.fraction);
}

Result SampleLegacyArcherPose(const ArcherPaletteInputs &rig, const AnimationPoseRef &pose,
    std::span<DirectX::XMFLOAT4X4> output)
{
    if (output.size() < rig.bone_count)
        return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                               "Legacy Archer palette destination is too small.");
    LegacyClipFrames base_clip{}, secondary_clip{};
    if (rig.bone_count != 0)
    {
        const auto base = FindLegacyClipFrames(rig, pose.clip,
            pose.normalized_time * std::max(0.0f, pose.playback_rate));
        const auto secondary = base ? FindLegacyClipFrames(rig, pose.secondary_clip,
            pose.secondary_normalized_time * std::max(0.0f, pose.secondary_playback_rate)) : std::nullopt;
        if (!secondary)
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Cooked animation transform cannot be blended.");
        base_clip = *base;
        secondary_clip = *secondary;
    }
    const auto secondary_weight = EasedWeight(pose.secondary_weight);
    const auto upper_body_weight = EasedWeight(pose.upper_body_weight);
    std::optional<LegacyClipFrames> upper_clip;
    std::array<DirectX::XMFLOAT4X4, kMaxCharacterBones> global_transforms{};
    for (std::uint32_t bone_index = 0; bone_index < rig.bone_count; ++bone_index)
    {
        auto base = SampleLegacyClip(rig, base_clip, bone_index);
        const auto secondary = SampleLegacyClip(rig, secondary_clip, bone_index);
        base = BlendTransform(base, secondary, secondary_weight);
        const auto upper_weight = upper_body_weight * rig.upper_body_weights[bone_index];
        if (upper_weight > 0.0f)
        {
            if (!upper_clip)
            {
                upper_clip = FindLegacyClipFrames(rig, pose.upper_body_clip,
                    pose.upper_body_normalized_time * std::max(0.0f, pose.upper_body_playback_rate));
                if (!upper_clip)
                    return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                           "Cooked upper-body animation cannot be blended.");
            }
            base = BlendTransform(base, SampleLegacyClip(rig, *upper_clip, bone_index), upper_weight);
        }
        const auto local =
            DirectX::XMMatrixScaling(base.scale[0], base.scale[1], base.scale[2]) *
            DirectX::XMMatrixRotationQuaternion(DirectX::XMVectorSet(
                base.rotation[0], base.rotation[1], base.rotation[2], base.rotation[3])) *
            DirectX::XMMatrixTranslation(base.translation[0], base.translation[1], base.translation[2]);
        const auto parent = rig.parents[bone_index];
        const auto global = parent == std::numeric_limits<std::uint16_t>::max()
            ? local : local * DirectX::XMLoadFloat4x4(&global_transforms[parent]);
        DirectX::XMStoreFloat4x4(&global_transforms[bone_index], global);
        DirectX::XMFLOAT4X4 inverse_bind;
        std::memcpy(&inverse_bind, rig.inverse_bind_matrices[bone_index].data(), sizeof(inverse_bind));
        const auto skin = DirectX::XMMatrixTranspose(DirectX::XMLoadFloat4x4(&inverse_bind)) * global;
        const auto determinant = DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(skin));
        if (!std::isfinite(determinant) || std::abs(determinant) <= 0.0001f ||
            DirectX::XMMatrixIsNaN(skin) || DirectX::XMMatrixIsInfinite(skin))
            return Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                   "Blended animation produced an invalid skin pose.");
        DirectX::XMStoreFloat4x4(&output[bone_index], DirectX::XMMatrixTranspose(skin));
    }
    // Local-TRS blending changes foot height even when both clips are grounded.
    // Correct the final skin pose before the instance ground offset. Death uses
    // the cooker's whole-body grounding instead of the standing support surface.
    if (pose.clip != CharacterAnimationClip::Death && !rig.support_vertices.empty())
    {
        float support_y = std::numeric_limits<float>::max();
        for (const auto &vertex : rig.support_vertices)
        {
            float y = 0.0f;
            for (std::size_t influence = 0; influence < vertex.bone_weights.size(); ++influence)
            {
                const auto &skin = output[vertex.bone_indices[influence]];
                y += vertex.bone_weights[influence] *
                     (skin._21 * vertex.position[0] + skin._22 * vertex.position[1] +
                      skin._23 * vertex.position[2] + skin._24);
            }
            support_y = std::min(support_y, y);
        }
        float correction = -rig.ground_offset - support_y;
        // The run leaves the ground between strides.
        if (correction < 0.0f && pose.secondary_clip == CharacterAnimationClip::Run)
            correction *= 1.0f - EasedWeight(pose.secondary_weight);
        for (std::uint32_t bone = 0; bone < rig.bone_count; ++bone)
            output[bone]._24 += correction;
    }
    return Result::Success();
}
} // namespace

const AnimationPoseRef &ArcherPoseLookup::operator()(std::size_t ordered) const
{
    if (const auto *candidate = poses_by_source[original_source_ordinals[ordered_source_indices[ordered]]])
        return *candidate;
    return fallback;
}

Result PrepareArcherPalettes(const ArcherPaletteInputs &inputs,
    std::vector<PreparedArcherPalette> &cache, ArcherPalettes &palettes)
{
    const auto stride = static_cast<std::size_t>(inputs.bone_count) * sizeof(DirectX::XMFLOAT4X4);
    const auto end = inputs.first + inputs.count;
    palettes.sources.clear();
    palettes.sources.reserve(inputs.count);
    palettes.slots.assign(end, std::numeric_limits<std::uint32_t>::max());
    for (std::size_t index = inputs.first; index < end; ++index)
    {
        const auto &instance = inputs.instances[index];
        const auto *instance_pose = instance.animation_clip_id.value ? nullptr : &inputs.poses(index);
        const auto key = MakeRenderPoseSampleKey(instance, instance_pose);
        const auto shared = std::ranges::find_if(palettes.sources,
            [&](std::size_t source) { return cache[source].key == key; });
        if (shared != palettes.sources.end())
        {
            palettes.slots[index] = static_cast<std::uint32_t>(shared - palettes.sources.begin());
            continue;
        }
        const auto slot = palettes.sources.size();
        auto cached = static_cast<std::size_t>(std::ranges::find_if(cache,
            [&](const auto &entry) { return entry.key == key; }) - cache.begin());
        if (cached == cache.size())
        {
            auto &next = cache.emplace_back();
            next.key = key;
            const auto output = std::span(next.bones.data(), inputs.bone_count);
            if (instance.animation_clip_id.value != 0)
            {
                const auto sampled = inputs.compiled_animation
                    ? SampleNamedCharacterAnimation(*inputs.compiled_animation,
                        inputs.named_packed_transforms, instance, output)
                    : SampleNamedCharacterAnimation(inputs.named_animations, instance, output);
                if (!sampled) return sampled;
            }
            else if (auto sampled = SampleLegacyArcherPose(inputs, *instance_pose, output); !sampled)
                return sampled;
        }
        std::memcpy(inputs.destination.data() + slot * stride, cache[cached].bones.data(), stride);
        palettes.sources.push_back(cached);
        palettes.slots[index] = static_cast<std::uint32_t>(slot);
    }
    return Result::Success();
}
} // namespace hs
