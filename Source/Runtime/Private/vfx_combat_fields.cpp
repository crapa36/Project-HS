#include "vfx_cues.hpp"
#include <algorithm>
#include <cmath>

// Effects that live as long as their gameplay owner: warnings, areas, traps, auras, pickups, links.
namespace hs::runtime_detail::cue
{
using namespace authored;
namespace
{
// Areas grow in and thin out instead of switching, which also spares the temporal history of the grass.
float Presence(float seconds, float ratio) noexcept
{
    return std::clamp(seconds * 6.0f, 0.0f, 1.0f) * std::clamp((1.0f - ratio) * 12.0f, 0.0f, 1.0f);
}
VfxEmitterInput Flames(Float3 ground, float seconds, float count, std::uint32_t seed, float radius, float size,
    const Palette &palette, float strength) noexcept
{
    auto e = Rising(Material::Flame, ground, seconds, 0.6f, count * 2.2f, seed, radius, 1.1f + 0.7f * size);
    Colour(e, Mix(palette.core, {1.6f, 0.75f, 0.25f}, 0.6f), palette.body, 2.4f * strength, 0.45f * strength);
    e.size_start = 0.21f * size;
    e.size_end = 0.13f * size;
    e.stretch_seconds = 0.3f;
    e.turbulence = 0.05f;
    return e;
}

void EmitSector(VfxStage &stage, Float3 centre, Float3 direction, float half_angle, float inner, float outer, float filled,
    float age, std::uint32_t seed, const Palette &palette, float intensity)
{
    auto zone = OnGround(Material::GroundZone, centre, age, 1.0e6f, outer, outer, seed, palette, intensity, 0.14f * std::min(intensity, 1.0f));
    zone.axis = direction;
    zone.motion[1] = filled;
    zone.motion[2] = half_angle;
    zone.motion[3] = inner / std::max(outer, 0.01f);
    stage.Emit(zone);
}

void EmitTrap(VfxStage &stage, const Attachment &trap, bool armed)
{
    const auto &palette = Tint(trap.tone);
    const float t = trap.seconds, radius = trap.radius;
    const float grown = armed ? 1.0f : std::clamp(trap.ratio * 1.1f, 0.0f, 1.0f), eased = 1.0f - (1.0f - grown) * (1.0f - grown);
    const float beat = armed ? 0.8f + 0.2f * std::sin(t * 4.2f) : 0.55f;
    auto sigil = OnGround(Material::GroundSigil, trap.ground, t, 1.0e6f, radius * (0.45f + 0.55f * eased), radius * (0.45f + 0.55f * eased),
        trap.seed, palette, 0.95f * beat, 0.22f);
    sigil.motion[1] = 6.0f;
    sigil.motion[2] = armed ? 0.045f : 0.5f * (1.0f - grown);
    stage.Emit(sigil);
    const auto core = trap.ground + kUp * 0.22f;
    stage.Emit(Glow(core, armed ? 0.55f : 0.4f, trap.seed, palette, 1.1f * beat));
    auto motes = armed ? Rising(Material::Spark, trap.ground, t, 0.9f, 14.0f, trap.seed, radius * 0.7f, 0.9f, 0.8f)
                       : Emitter(Motion::Gather, Material::Spark, core, kUp, t, 0.35f, 26, trap.seed);
    if (!armed)
    {
        motes.radius = radius;
        motes.size_start = 0.045f;
        motes.size_end = 0.02f;
        motes.stretch_seconds = 0.05f;
        motes.motion[0] = 0.5f;
        motes.motion[1] = 0.8f;
    }
    Colour(motes, palette.core, palette.body, 2.8f, 0.25f);
    stage.Emit(motes);
    stage.Light(trap.id ^ 0x54524150ull, core, 2.6f, palette.body, 4.0f * beat);
}

// Power that a body stands in.
void EmitFooting(VfxStage &stage, const Attachment &aura)
{
    const auto &palette = Tint(aura.tone);
    const float size = std::max(aura.radius, 0.6f), t = aura.seconds;
    const auto body = aura.ground + kUp * (0.95f * std::sqrt(size));
    stage.Emit(OnGround(Material::GroundInflow, aura.ground, t, 1.0e6f, 1.7f * size + 0.4f, 1.7f * size + 0.4f, aura.seed, palette, 0.9f, 0.25f));
    stage.Light(aura.id ^ 0x57415244ull, body, 3.0f + 1.5f * size, palette.body, 7.0f + 1.5f * std::sin(t * 9.0f));
}
}

void Telegraph(VfxStage &stage, const Warning &warning, double display_tick)
{
    const auto &input = warning.input;
    const auto &palette = Tint(warning.tone);
    const double start = input.owner.id ? static_cast<double>(input.owner.start_tick) : static_cast<double>(input.event_tick);
    if (display_tick < start) return;
    const float age = Seconds(display_tick, start);
    const float progress = std::clamp(static_cast<float>((display_tick - start) / std::max(warning.until - start, 1.0)), 0.001f, 1.0f);
    // The last moments beat faster, so the danger is felt before it is read.
    const float urgency = progress * progress;
    const float intensity = (0.85f + 0.5f * urgency) * (1.0f + 0.25f * urgency * std::sin(age * 34.0f)) * std::clamp(age * 10.0f, 0.0f, 1.0f);
    if (const auto *circle = std::get_if<VfxCirclePayload>(&input.payload))
    {
        EmitSector(stage, circle->center, {0, 0, 1}, 0.0f, 0.0f, circle->radius, progress, age, input.stable_seed, palette, intensity);
        auto embers = Rising(Material::Spark, circle->center, age, 0.6f, 10.0f + circle->radius * 8.0f, input.stable_seed, circle->radius * 0.9f, 1.4f);
        Colour(embers, palette.core, palette.body, 2.6f * progress, 0.2f * progress);
        stage.Emit(embers);
    }
    else if (const auto *cone = std::get_if<VfxConePayload>(&input.payload))
        EmitSector(stage, cone->origin, cone->direction, cone->half_angle_degrees * kPi / 180.0f, 0.0f, cone->range, progress, age,
            input.stable_seed, palette, intensity);
    else if (const auto *line = std::get_if<VfxLinePayload>(&input.payload))
    {
        const auto along = line->end - line->start;
        const float half_length = std::max(Length(along) * 0.5f, 0.01f);
        auto lane = OnGround(Material::GroundLane, Mix(line->start, line->end, 0.5f), age, 1.0e6f, half_length, half_length,
            input.stable_seed, palette, 1.25f * intensity, 0.2f * std::min(intensity, 1.0f));
        lane.axis = Direction(along);
        lane.count = 256;
        lane.motion[0] = line->width * 0.5f / half_length;
        lane.motion[2] = progress;
        stage.Emit(lane);
    }
    else if (const auto *safe = std::get_if<VfxSafeSectorPayload>(&input.payload))
        EmitSector(stage, safe->center, safe->direction, safe->half_angle_degrees * kPi / 180.0f, safe->inner_radius, safe->outer_radius,
            0.0f, age, input.stable_seed, palette, 1.1f * std::clamp(age * 10.0f, 0.0f, 1.0f));
    else if (const auto *ring = std::get_if<VfxRingGapsPayload>(&input.payload))
    {
        const auto gaps = static_cast<std::uint32_t>(ring->gaps.count);
        if (gaps == 0)
            EmitSector(stage, ring->center, {0, 0, 1}, 0.0f, ring->inner_radius, ring->outer_radius, progress, age, input.stable_seed, palette, intensity);
        for (std::uint32_t i = 0; i < gaps; ++i)
        {
            // Between two gaps the ring is dangerous. Gap angles turn from +X toward +Z.
            const float spacing = 360.0f / static_cast<float>(gaps);
            const float middle = (ring->gaps.AngleDegrees(i) + spacing * 0.5f) * kPi / 180.0f;
            EmitSector(stage, ring->center, {std::cos(middle), 0.0f, std::sin(middle)}, (spacing * 0.5f - ring->gap_half_width_degrees) * kPi / 180.0f,
                ring->inner_radius, ring->outer_radius, progress, age, input.stable_seed, palette, intensity);
        }
    }
}

void Wavefront(VfxStage &stage, const Attachment &wave)
{
    const auto &palette = Tint(wave.tone);
    const float held = Presence(wave.seconds, wave.ratio), middle_radius = (wave.inner + wave.radius) * 0.5f;
    const auto gaps = std::max<std::uint32_t>(wave.gaps.count, 1u);
    const float spacing = kFullTurn / static_cast<float>(gaps);
    const float half_angle = wave.gaps.count != 0 ? spacing * 0.5f - wave.gap_half_angle : kPi;
    for (std::uint32_t i = 0; i < gaps; ++i)
    {
        const float middle = (wave.gaps.count != 0 ? wave.gaps.AngleDegrees(i) * kPi / 180.0f : 0.0f) + spacing * 0.5f;
        EmitSector(stage, wave.ground, {std::cos(middle), 0.0f, std::sin(middle)}, wave.gaps.count != 0 ? half_angle : 0.0f,
            wave.inner, wave.radius, 1.0f, wave.seconds, wave.seed, palette, 1.0f * held);
        // A wall of fire marks the band that hurts.
        const int posts = std::clamp(static_cast<int>(2.0f * half_angle * middle_radius / 1.1f), 3, 28);
        for (int post = 0; post < posts; ++post)
        {
            const float angle = middle + half_angle * (2.0f * (static_cast<float>(post) + 0.5f) / static_cast<float>(posts) - 1.0f);
            const auto spot = wave.ground + Float3{std::cos(angle), 0.0f, std::sin(angle)} * middle_radius;
            stage.Emit(Flames(spot, wave.seconds + 0.4f, 13.0f, wave.seed + i * 64u + static_cast<std::uint32_t>(post), 0.5f, 1.5f, palette, held));
        }
    }
}

// The next wave closes in from the edge of the arena.
void Horizon(VfxStage &stage, const Attachment &border)
{
    const auto &palette = Tint(border.tone);
    const float held = std::sin(std::clamp(border.ratio, 0.0f, 1.0f) * kPi), radius = std::max(border.radius, 1.0f);
    EmitSector(stage, border.ground, {0, 0, 1}, 0.0f, radius * (0.99f - 0.08f * border.ratio), radius, 0.0f, border.seconds, border.seed,
        palette, 0.9f * held);
}

void Zone(VfxStage &stage, const Attachment &zone)
{
    const auto &palette = Tint(zone.tone);
    const float held = Presence(zone.seconds, zone.ratio), radius = zone.radius, area = radius * radius;
    const auto ground = zone.ground;
    const bool cold = zone.tone == Tone::Frost;
    // A trap or a rain already marks its own border; over it chill needs no surface, fire keeps its burning bed.
    const bool covered = std::ranges::any_of(stage.attachments, [&](const Attachment &other) {
        return (other.draw == TrapArmed || other.draw == Rain) && Length(other.ground - ground) < 0.3f; });

    auto field = OnGround(Material::GroundField, ground, zone.seconds, 1.0e6f, radius * 1.04f, radius * 1.04f, zone.seed, palette,
        cold ? 0.35f : 0.8f, cold ? 0.18f : 0.6f);
    field.motion[1] = cold ? 0.012f : 0.05f;
    field.motion[2] = held;
    if (!covered || !cold) stage.Emit(field);
    if (!covered)
        EmitSector(stage, ground, {0, 0, 1}, 0.0f, 0.0f, radius, 0.0f, zone.seconds, zone.seed, palette, 0.4f * held);
    if (cold)
    {
        auto mist = Rising(Material::Smoke, ground, zone.seconds, 1.9f, std::clamp(area * 2.6f, 6.0f, 34.0f), zone.seed, radius * 0.85f, 0.22f, 0.12f);
        Colour(mist, {}, {0.30f, 0.42f, 0.55f}, 1.0f, 0.2f * held);
        mist.size_start = 0.3f;
        mist.size_end = 0.75f;
        stage.Emit(mist);
        auto crystals = Rising(Material::Star, ground, zone.seconds, 1.1f, std::clamp(area * 2.0f, 5.0f, 26.0f), zone.seed + 1, radius * 0.9f, 0.45f);
        Colour(crystals, palette.core, palette.body, 1.5f * held, 0.2f * held);
        crystals.size_start = 0.05f;
        crystals.size_end = 0.16f;
        stage.Emit(crystals);
    }
    else
    {
        stage.Emit(Flames(ground, zone.seconds, std::clamp(area * 16.0f, 20.0f, 170.0f), zone.seed, radius * 0.9f, 1.0f, palette, held));
        auto embers = Rising(Material::Spark, ground, zone.seconds, 1.1f, std::clamp(area * 7.0f, 16.0f, 90.0f), zone.seed + 1, radius * 0.9f, 2.2f, 0.3f);
        Colour(embers, palette.core, palette.body, 3.6f * held, 0.3f * held);
        embers.turbulence = 0.16f;
        stage.Emit(embers);
        auto soot = Rising(Material::Smoke, ground + kUp * 0.7f, zone.seconds, 1.6f, std::clamp(area * 1.1f, 4.0f, 16.0f), zone.seed + 2, radius * 0.7f, 1.1f);
        Colour(soot, {}, {0.06f, 0.055f, 0.055f}, 1.0f, 0.24f * held);
        soot.size_start = 0.3f;
        soot.size_end = 0.8f;
        stage.Emit(soot);
    }
    const float flicker = cold ? 1.0f : 1.0f + 0.12f * std::sin(zone.seconds * 19.0f) + 0.08f * std::sin(zone.seconds * 31.0f);
    stage.Light(zone.id ^ 0x5a4f4e45ull, ground + kUp * 0.7f, 2.0f + radius * 1.5f, palette.body, (cold ? 5.0f : 15.0f) * held * flicker);
}

void Rain(VfxStage &stage, const Attachment &zone)
{
    const auto &palette = Tint(zone.tone);
    const float held = Presence(zone.seconds, zone.ratio), radius = zone.radius, area = radius * radius;
    const auto ground = zone.ground;
    EmitSector(stage, ground, {0, 0, 1}, 0.0f, 0.0f, radius, 0.0f, zone.seconds, zone.seed, palette, 0.45f * held);
    constexpr float kFall = 0.42f, kCycle = 0.95f;
    // The first arrows are already in the air, so they land as the area begins to hurt.
    auto shafts = Emitter(Motion::Fall, Material::Spark, ground + kUp * 8.0f, {0.6f, 0, 0.5f}, zone.seconds + kFall, kFall,
        static_cast<std::uint32_t>(std::clamp(area * 2.4f, 10.0f, 44.0f)), zone.seed);
    Colour(shafts, palette.core, palette.body, 3.6f * held, 0.45f * held);
    shafts.end.y = ground.y;
    shafts.radius = radius * 0.94f;
    shafts.size_start = shafts.size_end = 0.1f;
    shafts.stretch_seconds = 0.075f;
    shafts.motion[0] = kCycle;
    shafts.motion[1] = kCycle;
    stage.Emit(shafts);
    auto glints = Rising(Material::Spark, ground, zone.seconds, 0.35f, std::clamp(area * 2.0f, 8.0f, 40.0f), zone.seed + 1, radius * 0.94f, 2.2f);
    Colour(glints, palette.core, palette.body, 2.8f * held, 0.2f * held);
    stage.Emit(glints);
    // Sheaves land one after another, each bursting where it strikes.
    constexpr float kBeat = 0.15f, kBurst = 0.4f;
    const int beat = static_cast<int>(zone.seconds / kBeat);
    for (int i = 0; i < static_cast<int>(kBurst / kBeat) && i <= beat; ++i)
    {
        const auto strike = static_cast<std::uint32_t>(beat - i);
        const float own = zone.seconds - static_cast<float>(strike) * kBeat;
        const auto spot = ground + Around(static_cast<float>(strike) * 2.39996f + static_cast<float>(zone.seed % 63u) * 0.1f) *
            (radius * 0.9f * std::sqrt(std::fmod(static_cast<float>(strike) * 0.618034f + 0.3f, 1.0f)));
        const auto seed = zone.seed + strike * 13u;
        stage.Emit(Flash(spot + kUp * 0.6f, own, 0.18f, 0.75f, 2.0f, seed, palette, 3.2f * held));
        auto burst = Sparks(spot + kUp * 0.5f, kUp, own, kBurst, 30.0f, seed, palette, 5.5f * held, {6.5f, 1.6f, 5.0f, 6.0f}, ground.y);
        burst.size_start = 0.085f;
        stage.Emit(burst);
        stage.Emit(OnGround(Material::GroundRing, spot, own, 0.26f, 0.15f, 0.85f, seed, palette, 1.3f * held, 0.1f * held));
    }
    stage.Light(zone.id ^ 0x5241494eull, ground + kUp * 1.2f, 2.5f + radius * 1.8f, palette.body,
        (14.0f + 14.0f * std::exp(-std::fmod(zone.seconds, kBeat) * 14.0f)) * held);
}

void TrapPending(VfxStage &stage, const Attachment &trap) { EmitTrap(stage, trap, false); }
void TrapArmed(VfxStage &stage, const Attachment &trap) { EmitTrap(stage, trap, true); }

void Trail(VfxStage &stage, const Attachment &trail)
{
    const auto &palette = Tint(trail.tone);
    const float held = Presence(trail.seconds, trail.ratio), length = Length(trail.end - trail.ground);
    if (length < 0.1f) return;
    const float half_length = length * 0.5f, half_width = std::max(trail.half_width, 0.1f);
    const auto middle = Mix(trail.ground, trail.end, 0.5f);
    const bool cold = trail.tone == Tone::Frost, boss = trail.tone == Tone::Boss;
    auto strip = OnGround(Material::GroundField, middle, trail.seconds, 1.0e6f, half_length, half_length, trail.seed, palette,
        cold ? 0.28f : boss ? 0.8f : 0.3f, boss ? 0.6f : 0.04f);
    strip.axis = trail.direction;
    strip.count = 256;
    strip.motion[0] = std::min(half_width / half_length, 0.98f);
    strip.motion[1] = 0.03f;
    strip.motion[2] = held;
    stage.Emit(strip);
    if (!boss)
    {
        auto border = strip;
        border.material = Material::GroundZone;
        Colour(border, palette.core, palette.lane, 0.22f * held, 0.03f * held);
        border.motion[1] = border.motion[2] = 0.0f;
        stage.Emit(border);
    }
    const int posts = std::clamp(static_cast<int>(length / (half_width * 1.6f + 0.2f)), 1, 10);
    for (int i = 0; i < posts; ++i)
    {
        const auto spot = Mix(trail.ground, trail.end, (static_cast<float>(i) + 0.5f) / static_cast<float>(posts));
        const auto seed = trail.seed + static_cast<std::uint32_t>(i);
        if (boss) stage.Emit(Flames(spot, trail.seconds + 0.3f, 18.0f, seed, half_width * 0.8f, 0.95f, palette, held));
        auto motes = Rising(Material::Spark, spot, trail.seconds + 0.3f, 0.7f, 9.0f, seed, half_width, cold ? 0.7f : 1.5f);
        Colour(motes, palette.core, palette.body, 2.8f * held, 0.2f * held);
        stage.Emit(motes);
    }
}

void Aura(VfxStage &stage, const Attachment &aura)
{
    const auto &palette = Tint(aura.tone);
    const float size = std::clamp(aura.radius, 0.35f, 2.2f), t = aura.seconds + static_cast<float>(aura.seed % 97u) * 0.05f;
    const auto ground = aura.ground;
    switch (aura.tone)
    {
    case Tone::Fire:
    {
        stage.Emit(Flames(ground + kUp * (0.2f * size), t, 16.0f, aura.seed, 0.8f * size, 0.75f * std::sqrt(size), palette, 0.95f));
        auto embers = Rising(Material::Spark, ground, t, 0.8f, 8.0f, aura.seed, 0.8f * size, 2.0f);
        Colour(embers, palette.core, palette.body, 3.2f, 0.3f);
        embers.turbulence = 0.1f;
        stage.Emit(embers);
        break;
    }
    case Tone::Blood:
    {
        auto drops = Rising(Material::Shard, ground + kUp * (0.75f * size + 0.1f), t, 0.5f, 26.0f, aura.seed, 0.85f * size, -1.7f);
        Colour(drops, palette.body * 0.3f, {0.34f, 0.006f, 0.01f}, 1.6f, 1.0f);
        drops.size_start = 0.05f;
        drops.size_end = 0.085f;
        stage.Emit(drops);
        auto mist = Rising(Material::Spark, ground + kUp * (0.8f * size), t, 0.4f, 12.0f, aura.seed + 1, 0.8f * size, -1.2f);
        Colour(mist, palette.core, palette.body, 2.4f, 0.4f);
        stage.Emit(mist);
        break;
    }
    case Tone::Frost:
    {
        auto mist = Rising(Material::Star, ground, t, 0.9f, 6.0f, aura.seed, 0.95f * size, 0.6f, 1.2f);
        Colour(mist, palette.core, palette.body, 1.3f, 0.2f);
        mist.size_start = 0.05f;
        mist.size_end = 0.14f;
        stage.Emit(mist);
        stage.Emit(OnGround(Material::GroundInflow, ground, t * 0.35f, 1.0e6f, 1.35f * size, 1.35f * size, aura.seed, palette, 0.6f, 0.2f));
        break;
    }
    default:
    {
        auto sigil = OnGround(Material::GroundSigil, ground, t, 1.0e6f, 1.3f * size, 1.3f * size, aura.seed, palette, 0.6f, 0.08f);
        sigil.motion[1] = 4.0f;
        sigil.motion[2] = 0.12f;
        stage.Emit(sigil);
        auto glint = Flash(ground + kUp * (1.2f * size + 0.45f), 0.0f, 1.0f, 0.36f, 0.36f, aura.seed, palette, 1.5f + 0.4f * std::sin(t * 6.0f), 0.3f);
        stage.Emit(glint);
        break;
    }
    }
}

// Nothing gets through: two rings turning around the body instead of a bubble that hides it.
void Ward(VfxStage &stage, const Attachment &aura)
{
    const auto &palette = Tint(aura.tone);
    const float size = std::max(aura.radius, 0.6f), t = aura.seconds;
    const auto body = aura.ground + kUp * (0.95f * std::sqrt(size));
    for (int i = 0; i < 2; ++i)
    {
        const float turn = t * (i == 0 ? 2.6f : -2.1f);
        const auto axis = Direction(kUp + Around(turn) * 0.55f);
        auto ring = Emitter(Motion::AxisPlane, Material::Ring, body, axis, 0.18f, 1.0f, 1, aura.seed + static_cast<std::uint32_t>(i));
        Colour(ring, palette.core, palette.body, 1.5f, 0.12f);
        ring.size_start = ring.size_end = 1.15f * size + 0.35f;
        stage.Emit(ring);
    }
    auto motes = Emitter(Motion::Gather, Material::Spark, body, kUp, t, 0.7f, 34, aura.seed);
    Colour(motes, palette.core, palette.body, 2.6f, 0.2f);
    motes.radius = 1.2f * size + 0.4f;
    motes.size_start = 0.04f;
    motes.size_end = 0.018f;
    motes.stretch_seconds = 0.06f;
    motes.motion[0] = 0.8f;
    motes.motion[1] = 0.4f;
    stage.Emit(motes);
    EmitFooting(stage, aura);
}

void Fury(VfxStage &stage, const Attachment &aura)
{
    const auto &palette = Tint(aura.tone);
    const float size = std::max(aura.radius, 0.6f), t = aura.seconds;
    stage.Emit(Flames(aura.ground, t, 54.0f, aura.seed, 1.25f * size, 1.1f, palette, 0.9f));
    auto embers = Rising(Material::Spark, aura.ground, t, 1.2f, 46.0f, aura.seed, 1.5f * size, 2.8f, 0.8f);
    Colour(embers, palette.core, palette.body, 3.6f, 0.3f);
    embers.turbulence = 0.18f;
    stage.Emit(embers);
    EmitFooting(stage, aura);
}

void Countdown(VfxStage &stage, const Attachment &aura)
{
    const auto &palette = Tint(aura.tone);
    const float q = std::clamp(aura.ratio, 0.0f, 1.0f), size = std::max(aura.radius, 0.5f);
    // The beat quickens toward the detonation.
    const float beat = std::pow(0.5f + 0.5f * std::sin(q * q * 60.0f), 3.0f);
    const auto body = aura.ground + kUp * (0.7f * size + 0.15f);
    stage.Emit(Glow(body, (1.1f + 0.8f * q) * size, aura.seed, palette, 0.7f + (1.0f + 2.2f * q) * beat));
    auto sparks = Rising(Material::Spark, body, aura.seconds, 0.5f, 12.0f + 30.0f * q, aura.seed, 0.5f * size, 2.6f + 2.0f * q);
    Colour(sparks, palette.core, palette.body, 2.6f + 2.4f * q, 0.3f);
    sparks.turbulence = 0.12f;
    stage.Emit(sparks);
    stage.Light(aura.id ^ 0x434f554eull, body, 3.2f, palette.body, (4.0f + 18.0f * q) * beat);
}

void Link(VfxStage &stage, const Attachment &link)
{
    const auto &palette = Tint(link.tone);
    const float length = Length(link.end - link.ground);
    if (length < 0.1f) return;
    const float held = 1.0f - std::clamp(link.ratio, 0.0f, 1.0f);
    if (link.tone == Tone::Experience)
    {
        stage.Emit(Glow(link.ground + kUp * 0.2f, 0.4f, link.seed, palette, 1.1f));
        stage.Emit(Streak(link.ground + kUp * 0.2f - link.direction * 0.35f, link.direction, 0.0f, 1.0f, 0.075f, 0.6f, link.seed, palette, 2.0f));
        return;
    }
    for (std::uint32_t i = 0; i < 2; ++i)
    {
        auto bolt = Emitter(Motion::Billboard, Material::Arc, Mix(link.ground, link.end, 0.5f), link.direction, link.seconds, 1.0e6f, 1, link.seed + i);
        Colour(bolt, palette.core, palette.body, (i == 0 ? 4.0f : 2.4f) * held, 0.35f * held);
        bolt.size_start = bolt.size_end = 0.4f + 0.15f * static_cast<float>(i);
        bolt.motion[0] = length * 0.5f / bolt.size_start;
        bolt.motion[1] = 26.0f;
        stage.Emit(bolt);
    }
    stage.Emit(Flash(link.end, 0.3f * link.ratio, 0.4f, 0.4f, 0.8f, link.seed, palette, 2.0f * held));
    auto spill = Emitter(Motion::PathScatter, Material::Spark, link.ground, link.direction, link.seconds + 0.02f, 0.4f, 30, link.seed);
    spill.end = link.end;
    Colour(spill, palette.core, palette.body, 3.2f, 0.25f);
    spill.radius = 0.08f;
    spill.size_start = 0.04f;
    spill.size_end = 0.015f;
    spill.stretch_seconds = 0.04f;
    spill.motion[0] = 200.0f;
    spill.motion[1] = 1.6f;
    spill.motion[2] = 0.5f;
    spill.motion[3] = length;
    stage.Emit(spill);
    stage.Light(link.id ^ 0x4c494e4bull, link.end, 2.8f, palette.body, 10.0f * held);
}
}
