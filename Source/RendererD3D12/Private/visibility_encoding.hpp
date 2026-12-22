#pragma once

namespace hs
{

enum class OcclusionMode
{
    Disabled,
    Enabled,
};

[[nodiscard]] constexpr float EncodeGrassDeformationRadius(
    float radius, OcclusionMode mode) noexcept
{
    return mode == OcclusionMode::Enabled ? radius : -radius;
}

}
