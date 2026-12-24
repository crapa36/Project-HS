#include "vfx_combat_director.hpp"
#include "vfx_stable_id.hpp"
#include <hs/core/cooked_format.hpp>
#include <hs/game_domain/game_types.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>

namespace hs::runtime_detail
{
namespace
{
using namespace authored;

constexpr double kBlastTicks = 150.0;
constexpr float kFullChargeSeconds = 1.0f;
constexpr float kLaneFadeSeconds = 0.2f;
constexpr float kBowSpawnReach = 1.3f;
constexpr float kLegTurnCosine = 0.97f;
constexpr float kHitSearchReach = 3.0f;
constexpr double kDeathMergeTicks = 3.0;
constexpr float kDeathMergeReach = 2.0f;
constexpr float kDeathMergeRadius = 2.4f;
}

void VfxCombatDirector::Prepare(const VfxImage &image)
{
    cues_.clear();
    for (const auto &binding : CueTable())
        if (const auto *effect = image.FindEffect(MakeAssetId(binding.asset).value))
            cues_.push_back({effect->handle, binding.cue, binding.tone, binding.size});
    surface_effects_.clear();
    for (const auto &recipe : image.entity_surface_recipes) surface_effects_.push_back(recipe.effect_handle);
}

void VfxCombatDirector::Clear() noexcept
{
    stage_.blasts.clear();
    flights_.clear();
    live_flights_.clear();
    warnings_.clear();
    stage_.attachments.clear();
    charge_.reset();
    released_charge_.reset();
    stage_.BeginFrame();
    surface_events_.clear();
    surface_states_.clear();
    stage_.bow = bow_previous_ = bow_current_ = {};
    bow_tick_ = -1.0;
}

void VfxCombatDirector::TrackBow(double tick, std::optional<BowPose> pose) noexcept
{
    bow_previous_ = bow_tick_ + 1.0 == tick ? bow_current_ : std::nullopt;
    bow_current_ = pose;
    bow_tick_ = tick;
}

const VfxCombatDirector::PreparedCue *VfxCombatDirector::FindCue(VfxEffectHandle handle) const noexcept
{
    const auto found = std::ranges::find(cues_, handle, &PreparedCue::handle);
    return found == cues_.end() ? nullptr : &*found;
}

void VfxCombatDirector::Track(const VfxPersistentInput &input, Tone tone, double current_tick, double display_tick)
{
    Float3 velocity{};
    float radius{};
    if (const auto *head = std::get_if<VfxProjectilePayload>(&input.payload))
    {
        velocity = head->velocity;
        radius = head->radius;
    }
    const float speed = Length(velocity);
    if (speed < 0.01f) return;
    const auto position = Translation(input.current_transform);
    const auto direction = Direction(velocity);
    const auto [live, unseen] = live_flights_.try_emplace(input.stable_id, flights_.size());
    if (unseen)
    {
        const double start = display_tick - input.elapsed_ticks;
        const auto born = position - velocity * Seconds(current_tick, start);
        const bool from_bow = stage_.bow && std::hypot(born.x - stage_.bow->grip.x, born.z - stage_.bow->grip.z) < kBowSpawnReach;
        const auto origin = from_bow ? stage_.bow->grip : born;
        const bool leads = std::ranges::none_of(flights_, [&](const Flight &other) {
            return std::abs(other.start_tick - start) < 0.5 && Length(other.origin - origin) < 0.5f;
        });
        flights_.push_back({.id = input.stable_id, .start_tick = start, .origin = origin, .direction = direction,
            .speed = speed, .seed = input.stable_seed, .tone = tone, .leads = leads, .from_bow = from_bow});
    }
    else if (const auto along = flights_[live->second].direction; along.x * direction.x + along.y * direction.y + along.z * direction.z < kLegTurnCosine)
    {
        // A wake is straight, so a turning arrow is drawn as consecutive legs.
        flights_[live->second].end_tick = display_tick;
        Flight leg = flights_[live->second];
        leg.end_tick.reset();
        leg.start_tick = display_tick;
        leg.origin = leg.head;
        leg.direction = direction;
        ++leg.seed;
        leg.leads = false;
        leg.continues = true;
        live->second = flights_.size();
        flights_.push_back(leg);
    }
    auto &flight = flights_[live->second];
    flight.radius = radius;
    // The snapshot is at current_tick; the frame shows display_tick.
    const float reach = std::min(Length(position - flight.origin),
        flight.speed * std::max(Seconds(display_tick, flight.start_tick), 0.0f));
    flight.head = flight.origin + Direction(position - flight.origin, flight.direction) * reach;
    flight.seen_tick = display_tick;
}

void VfxCombatDirector::Consume(const VfxTypedFrameInputs &inputs, double current_tick, double display_tick, float interpolation,
    const std::function<bool(VfxEventInput &)> &refresh)
{
    stage_.attachments.clear();
    if (charge_)
    {
        released_charge_ = charge_;
        release_tick_ = display_tick;
    }
    charge_.reset();
    stage_.bow = bow_current_;
    if (stage_.bow && bow_previous_)
        stage_.bow = BowPose{Mix(bow_previous_->grip, bow_current_->grip, interpolation),
            Direction(Mix(bow_previous_->direction, bow_current_->direction, interpolation), bow_current_->direction)};
    const VfxPersistentInput *draw{};
    for (const auto &input : inputs.persistent)
    {
        const auto *found = FindCue(input.effect_handle);
        if (!found) continue;
        const auto *tracked = std::get_if<TrackedCue>(&found->cue);
        if (!tracked)
        {
            if (const auto *sustained = std::get_if<SustainedCue *>(&found->cue)) Attach(input, *sustained, *found, interpolation);
        }
        else if (*tracked == TrackedCue::Shot)
            Track(input, found->tone <= Tone::Gale && input.source_skill < static_cast<std::uint8_t>(SkillKind::Count)
                ? static_cast<Tone>(input.source_skill) : found->tone, current_tick, display_tick);
        else if (*tracked == TrackedCue::Draw) draw = &input;
        else if (*tracked == TrackedCue::ChargeGuide)
        {
            const auto &line = std::get<VfxLinePayload>(input.payload);
            const auto along = line.end - line.start;
            charge_ = Charge{.ground = line.start, .aim = Direction(along), .seconds = input.elapsed_seconds,
                .ratio = std::clamp(input.elapsed_seconds / kFullChargeSeconds, 0.0f, 1.0f), .range = Length(along),
                .half_width = line.width * 0.5f, .seed = input.stable_seed};
        }
    }
    // The guide only exists while a charged shot is drawn, so the draw it accompanies belongs to this skill.
    if (charge_ && draw)
    {
        charge_->ground = Mix(Translation(draw->previous_transform), Translation(draw->current_transform), interpolation);
        charge_->seconds = draw->elapsed_seconds;
        if (draw->source_duration_seconds > 0)
            charge_->ratio = std::clamp(draw->elapsed_seconds / draw->source_duration_seconds, 0.0f, 1.0f);
    }
    else if (draw) Attach(*draw, cue::BowDraw, {}, interpolation);
    for (const auto &input : inputs.events)
    {
        const auto *found = FindCue(input.effect_handle);
        if (!found) continue;
        if (const auto *tracked = std::get_if<TrackedCue>(&found->cue); tracked && *tracked == TrackedCue::Warning)
        {
            if (std::ranges::none_of(warnings_, [&](const Warning &warning) {
                    return warning.input.sequence == input.sequence && warning.input.effect_handle == input.effect_handle &&
                        warning.input.owner.sector == input.owner.sector; }))
                warnings_.push_back({input, input.owner.id ? static_cast<double>(input.owner.end_tick)
                    : static_cast<double>(input.event_tick) + found->size * 60.0, found->tone});
        }
        else if (const auto *shot = std::get_if<OneShotCue *>(&found->cue); shot &&
            std::ranges::none_of(stage_.BlastsNear(static_cast<double>(input.event_tick), 0.0), [&](const Blast &blast) {
                return blast.id == input.sequence && blast.draw == *shot; })) Begin(input, *shot, *found);
    }
    std::erase_if(warnings_, [&](Warning &warning) {
        if (!refresh(warning.input)) return true;
        // An owner may put its moment off.
        if (warning.input.owner.id) warning.until = static_cast<double>(warning.input.owner.end_tick);
        return display_tick >= warning.until;
    });
    const auto on_surface = [&](const auto &input) { return std::ranges::contains(surface_effects_, input.effect_handle); };
    surface_events_.clear();
    std::ranges::copy_if(inputs.events, std::back_inserter(surface_events_), on_surface);
    surface_states_.clear();
    std::ranges::copy_if(inputs.persistent, std::back_inserter(surface_states_), on_surface);
    for (auto &flight : flights_)
        if (flight.seen_tick != display_tick && !flight.end_tick) flight.end_tick = flight.seen_tick;
    std::erase_if(stage_.blasts, [&](const Blast &blast) {
        return display_tick - blast.tick > (blast.draw == cue::Hit ? cue::kHitSeconds * 60.0 : kBlastTicks);
    });
    std::erase_if(flights_, [&](const Flight &flight) {
        return flight.end_tick && display_tick - *flight.end_tick >
            (flight.tone == Tone::Charged ? kBlastTicks : cue::kArrowWakeSeconds * 60.0);
    });
    live_flights_.clear();
    for (std::size_t i = 0; i < flights_.size(); ++i)
        if (!flights_[i].end_tick) live_flights_.emplace(flights_[i].id, i);
}

void VfxCombatDirector::Begin(const VfxEventInput &input, OneShotCue *draw, const PreparedCue &authored)
{
    Blast blast{.draw = draw, .tick = static_cast<double>(input.event_tick),
        .position = Translation(input.world_transform), .direction = Forward(input.world_transform),
        .radius = authored.size, .seed = input.stable_seed, .id = input.sequence, .tone = authored.tone};
    if (const auto *circle = std::get_if<VfxCirclePayload>(&input.payload))
    {
        blast.position = circle->center;
        blast.radius = circle->radius;
    }
    else if (const auto *point = std::get_if<VfxPointPayload>(&input.payload))
    {
        blast.direction = Direction(point->direction);
        blast.radius *= std::clamp(point->scale, 0.7f, 1.5f);
    }
    else if (const auto *context = std::get_if<VfxContextPayload>(&input.payload))
    {
        blast.direction = Direction(context->direction);
        blast.power = context->ratio01;
    }
    else if (const auto *cone = std::get_if<VfxConePayload>(&input.payload))
    {
        blast.position = cone->origin;
        blast.direction = Direction(cone->direction);
        blast.half_angle = cone->half_angle_degrees * (kPi / 180.0f);
    }
    else if (const auto *link = std::get_if<VfxLinkPayload>(&input.payload))
    {
        blast.position = link->source_position;
        blast.end = link->target_position;
        blast.direction = Direction(blast.end - blast.position);
    }
    else if (const auto *line = std::get_if<VfxLinePayload>(&input.payload))
    {
        blast.position = line->start;
        blast.end = line->end;
        blast.direction = Direction(line->end - line->start);
    }
    else if (const auto *ring = std::get_if<VfxRingGapsPayload>(&input.payload)) blast.position = ring->center;
    else if (const auto *shot = std::get_if<VfxProjectilePayload>(&input.payload))
    {
        blast.direction = Direction(shot->velocity);
        if (draw == cue::Impact) blast.radius = shot->radius;
    }
    if (blast.draw == cue::Cancel || (blast.draw == cue::Ready && stage_.bow))
    {
        const auto bow = stage_.BowAt(blast.position - kUp * kBowHeight, blast.direction);
        blast.position = bow.grip;
        blast.direction = bow.direction;
    }
    if (blast.draw == cue::Hit && blast.tone <= Tone::Gale)
    {
        if (const auto *arrow = NearestFlight(blast.position)) blast.tone = arrow->tone;
        if (blast.tone == Tone::Charged) return; // Its own impact cue covers the hit.
        // A skill's own hit report arrives next to the common one.
        if (std::ranges::any_of(stage_.BlastsNear(blast.tick, 0.0), [&](const Blast &other) { return other.draw == cue::Hit &&
                Length(other.position - blast.position) < 0.6f; })) return;
    }
    if (blast.draw == cue::Explosion)
    {
        // Gameplay reports one detonation from several systems; the most specific colour and the widest reach win.
        const auto together = stage_.BlastsNear(blast.tick, 1.0);
        const auto same = std::ranges::find_if(together, [&](const Blast &other) { return other.draw == cue::Explosion &&
            Length(other.position - blast.position) < 1.0f; });
        if (same != together.end())
        {
            same->radius = std::max(same->radius, blast.radius);
            if (same->tone == Tone::Fire) same->tone = blast.tone;
            return;
        }
    }
    if (blast.draw == cue::Splatter)
    {
        const auto together = stage_.BlastsNear(blast.tick, kDeathMergeTicks);
        const auto same = std::ranges::find_if(together, [&](const Blast &other) { return other.draw == cue::Splatter &&
            other.power > 0.0f && Length(other.position - blast.position) < kDeathMergeReach; });
        if (same != together.end())
        {
            same->radius = std::min(std::hypot(same->radius, blast.radius), kDeathMergeRadius);
            blast.power = 0.0f; // Kept undrawn, so that the same event is not merged again.
        }
    }
    stage_.Add(blast);
}

void VfxCombatDirector::Attach(const VfxPersistentInput &input, SustainedCue *draw, const PreparedCue &authored, float interpolation)
{
    Attachment attachment{.draw = draw,
        .ground = Mix(Translation(input.previous_transform), Translation(input.current_transform), interpolation),
        .direction = Forward(input.current_transform), .seconds = input.elapsed_seconds,
        .ratio = input.normalized_age, .seed = input.stable_seed, .id = input.stable_id, .tone = authored.tone,
        .radius = authored.size};
    if (const auto *circle = std::get_if<VfxCirclePayload>(&input.payload))
    {
        attachment.ground = circle->center;
        attachment.radius = circle->radius;
    }
    else if (const auto *line = std::get_if<VfxLinePayload>(&input.payload))
    {
        attachment.ground = line->start;
        attachment.end = line->end;
        attachment.direction = Direction(line->end - line->start);
        attachment.half_width = line->width * 0.5f;
    }
    else if (const auto *link = std::get_if<VfxLinkPayload>(&input.payload))
    {
        attachment.ground = link->source_position;
        attachment.end = link->target_position;
        attachment.direction = Direction(link->target_position - link->source_position);
    }
    else if (const auto *ring = std::get_if<VfxRingGapsPayload>(&input.payload))
    {
        attachment.ground = ring->center;
        attachment.radius = ring->outer_radius;
        attachment.inner = ring->inner_radius;
        attachment.gaps = ring->gaps;
        attachment.gap_half_angle = ring->gap_half_width_degrees * (kPi / 180.0f);
    }
    else if (const auto *entity = std::get_if<VfxEntityPayload>(&input.payload); entity && draw != cue::Idle)
        attachment.radius = entity->footprint_radius;
    else if (const auto *context = std::get_if<VfxContextPayload>(&input.payload); context && draw == cue::Horizon)
        attachment.radius = context->radius;
    // An upgraded area is reported once for the area and once for the upgrade.
    if (std::ranges::any_of(stage_.attachments, [&](const Attachment &other) { return other.draw == attachment.draw &&
            other.tone == attachment.tone && Length(other.ground - attachment.ground) < 0.05f; })) return;
    stage_.attachments.push_back(attachment);
}

const Flight *VfxCombatDirector::NearestFlight(Float3 position) const noexcept
{
    const Flight *nearest{};
    float best = kHitSearchReach;
    for (const auto &flight : flights_)
        if (const float distance = Length(flight.head - position); distance < best)
        {
            best = distance;
            nearest = &flight;
        }
    return nearest;
}

void VfxCombatDirector::Build(double display_tick)
{
    stage_.BeginFrame();
    if (charge_) cue::ChargedDraw(stage_, *charge_);
    else if (released_charge_)
    {
        // Cutting the lane in one frame would leave its image in the temporal history of the grass.
        const float released = Seconds(display_tick, release_tick_) / kLaneFadeSeconds;
        if (released < 1.0f) cue::ChargedLane(stage_, *released_charge_, released);
        else released_charge_.reset();
    }
    for (const auto &attachment : stage_.attachments) attachment.draw(stage_, attachment);
    for (const auto &flight : flights_)
        if (flight.tone == Tone::Charged) cue::ChargedArrow(stage_, flight, display_tick);
        else cue::Arrow(stage_, flight, display_tick);
    for (const auto &blast : stage_.blasts)
        if (const float age = Seconds(display_tick, blast.tick); age >= 0) blast.draw(stage_, blast, age);
    // Last within its layer: no effect of the player covers a danger mark.
    for (const auto &warning : warnings_) cue::Telegraph(stage_, warning, display_tick);
    stage_.EndFrame();
}
}
