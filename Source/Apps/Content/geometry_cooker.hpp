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
enum class GeometryErrorSides { Both, CoarseToFine };
struct OpticalMaterialProfile
{
    std::uint32_t compatibility_group{};
    bool solid_transmission{};
};
// The closest point of a target surface to one source vertex.
struct SurfaceWitness
{
    std::uint32_t target_triangle{};
    std::array<double, 3> target_barycentric{};
};
[[nodiscard]] std::vector<SurfaceWitness> BuildSurfaceWitnesses(
    std::span<const render_data::ExpandedVertex> source,
    std::span<const render_data::ExpandedVertex> target);
void IndexVertices(std::span<const render_data::ExpandedVertex> expanded,
                   std::vector<render_data::ExpandedVertex> &vertices,
                   std::vector<unsigned> &indices);
[[nodiscard]] render_data::GeometryData CookGeometry(
    std::span<const render_data::ExpandedVertex> expanded, std::uint32_t flags,
    std::span<const OpticalMaterialProfile> optical_profiles = {});
[[nodiscard]] std::vector<render_data::ExpandedVertex> SimplifySkinnedGeometry(
    const render_data::GeometryData &fine, double triangle_ratio);
[[nodiscard]] GeometryErrorBounds MeasureGeometryError(
    std::span<const render_data::ExpandedVertex> fine,
    std::span<const render_data::ExpandedVertex> coarse,
    std::span<const std::uint16_t> material_mapping = {},
    std::uint64_t refinement_budget = 4096,
    GeometryErrorCheckMode checks = GeometryErrorCheckMode::Normal,
    GeometryErrorSides sides = GeometryErrorSides::Both);
}
