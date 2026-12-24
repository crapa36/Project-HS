#include "vfx_typed_frame_adapter.hpp"
#include "vfx_effect_sources.hpp"
#include "vfx_payloads.hpp"
#include <hs/core/cooked_format.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace hs::runtime_detail
{
namespace
{
constexpr std::uint32_t kGolden = 0x9e3779b9u;
constexpr float kFallingArrowRadius = 0.1f;

std::uint32_t EventSeed(Sequence sequence) noexcept
{
    return static_cast<std::uint32_t>(sequence) ^ (static_cast<std::uint32_t>(sequence >> 32) * kGolden);
}
std::uint32_t OwnerSeed(std::uint64_t stable_id, std::uint64_t effect_id) noexcept
{
    return static_cast<std::uint32_t>(stable_id) ^ static_cast<std::uint32_t>(stable_id >> 32) ^
        (static_cast<std::uint32_t>(effect_id) * kGolden);
}

VfxPersistentInput Begin(const PersistentVfxVisual &owner, const VfxEffectRecord &effect, double elapsed_ticks) noexcept
{
    VfxPersistentInput input;
    input.stable_id = owner.stable_id;
    input.status_episode_generation = owner.status_episode_generation;
    input.effect_handle = effect.handle;
    input.source_visual_kind = owner.kind;
    input.source_skill = owner.skill;
    input.current_transform = input.previous_transform = Transform(owner.position, owner.yaw);
    input.elapsed_ticks = elapsed_ticks;
    input.elapsed_seconds = static_cast<float>(elapsed_ticks) / 60.0f;
    input.stable_seed = OwnerSeed(owner.stable_id, effect.effect_id);
    return input;
}

// Counts down to the next wave during the last moments before it.
void AppendWaveTimer(const PersistentVfxVisual &timer, const VfxEffectRecord &effect, double display_tick, VfxTypedFrameInputs &result)
{
    const auto left = static_cast<double>(timer.source_horizon_tick) - display_tick;
    const auto window = static_cast<double>(std::ceil(effect.seconds * 60.0f));
    if (left <= 0.0 || left > window) return;
    auto input = Begin(timer, effect, window - left);
    input.normalized_age = input.elapsed_seconds / effect.seconds;
    if (input.normalized_age >= 1.0f) return;
    input.payload = VfxContextPayload{timer.stable_id, {}, input.normalized_age, timer.radius};
    result.persistent.push_back(std::move(input));
}

// An arrow that falls onto the place where gameplay will resolve it.
void AppendFallingArrow(const PersistentVfxVisual &delivery, const VfxEffectRecord &effect, const VfxOwnerFrame &frame, VfxTypedFrameInputs &result)
{
    const auto window = static_cast<Tick>(std::ceil(static_cast<double>(effect.seconds) * 60.0));
    const auto started = std::max(delivery.active_tick, delivery.expires > window ? delivery.expires - window : Tick{});
    if (frame.display_tick < started || frame.display_tick >= delivery.expires) return;
    const auto duration = static_cast<float>(delivery.expires - started);
    const float height = delivery.radius * 2.0f;
    auto position = delivery.position;
    position.y += height * (static_cast<float>(delivery.expires - frame.current_tick) / duration);
    auto input = Begin(delivery, effect, frame.display_tick - started);
    input.current_transform = input.previous_transform = Transform(position, 0.0f);
    input.payload = VfxProjectilePayload{{0, -height * 60.0f / duration, 0}, kFallingArrowRadius};
    result.persistent.push_back(std::move(input));
}

// How far the owner is through its life; zero while its end is unknown.
float Progress(const PersistentVfxVisual &owner, double display_tick) noexcept
{
    constexpr float almost = 1.0f - 1.0e-4f;
    if (owner.kind == PersistentVfxKind::PickupXpMagnetTrail)
        return owner.radius > 0.0f ? std::clamp(1.0f - owner.length / owner.radius, 0.0f, almost) : 0.0f;
    if (owner.kind == PersistentVfxKind::ChargedOverchargeLoop) return owner.charge_ratio;
    const auto elapsed = static_cast<float>(display_tick - owner.active_tick);
    if (owner.kind == PersistentVfxKind::PlayerBowDraw && owner.expires == 0)
        return std::clamp(elapsed / static_cast<float>(owner.source_horizon_tick - owner.active_tick), 0.0f, almost);
    return owner.expires == 0 ? 0.0f : std::clamp(elapsed / static_cast<float>(owner.expires - owner.active_tick), 0.0f, 1.0f);
}

void AppendOwner(const VfxImage &image, const VfxOwnerFrame &frame, const PersistentVfxVisual &owner, const PersistentVfxVisual *before,
    VfxTypedFrameInputs &result)
{
    if (frame.display_tick < owner.active_tick || (owner.expires != 0 && frame.display_tick >= owner.expires)) return;
    const auto effect_id = EffectOf(owner);
    if (effect_id == 0) return;
    const auto *effect = image.FindEffect(effect_id);
    if (!effect)
    {
        ++result.unsupported_input_count;
        return;
    }
    if (owner.kind == PersistentVfxKind::WaveTimer) return AppendWaveTimer(owner, *effect, frame.display_tick, result);
    if (owner.kind == PersistentVfxKind::ScheduledAreaDelivery) return AppendFallingArrow(owner, *effect, frame, result);
    auto payload = OwnerPayload(owner, effect->payload_kind);
    if (!payload)
    {
        ++result.unsupported_input_count;
        return;
    }
    auto input = Begin(owner, *effect, frame.display_tick - owner.active_tick);
    if (before) input.previous_transform = Transform(before->position, before->yaw);
    input.payload = std::move(*payload);
    input.normalized_age = Progress(owner, frame.display_tick);
    if (owner.kind == PersistentVfxKind::PlayerBowDraw)
        input.source_duration_seconds = static_cast<float>(owner.source_horizon_tick - owner.active_tick) / 60.0f;
    result.persistent.push_back(std::move(input));
}

// The owner between its two snapshots, or the earlier one when they do not show the same thing.
PersistentVfxVisual Between(const PersistentVfxVisual &before, const PersistentVfxVisual *now, float interpolation) noexcept
{
    auto shown = before;
    if (!now || before.status_episode_generation != now->status_episode_generation || before.active_tick != now->active_tick ||
        before.cast_id != now->cast_id || before.gap_count != now->gap_count) return shown;
    const auto mix = [&](float PersistentVfxVisual::*field) { shown.*field = std::lerp(before.*field, now->*field, interpolation); };
    const auto turn = [&](float PersistentVfxVisual::*field, float circle) {
        shown.*field = before.*field + std::remainder(now->*field - before.*field, circle) * interpolation; };
    shown.position = {std::lerp(before.position.x, now->position.x, interpolation), std::lerp(before.position.y, now->position.y, interpolation),
        std::lerp(before.position.z, now->position.z, interpolation)};
    for (const auto field : {&PersistentVfxVisual::radius, &PersistentVfxVisual::length, &PersistentVfxVisual::ring_inner_radius,
             &PersistentVfxVisual::ring_outer_radius, &PersistentVfxVisual::gap_half_angle_degrees, &PersistentVfxVisual::cone_half_angle_degrees})
        mix(field);
    turn(&PersistentVfxVisual::yaw, 2.0f * std::numbers::pi_v<float>);
    turn(&PersistentVfxVisual::gap_offset_degrees, 360.0f);
    return shown;
}

// The gaps of a warned ring are marked as the places to stand.
void AppendSafeGaps(const VfxImage &image, const VfxEventInput &warning, const VfxRingGapsPayload &ring, VfxTypedFrameInputs &result)
{
    const auto *marker = image.FindEffect(Fnv1a64("particle.boss.shockwave.safe_gap_marker"));
    for (std::uint32_t gap = 0; marker && gap < ring.gaps.count; ++gap)
    {
        auto sector = warning;
        sector.effect_handle = marker->handle;
        sector.owner.sector = gap;
        sector.stable_seed ^= kGolden * (gap + 1);
        sector.payload = SafeSector(ring, gap);
        result.events.push_back(std::move(sector));
    }
}
}

void AppendEventInputs(const VfxImage &image, std::span<const PresentationEvent> events, VfxTypedFrameInputs &result)
{
    for (const auto &event : events)
    {
        const auto effect_id = EffectOf(event);
        if (event.kind != PresentationKind::Vfx || effect_id == 0) continue;
        const auto *effect = image.FindEffect(effect_id);
        if (effect && effect->input_mode == VfxInputMode::Persistent) continue; // Left to VfxEventTraces.
        auto payload = effect ? EventPayload(event, effect->payload_kind) : std::nullopt;
        const auto warned = WarningOwnerKind(effect_id);
        if (!payload || (warned && (event.geometry.source_id == 0 || event.geometry.end_tick <= event.geometry.start_tick)))
        {
            ++result.unsupported_input_count;
            continue;
        }
        const auto direction = DecodeVfxParameters(event.parameters).direction;
        VfxEventInput input;
        input.effect_handle = effect->handle;
        input.event_tick = event.tick;
        input.world_transform = Transform(event.position,
            effect->payload_kind == VfxPayloadKind::Entity ? std::atan2(direction.x, direction.z) : 0.0f);
        input.payload = std::move(*payload);
        input.stable_seed = EventSeed(event.sequence);
        input.sequence = event.sequence;
        input.status_episode_generation = event.status_episode_generation;
        if (warned)
        {
            input.owner = {event.geometry.source_id, *warned, event.geometry.start_tick, event.geometry.end_tick};
            if (const auto *ring = std::get_if<VfxRingGapsPayload>(&input.payload)) AppendSafeGaps(image, input, *ring, result);
        }
        result.events.push_back(std::move(input));
    }
}

void AppendOwnerInputs(const VfxImage &image, const VfxOwnerFrame &frame, VfxTypedFrameInputs &result)
{
    const bool between = frame.interpolation < 1.0f;
    for (const auto &owner : frame.current)
    {
        const auto *before = frame.facts.Previous(owner.stable_id, owner.kind, frame.previous);
        if (!between) AppendOwner(image, frame, owner, before, result);
        // Until the shown moment reaches the newer snapshot, a new owner waits and a replaced one stays.
        else if (before)
            AppendOwner(image, frame, before->status_episode_generation == owner.status_episode_generation ? owner : *before, before, result);
    }
    if (!between) return;
    for (const auto &owner : frame.previous)
        if (!frame.facts.Current(owner.stable_id, owner.kind, frame.current)) AppendOwner(image, frame, owner, &owner, result);
}

bool FollowWarningOwner(VfxEventInput &warning, const VfxOwnerFrame &frame)
{
    if (warning.owner.id == 0 || warning.event_tick > frame.display_tick) return true;
    const auto *now = frame.facts.Current(warning.owner.id, warning.owner.kind, frame.current);
    const auto *before = frame.facts.Previous(warning.owner.id, warning.owner.kind, frame.previous);
    const bool between = frame.interpolation < 1.0f;
    if (between && !before)
    {
        warning.owner.start_tick = frame.current_tick;
        return true;
    }
    if (!between && !now) return false;
    const auto owner = between ? Between(*before, now, frame.interpolation) : *now;
    if (frame.display_tick < owner.active_tick || frame.display_tick >= owner.expires) return false;
    auto payload = OwnerPayload(owner, static_cast<VfxPayloadKind>(warning.payload.index()), warning.owner.sector);
    if (!payload) return false;
    warning.payload = std::move(*payload);
    warning.world_transform = Transform(owner.position, owner.yaw);
    warning.owner.start_tick = owner.active_tick;
    warning.owner.end_tick = owner.expires;
    return true;
}

void VfxEventTraces::Append(const VfxImage &image, std::span<const PresentationEvent> events, Tick current_tick, double display_tick,
    std::vector<VfxPersistentInput> &output)
{
    std::erase_if(traces_, [&](const Trace &trace) {
        return current_tick < trace.started || display_tick - trace.started >= trace.seconds * 60.0f; });
    for (const auto &event : events)
    {
        const auto *effect = event.kind == PresentationKind::Vfx ? image.FindEffect(EffectOf(event)) : nullptr;
        if (!effect || effect->input_mode != VfxInputMode::Persistent || !effect->Timed()) continue;
        auto payload = EventPayload(event, effect->payload_kind);
        if (!payload) continue;
        Trace trace{.started = event.tick, .seconds = effect->seconds};
        trace.input.stable_id = event.sequence ^ effect->effect_id;
        trace.input.effect_handle = effect->handle;
        trace.input.current_transform = trace.input.previous_transform = Transform(event.position, 0.0f);
        trace.input.payload = std::move(*payload);
        trace.input.stable_seed = OwnerSeed(trace.input.stable_id, effect->effect_id);
        traces_.push_back(std::move(trace));
    }
    for (const auto &trace : traces_)
    {
        const double elapsed = display_tick - trace.started;
        if (elapsed < 0.0 || elapsed >= trace.seconds * 60.0f) continue;
        auto &input = output.emplace_back(trace.input);
        input.elapsed_ticks = elapsed;
        input.elapsed_seconds = static_cast<float>(elapsed / 60.0);
        input.normalized_age = input.elapsed_seconds / trace.seconds;
    }
}
}
