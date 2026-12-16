#include <hs/render_data/static_shadow.hpp>
#include <hs/render_data/material_schema.hpp>

namespace hs::render_data
{
bool IsShadowCasterMesh(const RenderInstance &source) noexcept
{
    if (source.mesh == RenderMesh::EnemyProjectile) return false;
    if (source.mesh == RenderMesh::GroundDetail &&
        (source.environment_variant % kGroundDetailVariantCount) <= 3u) return false;
    return source.mesh != RenderMesh::MeadowSurface ||
        EnvironmentGeometryOrdinal(source.mesh, source.environment_variant) != kMeadowWaterGeometry;
}

} // namespace hs::render_data
