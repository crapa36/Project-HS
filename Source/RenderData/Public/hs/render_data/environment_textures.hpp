#pragma once

#include "../../../../../Content/Shaders/terrain_histogram_abi.hlsli"
#include <hs/render_data/texture_package.hpp>

#include <array>
#include <cstdint>
#include <string_view>

namespace hs::render_data
{
// Bark array slices: rough barks first, then the smooth zelkova bark, then plank wood.
inline constexpr std::uint32_t kBarkSliceSmooth = 2;
inline constexpr std::uint32_t kBarkSlicePlank = 3;
inline constexpr std::uint32_t kBarkSliceCount = kBarkSlicePlank + 1;

// Product render/texture/environment_<name>.rpkg. A non-empty role is cooked by
// environment/textures/<group>/<role>; an empty role comes from environment/histogram.
struct EnvironmentTexture
{
    std::string_view name;
    std::string_view group;
    std::string_view role;
    TextureDescription description;
};

namespace environment_texture_detail
{
inline constexpr TextureDescription kTerrain{HS_TERRAIN_SOURCE_TEXTURE_EDGE, HS_TERRAIN_SOURCE_TEXTURE_EDGE,
    HS_TERRAIN_HISTOGRAM_LAYERS, HS_TERRAIN_HISTOGRAM_MIPS};
inline constexpr TextureDescription kRock{4096, 4096, 4, 13};
inline constexpr TextureDescription kBark{2048, 2048, kBarkSliceCount, 12};
inline constexpr TextureDescription kGrass{2048, 2048, 2, 6};
inline constexpr TextureDescription kLeaf{2048, 2048, 3, 6};
inline constexpr TextureDescription kGroundDetail{2048, 2048, 2, 12};
inline constexpr TextureDescription kWater{2048, 2048, 1, 12};
[[nodiscard]] constexpr TextureDescription As(TextureDescription shape, std::uint32_t format) noexcept
{
    shape.format = format;
    return shape;
}
} // namespace environment_texture_detail

// The first kEnvironmentResidentTextureCount entries are resident in this order,
// which is the space2 t0.. register order of the environment shaders.
inline constexpr std::array kEnvironmentTextures = [] {
    using namespace environment_texture_detail;
    return std::array{
        EnvironmentTexture{"terrain_gaussian", "terrain", {}, As(kTerrain, kTextureFormatBc7)},
        EnvironmentTexture{"terrain_surface", "terrain", "surface_ra", As(kTerrain, kTextureFormatBc5)},
        EnvironmentTexture{"terrain_normal", "terrain", "normal", As(kTerrain, kTextureFormatBc5)},
        EnvironmentTexture{"terrain_detail", "terrain", "detail_normal", As(kTerrain, kTextureFormatBc5)},
        EnvironmentTexture{"terrain_height", "terrain", "height", As(kTerrain, kTextureFormatBc4)},
        EnvironmentTexture{"rock_basecolor", "rock", "base_color", As(kRock, kTextureFormatBc7Srgb)},
        EnvironmentTexture{"rock_surface", "rock", "surface_ra", As(kRock, kTextureFormatBc5)},
        EnvironmentTexture{"rock_normal", "rock", "normal", As(kRock, kTextureFormatBc5)},
        EnvironmentTexture{"rock_detail", "rock", "detail_normal", As(kRock, kTextureFormatBc5)},
        EnvironmentTexture{"bark_basecolor", "bark", "base_color", As(kBark, kTextureFormatBc7Srgb)},
        EnvironmentTexture{"bark_surface", "bark", "surface_ra", As(kBark, kTextureFormatBc5)},
        EnvironmentTexture{"bark_normal", "bark", "normal", As(kBark, kTextureFormatBc5)},
        EnvironmentTexture{"bark_detail", "bark", "detail_normal", As(kBark, kTextureFormatBc5)},
        EnvironmentTexture{"grass_basecolor", "grass", "base_color", As(kGrass, kTextureFormatBc7Srgb)},
        EnvironmentTexture{"grass_normal", "grass", "normal", As(kGrass, kTextureFormatBc5)},
        EnvironmentTexture{"grass_roughness", "grass", "roughness", As(kGrass, kTextureFormatBc4)},
        EnvironmentTexture{"leaf_basecolor", "leaf", "base_color", As(kLeaf, kTextureFormatBc7Srgb)},
        EnvironmentTexture{"leaf_normal", "leaf", "normal", As(kLeaf, kTextureFormatBc5)},
        EnvironmentTexture{"leaf_roughness", "leaf", "roughness", As(kLeaf, kTextureFormatBc4)},
        EnvironmentTexture{"terrain_histogram", "terrain", {},
            {HS_TERRAIN_HISTOGRAM_WIDTH, HS_TERRAIN_HISTOGRAM_HEIGHT, HS_TERRAIN_HISTOGRAM_LAYERS, 1,
             kTextureFormatRgba32Float}},
        EnvironmentTexture{"water_normal", "water", "normal", As(kWater, kTextureFormatBc5)},
        EnvironmentTexture{"ground_detail_basecolor", "ground_detail", "base_color",
            As(kGroundDetail, kTextureFormatBc7Srgb)},
        EnvironmentTexture{"ground_detail_surface", "ground_detail", "surface_ra",
            As(kGroundDetail, kTextureFormatBc5)},
        EnvironmentTexture{"ground_detail_normal", "ground_detail", "normal",
            As(kGroundDetail, kTextureFormatBc5)},
    };
}();
inline constexpr std::uint32_t kEnvironmentResidentTextureCount = 21;

[[nodiscard]] constexpr const EnvironmentTexture *FindEnvironmentTexture(
    std::string_view group, std::string_view role) noexcept
{
    for (const auto &texture : kEnvironmentTextures)
        if (texture.group == group && texture.role == role) return &texture;
    return nullptr;
}
} // namespace hs::render_data
