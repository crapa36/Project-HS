#pragma once

#include <hs/core/types.hpp>

#include <cstddef>

namespace hs
{

// Rectangle in 1920x1080 reference UI pixels, top-left origin.
struct UiRect
{
    float left{}, top{}, width{}, height{};

    [[nodiscard]] constexpr Float2 Anchor() const noexcept { return {left, top}; }
    [[nodiscard]] constexpr Float2 Size() const noexcept { return {width, height}; }
    [[nodiscard]] constexpr bool Contains(Float2 point) const noexcept
    {
        return point.x >= left && point.x <= left + width &&
               point.y >= top && point.y <= top + height;
    }
};

// Normalized UI cursor (-1..1, +y up) to reference pixels.
[[nodiscard]] constexpr Float2 ToReferenceUiPixels(Float2 normalized) noexcept
{
    return {(normalized.x + 1.0f) * 960.0f, (1.0f - normalized.y) * 540.0f};
}

// Button rectangles shared by drawing (snapshot projection), clicks
// (ResolveUiInteraction) and hover cues (Runtime). Move a button here, not at
// one of its users.
namespace ui_layout
{

inline constexpr std::size_t kMainMenuButtonCount = 4; // start, collection, settings, quit
[[nodiscard]] constexpr UiRect MainMenuButton(std::size_t index) noexcept
{
    return {760.0f, 270.0f + static_cast<float>(index) * 150.0f, 400.0f, 92.0f};
}

inline constexpr UiRect kSelectionReroll{760.0f, 790.0f, 400.0f, 72.0f};

inline constexpr std::size_t kPauseButtonCount = 3; // resume, settings, quit
[[nodiscard]] constexpr UiRect PauseButton(std::size_t index) noexcept
{
    return {760.0f, 420.0f + static_cast<float>(index) * 100.0f, 400.0f, 72.0f};
}

inline constexpr UiRect kResultMainMenu{760.0f, 895.0f, 400.0f, 64.0f};

} // namespace ui_layout
} // namespace hs
