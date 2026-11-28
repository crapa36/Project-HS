#pragma once

#include <hs/core/result.hpp>
#include <hs/core/types.hpp>
#include <hs/presentation/ui_layout.hpp>
#include <hs/render_data/render_snapshot_values.hpp>

#include <Windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <cstdint>
#include <functional>
#include <string_view>

namespace hs::runtime_detail
{

// Display-settings modal state. Main owns the transitions; Simulation reads it
// to draw the modal and Main's click handler reads the drawn copy.
enum class GraphicsUiPhase : std::uint8_t
{
    Applied,
    Requested,
    Pending,
    AwaitingDisplayConfirmation,
    RestoringDisplay,
    ApplyFailed,
};

// Shared failure and stop signals for the Simulation and Render threads.
// Every callback is safe to call from any runtime thread.
struct RuntimeThreadControl
{
    std::function<void(Result)> record_failure;
    std::function<void()> request_stop;
    std::function<void()> finish_simulation;
};

inline void SetThreadName(const wchar_t *name) noexcept
{
    SetThreadDescription(GetCurrentThread(), name);
}

inline UiModel SettingsStatusText(std::string_view label, Float2 anchor,
                                  std::uint32_t color = 0xFFFFFFFFu)
{
    UiModel model;
    model.kind = UiModel::Kind::Text;
    model.anchor_pixels = anchor;
    model.size_pixels = {920, 27};
    model.color_rgba = color;
    model.font_pixels = 18;
    std::copy_n(label.data(), std::min(label.size(), model.utf8_text.size() - 1),
                model.utf8_text.data());
    return model;
}

// Display-change confirmation modal buttons, shared by drawing and clicks.
inline constexpr UiRect kDisplayKeepButton{650.0f, 600.0f, 260.0f, 64.0f};
inline constexpr UiRect kDisplayCancelButton{1010.0f, 600.0f, 260.0f, 64.0f};

inline UiModel SettingsConfirmButton(std::string_view label, const UiRect &rect)
{
    auto model = SettingsStatusText(label, rect.Anchor(), 0xFFFFFFFFu);
    model.kind = UiModel::Kind::Button;
    model.size_pixels = rect.Size();
    model.color_rgba = 0xFF34495Eu;
    model.font_pixels = 25;
    return model;
}

#ifdef HS_DEVELOPMENT_TOOLS
// Best-effort diagnostic artifact; only development captures write files.
inline void WriteText(const std::filesystem::path &path, std::string_view text)
{
    std::ofstream stream(path, std::ios::trunc);
    stream << text;
}

inline std::uint64_t ReadDiagnosticQpc() noexcept
{
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return static_cast<std::uint64_t>(value.QuadPart);
}
#endif

} // namespace hs::runtime_detail
