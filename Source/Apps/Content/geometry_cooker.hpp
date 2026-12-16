#pragma once
#include <hs/render_data/geometry_package.hpp>
#include <cstdint>
#include <span>
#include <vector>
namespace hs::geometry_content
{
struct GeometryErrorBounds
{
    double lower{}, upper{};
};
enum class GeometryErrorCheckMode { Normal, Exhaustive };
// CoarseToFine bounds only the surviving coarse surface, for LODs that drop
// whole elements and widen the rest to keep coverage.
enum class GeometryErrorSides { Both, CoarseToFine };
struct OpticalMaterialProfile
{
    std::uint32_t compatibility_group{};
    bool solid_transmission{};
};
// One fixed target triangle per source triangle. Its three barycentric
// witnesses are reused at both palette endpoints; convexity then encloses
// the complete source triangle throughout linear skin interpolation.
struct SurfaceWitness
{
    std::uint32_t target_triangle{};
    std::array<std::array<double, 3>, 3> target_barycentric{};
};
[[nodiscard]] std::vector<SurfaceWitness> BuildSurfaceWitnesses(
    std::span<const render_data::ExpandedVertex> source,
    std::span<const render_data::ExpandedVertex> target);
// Preserve complete vertex field identity without a portable encode/decode roundtrip.
void IndexVertices(std::span<const render_data::ExpandedVertex> expanded,
                   std::vector<render_data::ExpandedVertex> &vertices,
                   std::vector<unsigned> &indices);
[[nodiscard]] render_data::GeometryData CookGeometry(
    std::span<const render_data::ExpandedVertex> expanded, std::uint32_t flags,
    std::span<const OpticalMaterialProfile> optical_profiles = {});
// Index-only skinned simplification keeps every surviving authored vertex
// field intact. Each material submesh is simplified independently.
[[nodiscard]] std::vector<render_data::ExpandedVertex> SimplifySkinnedGeometry(
    const render_data::GeometryData &fine, float absolute_error);
// Method ABI 1: material-aware distance (symmetric unless CoarseToFine) to closed triangle
// surfaces, with adaptive Lipschitz upper bounds (including degenerate faces).
// ExpandedVertex::material_index may be a shader/atlas entry rather than the
// actual MaterialDefinition identity. When supplied, material_mapping maps
// each authored entry to that identity; an empty mapping preserves identity.
[[nodiscard]] GeometryErrorBounds MeasureGeometryError(
    std::span<const render_data::ExpandedVertex> fine,
    std::span<const render_data::ExpandedVertex> coarse,
    std::span<const std::uint16_t> material_mapping = {},
    std::uint64_t refinement_budget = 4096,
    GeometryErrorCheckMode checks = GeometryErrorCheckMode::Normal,
    GeometryErrorSides sides = GeometryErrorSides::Both);
}
