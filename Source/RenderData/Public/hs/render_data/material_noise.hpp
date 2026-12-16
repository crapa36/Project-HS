#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace hs::render_data
{
namespace terrain_ground
{
using uint = std::uint32_t;
using std::abs;
using std::clamp;
using std::floor;
using std::max;
using std::sin;
using std::sqrt;
inline float lerp(float a, float b, float t) noexcept { return a + (b - a) * t; }
inline float smoothstep(float low, float high, float value) noexcept
{
    const float t = std::clamp((value - low) / (high - low), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
#include "../../../../../Content/Shaders/terrain_ground_abi.hlsli"
} // namespace terrain_ground
using terrain_ground::SeededGradientNoise;
using terrain_ground::SeededNoiseHash;
using terrain_ground::SeededNoiseRandom;

inline float SeededNoiseValue(float x, float y, std::uint32_t seed) noexcept
{
    const float ix = std::floor(x);
    const float iy = std::floor(y);
    const float fx = x - ix;
    const float fy = y - iy;
    const float ux = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
    const float uy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
    const auto cell = [&](std::int32_t cell_x, std::int32_t cell_y) {
        const auto ux = static_cast<std::uint32_t>(cell_x);
        const auto uy = static_cast<std::uint32_t>(cell_y);
        return SeededNoiseHash(ux ^ SeededNoiseHash(uy) ^ seed);
    };
    const float x0y0 = SeededNoiseRandom(cell(static_cast<std::int32_t>(ix),
                                               static_cast<std::int32_t>(iy)));
    const float x1y0 = SeededNoiseRandom(cell(static_cast<std::int32_t>(ix + 1.0f),
                                               static_cast<std::int32_t>(iy)));
    const float x0y1 = SeededNoiseRandom(cell(static_cast<std::int32_t>(ix),
                                               static_cast<std::int32_t>(iy + 1.0f)));
    const float x1y1 = SeededNoiseRandom(cell(static_cast<std::int32_t>(ix + 1.0f),
                                               static_cast<std::int32_t>(iy + 1.0f)));
    const float x0 = x0y0 + (x1y0 - x0y0) * ux;
    const float x1 = x0y1 + (x1y1 - x0y1) * ux;
    return (x0 + (x1 - x0) * uy) * 2.0f - 1.0f;
}
} // namespace hs::render_data
