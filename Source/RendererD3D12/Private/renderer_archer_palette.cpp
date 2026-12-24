#include "renderer_archer_palette.hpp"

#include "renderer_character_pose.hpp"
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

struct LegacyClipFrames
{
    std::uint32_t first_transform_base;
    std::uint32_t second_transform_base;
    float fraction;
};

std::optional<LegacyClipFrames> FindLegacyClipFrames(const ArcherRig &rig,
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

CharacterLocalTransform SampleLegacyClip(const ArcherRig &rig, const LegacyClipFrames &frames,
    std::uint32_t bone_index)
{
    const auto first_index = frames.first_transform_base + bone_index;
    const auto second_index = frames.second_transform_base + bone_index;
    const auto first = rig.packed_transforms.empty() ? rig.transforms[first_index]
        : rig.packed_transforms[first_index].Value();
    const auto second = rig.packed_transforms.empty() ? rig.transforms[second_index]
        : rig.packed_transforms[second_index].Value();
    return BlendCharacterTransform(first, second, frames.fraction);
}

Result SampleLegacyArcherPose(const ArcherRig &rig, const AnimationPoseRef &pose,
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
    CharacterSkinComposer composer(rig.parents, rig.inverse_bind_matrices);
    for (std::uint32_t bone_index = 0; bone_index < rig.bone_count; ++bone_index)
    {
        auto base = SampleLegacyClip(rig, base_clip, bone_index);
        const auto secondary = SampleLegacyClip(rig, secondary_clip, bone_index);
        base = BlendCharacterTransform(base, secondary, secondary_weight);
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
            base = BlendCharacterTransform(base, SampleLegacyClip(rig, *upper_clip, bone_index), upper_weight);
        }
        output[bone_index] = composer.TransposedSkin(bone_index, base);
    }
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
        if (correction < 0.0f && pose.secondary_clip == CharacterAnimationClip::Run)
            correction *= 1.0f - EasedWeight(pose.secondary_weight);
        for (std::uint32_t bone = 0; bone < rig.bone_count; ++bone)
            output[bone]._24 += correction;
    }
    return Result::Success();
}
}

const AnimationPoseRef &ArcherPoseLookup::operator()(std::size_t ordered) const
{
    if (const auto *candidate = poses_by_source[original_source_ordinals[ordered_source_indices[ordered]]])
        return *candidate;
    return fallback;
}

Result SampleArcherSkin(const ArcherRig &rig, const RenderInstance &instance, const AnimationPoseRef *pose,
    std::span<DirectX::XMFLOAT4X4> output)
{
    if (pose) return SampleLegacyArcherPose(rig, *pose, output);
    return rig.compiled_animation
        ? SampleNamedCharacterAnimation(*rig.compiled_animation, rig.named_packed_transforms, instance, output)
        : SampleNamedCharacterAnimation(*rig.named_animations, instance, output);
}

Result PrepareArcherPalettes(const ArcherPaletteInputs &inputs,
    std::vector<PreparedArcherPalette> &cache, ArcherPalettes &palettes)
{
    const auto stride = static_cast<std::size_t>(inputs.rig.bone_count) * sizeof(DirectX::XMFLOAT4X4);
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
            const auto output = std::span(next.bones.data(), inputs.rig.bone_count);
            if (auto sampled = SampleArcherSkin(inputs.rig, instance, instance_pose, output); !sampled) return sampled;
        }
        std::memcpy(inputs.destination.data() + slot * stride, cache[cached].bones.data(), stride);
        palettes.sources.push_back(cached);
        palettes.slots[index] = static_cast<std::uint32_t>(slot);
    }
    return Result::Success();
}

ArcherRig D3D12Renderer::Impl::ArcherRigView() const noexcept
{
    return {.clips = archer_clips, .transforms = archer_transforms, .packed_transforms = archer_packed_transforms,
        .parents = archer_parents, .inverse_bind_matrices = archer_inverse_bind_matrices,
        .upper_body_weights = archer_upper_body_weights, .support_vertices = archer_support_vertices,
        .compiled_animation = archer_compiled_animation, .named_packed_transforms = archer_named_packed_transforms,
        .named_animations = &archer_named_animations, .bone_count = archer_bone_count,
        .ground_offset = archer_ground_offset};
}

std::optional<RendererBowPose> D3D12Renderer::SampleBowPose(const RenderInstance &archer,
    const AnimationPoseRef *pose) const
{
    using namespace DirectX;
    if (!impl_) return {};
    std::uint32_t bone{};
    CharacterLocalTransform local;
    const auto find = [&](const auto &sockets) {
        const auto socket = std::ranges::find(sockets, render_data::kBowSocketName,
            [](const auto &entry) { return std::string_view(entry.name); });
        if (socket == sockets.end()) return false;
        bone = socket->bone_index;
        local = socket->local_transform;
        return true;
    };
    if (!(impl_->archer_compiled_animation ? find(impl_->archer_compiled_animation->sockets)
                                           : find(impl_->archer_named_animations.sockets))) return {};
    std::array<XMFLOAT4X4, kMaxCharacterBones> skin;
    const auto rig = impl_->ArcherRigView();
    if (!SampleArcherSkin(rig, archer, archer.animation_clip_id.value ? nullptr : pose, skin)) return {};
    XMFLOAT4X4 inverse_bind;
    std::memcpy(&inverse_bind, rig.inverse_bind_matrices[bone].data(), sizeof(inverse_bind));
    const auto animated = XMMatrixInverse(nullptr, XMMatrixTranspose(XMLoadFloat4x4(&inverse_bind))) *
        XMMatrixTranspose(XMLoadFloat4x4(&skin[bone])) *
        XMMatrixTranslation(0.0f, rig.ground_offset, 0.0f) *
        XMMatrixScaling(archer.scale.x, archer.scale.y, archer.scale.z) * XMMatrixRotationY(archer.yaw) *
        XMMatrixTranslation(archer.position.x, archer.position.y, archer.position.z);
    XMFLOAT3 grip, direction;
    XMStoreFloat3(&grip, XMVector3TransformCoord(XMVectorSet(local.translation[0], local.translation[1],
        local.translation[2], 1.0f), animated));
    XMStoreFloat3(&direction, XMVector3Normalize(XMVector3TransformNormal(XMVector3Rotate(XMVectorSet(0, 0, 1, 0),
        XMVectorSet(local.rotation[0], local.rotation[1], local.rotation[2], local.rotation[3])), animated)));
    return RendererBowPose{{grip.x, grip.y, grip.z}, {direction.x, direction.y, direction.z}};
}
}
