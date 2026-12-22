#pragma once

#include <hs/render_data/render_bulk.hpp>
#include <string_view>

namespace hs::render_data
{
struct RendererSourceRevision
{
    AssetId asset_id;
    std::string_view product_id;
    std::array<std::byte, 32> digest;
};
struct RendererRevisionBulk
{
    std::string_view product_id;
    std::uint32_t bulk_index{};
};
[[nodiscard]] bool IsTerrainSurfaceProduct(std::string_view product_id);
[[nodiscard]] bool IsTerrainSurfaceSectionProduct(std::string_view product_id);
[[nodiscard]] bool IsRendererMaterialRevisionProduct(std::string_view product_id);
}
