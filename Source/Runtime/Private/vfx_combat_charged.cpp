#include "vfx_cues.hpp"
#include <algorithm>
#include <cmath>

// The charged shot: draw, release, flight and what it leaves behind.
namespace hs::runtime_detail::cue
{
using namespace authored;
namespace
{
constexpr float kWakeSeconds = 0.62f;
constexpr float kGlitterSeconds = 1.35f;
constexpr float kMinimumShotRadius = 0.4f;
constexpr float kMaximumShotRadius = 0.88f;

// Power that stays on the archer: q is its strength, fade closes it.
void EmitHeldPower(VfxStage &stage, const Attachment &attachment, std::uint32_t arc_count, float q, float fade)
{
    const auto [bow, facing] = stage.BowAt(attachment.ground, attachment.direction);
    const float t = attachment.seconds;

    auto swirl = Emitter(Motion::Gather, Material::Spark, attachment.ground + kUp * 0.9f, kUp, t, 0.45f, 56, attachment.seed);
    Colour(swirl, kCharged.core, kCharged.edge, (2.5f + 3.0f * q) * fade, 0.35f * fade);
    swirl.radius = 1.7f + 0.6f * q;
    swirl.size_start = 0.05f;
    swirl.size_end = 0.02f;
    swirl.stretch_seconds = 0.06f;
    swirl.motion[0] = 0.85f;
    swirl.motion[1] = 0.6f;
    stage.Emit(swirl);

    auto arcs = Emitter(Motion::Billboard, Material::Arc, bow, facing, t, 1.0e6f, arc_count, attachment.seed);
    Colour(arcs, kCharged.core, kCharged.edge, (1.3f + 1.2f * q) * fade, 0.25f * fade);
    arcs.size_start = arcs.size_end = 0.55f + 0.25f * q;
    arcs.radius = 0.3f;
    arcs.motion[1] = 22.0f;
    stage.Emit(arcs);

    auto glow = Emitter(Motion::Billboard, Material::Glow, bow, facing, 0.0f, 1.0f, 1, attachment.seed);
    Colour(glow, kCharged.body, kCharged.edge, (0.4f + 0.5f * q) * fade, 0.0f);
    glow.size_start = glow.size_end = 1.3f;
    stage.Emit(glow);

    auto ground = Emitter(Motion::Ground, Material::GroundInflow, attachment.ground, attachment.direction, t, 1.0e6f, 64, attachment.seed);
    Colour(ground, kCharged.core, kCharged.edge, (0.35f + 0.55f * q) * fade, 0.2f * fade);
    ground.size_start = ground.size_end = 1.4f + 0.5f * q;
    ground.motion[0] = 1.0f;
    stage.Emit(ground);
}
}

void ChargedLane(VfxStage &stage, const Charge &charge, float released)
{
    auto lane = Emitter(Motion::Ground, Material::GroundLane, charge.ground + charge.aim * (charge.range * 0.5f),
        charge.aim, charge.seconds, 1.0e6f, 256, charge.seed);
    Colour(lane, kCharged.core, kCharged.lane, 1.1f + 0.35f * charge.ratio, 0.2f);
    lane.size_start = lane.size_end = charge.range * 0.5f;
    lane.motion[0] = charge.half_width / std::max(charge.range * 0.5f, 0.01f);
    lane.motion[1] = released * (2.0f - released);
    stage.Emit(lane);
}

void ChargedDraw(VfxStage &stage, const Charge &charge)
{
    const float q = charge.ratio, t = charge.seconds;
    const auto [grip, facing] = stage.BowAt(charge.ground, charge.aim);
    const auto bow = grip + facing * 0.12f;
    const float ramp = q * q;
    const float flicker = 1.0f + 0.08f * std::sin(t * 41.0f) + 0.06f * std::sin(t * 67.0f);

    ChargedLane(stage, charge, 0.0f);
    auto inflow = Emitter(Motion::Ground, Material::GroundInflow, charge.ground, facing, t, 1.0e6f, 64, charge.seed);
    Colour(inflow, kCharged.core, kCharged.body, 0.1f + 0.75f * ramp, 0.2f * q);
    inflow.size_start = inflow.size_end = 1.25f + 0.35f * q;
    inflow.motion[0] = 1.0f;
    stage.Emit(inflow);

    auto streaks = Emitter(Motion::Gather, Material::Spark, bow, facing, t, 0.62f - 0.2f * q, 48 + static_cast<std::uint32_t>(72 * q), charge.seed);
    Colour(streaks, kCharged.core, kCharged.body, 2.2f + 3.0f * q, 0.35f);
    streaks.radius = 2.1f;
    streaks.size_start = 0.045f;
    streaks.size_end = 0.02f;
    streaks.stretch_seconds = 0.055f;
    streaks.turbulence = 0.18f;
    streaks.motion[0] = 0.32f;
    streaks.motion[1] = 0.2f;
    stage.Emit(streaks);

    auto motes = Emitter(Motion::Gather, Material::Spark, bow, kUp, t, 1.05f, 54, charge.seed + 1);
    Colour(motes, kCharged.body, kCharged.edge, 2.4f + 2.0f * q, 0.3f);
    motes.radius = 2.6f;
    motes.size_start = 0.05f;
    motes.size_end = 0.02f;
    motes.stretch_seconds = 0.03f;
    motes.turbulence = 0.35f;
    motes.motion[0] = 0.7f;
    motes.motion[1] = 0.55f;
    stage.Emit(motes);

    auto glow = Emitter(Motion::Billboard, Material::Glow, bow, facing, 0.0f, 1.0f, 1, charge.seed);
    Colour(glow, kCharged.body, kCharged.edge, (0.35f + 1.3f * ramp) * flicker, 0.0f);
    glow.size_start = glow.size_end = 0.8f + 0.9f * q;
    stage.Emit(glow);

    auto orb = Emitter(Motion::Billboard, Material::Orb, bow, facing, t, 1.0e6f, 1, charge.seed);
    Colour(orb, kCharged.core, Mix(kCharged.body, kCharged.edge, 0.3f), (0.9f + 1.5f * q) * flicker, 0.6f);
    orb.size_start = orb.size_end = 0.2f + 0.36f * q;
    stage.Emit(orb);

    // Pressure rings close on the grip, faster as the draw tightens.
    for (int i = 0; i < 2; ++i)
    {
        const float period = 0.62f - 0.24f * q;
        const float phase = std::fmod(t / period + 0.5f * static_cast<float>(i), 1.0f);
        auto ring = Emitter(Motion::AxisPlane, Material::Ring, bow + facing * (0.45f * (1.0f - phase)), facing,
            phase * 0.6f, 1.0f, 1, charge.seed + static_cast<std::uint32_t>(t / period + 0.5f * static_cast<float>(i)));
        Colour(ring, kCharged.core, kCharged.body, (0.5f + 2.4f * ramp) * phase, 0.1f);
        ring.size_start = ring.size_end = (0.95f + 0.25f * q) * (1.0f - phase * phase) + 0.08f;
        stage.Emit(ring);
    }
    if (q > 0.45f)
    {
        auto arcs = Emitter(Motion::Billboard, Material::Arc, bow, facing, t, 1.0e6f, 4, charge.seed);
        Colour(arcs, kCharged.core, kCharged.edge, 3.5f * (q - 0.45f) / 0.55f, 0.3f);
        arcs.size_start = arcs.size_end = 0.55f + 0.25f * q;
        arcs.radius = 0.16f;
        arcs.motion[1] = 18.0f;
        stage.Emit(arcs);
    }
    stage.Light(charge.seed ^ 0x43484152ull, bow, 5.0f + 2.0f * q, kCharged.body, (2.0f + 16.0f * ramp) * flicker);
}

void FullReady(VfxStage &stage, const Attachment &attachment)
{
    EmitHeldPower(stage, attachment, 4, 1.0f, 1.0f - std::clamp((attachment.ratio - 0.6f) / 0.4f, 0.0f, 1.0f));
}

void Overcharge(VfxStage &stage, const Attachment &attachment)
{
    EmitHeldPower(stage, attachment, 5, attachment.ratio, 1.0f);
}

void Ready(VfxStage &stage, const Blast &blast, float age)
{
    const auto bow = stage.bow ? stage.bow->grip : blast.position;
    auto star = Emitter(Motion::Billboard, Material::Star, bow, blast.direction, age, 0.26f, 1, blast.seed);
    Colour(star, kCharged.core, kCharged.body, 5.0f, 0.4f);
    star.size_start = 0.7f;
    star.size_end = 1.9f;
    stage.Emit(star);

    auto ring = Emitter(Motion::Billboard, Material::Ring, bow, blast.direction, age, 0.34f, 1, blast.seed);
    Colour(ring, kCharged.core, kCharged.body, 1.5f, 0.15f);
    ring.size_start = 0.3f;
    ring.size_end = 1.25f;
    stage.Emit(ring);

    auto sparks = Emitter(Motion::Burst, Material::Spark, bow, kUp, age, 0.34f, 70, blast.seed);
    Colour(sparks, kCharged.core, kCharged.body, 5.0f, 0.4f);
    sparks.size_start = 0.05f;
    sparks.size_end = 0.02f;
    sparks.stretch_seconds = 0.04f;
    sparks.motion[0] = 7.0f;
    sparks.motion[1] = 3.1f;
    sparks.motion[2] = 5.0f;
    sparks.motion[3] = 3.0f;
    stage.Emit(sparks);
    stage.Light(blast.id ^ 0x52454459ull, bow, 7.0f, kCharged.body, 40.0f * std::exp(-age * 12.0f));
}

void ChargedArrow(VfxStage &stage, const Flight &flight, double display_tick)
{
    const float age = Seconds(display_tick, flight.start_tick);
    if (age < 0) return;
    const float p = std::clamp((flight.radius - kMinimumShotRadius) / (kMaximumShotRadius - kMinimumShotRadius), 0.0f, 1.0f);
    const float reach = Length(flight.head - flight.origin);
    const auto axis = Direction(flight.head - flight.origin, flight.direction);
    const float since_end = flight.end_tick ? Seconds(display_tick, *flight.end_tick) : 0.0f;
    const auto ground = flight.origin - kUp * kBowHeight;
    const auto muzzle = flight.origin + axis * 0.2f;

    // Release.
    if (age < 1.3f && flight.leads)
    {
        auto star = Emitter(Motion::Billboard, Material::Star, muzzle, axis, age, 0.15f, 1, flight.seed);
        Colour(star, kCharged.core, kCharged.body, 3.2f + 1.8f * p, 0.45f);
        star.size_start = 0.9f + 0.6f * p;
        star.size_end = 1.4f + 1.3f * p;
        stage.Emit(star);

        for (int i = 0; i < 2; ++i)
        {
            const float delay = 0.03f * static_cast<float>(i);
            auto ring = Emitter(Motion::AxisPlane, Material::Ring, muzzle + axis * (0.3f + 1.3f * static_cast<float>(i)), axis,
                age - delay, 0.3f + 0.05f * static_cast<float>(i), 1, flight.seed + static_cast<std::uint32_t>(i));
            Colour(ring, kCharged.core, kCharged.body, 2.2f + 1.6f * p, 0.2f);
            ring.size_start = 0.2f;
            ring.size_end = (0.75f + 0.95f * p) * (i == 0 ? 1.0f : 0.62f);
            ring.motion[0] = 1.6f;
            stage.Emit(ring);
        }
        auto jet = Emitter(Motion::Burst, Material::Spark, muzzle, axis, age, 0.38f, 40 + static_cast<std::uint32_t>(50 * p), flight.seed);
        Colour(jet, kCharged.core, kCharged.body, 4.5f, 0.4f);
        jet.size_start = 0.06f;
        jet.size_end = 0.02f;
        jet.stretch_seconds = 0.045f;
        jet.motion[0] = 20.0f + 10.0f * p;
        jet.motion[1] = 0.42f;
        jet.motion[2] = 7.0f;
        jet.motion[3] = 4.0f;
        stage.Emit(jet);

        auto blaze = Emitter(Motion::Burst, Material::Flame, muzzle, axis, age, 0.26f, 10 + static_cast<std::uint32_t>(10 * p), flight.seed + 6);
        Colour(blaze, kCharged.core, Mix(kCharged.body, kCharged.edge, 0.3f), 1.7f, 0.6f);
        blaze.size_start = 0.14f + 0.1f * p;
        blaze.size_end = 0.34f + 0.26f * p;
        blaze.motion[0] = 13.0f + 9.0f * p;
        blaze.motion[1] = 0.38f;
        blaze.motion[2] = 8.0f;
        stage.Emit(blaze);

        auto dust = Emitter(Motion::GroundSpray, Material::Smoke, ground, axis, age, 0.9f, 14 + static_cast<std::uint32_t>(16 * p), flight.seed);
        Colour(dust, {}, kDust, 1.0f, 0.13f);
        dust.radius = 0.5f;
        dust.size_start = 0.22f;
        dust.size_end = 0.75f + 0.35f * p;
        dust.turbulence = 0.05f;
        dust.motion[0] = 4.0f + 3.0f * p;
        dust.motion[1] = 3.1416f;
        dust.motion[2] = 4.0f;
        dust.motion[3] = 0.4f;
        stage.Emit(dust);

        stage.Light(flight.id ^ 0x4d555a5aull, muzzle, 7.0f + 3.0f * p, kCharged.body, (30.0f + 45.0f * p) * std::exp(-age * 14.0f));
        stage.Kick(axis * -1.0f, 0.05f + 0.11f * p, age);
    }

    // Head.
    if (!flight.end_tick)
    {
        // It leaves the bow: the tail never reaches behind the grip.
        const float half_length = std::min(0.95f + 0.85f * p, (reach + 0.35f) / 1.62f);
        auto spear = Emitter(Motion::Billboard, Material::Spear, flight.head - axis * (half_length * 0.62f), axis, age, 1.0e6f, 1, flight.seed);
        spear.size_start = spear.size_end = 0.3f + 0.34f * p;
        spear.motion[0] = half_length / spear.size_start;
        Colour(spear, kCharged.core, kCharged.body, 2.6f + 0.7f * p, 0.7f);
        stage.Emit(spear);
        auto glow = Emitter(Motion::Billboard, Material::Glow, flight.head, axis, 0.0f, 1.0f, 1, flight.seed);
        Colour(glow, kCharged.body, kCharged.edge, 0.9f + 0.6f * p, 0.0f);
        glow.size_start = glow.size_end = 1.0f + 0.8f * p;
        stage.Emit(glow);
    }
    stage.Light(flight.id, flight.head, 5.5f + 2.0f * p, kCharged.body, (22.0f + 20.0f * p) * std::exp(-since_end * 11.0f));

    // Wake. Every slice ages from the moment the head passed it, so it keeps tearing apart after the hit.
    const float passed = reach / flight.speed;
    if (passed + kGlitterSeconds < age) return;
    auto glitter = Emitter(Motion::PathScatter, Material::Spark, flight.origin, axis, age, kGlitterSeconds, 70 + static_cast<std::uint32_t>(90 * p), flight.seed + 31);
    glitter.end = flight.head;
    Colour(glitter, kCharged.core, Mix(kCharged.body, kCharged.edge, 0.6f), 3.2f, 0.3f);
    glitter.radius = 0.35f + 0.35f * p;
    glitter.size_start = 0.035f;
    glitter.size_end = 0.015f;
    glitter.stretch_seconds = 0.03f;
    glitter.turbulence = 0.3f;
    glitter.motion[0] = flight.speed;
    glitter.motion[1] = 1.1f;
    glitter.motion[2] = 0.8f;
    glitter.motion[3] = 17.0f;
    stage.Emit(glitter);
    // Shock rings hang where the head broke through.
    for (float along = 2.6f; along < reach; along += 2.9f)
    {
        const float ring_age = age - along / flight.speed;
        if (ring_age < 0 || ring_age > 0.34f) continue;
        auto shock = Emitter(Motion::AxisPlane, Material::Ring, flight.origin + axis * along, axis, ring_age, 0.34f, 1,
            flight.seed + static_cast<std::uint32_t>(along * 10.0f));
        Colour(shock, kCharged.core, Mix(kCharged.body, kCharged.edge, 0.35f), 1.1f + 1.2f * p, 0.12f);
        shock.size_start = 0.2f;
        shock.size_end = 0.6f + 0.75f * p;
        shock.motion[0] = -1.2f;
        stage.Emit(shock);
    }
    if (passed + kWakeSeconds * 1.6f < age) return;
    const auto ribbon = [&](Material material, float life, float start, float end, float helix, float twist, float phase, std::uint32_t salt) {
        auto e = Emitter(Motion::PathRibbon, material, flight.origin + axis * 0.4f, axis, age, life, 48, flight.seed + salt);
        e.end = flight.head;
        e.size_start = start;
        e.size_end = end;
        e.turbulence = helix;
        e.motion[0] = flight.speed;
        e.motion[1] = twist;
        e.motion[2] = phase;
        e.motion[3] = 1.1f;
        return e;
    };
    auto vapor = ribbon(Material::Vapor, kWakeSeconds * 1.5f, 0.22f + 0.2f * p, 0.55f + 0.5f * p, 0.0f, 0.0f, 0.0f, 11);
    Colour(vapor, kCharged.body, kCharged.edge, 0.85f, 0.22f);
    stage.Emit(vapor);
    auto core = ribbon(Material::Plasma, kWakeSeconds, 0.2f + 0.17f * p, 0.13f + 0.1f * p, 0.0f, 0.0f, 0.0f, 12);
    Colour(core, Mix(kCharged.core, kCharged.body, 0.35f), kCharged.body, 1.6f + 0.5f * p, 0.5f);
    stage.Emit(core);
    const int strands = p > 0.6f ? 4 : 3;
    for (int i = 0; i < strands; ++i)
    {
        auto strand = ribbon(Material::Plasma, kWakeSeconds * 1.15f, 0.07f + 0.04f * p, 0.05f, 0.2f + 0.3f * p, 1.5f,
            6.2831853f * static_cast<float>(i) / static_cast<float>(strands), 20u + static_cast<std::uint32_t>(i));
        Colour(strand, kCharged.core, Mix(kCharged.body, kCharged.edge, 0.75f), 3.0f + 1.2f * p, 0.35f);
        stage.Emit(strand);
    }
    auto shed = Emitter(Motion::PathScatter, Material::Spark, flight.origin, axis, age, 0.6f, 90 + static_cast<std::uint32_t>(80 * p), flight.seed);
    shed.end = flight.head;
    Colour(shed, kCharged.core, Mix(kCharged.body, kCharged.edge, 0.4f), 3.8f, 0.35f);
    shed.radius = 0.12f + 0.2f * p;
    shed.size_start = 0.045f;
    shed.size_end = 0.018f;
    shed.stretch_seconds = 0.05f;
    shed.turbulence = 0.1f;
    shed.motion[0] = flight.speed;
    shed.motion[1] = 2.2f + 1.6f * p;
    shed.motion[2] = 5.0f;
    shed.motion[3] = 17.0f;
    stage.Emit(shed);

    auto wash = Emitter(Motion::PathScatter, Material::Smoke, ground + kUp * 0.2f, axis, age, 0.95f, 46, flight.seed + 3);
    wash.end = flight.head - kUp * (kBowHeight - 0.2f);
    Colour(wash, {}, kDust, 1.0f, 0.12f + 0.1f * p);
    wash.radius = 0.25f;
    wash.size_start = 0.18f;
    wash.size_end = 0.5f + 0.3f * p;
    wash.motion[0] = flight.speed;
    wash.motion[1] = 1.4f;
    wash.motion[2] = 1.5f;
    wash.motion[3] = 17.0f;
    stage.Emit(wash);
}

void Impact(VfxStage &stage, const Blast &blast, float age)
{
    const float p = std::clamp((blast.radius - kMinimumShotRadius) / (kMaximumShotRadius - kMinimumShotRadius), 0.0f, 1.0f);
    const auto axis = blast.direction;
    const float share = stage.FlashShare(blast);
    auto star = Emitter(Motion::Billboard, Material::Star, blast.position, axis, age, 0.17f, 1, blast.seed);
    Colour(star, kCharged.core, kCharged.body, (1.6f + 0.5f * p) * share, 0.4f);
    star.size_start = 0.7f + 0.3f * p;
    star.size_end = 1.3f + 0.6f * p;
    stage.Emit(star);

    auto ring = Emitter(Motion::AxisPlane, Material::Ring, blast.position, axis, age, 0.28f, 1, blast.seed);
    Colour(ring, kCharged.core, kCharged.body, 3.0f * share, 0.25f);
    ring.size_start = 0.25f;
    ring.size_end = 1.1f + 0.6f * p;
    ring.motion[0] = 2.0f;
    stage.Emit(ring);

    auto pierce = Emitter(Motion::Burst, Material::Spark, blast.position, axis, age, 0.42f, 54 + static_cast<std::uint32_t>(40 * p), blast.seed);
    Colour(pierce, kCharged.core, kCharged.body, 5.5f, 0.45f);
    pierce.end.y = blast.position.y - kBowHeight;
    pierce.size_start = 0.06f;
    pierce.size_end = 0.02f;
    pierce.stretch_seconds = 0.045f;
    pierce.motion[0] = 19.0f + 6.0f * p;
    pierce.motion[1] = 0.62f;
    pierce.motion[2] = 7.0f;
    pierce.motion[3] = 8.0f;
    stage.Emit(pierce);

    auto spatter = Emitter(Motion::Burst, Material::Flame, blast.position, axis, age, 0.38f, 12, blast.seed + 5);
    Colour(spatter, kCharged.core, Mix(kCharged.body, kCharged.edge, 0.55f), 1.2f * share, 0.6f);
    spatter.size_start = 0.22f + 0.1f * p;
    spatter.size_end = 0.5f + 0.25f * p;
    spatter.radius = 0.1f;
    spatter.motion[0] = 7.0f;
    spatter.motion[1] = 1.2f;
    spatter.motion[2] = 6.0f;
    spatter.motion[3] = -1.0f;
    stage.Emit(spatter);
    // The arrow is seen passing through, crossed by two cuts: the mark that belongs to this skill alone.
    const auto side = Direction(Float3{axis.z, 0.0f, -axis.x});
    const auto cut = [&](Float3 direction, float half_width, float half_length, float seconds, float intensity) {
        auto slash = Emitter(Motion::Billboard, Material::Spear, blast.position, direction, age, seconds, 1, blast.seed);
        Colour(slash, kCharged.core, kCharged.body, intensity * std::sqrt(share), 0.5f);
        slash.size_start = half_width;
        slash.size_end = half_width * 0.35f;
        slash.motion[0] = half_length / half_width;
        stage.Emit(slash);
    };
    cut(axis, 0.34f + 0.16f * p, 1.7f + 1.0f * p, 0.2f, 3.0f);
    cut(Direction(side + kUp * 0.75f - axis * 0.25f), 0.17f + 0.08f * p, 1.15f + 0.65f * p, 0.22f, 4.4f);
    cut(Direction(side * -1.0f + kUp * 0.75f - axis * 0.25f), 0.17f + 0.08f * p, 1.15f + 0.65f * p, 0.22f, 4.4f);

    auto crystals = Emitter(Motion::Burst, Material::Shard, blast.position, Direction(axis + kUp * 0.6f), age, 0.75f,
        12 + static_cast<std::uint32_t>(14 * p), blast.seed + 7);
    Colour(crystals, kCharged.core, {0.10f, 0.34f, 0.85f}, 3.4f, 0.9f);
    crystals.end.y = blast.position.y - kBowHeight;
    crystals.size_start = 0.11f;
    crystals.size_end = 0.05f;
    crystals.motion[0] = 9.0f + 3.0f * p;
    crystals.motion[1] = 1.0f;
    crystals.motion[2] = 2.2f;
    crystals.motion[3] = 13.0f;
    stage.Emit(crystals);

    constexpr float kArcSeconds = 0.38f;
    if (age < kArcSeconds)
    {
        auto arcs = Emitter(Motion::Billboard, Material::Arc, blast.position, axis, age, 1.0e6f, 4, blast.seed + 8);
        Colour(arcs, kCharged.core, kCharged.edge, 3.4f * share * (1.0f - age / kArcSeconds), 0.3f);
        arcs.size_start = arcs.size_end = 0.6f + 0.3f * p;
        arcs.radius = 0.3f;
        arcs.motion[1] = 24.0f;
        stage.Emit(arcs);
    }
    const Float3 below = blast.position - kUp * kBowHeight;
    auto crack = Emitter(Motion::Ground, Material::GroundScorch, below, axis, age, 1.1f, 36, blast.seed + 9);
    Colour(crack, kCharged.core, kCharged.lane, 2.4f, 0.4f);
    crack.size_start = crack.size_end = 0.75f + 0.45f * p;
    crack.motion[0] = 1.0f;
    stage.Emit(crack);
    stage.Light(blast.id ^ 0x48495421ull, blast.position, 6.0f, kCharged.body, (16.0f + 10.0f * p) * share * std::exp(-age * 15.0f));
    stage.Kick(axis, 0.025f + 0.03f * p, age);
}

void RadialSplit(VfxStage &stage, const Blast &blast, float age)
{
    auto star = Emitter(Motion::Billboard, Material::Star, blast.position, blast.direction, age, 0.18f, 1, blast.seed);
    Colour(star, kCharged.core, kCharged.edge, 5.0f, 0.4f);
    star.size_start = 0.7f;
    star.size_end = 1.6f;
    stage.Emit(star);
    auto ring = Emitter(Motion::AxisPlane, Material::Ring, blast.position, kUp, age, 0.32f, 1, blast.seed);
    Colour(ring, kCharged.core, kCharged.edge, 3.0f, 0.2f);
    ring.size_start = 0.3f;
    ring.size_end = 2.1f;
    stage.Emit(ring);
    for (int i = 0; i < 8; ++i)
    {
        const float angle = 0.7853982f * static_cast<float>(i);
        const Float3 direction{std::sin(angle), 0.0f, std::cos(angle)};
        auto jet = Emitter(Motion::Burst, Material::Spark, blast.position, direction, age, 0.36f, 12, blast.seed + static_cast<std::uint32_t>(i));
        Colour(jet, kCharged.core, kCharged.edge, 5.0f, 0.4f);
        jet.end.y = blast.position.y - kBowHeight;
        jet.size_start = 0.06f;
        jet.size_end = 0.02f;
        jet.stretch_seconds = 0.05f;
        jet.motion[0] = 17.0f;
        jet.motion[1] = 0.12f;
        jet.motion[2] = 7.0f;
        stage.Emit(jet);
    }
    stage.Light(blast.id ^ 0x53504c54ull, blast.position, 6.0f, kCharged.edge, 36.0f * std::exp(-age * 12.0f));
}

void Pulse(VfxStage &stage, const Blast &blast, float age)
{
    const float strength = 0.45f + 0.55f * blast.power;
    auto rush = Emitter(Motion::Burst, Material::Spark, blast.position + kUp * 0.15f, kUp, age, 0.45f, 36, blast.seed);
    Colour(rush, kCharged.core, kCharged.body, 4.0f * strength, 0.3f);
    rush.end.y = blast.position.y;
    rush.radius = 0.9f;
    rush.size_start = 0.045f;
    rush.size_end = 0.02f;
    rush.stretch_seconds = 0.07f;
    rush.motion[0] = 5.0f;
    rush.motion[1] = 0.9f;
    rush.motion[2] = 3.0f;
    stage.Emit(rush);
}

void Cancel(VfxStage &stage, const Blast &blast, float age)
{
    const auto bow = blast.position;
    auto collapse = Emitter(Motion::Billboard, Material::Orb, bow, blast.direction, age, 0.22f, 1, blast.seed);
    const float left = std::clamp(1.0f - age / 0.22f, 0.0f, 1.0f);
    Colour(collapse, kCharged.core, kCharged.edge, 1.7f * left, 0.35f * left);
    collapse.size_start = 0.3f;
    collapse.size_end = 0.12f;
    stage.Emit(collapse);
    auto fall = Emitter(Motion::Burst, Material::Spark, bow, blast.direction, age, 0.75f, 42, blast.seed);
    Colour(fall, kCharged.body, kCharged.edge, 3.4f, 0.35f);
    fall.end.y = blast.position.y - kBowHeight;
    fall.size_start = 0.045f;
    fall.size_end = 0.018f;
    fall.stretch_seconds = 0.035f;
    fall.turbulence = 0.12f;
    fall.motion[0] = 3.6f;
    fall.motion[1] = 2.6f;
    fall.motion[2] = 3.0f;
    fall.motion[3] = 7.0f;
    stage.Emit(fall);
    auto wisp = Emitter(Motion::Burst, Material::Smoke, bow, kUp, age, 0.9f, 7, blast.seed);
    Colour(wisp, {}, {0.16f, 0.16f, 0.26f}, 1.0f, 0.3f);
    wisp.radius = 0.1f;
    wisp.size_start = 0.18f;
    wisp.size_end = 0.5f;
    wisp.motion[0] = 1.2f;
    wisp.motion[1] = 1.2f;
    wisp.motion[2] = 2.5f;
    wisp.motion[3] = -1.0f;
    stage.Emit(wisp);
    stage.Light(blast.id ^ 0x43414e43ull, bow, 4.0f, kCharged.edge, 12.0f * left);
}
}
