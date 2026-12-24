#pragma once

#include <hs/render_data/character_package.hpp>

#include <DirectXMath.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>

namespace hs
{
[[nodiscard]] inline CharacterLocalTransform BlendCharacterTransform(const CharacterLocalTransform &first,
    const CharacterLocalTransform &second, float weight) noexcept
{
    CharacterLocalTransform output;
    for (std::size_t axis = 0; axis < 3; ++axis)
    {
        output.translation[axis] = std::lerp(first.translation[axis], second.translation[axis], weight);
        output.scale[axis] = std::lerp(first.scale[axis], second.scale[axis], weight);
    }
    const auto first_rotation = DirectX::XMVectorSet(
        first.rotation[0], first.rotation[1], first.rotation[2], first.rotation[3]);
    auto second_rotation = DirectX::XMVectorSet(
        second.rotation[0], second.rotation[1], second.rotation[2], second.rotation[3]);
    if (DirectX::XMVectorGetX(DirectX::XMQuaternionDot(first_rotation, second_rotation)) < 0.0f)
        second_rotation = DirectX::XMVectorNegate(second_rotation);
    DirectX::XMFLOAT4 rotation;
    DirectX::XMStoreFloat4(&rotation, DirectX::XMQuaternionNormalize(
        DirectX::XMVectorLerp(first_rotation, second_rotation, weight)));
    output.rotation = {rotation.x, rotation.y, rotation.z, rotation.w};
    return output;
}

class CharacterSkinComposer
{
  public:
    CharacterSkinComposer(std::span<const std::uint16_t> parents,
        std::span<const std::array<float, 16>> inverse_bind_matrices) noexcept
        : parents_(parents), inverse_bind_matrices_(inverse_bind_matrices)
    {
    }

    [[nodiscard]] DirectX::XMFLOAT4X4 TransposedSkin(std::size_t bone,
        const CharacterLocalTransform &transform) noexcept
    {
        const auto local = DirectX::XMMatrixScaling(transform.scale[0], transform.scale[1], transform.scale[2]) *
            DirectX::XMMatrixRotationQuaternion(DirectX::XMVectorSet(
                transform.rotation[0], transform.rotation[1], transform.rotation[2], transform.rotation[3])) *
            DirectX::XMMatrixTranslation(transform.translation[0], transform.translation[1], transform.translation[2]);
        const auto parent = parents_[bone];
        const auto global = parent == std::numeric_limits<std::uint16_t>::max()
            ? local : local * DirectX::XMLoadFloat4x4(&global_transforms_[parent]);
        DirectX::XMStoreFloat4x4(&global_transforms_[bone], global);
        DirectX::XMFLOAT4X4 inverse_bind;
        std::memcpy(&inverse_bind, inverse_bind_matrices_[bone].data(), sizeof(inverse_bind));
        DirectX::XMFLOAT4X4 output;
        DirectX::XMStoreFloat4x4(&output, DirectX::XMMatrixTranspose(
            DirectX::XMMatrixTranspose(DirectX::XMLoadFloat4x4(&inverse_bind)) * global));
        return output;
    }

  private:
    std::span<const std::uint16_t> parents_;
    std::span<const std::array<float, 16>> inverse_bind_matrices_;
    std::array<DirectX::XMFLOAT4X4, kMaxCharacterBones> global_transforms_;
};
}
