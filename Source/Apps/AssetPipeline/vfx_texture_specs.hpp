#pragma once

#include <hs/render_data/texture_package.hpp>
#include <string_view>

namespace hs::asset_pipeline
{
struct VfxTextureSpec
{
    std::string_view name;
    render_data::TextureDescription description;
    bool volume{};
};

inline constexpr VfxTextureSpec kVfxTextureSpecs[] = {
    {"vfx_gradient_lut", {256, 0, 1, 1, render_data::kTextureFormatRgba16Float}},
    {"vfx_noise_basis_2d", {256, 256, 1, 9, render_data::kTextureFormatRgba8}},
    {"vfx_noise_volume_64", {64, 64, 1, 1, render_data::kTextureFormatRgba8}, true},
    {"vfx_stbn_scalar", {64, 64, 64, 1, render_data::kTextureFormatR8}},
};
}
