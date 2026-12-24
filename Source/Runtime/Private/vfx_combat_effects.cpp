#include "vfx_cues.hpp"
#include <algorithm>
#include <cmath>

// One-shot effects: detonations, waves, blessings, afflictions, deaths.
namespace hs::runtime_detail::cue
{
using namespace authored;
namespace
{
void EmitAffliction(VfxStage &stage, const Blast &blast, float age, float strength)
{
    constexpr float kSeconds = 0.6f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = std::max(blast.radius, 0.7f), share = stage.FlashShare(blast);
    const auto body = blast.position + kUp * 0.75f;
    const float floor = blast.position.y;
    stage.Emit(Flash(body, age, 0.14f, 0.35f * size, 0.8f * size * (0.5f + 0.5f * strength), blast.seed, palette, 1.9f * share * strength));
    switch (blast.tone)
    {
    case Tone::Blood:
    {
        stage.Emit(Chips(body, Direction(kUp + blast.direction * 0.4f), age, 0.55f, 10.0f + 22.0f * strength, blast.seed,
            palette.body * 0.35f, {0.30f, 0.005f, 0.008f}, 0.055f, {4.6f * size, 1.25f, 1.6f, 15.0f}, floor));
        stage.Emit(Sparks(body, kUp, age, 0.35f, 24.0f * strength, blast.seed + 1, palette, 2.6f, {4.5f * size, 1.7f, 3.0f, 12.0f}, floor));
        if (strength > 0.9f)
        {
            const auto side = Direction(Float3{blast.direction.z, 0.0f, -blast.direction.x});
            stage.Emit(Streak(body, Direction(side + kUp * 0.8f), age, 0.17f, 0.09f, 0.95f * size, blast.seed, palette, 3.2f));
        }
        break;
    }
    case Tone::Fire:
    {
        auto flames = Emitter(Motion::Burst, Material::Flame, body - kUp * 0.35f, kUp, age, 0.42f,
            static_cast<std::uint32_t>(8.0f + 18.0f * strength), blast.seed);
        Colour(flames, palette.core, palette.body, 2.6f, 0.5f);
        flames.radius = 0.3f * size;
        flames.stretch_seconds = 0.14f;
        flames.size_start = 0.2f * size;
        flames.size_end = 0.14f * size;
        flames.motion[0] = 3.2f * size;
        flames.motion[1] = 1.2f;
        flames.motion[2] = 3.5f;
        flames.motion[3] = -4.0f;
        stage.Emit(flames);
        stage.Emit(Sparks(body, kUp, age, 0.55f, 34.0f * strength, blast.seed + 1, palette, 4.0f, {3.6f * size, 1.4f, 2.6f, -2.5f}, floor));
        break;
    }
    case Tone::Frost:
    {
        stage.Emit(Chips(body, kUp, age, 0.55f, 20.0f * strength, blast.seed, palette.core * 0.5f, {0.38f, 0.62f, 0.85f}, 0.075f,
            {3.8f * size, 1.7f, 2.4f, 9.0f}, floor));
        stage.Emit(OnGround(Material::GroundRing, blast.position, age, 0.4f, 0.25f, 1.05f * size, blast.seed, palette, 1.4f, 0.2f));
        auto mist = Dust(blast.position, age, 0.35f, 1.6f, 12.0f, blast.seed, 0.09f);
        mist.cool = {0.28f, 0.38f, 0.5f};
        stage.Emit(mist);
        break;
    }
    default:
    {
        auto sigil = Emitter(Motion::Billboard, Material::Ring, body, kUp, age, 0.32f, 1, blast.seed);
        Colour(sigil, palette.core, palette.body, 2.0f * share, 0.15f);
        sigil.size_start = 0.85f * size;
        sigil.size_end = 0.25f * size;
        stage.Emit(sigil);
        for (int i = 0; i < 4; ++i)
        {
            // Four needles close on the target like a reticle.
            const float angle = kFullTurn * (0.125f + 0.25f * static_cast<float>(i));
            const auto inward = Direction(Around(angle) * -1.0f - kUp * 0.35f);
            const float gap = 0.35f + 0.5f * Fade(age, 0.12f);
            stage.Emit(Streak(body - inward * (gap * size), inward, age, 0.3f, 0.06f, 0.32f * size, blast.seed + static_cast<std::uint32_t>(i), palette, 3.0f));
        }
        stage.Emit(Sparks(body, kUp, age, 0.4f, 26.0f * strength, blast.seed, palette, 3.6f, {4.5f * size, 2.2f, 4.0f, 4.0f}, floor));
        break;
    }
    }
    if (strength > 0.9f) stage.Light(blast.id ^ 0x41464c49ull, body, 2.8f, palette.body, 9.0f * share * std::exp(-age * 12.0f));
}
}

void Explosion(VfxStage &stage, const Blast &blast, float age)
{
    const auto &palette = Tint(blast.tone);
    // Everything but pure bow energy burns with real flame and soot.
    const bool fire = blast.tone != Tone::Charged && blast.tone != Tone::Mark;
    const float share = stage.FlashShare(blast);
    const float radius = blast.radius;
    const auto ground = blast.position;
    const auto centre = ground + kUp * 0.7f;

    auto scorch = Emitter(Motion::Ground, Material::GroundScorch, ground, blast.direction, age, 2.4f, 144, blast.seed);
    Colour(scorch, palette.core, palette.body, 2.6f, 0.7f);
    scorch.size_start = scorch.size_end = radius * 0.8f;
    scorch.motion[0] = 1.0f;
    stage.Emit(scorch);
    if (fire && age > 0.12f)
    {
        // What stays behind is thin: embers lifting off the burnt ground.
        const float left = Fade(age, 1.7f);
        auto embers = Rising(Material::Spark, ground, age, 0.8f, 14.0f + radius * 16.0f, blast.seed + 7, radius * 0.75f, 1.5f, 0.4f);
        Colour(embers, palette.core, palette.body, 3.4f * left, 0.3f * left);
        embers.turbulence = 0.14f;
        stage.Emit(embers);
    }

    // The exact damage area, held long enough to read.
    auto zone = Emitter(Motion::Ground, Material::GroundZone, ground, blast.direction, age, 0.6f, 256, blast.seed);
    Colour(zone, palette.core, palette.lane, 0.34f, 0.04f);
    zone.size_start = zone.size_end = radius;
    zone.motion[0] = 1.0f;
    stage.Emit(zone);

    auto wave = Emitter(Motion::Ground, Material::GroundRing, ground, blast.direction, age, 0.42f, 256, blast.seed);
    Colour(wave, palette.core, palette.body, 1.8f, 0.25f);
    wave.size_start = radius * 0.2f;
    wave.size_end = radius * 1.08f;
    wave.motion[0] = 1.0f;
    stage.Emit(wave);

    auto star = Emitter(Motion::Billboard, Material::Star, centre, blast.direction, age, 0.16f, 1, blast.seed);
    Colour(star, palette.core, palette.body, 4.0f * share, 0.5f);
    star.size_start = radius * 0.7f;
    star.size_end = radius * 1.3f;
    stage.Emit(star);

    // Hollow after the flash: the second colour of the palette opens around the spent core.
    auto shell = Emitter(Motion::Billboard, Material::Ring, centre, blast.direction, age - 0.05f, 0.26f, 1, blast.seed);
    Colour(shell, palette.core, Mix(palette.body, palette.edge, 0.5f), 2.6f * share, 0.15f);
    shell.size_start = radius * 0.3f;
    shell.size_end = radius * 0.95f;
    if (age >= 0.05f) stage.Emit(shell);

    auto heart = Emitter(Motion::Burst, Material::Flame, centre, kUp, age, 0.3f, 12, blast.seed + 5);
    Colour(heart, palette.core, Mix(palette.core, palette.body, 0.6f), 2.6f * share, 0.6f);
    heart.size_start = radius * 0.3f;
    heart.size_end = radius * 0.5f;
    heart.motion[0] = radius * 2.4f;
    heart.motion[1] = 1.9f;
    heart.motion[2] = 7.0f;
    stage.Emit(heart);

    auto fireball = Emitter(Motion::Burst, Material::Flame, centre, kUp, age, fire ? 0.52f : 0.42f, 40, blast.seed);
    Colour(fireball, palette.core, fire ? palette.body : Mix(palette.body, palette.edge, 0.15f), fire ? 1.6f : 2.0f, 0.85f);
    fireball.radius = radius * 0.12f;
    fireball.size_start = radius * 0.2f;
    fireball.size_end = radius * 0.4f;
    fireball.motion[0] = radius * 6.0f;
    fireball.motion[1] = 1.75f;
    fireball.motion[2] = 7.5f;
    fireball.motion[3] = fire ? -5.0f : -2.0f;
    stage.Emit(fireball);

    auto smoke = Emitter(Motion::Burst, Material::Smoke, centre, kUp, age - 0.05f, 1.7f, 20, blast.seed + 9);
    Colour(smoke, palette.body, fire ? Float3{0.035f, 0.032f, 0.031f} : Float3{0.13f, 0.13f, 0.20f}, 1.0f, 0.5f);
    smoke.radius = radius * 0.2f;
    smoke.size_start = radius * 0.24f;
    smoke.size_end = radius * 0.62f;
    smoke.turbulence = 0.08f;
    smoke.motion[0] = radius * 2.6f;
    smoke.motion[1] = 1.8f;
    smoke.motion[2] = 4.5f;
    smoke.motion[3] = -1.3f;
    stage.Emit(smoke);

    auto dust = Emitter(Motion::GroundSpray, Material::Smoke, ground, blast.direction, age, 1.3f, 26, blast.seed);
    Colour(dust, {}, kDust * 0.6f, 1.0f, 0.3f);
    dust.radius = radius * 0.3f;
    dust.size_start = 0.3f;
    dust.size_end = radius * 0.42f;
    dust.motion[0] = radius * 3.6f;
    dust.motion[1] = 3.1416f;
    dust.motion[2] = 4.6f;
    dust.motion[3] = 0.8f;
    stage.Emit(dust);

    auto sparks = Emitter(Motion::Burst, Material::Spark, centre, kUp, age, fire ? 1.0f : 0.8f,
        static_cast<std::uint32_t>(std::clamp(radius * 60.0f, 60.0f, 180.0f)), blast.seed);
    Colour(sparks, palette.core, palette.body, 6.0f, 0.4f);
    sparks.end.y = ground.y;
    sparks.size_start = 0.075f;
    sparks.size_end = 0.02f;
    sparks.stretch_seconds = 0.04f;
    sparks.turbulence = fire ? 0.25f : 0.05f;
    sparks.motion[0] = radius * 9.0f;
    sparks.motion[1] = 1.7f;
    sparks.motion[2] = 5.0f;
    sparks.motion[3] = 9.0f;
    stage.Emit(sparks);

    auto debris = Emitter(Motion::Burst, Material::Shard, centre, kUp, age, 1.0f, 26, blast.seed + 2);
    Colour(debris, palette.body, {0.11f, 0.09f, 0.07f}, 1.5f, 1.0f);
    debris.end.y = ground.y;
    debris.size_start = debris.size_end = 0.075f;
    debris.motion[0] = radius * 4.6f;
    debris.motion[1] = 1.2f;
    debris.motion[2] = 1.4f;
    debris.motion[3] = 15.0f;
    stage.Emit(debris);
    stage.Light(blast.id ^ 0x424f4f4dull, centre, radius * 5.0f, palette.body, std::min(radius * 38.0f, 130.0f) * share * std::exp(-age * 7.0f));
    stage.Kick(kUp * -1.0f, std::min(radius * 0.065f, 0.2f) * share, age);
}

void Nova(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.9f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float radius = blast.radius;
    const auto ground = blast.position;

    auto wave = OnGround(Material::GroundRing, ground, age, 0.45f, radius * 0.25f, radius * 1.1f, blast.seed, palette, 1.7f, 0.2f);
    stage.Emit(wave);
    auto echo = OnGround(Material::GroundRing, ground, age - 0.07f, 0.4f, radius * 0.15f, radius * 0.72f, blast.seed + 1, palette, 0.9f, 0.1f);
    if (age > 0.07f) stage.Emit(echo);

    auto rush = Emitter(Motion::GroundSpray, Material::Spark, ground, {0, 0, 1}, age, 0.5f,
        static_cast<std::uint32_t>(std::clamp(radius * 34.0f, 30.0f, 130.0f)), blast.seed);
    Colour(rush, palette.core, palette.body, 4.0f, 0.3f);
    rush.radius = radius * 0.25f;
    rush.size_start = 0.05f;
    rush.size_end = 0.016f;
    rush.stretch_seconds = 0.05f;
    rush.motion[0] = radius * 5.0f;
    rush.motion[1] = kPi;
    rush.motion[2] = 4.5f;
    rush.motion[3] = 1.6f;
    stage.Emit(rush);
    stage.Emit(Dust(ground, age, radius * 0.35f, radius * 3.0f, 12.0f + radius * 6.0f, blast.seed + 2, 0.24f));
    stage.Emit(Flash(ground + kUp * 0.5f, age, 0.14f, radius * 0.3f, radius * 0.7f, blast.seed, palette, 1.8f));
    stage.Light(blast.id ^ 0x4e4f5641ull, ground + kUp * 0.8f, 2.5f + radius * 1.6f, palette.body,
        std::min(12.0f + radius * 9.0f, 50.0f) * std::exp(-age * 11.0f));
    if (radius > 2.5f) stage.Kick(kUp * -1.0f, 0.08f, age);
}

void Implode(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.42f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float radius = blast.radius, x = age / kSeconds, swell = std::sin(x * kPi);
    const auto ground = blast.position, centre = ground + kUp * 0.6f;

    stage.Emit(OnGround(Material::GroundRing, ground, age, kSeconds, radius * 1.1f, radius * 0.12f, blast.seed, palette, 1.9f, 0.2f));
    auto inflow = OnGround(Material::GroundInflow, ground, age * 3.0f, 1.0e6f, radius, radius, blast.seed, palette, 1.5f * swell, 0.3f * swell);
    stage.Emit(inflow);
    auto pulled = Emitter(Motion::Gather, Material::Spark, centre, kUp, age + 0.3f, 0.3f,
        static_cast<std::uint32_t>(std::clamp(radius * 40.0f, 40.0f, 140.0f)), blast.seed);
    Colour(pulled, palette.core, palette.body, 4.2f * swell, 0.35f * swell);
    pulled.radius = radius;
    pulled.size_start = 0.055f;
    pulled.size_end = 0.02f;
    pulled.stretch_seconds = 0.05f;
    pulled.motion[0] = 0.35f;
    pulled.motion[1] = 0.75f;
    stage.Emit(pulled);
    stage.Emit(Glow(centre, 0.5f + 0.7f * x, blast.seed, palette, 1.6f * x));
    stage.Light(blast.id ^ 0x494d504cull, centre, 2.0f + radius, palette.body, 16.0f * x);
}

void Pop(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.5f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius;
    const auto centre = blast.position + kUp * (0.35f + 0.35f * size);
    stage.Emit(Flash(centre, age, 0.16f, 0.45f * size, 1.0f * size, blast.seed, palette, 2.4f));
    auto ring = Emitter(Motion::Billboard, Material::Ring, centre, kUp, age, 0.26f, 1, blast.seed);
    Colour(ring, palette.core, palette.body, 1.5f, 0.12f);
    ring.size_start = 0.15f * size;
    ring.size_end = 0.95f * size;
    stage.Emit(ring);
    stage.Emit(Sparks(centre, kUp, age, 0.42f, 16.0f + 18.0f * size, blast.seed, palette, 3.8f,
        {5.5f * size, 1.9f, 4.0f, 7.0f}, blast.position.y));
    stage.Light(blast.id ^ 0x504f5050ull, centre, 2.0f + 2.0f * size, palette.body, 14.0f * size * std::exp(-age * 14.0f));
}

void Volley(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 1.0f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float radius = blast.radius;
    const auto ground = blast.position;
    const float arrows = std::clamp(radius * radius * 1.2f, 6.0f, 24.0f);
    auto splash = Emitter(Motion::GroundSpray, Material::Spark, ground, {0, 0, 1}, age, 0.4f,
        static_cast<std::uint32_t>(arrows * 3.0f), blast.seed + 1);
    Colour(splash, palette.core, palette.body, 4.0f, 0.3f);
    splash.radius = radius * 0.95f;
    splash.size_start = 0.05f;
    splash.size_end = 0.016f;
    splash.stretch_seconds = 0.045f;
    splash.motion[0] = 1.8f;
    splash.motion[1] = kPi;
    splash.motion[2] = 4.0f;
    splash.motion[3] = 4.5f;
    stage.Emit(splash);
    stage.Emit(Dust(ground, age, radius * 0.9f, 1.4f, arrows * 0.7f, blast.seed + 2, 0.3f));
    for (std::uint32_t i = 0; i < 3; ++i)
    {
        // A few of the strikes flash and crack the ground on their own beat.
        const float turn = 2.4f * static_cast<float>(i + blast.seed % 5u), own = age - 0.03f * static_cast<float>(i);
        if (own < 0.0f) continue;
        const auto spot = ground + Around(turn) * (radius * (0.25f + 0.13f * static_cast<float>(i)));
        stage.Emit(Flash(spot + kUp * 0.55f, own, 0.15f, 0.5f, 1.3f, blast.seed + i, palette, 2.8f));
        stage.Emit(Sparks(spot + kUp * 0.45f, kUp, own, 0.42f, 20.0f, blast.seed + i, palette, 4.2f, {5.5f, 1.5f, 5.0f, 7.0f}, ground.y));
        stage.Emit(OnGround(Material::GroundRing, spot, own, 0.28f, 0.15f, 0.9f, blast.seed + i, palette, 1.5f, 0.12f));
    }
    stage.Light(blast.id ^ 0x564f4c4cull, ground + kUp, 2.0f + radius * 1.5f, palette.body, 26.0f * std::exp(-age * 12.0f));
}

void Afflict(VfxStage &stage, const Blast &blast, float age) { EmitAffliction(stage, blast, age, 1.0f); }
void AfflictTick(VfxStage &stage, const Blast &blast, float age) { EmitAffliction(stage, blast, age, 0.4f); }

// A slime bursts: its own matter splashes out and what drove it slips away upward. Many die at once, so it stays lean.
void Splatter(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.95f;
    if (age > kSeconds || blast.power <= 0.0f) return;
    const auto &palette = Tint(blast.tone);
    const float size = std::max(blast.radius, 0.8f), share = stage.FlashShare(blast);
    const auto ground = blast.position, body = ground + kUp * (0.5f * size);
    stage.Emit(Flash(body, age, 0.16f, 0.7f * size, 1.6f * size, blast.seed, palette, 2.6f * share));
    auto gobs = Chips(body, kUp, age, 0.8f, 26.0f * size, blast.seed, palette.body * 0.35f, {0.03f, 0.27f, 0.42f}, 0.13f,
        {6.2f * size, 1.25f, 1.1f, 15.0f}, ground.y);
    gobs.size_end = 0.05f;
    stage.Emit(gobs);
    stage.Emit(OnGround(Material::GroundRing, ground, age, 0.38f, 0.3f * size, 1.7f * size, blast.seed, palette, 1.7f * share, 0.2f));
    auto burst = Emitter(Motion::Billboard, Material::Ring, body, kUp, age, 0.24f, 1, blast.seed);
    Colour(burst, palette.core, palette.body, 1.8f * share, 0.15f);
    burst.size_start = 0.3f * size;
    burst.size_end = 1.35f * size;
    stage.Emit(burst);
    auto soul = Rising(Material::Spark, ground, age + 0.15f, 0.8f, 16.0f * size, blast.seed + 1, 0.4f * size, 3.6f, 3.2f);
    const float left = Fade(age, kSeconds);
    Colour(soul, palette.core, palette.body, 4.0f * left, 0.3f * left);
    soul.size_start = 0.06f;
    soul.stretch_seconds = 0.08f;
    stage.Emit(soul);
    stage.Light(blast.id ^ 0x53484154ull, body, 2.8f, palette.body, 9.0f * share * std::exp(-age * 9.0f));
}

// The archer falls: blood breaks loose, then the life leaves in a thinning thread of light.
void Fall(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 1.8f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, body = ground + kUp * 0.95f;
    const float left = Fade(age, kSeconds);
    stage.Emit(Flash(body, age, 0.24f, 0.9f, 2.6f, blast.seed, palette, 3.4f));
    stage.Emit(OnGround(Material::GroundRing, ground, age, 0.6f, 0.4f, 3.2f, blast.seed, palette, 2.2f, 0.2f));
    stage.Emit(Chips(body, kUp, age, 0.9f, 44.0f, blast.seed, palette.body * 0.4f, {0.30f, 0.005f, 0.008f}, 0.07f, {6.5f, 1.5f, 1.4f, 14.0f}, ground.y));
    stage.Emit(Sparks(body, kUp, age, 0.7f, 80.0f, blast.seed, palette, 4.4f, {8.5f, 2.2f, 3.2f, 8.0f}, ground.y));
    stage.Emit(Column(ground, age, 0.55f * left * left + 0.01f, 4.6f, blast.seed, palette, 1.2f * left));
    for (int i = 0; i < 2; ++i)
        stage.Emit(Coil(ground, 4.0f, 0.45f, 1.4f, kPi * static_cast<float>(i), age, 0.9f, 0.5f, 0.07f,
            blast.seed + static_cast<std::uint32_t>(i), palette, 2.2f));
    auto embers = Rising(Material::Spark, ground, age, 1.2f, 46.0f, blast.seed + 1, 1.1f, 2.2f, 0.7f);
    Colour(embers, palette.core, palette.body, 3.2f * left, 0.3f * left);
    embers.turbulence = 0.16f;
    stage.Emit(embers);
    stage.Light(blast.id ^ 0x46414c4cull, body, 5.0f, palette.body, 28.0f * left * left);
    stage.Kick(kUp * -1.0f, 0.12f, age);
}

void Dash(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.9f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius;
    const auto ground = blast.position, axis = blast.direction, body = ground + kUp * (0.4f + 0.35f * size);
    auto ring = Emitter(Motion::AxisPlane, Material::Ring, body, axis, age, 0.28f, 1, blast.seed);
    Colour(ring, palette.core, palette.body, 1.7f, 0.15f);
    ring.size_start = 0.3f * size;
    ring.size_end = 1.15f * size;
    ring.motion[0] = -1.5f;
    stage.Emit(ring);
    for (int i = 0; i < 5; ++i)
    {
        // Wind lines torn off behind the start.
        const float across = (static_cast<float>(i) - 2.0f) * 0.22f * size;
        const auto side = Direction(Float3{axis.z, 0.0f, -axis.x});
        const float lift = 0.18f * static_cast<float>((i * 2) % 5) * size;
        stage.Emit(Streak(ground + kUp * (0.3f + lift) + side * across + axis * (age * 6.0f - 0.3f * size), axis, age,
            0.24f + 0.03f * static_cast<float>(i), 0.055f * size, 0.95f * size, blast.seed + static_cast<std::uint32_t>(i), palette, 2.0f, 0.2f));
    }
    auto kicked = Dust(ground, age, 0.25f * size, 4.5f * size, 16.0f + 8.0f * size, blast.seed, 0.32f);
    kicked.axis = axis * -1.0f;
    kicked.motion[1] = 0.8f;
    stage.Emit(kicked);
    stage.Emit(Sparks(ground + kUp * 0.25f, Direction(axis * -1.0f + kUp * 0.35f), age, 0.45f, 26.0f * size, blast.seed, palette, 3.6f,
        {8.0f * size, 0.6f, 4.5f, 6.0f}, ground.y));
    stage.Light(blast.id ^ 0x44415348ull, body, 2.0f + 2.0f * size, palette.body, 14.0f * size * std::exp(-age * 12.0f));
}

void Tether(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kTravel = 0.16f, kSeconds = 0.6f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float reach = Length(blast.end - blast.position);
    const auto start = blast.position + kUp * 0.3f, end = blast.end + kUp * 0.7f;
    if (reach > 0.15f)
    {
        auto thread = Emitter(Motion::PathRibbon, Material::Plasma, start, blast.direction, age, 0.26f,
            static_cast<std::uint32_t>(std::clamp(reach * 4.0f, 6.0f, 40.0f)), blast.seed);
        thread.end = Mix(start, end, std::min(age / kTravel, 1.0f));
        Colour(thread, palette.core, palette.body, 2.4f, 0.3f);
        thread.size_start = 0.075f;
        thread.size_end = 0.03f;
        thread.turbulence = 0.08f;
        thread.motion[0] = reach / kTravel;
        thread.motion[1] = 2.2f;
        thread.motion[3] = 0.2f;
        stage.Emit(thread);
    }
    if (age < kTravel) return;
    const float arrived = age - kTravel;
    stage.Emit(Flash(end, arrived, 0.16f, 0.2f, 0.55f, blast.seed, palette, 1.8f));
    stage.Emit(Sparks(end, kUp, arrived, 0.4f, 14.0f, blast.seed, palette, 3.2f, {2.8f, 1.5f, 3.0f, -1.5f}, end.y - 1.5f));
}
}
