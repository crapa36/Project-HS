#pragma once
#include <hs/runtime/vfx_image.hpp>
#include <hs/render_data/vfx_frame_input.hpp>
#include <hs/render_data/vfx_screen_input.hpp>
#include <span>
#include <vector>
namespace hs::runtime_detail
{
struct VfxLowHealthPulseState
{
    std::uint64_t stable_id{}, owner_id{};
    Tick last_tick{}, entered_tick{}, previous_tick{};
    double phase{}, previous_phase{};
    float frequency{}, previous_frequency{};
    void Clear() noexcept { *this = {}; }
    void Advance(std::uint64_t stable, std::uint64_t owner, Tick tick, float ratio) noexcept;
    [[nodiscard]] double PhaseAt(double display_tick) const noexcept;
    [[nodiscard]] float EntryFade(double display_tick) const noexcept;
};
void BuildVfxTypedScreenCommands(const VfxImage &image, std::span<const VfxEventInput> events,
    std::span<const VfxPersistentInput> persistent, Tick observation_tick, double display_tick,
    VfxLowHealthPulseState &pulse, std::vector<VfxScreenInput> &output);
}
