#pragma once
#include "vfx_emitter_authoring.hpp"
#include <hs/render_data/vfx_emitter_input.hpp>
#include <hs/render_data/vfx_light_input.hpp>
#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

// A cue draws one effect. The director owns the lifetime of what a cue draws; the cue only emits onto the stage.
namespace hs::runtime_detail
{
class VfxStage;
struct Blast;
struct Attachment;
using OneShotCue = void(VfxStage &stage, const Blast &blast, float age);
using SustainedCue = void(VfxStage &stage, const Attachment &attachment);

struct BowPose
{
    Float3 grip{}, direction{0, 0, 1};
};
// Something that happened once and is still seen.
struct Blast
{
    OneShotCue *draw{};
    double tick{};
    Float3 position{}, direction{0, 0, 1};
    float radius{1}, power{1};
    std::uint32_t seed{};
    std::uint64_t id{};
    authored::Tone tone{};
    Float3 end{};
    float half_angle{authored::kPi};
};
// Something that lasts as long as its gameplay owner; rebuilt every frame.
struct Attachment
{
    SustainedCue *draw{};
    Float3 ground{}, direction{0, 0, 1};
    float seconds{}, ratio{};
    std::uint32_t seed{};
    std::uint64_t id{};
    authored::Tone tone{};
    float radius{1}, inner{}, half_width{};
    Float3 end{};
    VfxUniformRingGaps gaps{};
    float gap_half_angle{};
};
struct Warning
{
    VfxEventInput input;
    double until{};
    authored::Tone tone{};
};
// One straight leg of an arrow.
struct Flight
{
    std::uint64_t id{};
    double start_tick{}, seen_tick{};
    std::optional<double> end_tick;
    Float3 origin{}, head{}, direction{0, 0, 1};
    float speed{}, radius{};
    std::uint32_t seed{};
    authored::Tone tone{};
    bool leads{};     // First of the arrows leaving this point; it alone draws the release.
    bool from_bow{};
    bool continues{}; // Same arrow after a turn.
};
struct Charge
{
    Float3 ground{}, aim{0, 0, 1};
    float seconds{}, ratio{}, range{}, half_width{};
    std::uint32_t seed{};
};

// What cues draw on, and what they may see of each other.
class VfxStage
{
  public:
    std::optional<BowPose> bow;
    std::vector<Blast> blasts; // In tick order.
    std::vector<Attachment> attachments;

    void Add(const Blast &blast);
    // Those starting at most this many ticks before or after.
    [[nodiscard]] std::span<Blast> BlastsNear(double tick, double ticks) noexcept;
    void BeginFrame() noexcept;
    // Emitters() is empty until the frame ends.
    void EndFrame();
    // Emitters whose every element has ended are not kept.
    void Emit(const VfxEmitterInput &emitter);
    // Lights of one identity merge into the brightest.
    void Light(std::uint64_t id, Float3 position, float radius, Float3 color, float intensity);
    void Kick(Float3 direction, float metres, float age);
    [[nodiscard]] BowPose BowAt(Float3 ground, Float3 direction) const noexcept;
    // Hits landing within a few ticks share one flash budget.
    [[nodiscard]] float FlashShare(const Blast &blast) noexcept;

    [[nodiscard]] std::span<const VfxEmitterInput> Emitters() const noexcept { return emitters_; }
    [[nodiscard]] std::span<const VfxLightInput> Lights() const noexcept { return lights_; }
    [[nodiscard]] Float3 CameraKick() const noexcept { return camera_kick_; }

  private:
    std::array<std::vector<VfxEmitterInput>, kVfxLayerCount> layers_;
    std::vector<VfxEmitterInput> emitters_; // Layer after layer, each in the order it was emitted.
    std::vector<VfxLightInput> lights_;
    std::unordered_map<std::uint64_t, std::size_t> light_slots_; // Into lights_, by identity.
    struct SharedFlash
    {
        double tick{};
        OneShotCue *draw{};
        float share{};
    } shared_flash_; // Of the last blast asked about; those of one tick follow each other.
    Float3 camera_kick_{};
};

namespace cue
{
// vfx_combat_arrows.cpp
inline constexpr float kHitSeconds = 0.4f;       // Nothing of a hit is drawn after this,
inline constexpr float kArrowWakeSeconds = 0.8f; // nor of an arrow this long after its flight.
OneShotCue Fan, Hit, Quicken;
SustainedCue BowDraw, Empowered;
void Arrow(VfxStage &stage, const Flight &flight, double display_tick);
// vfx_combat_charged.cpp
OneShotCue Ready, Impact, RadialSplit, Pulse, Cancel;
SustainedCue FullReady, Overcharge;
void ChargedDraw(VfxStage &stage, const Charge &charge);
void ChargedLane(VfxStage &stage, const Charge &charge, float released);
void ChargedArrow(VfxStage &stage, const Flight &flight, double display_tick);
// vfx_combat_effects.cpp
OneShotCue Explosion, Nova, Implode, Pop, Volley, Afflict, AfflictTick, Splatter, Fall, Dash, Tether;
// vfx_combat_moments.cpp
OneShotCue LevelUp, Unlock, Grant, Mend, Revive, Haste, Guard, Reward, Land, OpenChest, Collect, Attract, Victory, Defeat,
    Emerge, Enrage, BossDeath, Slash, Windup, Muzzle, Herald, Loose, Radiate, Resonate, Burden, Spikes, Chain, Conjure;
SustainedCue Idle;
// vfx_combat_fields.cpp
SustainedCue Zone, Rain, TrapPending, TrapArmed, Trail, Aura, Ward, Fury, Countdown, Link, Wavefront, Horizon;
void Telegraph(VfxStage &stage, const Warning &warning, double display_tick);
}

// Effects whose drawing depends on state the director keeps between frames.
enum class TrackedCue : std::uint8_t { Shot, Draw, ChargeGuide, Warning };
struct CueBinding
{
    std::string_view asset;
    std::variant<TrackedCue, OneShotCue *, SustainedCue *> cue;
    authored::Tone tone{};
    float size{1}; // Metres, where the payload carries no geometry; seconds for a warning without an owner.
};
// Every authored effect. A new one needs its row here and its function above.
[[nodiscard]] std::span<const CueBinding> CueTable() noexcept;
}
