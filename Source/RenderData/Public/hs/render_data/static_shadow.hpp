#pragma once

#include <hs/render_data/material_schema.hpp>

#include <array>
#include <cstddef>

namespace hs::render_data
{
// Coarse leaf cards remove whole branches from the projected canopy silhouette.
[[nodiscard]] constexpr std::uint32_t EnvironmentShadowPage(std::uint32_t ordinal) noexcept
{
    // Coarse solid LODs poke through LOD0 and self-shadow it; rocks use LOD0, others LOD1.
    const auto mesh = EnvironmentMeshForOrdinal(ordinal);
    const auto lod = (mesh == RenderMesh::TreeCanopy || mesh == RenderMesh::Rock) ? 0u : 1u;
    return ordinal * kEnvironmentGeometryLodCount + lod;
}
[[nodiscard]] bool IsShadowCasterMesh(const RenderInstance &) noexcept;
// Source eligibility only; the native baker also qualifies actual material opacity.
[[nodiscard]] bool IsStaticShadowCaster(const RenderInstance &) noexcept;
// Geometry-affecting source fields only, in source order. Product digests belong
// to the content Action; session/Generation/revision counters are not geometry.
[[nodiscard]] std::array<std::byte, 32> StaticShadowLayoutDigest(const StaticRenderScene &);
} // namespace hs::render_data
