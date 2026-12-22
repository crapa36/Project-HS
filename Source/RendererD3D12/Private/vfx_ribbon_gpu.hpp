#pragma once
#include <hs/core/types.hpp>
#include <array>

namespace hs::renderer_detail
{
inline constexpr std::uint32_t kRibbonHistorySamples = 64;
inline constexpr std::uint32_t kRibbonHistoryStride = 32 + 32 * kRibbonHistorySamples;
inline constexpr std::uint32_t kRibbonArgumentStride = 20;
struct alignas(16) GpuRibbonSourceUpdate
{
    Float4 position_duration;
    Float4 previous_interpolation;
    std::array<std::uint32_t,4> identity{};
    Float4 rendered_head;
    Float4 control_age;
};
struct alignas(16) GpuRibbonOutput
{
    std::array<std::uint32_t,4> metadata{};
    Float4 widths;
    Float4 color;
    Float4 material;
    Float3 previous_eye;
    std::uint32_t current_tick{};
    Float4 detail;
    Float4 analytic;
};
static_assert(sizeof(GpuRibbonSourceUpdate)==80);
static_assert(sizeof(GpuRibbonOutput)==112);
}
