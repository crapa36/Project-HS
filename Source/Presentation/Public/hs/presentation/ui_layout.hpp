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

namespace ui_layout
{

inline constexpr std::size_t kMainMenuButtonCount = 4; // start, collection, settings, quit
[[nodiscard]] constexpr UiRect MainMenuButton(std::size_t index) noexcept
{
    return {760.0f, 270.0f + static_cast<float>(index) * 150.0f, 400.0f, 92.0f};
}

inline constexpr std::size_t kSettingsGroupCount = 8;
inline constexpr std::size_t kSoundAndControlsGroup = 7;
[[nodiscard]] constexpr UiRect SettingsGroupTab(std::size_t group) noexcept
{
    return {210.0f + static_cast<float>(group) * 190.0f, 175.0f, 180.0f, 48.0f};
}
[[nodiscard]] constexpr float SettingsRowTop(std::size_t row) noexcept
{
    return 250.0f + static_cast<float>(row) * 56.0f;
}
[[nodiscard]] constexpr UiRect SettingsValue(std::size_t row) noexcept
{
    return {900.0f, SettingsRowTop(row), 530.0f, 48.0f};
}
[[nodiscard]] constexpr UiRect SettingsDecrease(std::size_t row) noexcept
{
    return {1450.0f, SettingsRowTop(row), 64.0f, 48.0f};
}
[[nodiscard]] constexpr UiRect SettingsIncrease(std::size_t row) noexcept
{
    return {1550.0f, SettingsRowTop(row), 64.0f, 48.0f};
}
inline constexpr std::size_t kSettingsVolumeRowCount = 4; // master, music, effects, interface
inline constexpr std::size_t kSettingsScreenEffectRow = kSettingsVolumeRowCount;
[[nodiscard]] constexpr UiRect SettingsSkillKey(std::size_t slot) noexcept
{
    return {950.0f, SettingsRowTop(kSettingsScreenEffectRow + 1 + slot), 664.0f, 48.0f};
}
inline constexpr UiRect kSettingsBack{210.0f, 900.0f, 300.0f, 56.0f};
inline constexpr UiRect kSettingsPreviousPage{1250.0f, 900.0f, 160.0f, 56.0f};
inline constexpr UiRect kSettingsNextPage{1450.0f, 900.0f, 160.0f, 56.0f};

[[nodiscard]] constexpr UiRect CollectionSkill(std::size_t skill) noexcept
{
    return {210.0f, 150.0f + static_cast<float>(skill) * 70.0f, 360.0f, 56.0f};
}
inline constexpr UiRect kCollectionBack{210.0f, 900.0f, 360.0f, 56.0f};

[[nodiscard]] constexpr UiRect SelectionCard(std::size_t index) noexcept
{
    return {360.0f + static_cast<float>(index) * 420.0f, 300.0f, 360.0f, 420.0f};
}
inline constexpr UiRect kSelectionReroll{760.0f, 790.0f, 400.0f, 72.0f};

[[nodiscard]] constexpr UiRect StatButton(std::size_t stat) noexcept
{
    return {390.0f + static_cast<float>(stat % 3) * 400.0f,
            310.0f + static_cast<float>(stat / 3) * 260.0f, 340.0f, 180.0f};
}

inline constexpr std::size_t kPauseButtonCount = 3; // resume, settings, quit
[[nodiscard]] constexpr UiRect PauseButton(std::size_t index) noexcept
{
    return {760.0f, 420.0f + static_cast<float>(index) * 100.0f, 400.0f, 72.0f};
}

inline constexpr std::size_t kCharacterTabCount = 3; // overview, skills, relics
[[nodiscard]] constexpr UiRect CharacterTab(std::size_t index) noexcept
{
    return {350.0f + static_cast<float>(index) * 300.0f, 140.0f, 280.0f, 58.0f};
}
inline constexpr UiRect kCharacterClose{1520.0f, 140.0f, 120.0f, 58.0f};
inline constexpr UiRect kCharacterPreviousPage{1250.0f, 950.0f, 160.0f, 36.0f};
inline constexpr UiRect kCharacterNextPage{1450.0f, 950.0f, 160.0f, 36.0f};
[[nodiscard]] constexpr UiRect LoadoutSlot(std::size_t slot) noexcept
{
    return {780.0f + static_cast<float>(slot) * 195.0f, 225.0f, 180.0f, 54.0f};
}
[[nodiscard]] constexpr UiRect CharacterSkill(std::size_t skill) noexcept
{
    return {350.0f, 240.0f + static_cast<float>(skill) * 78.0f, 360.0f, 64.0f};
}

inline constexpr UiRect kResultMainMenu{760.0f, 895.0f, 400.0f, 64.0f};

}
}
