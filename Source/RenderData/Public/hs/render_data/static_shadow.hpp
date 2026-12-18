#pragma once

#include <hs/render_data/material_schema.hpp>

namespace hs::render_data
{
// Coarse leaf cards remove whole branches from the projected canopy silhouette.
[[nodiscard]] constexpr std::uint32_t EnvironmentShadowLod(std::uint32_t ordinal) noexcept
{
    const auto mesh = EnvironmentMeshForOrdinal(ordinal);
    return (mesh == RenderMesh::TreeCanopy || mesh == RenderMesh::Rock || mesh == RenderMesh::Grass) ? 0u : 1u;
}
[[nodiscard]] constexpr std::uint32_t EnvironmentShadowPage(std::uint32_t ordinal) noexcept
{
    return EnvironmentGeometryPage(ordinal, EnvironmentShadowLod(ordinal));
}
[[nodiscard]] bool IsShadowCasterMesh(const RenderInstance &) noexcept;
} // namespace hs::render_data
