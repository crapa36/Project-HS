#pragma once
#include <hs/runtime/vfx_image_io.hpp>
#include <nlohmann/json_fwd.hpp>
#include <cstddef>
#include <vector>

namespace hs::content
{
// Both read ContentSource/VFX/effects.json and throw on anything they do not understand.
[[nodiscard]] VfxImageData CookVfxImage(const nlohmann::json &source);
// One 256-texel row per gradient; recipes refer to rows by the sorted order of gradient names.
[[nodiscard]] std::vector<std::byte> CookVfxGradientLut(const nlohmann::json &source);
}
