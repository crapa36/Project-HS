#pragma once

#include <hs/render_data/render_asset_format.hpp>

namespace hs::render_data
{
[[nodiscard]] std::vector<std::byte> BuildPackageWithTypedGeometryVertices(
    AssetId asset_id, std::span<const std::string> dependencies,
    std::span<const ChunkSource> chunks, std::span<const ExpandedVertex> vertices);
}
