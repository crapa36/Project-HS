#pragma once
#include "vfx_cues.hpp"
#include "vfx_typed_frame_adapter.hpp"
#include <hs/presentation/projector.hpp>
#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace hs::runtime_detail
{
// Turns effect inputs into running cues. It keeps what must outlive the gameplay object (wakes, blasts) and has
// every live cue redraw itself on the stage each frame.
class VfxCombatDirector
{
  public:
    void Prepare(const VfxImage &image);
    void Clear() noexcept;

    using BowPose = runtime_detail::BowPose;
    // The bow in the archer's animated hand at one simulation tick; empty when no archer is on stage.
    void TrackBow(double tick, std::optional<BowPose> pose) noexcept;
    [[nodiscard]] double BowTick() const noexcept { return bow_tick_; }

    // Refresh moves a warning with its gameplay owner and returns false once that owner is gone.
    void Consume(const VfxTypedFrameInputs &inputs, double current_tick, double display_tick, float interpolation,
        const std::function<bool(VfxEventInput &)> &refresh);
    void Build(double display_tick);

    [[nodiscard]] std::span<const VfxEmitterInput> Emitters() const noexcept { return stage_.Emitters(); }
    [[nodiscard]] std::span<const VfxLightInput> Lights() const noexcept { return stage_.Lights(); }
    [[nodiscard]] Float3 CameraKick() const noexcept { return stage_.CameraKick(); }
    // Inputs of this frame that also change the surface of a body, which stays with the entity renderer.
    [[nodiscard]] std::span<const VfxEventInput> SurfaceEvents() const noexcept { return surface_events_; }
    [[nodiscard]] std::span<const VfxPersistentInput> SurfaceStates() const noexcept { return surface_states_; }

  private:
    using Tone = authored::Tone;
    struct PreparedCue
    {
        VfxEffectHandle handle{};
        decltype(CueBinding::cue) cue{};
        Tone tone{};
        float size{};
    };
    [[nodiscard]] const PreparedCue *FindCue(VfxEffectHandle handle) const noexcept;
    [[nodiscard]] const Flight *NearestFlight(Float3 position) const noexcept;
    void Track(const VfxPersistentInput &input, Tone tone, double current_tick, double display_tick);
    void Attach(const VfxPersistentInput &input, SustainedCue *draw, const PreparedCue &authored, float interpolation);
    void Begin(const VfxEventInput &input, OneShotCue *draw, const PreparedCue &authored);

    std::vector<PreparedCue> cues_;
    std::vector<VfxEffectHandle> surface_effects_;
    VfxStage stage_;
    std::optional<BowPose> bow_previous_, bow_current_;
    double bow_tick_{-1.0};
    std::vector<Flight> flights_;
    std::unordered_map<std::uint64_t, std::size_t> live_flights_; // Not ended yet, by identity.
    std::vector<Warning> warnings_;
    std::optional<Charge> charge_, released_charge_;
    double release_tick_{};
    std::vector<VfxEventInput> surface_events_;
    std::vector<VfxPersistentInput> surface_states_;
};
}
