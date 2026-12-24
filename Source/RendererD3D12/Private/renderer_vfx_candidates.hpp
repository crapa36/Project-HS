#pragma once

#include <hs/render_data/vfx_light_input.hpp>

namespace hs
{
struct VfxLightCandidate
{
    const VfxLightInput *source{};
    float area{};
};
}
