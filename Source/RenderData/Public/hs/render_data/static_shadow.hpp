#pragma once

#include <hs/render_data/material_schema.hpp>

namespace hs::render_data
{
// Coarse leaf cards remove whole branches from the projected canopy silhouette.
[[nodiscard]] constexpr std::uint32_t EnvironmentShadowPage(std::uint32_t ordinal) noexcept
{
    const auto mesh = EnvironmentMeshForOrdinal(ordinal);
    const auto lod = (mesh == RenderMesh::TreeCanopy || mesh == RenderMesh::Rock || mesh == RenderMesh::Grass) ? 0u : 1u;
    return ordinal * kEnvironmentGeometryLodCount + lod;
}
[[nodiscard]] bool IsShadowCasterMesh(const RenderInstance &) noexcept;
} // namespace hs::render_data
