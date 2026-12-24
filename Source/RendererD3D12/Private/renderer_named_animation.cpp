#include "renderer_named_animation.hpp"
#include "renderer_character_pose.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <type_traits>

namespace hs
{
namespace
{
Result Invalid(ErrorCode code, std::string message)
{
    return Result::Failure(code, "hs_renderer_named_animation", std::move(message));
}

}

template<class Animation, class Transform>
Result SampleNamedAnimation(
    const Animation &animation, std::span<const Transform> transforms,
    const RenderInstance &instance,
    std::span<DirectX::XMFLOAT4X4> transposed_skin_matrices)
{
    if (instance.animation_clip_id.value == 0)
        return Invalid(ErrorCode::InvalidArgument, "Named playback requires an explicit clip identity.");
    if (instance.asset_id.value == 0 || animation.character_asset_id.value != instance.asset_id.value)
        return Invalid(ErrorCode::InvalidArgument, "Named animation does not belong to the selected character asset.");
    if (!std::isfinite(instance.animation_time_seconds) || !std::isfinite(instance.animation_playback_rate))
        return Invalid(ErrorCode::InvalidArgument, "Named animation time and playback rate must be finite.");
    const auto bones = animation.parents.size();
    if (bones == 0 || bones > kMaxCharacterBones || animation.bone_names.size() != bones ||
        animation.inverse_bind_matrices.size() != bones || transposed_skin_matrices.size() < bones)
        return Invalid(ErrorCode::InvalidState, "Named animation skeleton or destination matrix count is invalid.");
    const auto clip = std::ranges::find_if(animation.clips,
        [&](const auto &entry) { return entry.id.value == instance.animation_clip_id.value; });
    if (clip == animation.clips.end())
        return Invalid(ErrorCode::InvalidArgument, "Selected named clip " +
            std::to_string(instance.animation_clip_id.value) + " is absent from this character's immutable animation product.");
    if (clip->frame_count < 2 || !std::isfinite(clip->duration_seconds) || clip->duration_seconds <= 0.0f ||
        clip->first_transform > transforms.size() ||
        clip->frame_count > (transforms.size() - clip->first_transform) / bones)
        return Invalid(ErrorCode::InvalidState, "Selected named animation has an invalid frame range or duration.");

    const double duration = clip->duration_seconds;
    double time = instance.animation_time_seconds * static_cast<double>(instance.animation_playback_rate);
    if (!std::isfinite(time))
        return Invalid(ErrorCode::InvalidArgument, "Named animation playback time overflowed.");
    if (clip->looping)
    {
        time = std::fmod(time, duration);
        if (time < 0.0) time += duration;
    }
    else time = std::clamp(time, 0.0, duration);
    const double frame_position = std::clamp(time / duration, 0.0, 1.0) *
                                  static_cast<double>(clip->frame_count - 1);
    const auto first_frame = static_cast<std::size_t>(frame_position);
    const auto second_frame = std::min(first_frame + 1, static_cast<std::size_t>(clip->frame_count - 1));
    const auto weight = static_cast<float>(frame_position - static_cast<double>(first_frame));
    CharacterSkinComposer composer(animation.parents, animation.inverse_bind_matrices);
    const auto first_base = static_cast<std::size_t>(clip->first_transform) + first_frame * bones;
    const auto second_base = static_cast<std::size_t>(clip->first_transform) + second_frame * bones;
    const auto value = [&](std::size_t index) {
        if constexpr (std::is_same_v<Transform, render_data::PackedCharacterTransform>) return transforms[index].Value();
        else return transforms[index];
    };
    for (std::size_t bone = 0; bone < bones; ++bone)
        transposed_skin_matrices[bone] = composer.TransposedSkin(bone,
            BlendCharacterTransform(value(first_base + bone), value(second_base + bone), weight));
    return Result::Success();
}
Result SampleNamedCharacterAnimation(const render_data::CharacterAnimationExtensionData &animation,
    const RenderInstance &instance, std::span<DirectX::XMFLOAT4X4> output)
{ return SampleNamedAnimation(animation, std::span<const CharacterLocalTransform>(animation.transforms), instance, output); }
Result SampleNamedCharacterAnimation(const render_data::AnimationDescriptor &animation,
    std::span<const render_data::PackedCharacterTransform> transforms,
    const RenderInstance &instance, std::span<DirectX::XMFLOAT4X4> output)
{ return SampleNamedAnimation(animation, transforms, instance, output); }
}
