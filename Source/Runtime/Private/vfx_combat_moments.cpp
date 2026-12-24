#include "vfx_cues.hpp"
#include <algorithm>
#include <cmath>

// The moments of a session: growth, rewards, relics, pickups, bosses, the end.
namespace hs::runtime_detail::cue
{
using namespace authored;
namespace
{
constexpr Float3 kSoot{0.05f, 0.045f, 0.045f};
// Opens quickly and closes slowly within the given seconds.
float Swell(float age, float seconds, float open = 0.08f) noexcept
{
    const float left = Fade(age, seconds);
    return std::clamp(age / open, 0.0f, 1.0f) * left * left * (3.0f - 2.0f * left);
}
float EaseOut(float x) noexcept { return 1.0f - std::pow(1.0f - std::clamp(x, 0.0f, 1.0f), 3.0f); }
VfxEmitterInput Halo(Float3 centre, Float3 axis, float age, float lifetime, float start, float end, std::uint32_t seed,
    const Palette &palette, float intensity) noexcept
{
    auto e = Emitter(Motion::AxisPlane, Material::Ring, centre, axis, age, lifetime, 1, seed);
    Colour(e, palette.core, palette.body, intensity, 0.12f);
    e.size_start = start;
    e.size_end = end;
    return e;
}
VfxEmitterInput Tongues(Float3 centre, float age, float lifetime, float count, std::uint32_t seed, float size, float speed,
    const Palette &palette, float intensity) noexcept
{
    auto e = Emitter(Motion::Burst, Material::Flame, centre, kUp, age, lifetime, static_cast<std::uint32_t>(count), seed);
    // Pure colours burn flat; a share of orange keeps depth between the lobes, and the glow dies before the shape does.
    Colour(e, palette.core, Mix(palette.body, {1.3f, 0.34f, 0.05f}, 0.45f), intensity * (0.35f + 0.65f * Fade(age, lifetime * 0.7f)), 0.45f);
    e.radius = size * 0.6f;
    e.size_start = size * 0.6f;
    e.size_end = size;
    e.motion[0] = speed;
    e.motion[1] = 1.7f;
    e.motion[2] = 5.5f;
    e.motion[3] = -3.0f;
    return e;
}
VfxEmitterInput Bolts(Float3 centre, float seconds, float size, std::uint32_t count, std::uint32_t seed, const Palette &palette,
    float intensity) noexcept
{
    auto e = Emitter(Motion::Billboard, Material::Arc, centre, kUp, seconds, 1.0e6f, count, seed);
    Colour(e, palette.core, palette.body, intensity, 0.3f);
    e.size_start = e.size_end = size;
    e.radius = size * 0.35f;
    e.motion[1] = 20.0f;
    return e;
}
VfxEmitterInput GroundRing(Float3 ground, float age, float lifetime, float start, float end, std::uint32_t seed,
    const Palette &palette, float intensity) noexcept
{
    return OnGround(Material::GroundRing, ground, age, lifetime, start, end, seed, palette, intensity, 0.18f);
}
VfxEmitterInput Scorch(Float3 ground, float age, float radius, std::uint32_t seed, const Palette &palette, float glow) noexcept
{
    auto e = OnGround(Material::GroundScorch, ground, age, 2.4f, radius, radius, seed, palette, glow, 0.7f);
    e.count = 256;
    return e;
}
constexpr float kRelicSeconds = 1.0f;
// The burst every relic shares.
void EmitInvocation(VfxStage &stage, const Blast &blast, float age)
{
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius, held = Swell(age, kRelicSeconds, 0.05f);
    const auto ground = blast.position, chest = ground + kUp * 1.0f;
    stage.Emit(Flash(chest, age, 0.2f, 0.5f * size, 1.2f * std::min(size, 2.0f), blast.seed, palette, 2.6f));
    stage.Emit(Sparks(chest, kUp, age, 0.6f, 44.0f, blast.seed, palette, 4.2f, {6.0f, 2.6f, 3.6f, 4.0f}, ground.y));
    stage.Light(blast.id ^ 0x52454c49ull, chest, 3.5f + size, palette.body, 22.0f * held);
}
}

// Twin coils wind up a shaft of gold; the circle under it is written, then the power breaks outward.
void LevelUp(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 1.7f, kBreak = 0.3f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position;
    const float held = Swell(age, kSeconds);
    stage.Emit(Rune(ground, age, kSeconds, 1.9f, 2.0f, 8.0f, 0.06f, blast.seed, palette, 1.5f, std::min(age / kBreak, 1.0f)));
    stage.Emit(Column(ground, age, 0.95f * (0.35f + 0.65f * EaseOut(age / 0.25f)) * std::sqrt(Fade(age, kSeconds)) + 0.02f, 5.2f,
        blast.seed, palette, 1.15f * held));
    for (int i = 0; i < 2; ++i)
        stage.Emit(Coil(ground, 3.4f, 0.8f, 1.6f, kPi * static_cast<float>(i), age, 0.42f, 0.5f, 0.12f,
            blast.seed + static_cast<std::uint32_t>(i), palette, 3.0f));
    auto motes = Rising(Material::Spark, ground, age + 0.1f, 0.8f, 110.0f, blast.seed, 1.25f, 4.4f, 1.4f);
    Colour(motes, palette.core, palette.body, 4.2f * held, 0.3f * held);
    stage.Emit(motes);
    if (age > kBreak)
    {
        const float own = age - kBreak;
        const auto chest = ground + kUp * 1.0f;
        stage.Emit(Glyph(Symbol::Chevron, ground + kUp * (2.1f + 0.9f * EaseOut(own / 0.8f)), own, 1.0f, 0.35f, 0.62f, blast.seed, palette, 2.6f));
        stage.Emit(Flash(chest, own, 0.24f, 0.8f, 2.4f, blast.seed, palette, 3.6f));
        stage.Emit(GroundRing(ground, own, 0.5f, 0.5f, 3.4f, blast.seed, palette, 2.2f));
        stage.Emit(GroundRing(ground, own, 0.7f, 0.3f, 2.4f, blast.seed + 1, palette, 1.1f));
        stage.Emit(Halo(chest, kUp, own, 0.4f, 0.4f, 2.4f, blast.seed, palette, 1.6f));
        stage.Emit(Sparks(chest, kUp, own, 0.9f, 90.0f, blast.seed, palette, 5.0f, {9.0f, 1.9f, 3.2f, 6.0f}, ground.y));
        auto stars = Sparks(chest, kUp, own, 1.1f, 14.0f, blast.seed + 1, palette, 2.4f, {5.0f, 1.5f, 3.0f, 0.6f}, ground.y);
        stars.material = Material::Star;
        stars.size_start = 0.12f;
        stars.size_end = 0.26f;
        stars.stretch_seconds = 0.0f;
        stage.Emit(stars);
        stage.Emit(Dust(ground, own, 0.6f, 5.0f, 18.0f, blast.seed, 0.2f));
        stage.Kick(kUp * -1.0f, 0.06f, own);
    }
    stage.Light(blast.id ^ 0x4c45564cull, ground + kUp * 1.5f, 7.5f, palette.body, 46.0f * held);
}

// The new skill gathers as light, locks into a circle around the archer and flares.
void Unlock(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 1.5f, kLock = 0.4f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, chest = ground + kUp * 1.1f;
    const float held = Swell(age, kSeconds);
    stage.Emit(Rune(ground, age, kSeconds, 1.6f, 1.6f, 7.0f, 0.12f, blast.seed, palette, 1.6f, std::min(age / kLock, 1.0f)));
    if (age < kLock)
    {
        stage.Emit(Drawn(chest, age + 0.35f, 0.35f, 110.0f, blast.seed, 2.8f, 0.6f, 0.2f, palette, 4.5f * age / kLock));
        stage.Emit(Glow(chest, 0.5f + 1.1f * age / kLock, blast.seed, palette, 2.2f * age / kLock));
        stage.Emit(Bolts(chest, age, 0.9f, 3, blast.seed, palette, 2.4f * age / kLock));
    }
    else
    {
        const float own = age - kLock;
        stage.Emit(Flash(chest, own, 0.28f, 1.0f, 2.8f, blast.seed, palette, 4.0f));
        for (int i = 0; i < 3; ++i)
        {
            const auto axis = Direction(kUp + Around(kFullTurn * static_cast<float>(i) / 3.0f + own * 2.2f) * 0.9f);
            stage.Emit(Halo(chest, axis, own, 0.8f, 0.5f, 1.55f, blast.seed + static_cast<std::uint32_t>(i), palette, 1.9f));
        }
        stage.Emit(GroundRing(ground, own, 0.45f, 0.4f, 2.8f, blast.seed, palette, 2.0f));
        stage.Emit(Sparks(chest, kUp, own, 0.8f, 80.0f, blast.seed, palette, 4.8f, {8.0f, 3.1f, 3.6f, 1.0f}, ground.y));
        stage.Emit(Column(ground, age, 0.6f * Fade(own, 0.8f), 4.0f, blast.seed, palette, 1.0f * Fade(own, 0.8f)));
    }
    stage.Light(blast.id ^ 0x554e4c4bull, chest, 6.5f, palette.body, 40.0f * held);
}

void Grant(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.85f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position;
    stage.Emit(GroundRing(ground, age, 0.4f, 0.9f, 0.35f, blast.seed, palette, 1.7f));
    stage.Emit(Coil(ground, 2.0f, 0.55f, 1.0f, 0.0f, age, 0.28f, 0.35f, 0.07f, blast.seed, palette, 2.6f));
    stage.Emit(Glyph(Symbol::Chevron, ground + kUp * (1.7f + 0.7f * EaseOut(age / 0.6f)), age, 0.75f, 0.2f, 0.34f, blast.seed, palette, 2.4f));
    stage.Emit(Flash(ground + kUp * 1.0f, age, 0.18f, 0.4f, 1.0f, blast.seed, palette, 2.0f));
    stage.Emit(Sparks(ground + kUp * 0.6f, kUp, age, 0.7f, 30.0f, blast.seed, palette, 3.6f, {4.5f, 0.7f, 2.4f, 1.5f}, ground.y));
    stage.Light(blast.id ^ 0x4752414eull, ground + kUp, 3.5f, palette.body, 16.0f * Swell(age, kSeconds));
}

// Warm green breath: crosses drift up through a loose coil, the ground glows underfoot.
void Mend(VfxStage &stage, const Blast &blast, float age)
{
    const float size = blast.radius, seconds = 0.9f + 0.25f * size;
    if (age > seconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position;
    const float held = Swell(age, seconds);
    stage.Emit(OnGround(Material::GroundInflow, ground, age * 1.4f, 1.0e6f, 1.35f * size, 1.35f * size, blast.seed, palette, 1.0f * held, 0.15f * held));
    stage.Emit(GroundRing(ground, age, 0.5f, 0.3f, 1.5f * size, blast.seed, palette, 1.5f));
    for (int i = 0; i < 2; ++i)
        stage.Emit(Coil(ground, 2.1f, 0.62f * size, 0.9f, kPi * static_cast<float>(i), age, 0.45f, 0.5f, 0.08f,
            blast.seed + static_cast<std::uint32_t>(i), palette, 2.2f));
    stage.Emit(RisingGlyphs(Symbol::Cross, ground + kUp * 0.3f, age + 0.35f, 0.95f, 5.0f + 4.0f * size, blast.seed, 0.8f * size, 2.4f, 0.17f, palette, 2.4f * held));
    auto motes = Rising(Material::Spark, ground, age + 0.2f, 0.9f, 34.0f * size, blast.seed + 1, 0.9f * size, 1.9f, 0.8f);
    Colour(motes, palette.core, palette.body, 3.4f * held, 0.25f * held);
    motes.turbulence = 0.08f;
    stage.Emit(motes);
    stage.Emit(Glow(ground + kUp * 0.9f, 1.5f * size, blast.seed, palette, 0.8f * held));
    stage.Light(blast.id ^ 0x4d454e44ull, ground + kUp, 3.5f + size, palette.body, 17.0f * held);
}

// Death is refused: a pillar strikes down, wings open and the shock clears the ground around.
void Revive(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 2.2f, kStrike = 0.16f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto &gold = Tint(Tone::Gold);
    const auto ground = blast.position, chest = ground + kUp * 1.15f;
    const float held = Swell(age, kSeconds, kStrike);
    stage.Emit(Column(ground, age, 1.5f * EaseOut(age / kStrike) * std::sqrt(Fade(age, kSeconds)) + 0.03f, 8.0f, blast.seed, gold, 1.5f * held));
    stage.Emit(Rune(ground, age, kSeconds, 2.6f, 2.8f, 6.0f, 0.05f, blast.seed, palette, 1.5f, std::min(age / 0.35f, 1.0f)));
    if (age > kStrike)
    {
        const float own = age - kStrike;
        stage.Emit(Glyph(Symbol::Wings, chest + kUp * (0.25f + 0.25f * EaseOut(own / 1.4f)), own, 1.9f, 2.0f, 2.5f, blast.seed, gold, 2.2f, 0.35f));
        stage.Emit(Flash(chest, own, 0.35f, 1.4f, 4.0f, blast.seed, gold, 4.2f));
        stage.Emit(GroundRing(ground, own, 0.6f, 0.8f, 5.6f, blast.seed, palette, 2.6f));
        stage.Emit(GroundRing(ground, own, 0.8f, 0.4f, 3.8f, blast.seed + 1, gold, 1.5f));
        stage.Emit(Sparks(chest, kUp, own, 1.1f, 130.0f, blast.seed, gold, 5.2f, {13.0f, 1.9f, 3.4f, 6.0f}, ground.y));
        stage.Emit(Dust(ground, own, 1.0f, 8.5f, 34.0f, blast.seed, 0.32f));
        // Feathers of light settle long after the strike.
        auto feathers = Rising(Material::Star, chest + kUp * 2.4f, own + 0.2f, 1.5f, 34.0f, blast.seed, 2.0f, -1.5f, 0.5f);
        Colour(feathers, gold.core, palette.body, 1.9f * held, 0.2f * held);
        feathers.size_start = 0.09f;
        feathers.size_end = 0.17f;
        feathers.turbulence = 0.12f;
        stage.Emit(feathers);
        stage.Kick(kUp * -1.0f, 0.16f, own);
    }
    stage.Light(blast.id ^ 0x52455649ull, chest, 10.0f, gold.body, 80.0f * held);
}

void Haste(VfxStage &stage, const Blast &blast, float age)
{
    const float size = blast.radius, seconds = 0.95f;
    if (age > seconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, chest = ground + kUp * 1.0f;
    const float held = Swell(age, seconds);
    stage.Emit(Glyph(Symbol::Clock, ground + kUp * 2.35f, age, seconds, 0.42f * size, 0.55f * size, blast.seed, palette, 2.3f));
    for (int i = 0; i < 3; ++i)
        if (const float own = age - 0.1f * static_cast<float>(i); own > 0.0f)
            stage.Emit(Halo(ground + kUp * (0.25f + 0.65f * static_cast<float>(i)), kUp, own, 0.38f, 1.3f * size, 0.45f * size,
                blast.seed + static_cast<std::uint32_t>(i), palette, 1.7f));
    stage.Emit(Drawn(chest, age + 0.3f, 0.32f, 60.0f * size, blast.seed, 1.7f * size, 0.9f, 0.4f, palette, 3.8f * held));
    stage.Emit(Flash(chest, age, 0.2f, 0.5f * size, 1.2f * size, blast.seed, palette, 1.8f));
    stage.Light(blast.id ^ 0x48415354ull, chest, 3.8f, palette.body, 16.0f * held);
}

void Guard(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.95f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, chest = ground + kUp * 1.0f;
    const float held = Swell(age, kSeconds, 0.04f);
    stage.Emit(Glyph(Symbol::Shield, chest + kUp * 0.15f, age, 0.7f, 1.25f, 0.95f, blast.seed, palette, 1.7f, 0.2f));
    for (int i = 0; i < 2; ++i)
        stage.Emit(Halo(chest, Direction(kUp + Around(age * 3.0f + kPi * static_cast<float>(i)) * 0.6f), age, 0.7f, 1.5f, 1.2f,
            blast.seed + static_cast<std::uint32_t>(i), palette, 1.5f));
    stage.Emit(GroundRing(ground, age, 0.45f, 0.5f, 2.0f, blast.seed, palette, 1.8f));
    stage.Emit(Chips(chest, kUp, age, 0.7f, 26.0f, blast.seed, palette.core * 0.5f, {0.36f, 0.6f, 0.85f}, 0.085f, {5.5f, 2.2f, 3.0f, 9.0f}, ground.y));
    stage.Emit(Sparks(chest, kUp, age, 0.5f, 40.0f, blast.seed, palette, 4.0f, {6.5f, 3.1f, 4.0f, 2.0f}, ground.y));
    stage.Emit(Flash(chest, age, 0.16f, 0.9f, 1.8f, blast.seed, palette, 2.8f));
    stage.Light(blast.id ^ 0x47554152ull, chest, 4.5f, palette.body, 24.0f * held);
}

// Small thanks for a feat: a bright pop with a few falling coins of light.
void Reward(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.9f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius;
    const auto ground = blast.position, centre = ground + kUp * 1.9f;
    stage.Emit(Flash(centre, age, 0.26f, 0.5f * size, 1.35f * size, blast.seed, palette, 2.8f));
    auto ring = Emitter(Motion::Billboard, Material::Ring, centre, kUp, age, 0.32f, 1, blast.seed);
    Colour(ring, palette.core, palette.body, 1.7f, 0.1f);
    ring.size_start = 0.2f * size;
    ring.size_end = 1.1f * size;
    stage.Emit(ring);
    auto coins = Sparks(centre, kUp, age, 0.9f, 18.0f * size, blast.seed, palette, 2.6f, {4.6f, 1.1f, 1.6f, 9.0f}, ground.y);
    coins.material = Material::Star;
    coins.size_start = 0.13f;
    coins.size_end = 0.09f;
    coins.stretch_seconds = 0.0f;
    stage.Emit(coins);
    stage.Emit(Sparks(centre, kUp, age, 0.55f, 34.0f * size, blast.seed + 1, palette, 4.2f, {6.0f, 2.4f, 3.6f, 5.0f}, ground.y));
    stage.Light(blast.id ^ 0x52574152ull, centre, 3.5f, palette.body, 16.0f * std::exp(-age * 7.0f));
}

// A pickup is thrown clear, lands, and lights up in its own colour.
void Land(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kFlight = 0.42f, kSeconds = 1.0f;
    const float own = age - kFlight;
    if (own < 0.0f || own > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius;
    const auto ground = blast.position, centre = ground + kUp * 0.35f;
    stage.Emit(GroundRing(ground, own, 0.42f, 0.2f, 1.9f * size, blast.seed, palette, 2.0f));
    stage.Emit(Flash(centre, own, 0.2f, 0.6f * size, 1.5f * size, blast.seed, palette, 2.8f));
    stage.Emit(Column(ground, own, 0.5f * size * Fade(own, 0.7f) + 0.01f, 3.4f * size, blast.seed, palette, 1.3f * Fade(own, 0.7f)));
    stage.Emit(Sparks(centre, kUp, own, 0.75f, 40.0f * size, blast.seed, palette, 4.4f, {5.5f * size, 1.1f, 3.0f, 8.0f}, ground.y));
    stage.Emit(Dust(ground, own, 0.25f, 2.6f, 12.0f * size, blast.seed, 0.24f));
    stage.Light(blast.id ^ 0x4c414e44ull, centre, 2.8f + size, palette.body, 20.0f * size * std::exp(-own * 7.0f));
}

// The lid gives way: light shoots out, treasure sprays, and the circle of the relic burns on the ground.
void OpenChest(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 2.0f, kStrain = 0.22f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto &gold = Tint(Tone::Gold);
    const auto ground = blast.position, lid = ground + kUp * 0.65f;
    const float held = Swell(age, kSeconds, kStrain);
    stage.Emit(Rune(ground, age, kSeconds, 2.0f, 2.2f, 6.0f, 0.08f, blast.seed, palette, 1.7f, std::min(age / 0.35f, 1.0f)));
    if (age < kStrain)
    {
        stage.Emit(Drawn(lid, age + 0.25f, 0.25f, 70.0f, blast.seed, 2.0f, 0.5f, 0.3f, palette, 4.0f));
        stage.Emit(Glow(lid, 0.6f + 3.5f * age, blast.seed, gold, 2.6f * age / kStrain));
    }
    else
    {
        const float own = age - kStrain, left = Fade(own, 1.6f);
        stage.Emit(Column(ground, own, (0.35f + 0.8f * EaseOut(own / 0.2f)) * std::sqrt(left) + 0.01f, 7.0f, blast.seed, palette, 1.8f * left));
        stage.Emit(Column(ground, own + 3.0f, 0.4f * EaseOut(own / 0.12f) * left + 0.01f, 5.4f, blast.seed + 1, gold, 1.8f * left));
        for (int i = 0; i < 6; ++i)
        {
            // Rays fan out of the opening.
            const float angle = kFullTurn * static_cast<float>(i) / 6.0f + 0.35f * own;
            const auto ray = Direction(kUp * 1.35f + Around(angle));
            stage.Emit(Streak(lid + ray * 1.5f, ray, own, 0.75f, 0.16f, 1.5f, blast.seed + static_cast<std::uint32_t>(i), gold, 1.5f, 0.1f));
        }
        stage.Emit(Flash(lid, own, 0.34f, 1.2f, 3.4f, blast.seed, gold, 4.4f));
        stage.Emit(GroundRing(ground, own, 0.55f, 0.5f, 4.0f, blast.seed, palette, 2.3f));
        stage.Emit(Sparks(lid, kUp, own, 1.25f, 120.0f, blast.seed, gold, 5.4f, {10.5f, 0.75f, 1.8f, 11.0f}, ground.y));
        auto gems = Chips(lid, kUp, own, 1.3f, 26.0f, blast.seed, palette.body, {0.6f, 0.22f, 0.32f}, 0.085f, {8.0f, 0.7f, 1.3f, 12.0f}, ground.y);
        stage.Emit(gems);
        auto stars = Rising(Material::Star, ground, own, 1.2f, 20.0f, blast.seed, 1.4f, 2.6f, 0.9f);
        Colour(stars, palette.core, palette.body, 2.2f * left, 0.2f * left);
        stars.size_start = 0.1f;
        stars.size_end = 0.24f;
        stage.Emit(stars);
        stage.Emit(Dust(ground, own, 0.6f, 5.5f, 22.0f, blast.seed, 0.26f));
        stage.Kick(kUp * -1.0f, 0.1f, own);
    }
    stage.Light(blast.id ^ 0x4f50454eull, lid + kUp * 0.6f, 8.0f, gold.body, 58.0f * held);
}

void Collect(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 1.3f, kTake = 0.35f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, chest = ground + kUp * 1.1f;
    if (age < kTake)
    {
        const float x = age / kTake;
        stage.Emit(Drawn(chest, age + 0.35f, 0.35f, 120.0f, blast.seed, 2.4f, 0.7f, 0.3f, palette, 4.6f * x));
        auto orb = Emitter(Motion::Billboard, Material::Orb, chest, kUp, age, 1.0e6f, 1, blast.seed);
        Colour(orb, palette.core, palette.body, 2.2f * x, 0.4f * x);
        orb.size_start = orb.size_end = 0.95f - 0.5f * x;
        stage.Emit(orb);
        stage.Emit(GroundRing(ground, age, kTake, 2.2f, 0.4f, blast.seed, palette, 1.8f));
    }
    else
    {
        const float own = age - kTake;
        stage.Emit(Flash(chest, own, 0.26f, 0.8f, 2.3f, blast.seed, palette, 3.6f));
        for (int i = 0; i < 2; ++i)
        {
            stage.Emit(Halo(chest, Direction(kUp + Around(1.6f * static_cast<float>(i) + own) * 0.7f), own, 0.55f, 0.3f, 1.7f,
                blast.seed + static_cast<std::uint32_t>(i), palette, 1.8f));
            stage.Emit(Coil(ground, 2.4f, 0.65f, 1.2f, kPi * static_cast<float>(i), own, 0.3f, 0.45f, 0.09f,
                blast.seed + static_cast<std::uint32_t>(i), palette, 2.6f));
        }
        stage.Emit(GroundRing(ground, own, 0.45f, 0.4f, 2.6f, blast.seed + 1, palette, 1.9f));
        stage.Emit(Sparks(chest, kUp, own, 0.8f, 70.0f, blast.seed, palette, 4.6f, {7.0f, 2.4f, 3.4f, 2.0f}, ground.y));
    }
    stage.Light(blast.id ^ 0x434f4c4cull, chest, 5.5f, palette.body, 30.0f * Swell(age, kSeconds, kTake));
}

// Field lines close on the archer from every side, wave after wave.
void Attract(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 1.25f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float reach = std::clamp(blast.radius, 3.0f, 9.0f), held = Swell(age, kSeconds);
    const auto ground = blast.position, chest = ground + kUp * 0.9f;
    for (int i = 0; i < 4; ++i)
        if (const float own = age - 0.17f * static_cast<float>(i); own > 0.0f)
            stage.Emit(GroundRing(ground, own, 0.55f, reach, 0.5f, blast.seed + static_cast<std::uint32_t>(i), palette, 1.9f));
    constexpr int kLines = 10;
    for (int i = 0; i < kLines; ++i)
    {
        const auto from = Around(kFullTurn * (static_cast<float>(i) + 0.13f * static_cast<float>(blast.seed % 7u)) / static_cast<float>(kLines));
        const float x = std::fmod(age * 1.9f + 0.37f * static_cast<float>(i), 1.0f), distance = reach * (1.0f - x * x);
        const auto spot = ground + from * distance + kUp * (0.3f + 1.4f * x * (1.0f - x) * 2.0f);
        stage.Emit(Streak(spot, from * -1.0f, 0.0f, 1.0f, 0.08f, 0.55f + 0.5f * x, blast.seed + static_cast<std::uint32_t>(i), palette,
            2.6f * held * std::min(x * 5.0f, 1.0f), 0.2f));
    }
    auto pulled = Drawn(chest, age + 0.6f, 0.6f, 150.0f, blast.seed, reach, 0.25f, 0.8f, palette, 4.0f * held);
    pulled.stretch_seconds = 0.07f;
    stage.Emit(pulled);
    stage.Emit(Bolts(chest, age, 1.0f, 5, blast.seed, palette, 3.0f * held));
    stage.Emit(Glow(chest, 1.8f, blast.seed, palette, 1.3f * held));
    stage.Emit(Flash(chest, age, 0.22f, 0.7f, 2.0f, blast.seed, palette, 3.0f));
    stage.Light(blast.id ^ 0x41545452ull, chest, 7.0f, palette.body, 34.0f * held);
}

// Fireworks over a crown and a golden circle.
void Victory(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 2.45f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position;
    const float held = Swell(age, kSeconds, 0.2f);
    stage.Emit(Rune(ground, age, kSeconds, 3.4f, 3.7f, 8.0f, 0.04f, blast.seed, palette, 1.6f, std::min(age / 0.5f, 1.0f)));
    stage.Emit(Column(ground, age, 1.5f * EaseOut(age / 0.4f) * std::sqrt(Fade(age, kSeconds)) + 0.02f, 7.5f, blast.seed, palette, 1.2f * held));
    stage.Emit(GroundRing(ground, age, 0.8f, 0.6f, 6.5f, blast.seed, palette, 2.2f));
    stage.Emit(Glyph(Symbol::Crown, ground + kUp * (2.7f + 0.5f * EaseOut(age / 0.9f)), age, 2.3f, 0.6f, 0.95f, blast.seed, palette, 2.6f));
    auto motes = Rising(Material::Spark, ground, age, 1.2f, 130.0f, blast.seed, 3.0f, 4.2f, 0.5f);
    Colour(motes, palette.core, palette.body, 4.0f * held, 0.3f * held);
    stage.Emit(motes);
    static constexpr std::array kShells{Tone::Gold, Tone::Relic, Tone::Rain, Tone::Gold, Tone::Heal, Tone::Relic};
    for (std::size_t i = 0; i < kShells.size(); ++i)
    {
        const float own = age - 0.18f - 0.26f * static_cast<float>(i);
        if (own < 0.0f || own > 1.1f) continue;
        const auto &shell = Tint(kShells[i]);
        const auto at = ground + Around(2.4f * static_cast<float>(i) + 0.6f) * (1.6f + 0.35f * static_cast<float>(i % 3)) +
            kUp * (2.6f + 0.7f * static_cast<float>((i * 2) % 3));
        const auto seed = blast.seed + static_cast<std::uint32_t>(i) * 17u;
        stage.Emit(Flash(at, own, 0.22f, 0.7f, 1.9f, seed, shell, 3.8f));
        auto spray = Sparks(at, kUp, own, 1.05f, 80.0f, seed, shell, 5.0f, {7.5f, 3.14f, 3.0f, 3.2f}, ground.y);
        spray.size_start = 0.065f;
        spray.stretch_seconds = 0.06f;
        stage.Emit(spray);
        stage.Light(blast.id ^ (0x56494354ull + i), at, 6.0f, shell.body, 34.0f * std::exp(-own * 6.0f));
    }
    stage.Light(blast.id ^ 0x56494300ull, ground + kUp * 1.5f, 8.0f, palette.body, 34.0f * held);
}

// Everything the archer was drains into the ground; ash is what remains.
void Defeat(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 2.4f, kFall = 0.55f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, body = ground + kUp * 0.8f;
    const float held = Swell(age, kSeconds, 0.2f), radius = blast.radius;
    auto bed = OnGround(Material::GroundField, ground, age, 1.0e6f, radius, radius, blast.seed, palette, 0.8f, 0.8f);
    bed.motion[1] = -0.04f;
    bed.motion[2] = held;
    stage.Emit(bed);
    if (age < kFall)
    {
        const float x = age / kFall;
        stage.Emit(GroundRing(ground, age, kFall, radius * 1.4f, 0.3f, blast.seed, palette, 2.2f));
        stage.Emit(Drawn(body, age + 0.5f, 0.5f, 140.0f, blast.seed, radius * 1.1f, 0.4f, 0.6f, palette, 4.0f * x));
    }
    else
    {
        const float own = age - kFall;
        stage.Emit(Flash(body, own, 0.3f, 0.9f, 3.0f, blast.seed, palette, 3.0f));
        stage.Emit(GroundRing(ground, own, 0.7f, 0.4f, radius * 1.5f, blast.seed + 1, palette, 1.8f));
        stage.Emit(Glyph(Symbol::Skull, ground + kUp * (2.0f + 0.5f * EaseOut(own / 1.4f)), own, 1.7f, 0.75f, 1.0f, blast.seed, palette, 1.7f, 0.4f));
        stage.Emit(Sparks(body, kUp, own, 1.0f, 70.0f, blast.seed, palette, 3.6f, {6.5f, 1.6f, 2.6f, 7.0f}, ground.y));
    }
    auto smoke = Rising(Material::Smoke, ground, age + 0.3f, 1.7f, 22.0f, blast.seed, radius * 0.8f, 1.2f, 0.25f);
    Colour(smoke, palette.body * 0.25f, kSoot, 1.0f, 0.4f * held);
    smoke.size_start = 0.35f;
    smoke.size_end = 1.0f;
    stage.Emit(smoke);
    auto ash = Rising(Material::Spark, ground + kUp * 3.4f, age, 1.9f, 60.0f, blast.seed + 3, radius, -1.3f, 0.2f);
    Colour(ash, palette.core, palette.body, 2.2f * held, 0.3f * held);
    ash.stretch_seconds = 0.0f;
    ash.turbulence = 0.22f;
    stage.Emit(ash);
    stage.Light(blast.id ^ 0x44454645ull, body, 6.0f, palette.body, 26.0f * held);
}

// The ground is claimed, cracks, and the boss climbs out of a pillar of its own fire.
void Emerge(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 2.4f, kErupt = 0.35f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, heart = ground + kUp * 1.6f;
    const float radius = blast.radius, held = Swell(age, kSeconds, 0.15f);
    stage.Emit(Rune(ground, age, kSeconds, radius * 1.25f, radius * 1.35f, 5.0f, -0.05f, blast.seed, palette, 1.8f, std::min(age / kErupt, 1.0f)));
    stage.Emit(Bolts(heart, age, 1.7f, 5, blast.seed, palette, 3.4f * held));
    if (age < kErupt)
    {
        stage.Emit(Drawn(ground + kUp * 0.4f, age + 0.35f, 0.35f, 150.0f, blast.seed, radius * 1.4f, 0.4f, 0.85f, palette, 4.6f));
        stage.Emit(GroundRing(ground, age, kErupt, radius * 1.5f, 0.5f, blast.seed, palette, 2.2f));
    }
    else
    {
        const float own = age - kErupt, left = Fade(own, 1.6f);
        stage.Emit(Scorch(ground, own, radius * 1.3f, blast.seed, palette, 4.0f));
        stage.Emit(Column(ground, own, (0.5f + 1.3f * EaseOut(own / 0.18f)) * std::sqrt(left) + 0.02f, 9.0f, blast.seed, palette, 2.0f * left));
        stage.Emit(Flash(heart, own, 0.32f, 1.6f, 4.6f, blast.seed, palette, 4.4f));
        stage.Emit(Tongues(heart, own, 0.5f, 60.0f, blast.seed, 0.8f, radius * 4.8f, palette, 1.5f));
        for (int i = 0; i < 6; ++i)
        {
            // Jets burst from the cracks one after another.
            const float jet = own - 0.05f * static_cast<float>(i);
            if (jet < 0.0f || jet > 0.7f) continue;
            const auto at = ground + Around(kFullTurn * static_cast<float>((i * 5) % 6) / 6.0f + 0.4f) * (radius * 0.85f);
            stage.Emit(Column(at, jet, 0.4f * Fade(jet, 0.7f) + 0.01f, 3.2f, blast.seed + static_cast<std::uint32_t>(i) + 9u, palette, 2.2f * Fade(jet, 0.7f)));
            stage.Emit(Sparks(at, kUp, jet, 0.7f, 20.0f, blast.seed + static_cast<std::uint32_t>(i), palette, 4.6f, {9.0f, 0.4f, 2.4f, 12.0f}, ground.y));
        }
        stage.Emit(GroundRing(ground, own, 0.6f, 0.8f, radius * 2.1f, blast.seed + 1, palette, 2.6f));
        stage.Emit(Chips(ground + kUp * 0.3f, kUp, own, 1.4f, 50.0f, blast.seed, palette.body * 0.5f, {0.11f, 0.09f, 0.07f}, 0.14f, {11.0f, 0.95f, 0.9f, 16.0f}, ground.y));
        stage.Emit(Dust(ground, own, radius * 0.5f, radius * 3.2f, 44.0f, blast.seed, 0.45f));
        auto smoke = Rising(Material::Smoke, ground, own + 0.2f, 1.6f, 22.0f, blast.seed, radius * 0.8f, 1.8f);
        Colour(smoke, palette.body * 0.3f, kSoot, 1.0f, 0.42f * left);
        smoke.size_start = 0.5f;
        smoke.size_end = 1.4f;
        stage.Emit(smoke);
        stage.Kick(kUp * -1.0f, 0.24f, own);
    }
    stage.Light(blast.id ^ 0x454d4552ull, heart, 11.0f, palette.body, 95.0f * held);
}

// Rage given shape: a double shock, blades of light and fire that keeps climbing.
void Enrage(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 1.8f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, heart = ground + kUp * 2.6f;
    const float radius = blast.radius, held = Swell(age, kSeconds, 0.05f);
    stage.Emit(Scorch(ground, age, radius * 0.7f, blast.seed, palette, 3.6f));
    stage.Emit(GroundRing(ground, age, 0.6f, 0.8f, radius * 1.1f, blast.seed, palette, 2.8f));
    if (age > 0.18f) stage.Emit(GroundRing(ground, age - 0.18f, 0.7f, 0.6f, radius * 0.9f, blast.seed + 1, palette, 2.0f));
    stage.Emit(Halo(heart, kUp, age, 0.45f, 0.8f, radius * 0.75f, blast.seed, palette, 2.0f));
    stage.Emit(Column(ground, age, 2.8f * std::sqrt(Fade(age, 1.3f)) + 0.02f, 12.0f, blast.seed, palette, 1.8f * Fade(age, 1.3f)));
    stage.Emit(Flash(heart, age, 0.32f, 3.0f, 8.0f, blast.seed, palette, 4.6f));
    for (int i = 0; i < 8; ++i)
    {
        const auto out = Direction(Around(kFullTurn * static_cast<float>(i) / 8.0f + 0.2f) + kUp * 0.25f);
        stage.Emit(Streak(heart + out * (2.4f + 14.0f * age), out, age, 0.36f, 0.24f, 2.6f, blast.seed + static_cast<std::uint32_t>(i), palette, 3.4f));
    }
    stage.Emit(Tongues(heart, age, 0.5f, 60.0f, blast.seed, 1.0f, radius * 3.2f, palette, 1.5f));
    stage.Emit(Bolts(heart, age, 3.6f, 8, blast.seed, palette, 4.0f * held));
    stage.Emit(Sparks(heart, kUp, age, 1.1f, 150.0f, blast.seed, palette, 5.6f, {radius * 3.0f, 2.0f, 3.0f, 7.0f}, ground.y));
    stage.Emit(Dust(ground, age, 1.2f, radius * 2.0f, 40.0f, blast.seed, 0.4f));
    auto embers = Rising(Material::Spark, ground, age, 1.1f, 90.0f, blast.seed + 1, radius * 0.6f, 4.0f, 0.6f);
    Colour(embers, palette.core, palette.body, 4.0f * held, 0.3f * held);
    embers.turbulence = 0.2f;
    stage.Emit(embers);
    stage.Light(blast.id ^ 0x454e5241ull, heart, 12.0f, palette.body, 110.0f * held);
    stage.Kick(kUp * -1.0f, 0.22f, age);
}

// The body fails in a run of ruptures before it bursts and its power leaves for the sky.
void BossDeath(VfxStage &stage, const Blast &blast, float age)
{
    constexpr std::array kRuptures{0.0f, 0.22f, 0.4f, 0.54f};
    constexpr float kBurst = 0.72f;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, heart = ground + kUp * 2.6f;
    if (age < kBurst)
    {
        for (std::size_t i = 0; i < kRuptures.size(); ++i)
        {
            const float own = age - kRuptures[i];
            if (own < 0.0f) continue;
            const auto seed = blast.seed + static_cast<std::uint32_t>(i) * 11u;
            const auto at = heart + Around(2.3f * static_cast<float>(i)) * 1.9f + kUp * (1.1f * std::sin(3.1f * static_cast<float>(i)));
            stage.Emit(Flash(at, own, 0.2f, 1.2f, 3.4f, seed, palette, 3.8f));
            stage.Emit(Tongues(at, own, 0.45f, 20.0f, seed, 0.8f, 8.0f, palette, 1.6f));
            stage.Emit(Sparks(at, kUp, own, 0.6f, 44.0f, seed, palette, 5.0f, {10.0f, 2.2f, 3.6f, 8.0f}, ground.y));
            stage.Kick(kUp * -1.0f, 0.07f, own);
        }
        const float x = age / kBurst;
        stage.Emit(Drawn(heart, age + 0.4f, 0.4f, 160.0f, blast.seed, blast.radius, 0.5f, 0.3f, palette, 4.6f * x));
        stage.Emit(Bolts(heart, age, 3.2f, 7, blast.seed, palette, 4.0f * x));
        stage.Emit(Glow(heart, 2.4f + 3.0f * x, blast.seed, palette, 2.4f * x * x));
        stage.Emit(Rune(ground, age, 1.0e6f, blast.radius, blast.radius, 5.0f, -0.1f, blast.seed, palette, 1.6f * x, x));
        stage.Light(blast.id ^ 0x44594e47ull, heart, 9.0f, palette.body, 70.0f * x * x);
        return;
    }
    const float own = age - kBurst, left = Fade(own, 1.5f);
    Explosion(stage, blast, own);
    stage.Emit(Column(ground, own, (1.2f + 2.6f * EaseOut(own / 0.2f)) * std::sqrt(left) + 0.02f, 15.0f, blast.seed, palette, 2.2f * left));
    stage.Emit(Halo(heart, kUp, own, 0.6f, 0.8f, blast.radius * 1.5f, blast.seed, palette, 2.4f));
    auto souls = Rising(Material::Star, ground, own, 1.3f, 44.0f, blast.seed, 2.0f, 5.5f, 1.1f);
    Colour(souls, palette.core, palette.body, 2.6f * left, 0.25f * left);
    souls.size_start = 0.12f;
    souls.size_end = 0.26f;
    stage.Emit(souls);
}

// Claws: three parallel crescents torn across the target.
void Slash(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.6f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius, share = stage.FlashShare(blast);
    const auto body = blast.position + kUp * 0.35f;
    const auto side = Direction(Float3{blast.direction.z, 0.0f, -blast.direction.x});
    for (int i = 0; i < 3; ++i)
    {
        const float own = age - 0.02f * static_cast<float>(i);
        if (own < 0.0f) continue;
        const float lane = static_cast<float>(i) - 1.0f;
        auto cut = Emitter(Motion::AxisPlane, Material::Slash, body + side * (0.2f * size * lane) + kUp * (0.2f * size * lane),
            Direction(kUp * 0.8f + blast.direction * -0.8f + side * 0.3f), own, 0.3f, 1, blast.seed + static_cast<std::uint32_t>(i));
        Colour(cut, palette.core, palette.body, (i == 1 ? 3.4f : 2.4f) * share, 0.4f);
        cut.size_start = 0.95f * size;
        cut.size_end = 1.2f * size;
        stage.Emit(cut);
    }
    stage.Emit(Flash(body, age, 0.12f, 0.45f * size, 0.95f * size, blast.seed, palette, 2.2f * share));
    stage.Emit(Sparks(body, Direction(blast.direction + kUp * 0.5f), age, 0.42f, 34.0f * size, blast.seed, palette, 4.2f, {8.0f * size, 0.9f, 4.0f, 9.0f}, blast.position.y - 1.0f));
    stage.Emit(Chips(body, Direction(blast.direction + kUp), age, 0.5f, 12.0f, blast.seed, palette.body * 0.4f, {0.32f, 0.01f, 0.01f}, 0.05f,
        {5.0f * size, 0.9f, 1.8f, 14.0f}, blast.position.y - 1.0f));
    stage.Light(blast.id ^ 0x534c4153ull, body, 3.0f, palette.body, 12.0f * share * std::exp(-age * 13.0f));
}

// The threat gathers in the raised limb: a glint that sharpens until the blow.
void Windup(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.5f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius, x = age / kSeconds, swell = std::sin(x * kPi);
    const auto limb = blast.position + kUp * 1.0f + blast.direction * 0.25f;
    stage.Emit(Drawn(limb, age + 0.25f, 0.25f, 34.0f, blast.seed, 1.1f * size, 0.5f, 0.2f, palette, 3.6f * swell));
    stage.Emit(Flash(limb, 0.0f, 1.0f, (0.35f + 0.5f * x) * size, (0.35f + 0.5f * x) * size, blast.seed, palette, 2.4f * swell));
    stage.Emit(GroundRing(blast.position, age, kSeconds, 1.3f * size, 0.35f, blast.seed, palette, 1.3f));
    stage.Light(blast.id ^ 0x57494e44ull, limb, 2.4f, palette.body, 9.0f * swell);
}

void Muzzle(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.5f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius;
    const auto axis = blast.direction, mouth = blast.position + kUp * 0.7f + axis * 0.45f;
    stage.Emit(Flash(mouth, age, 0.13f, 0.5f * size, 1.2f * size, blast.seed, palette, 3.0f));
    for (int i = 0; i < 2; ++i)
    {
        auto ring = Halo(mouth + axis * (0.45f * static_cast<float>(i)), axis, age, 0.24f, 0.15f * size, (0.8f - 0.25f * static_cast<float>(i)) * size,
            blast.seed + static_cast<std::uint32_t>(i), palette, 1.7f);
        ring.motion[0] = 2.0f;
        stage.Emit(ring);
    }
    stage.Emit(Streak(mouth + axis * 0.6f, axis, age, 0.15f, 0.2f * size, 0.95f * size, blast.seed, palette, 2.6f));
    stage.Emit(Sparks(mouth, axis, age, 0.35f, 30.0f, blast.seed, palette, 4.2f, {10.0f * size, 0.45f, 5.0f, 5.0f}, blast.position.y));
    stage.Light(blast.id ^ 0x4d555a5aull, mouth, 2.8f, palette.body, 13.0f * std::exp(-age * 14.0f));
}

// Relics that answer the archer's deeds. Each keeps one readable shape.
void Radiate(VfxStage &stage, const Blast &blast, float age)
{
    if (age > kRelicSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius;
    const auto ground = blast.position, chest = ground + kUp * 1.0f;
    for (int i = 0; i < 12; ++i)
    {
        const auto out = Around(kFullTurn * static_cast<float>(i) / 12.0f);
        stage.Emit(Streak(chest + out * (0.6f + 12.0f * std::min(age, 0.3f)), out, age, 0.3f, 0.13f, 1.0f, blast.seed + static_cast<std::uint32_t>(i), palette, 3.2f));
    }
    stage.Emit(Rune(ground, age, 0.7f, size * 0.5f, size, 6.0f, 0.3f, blast.seed, palette, 1.9f));
    EmitInvocation(stage, blast, age);
}

void Resonate(VfxStage &stage, const Blast &blast, float age)
{
    if (age > kRelicSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius, held = Swell(age, kRelicSeconds, 0.05f);
    const auto ground = blast.position, chest = ground + kUp * 1.0f;
    for (int i = 0; i < 3; ++i)
        if (const float own = age - 0.13f * static_cast<float>(i); own > 0.0f)
        {
            stage.Emit(GroundRing(ground, own, 0.55f, 0.3f, size * (1.25f - 0.2f * static_cast<float>(i)), blast.seed + static_cast<std::uint32_t>(i), palette, 2.0f));
            stage.Emit(Halo(ground + kUp * (0.35f + 0.3f * static_cast<float>(i)), kUp, own, 0.5f, 0.2f, size * 0.8f, blast.seed + static_cast<std::uint32_t>(i), palette, 1.2f));
        }
    stage.Emit(Bolts(chest, age, 0.9f, 4, blast.seed, palette, 2.8f * held));
    EmitInvocation(stage, blast, age);
}

void Burden(VfxStage &stage, const Blast &blast, float age)
{
    if (age > kRelicSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius;
    const auto ground = blast.position;
    // Weight comes down on the target.
    for (int i = 0; i < 3; ++i)
        if (const float own = age - 0.09f * static_cast<float>(i); own > 0.0f)
            stage.Emit(Halo(ground + kUp * (2.8f * std::pow(1.0f - std::min(own / 0.3f, 1.0f), 2.0f) + 0.15f), kUp, own, 0.5f, size, size * 0.8f,
                blast.seed + static_cast<std::uint32_t>(i), palette, 2.0f));
    stage.Emit(Scorch(ground, age, size, blast.seed, palette, 2.4f));
    stage.Emit(Dust(ground, age, size * 0.6f, 4.0f, 16.0f, blast.seed, 0.3f));
    EmitInvocation(stage, blast, age);
}

void Spikes(VfxStage &stage, const Blast &blast, float age)
{
    if (age > kRelicSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius;
    const auto ground = blast.position;
    for (int i = 0; i < 9; ++i)
    {
        const auto out = Around(kFullTurn * static_cast<float>(i) / 9.0f + 0.3f);
        const float tall = (0.55f + 0.35f * static_cast<float>((i * 4) % 3)) * EaseOut(age / 0.12f) * size;
        const auto along = Direction(kUp + out * 0.55f);
        stage.Emit(Streak(ground + out * (0.45f * size) + along * (tall * 0.6f), along, age, 0.8f, 0.17f * size, tall, blast.seed + static_cast<std::uint32_t>(i), palette, 1.9f, 0.6f));
    }
    stage.Emit(Chips(ground + kUp * 0.4f, kUp, age, 0.7f, 26.0f, blast.seed, palette.core * 0.5f, {0.38f, 0.62f, 0.85f}, 0.08f, {5.0f, 1.2f, 2.0f, 10.0f}, ground.y));
    stage.Emit(GroundRing(ground, age, 0.45f, 0.3f, 1.5f * size, blast.seed, palette, 1.8f));
    EmitInvocation(stage, blast, age);
}

void Chain(VfxStage &stage, const Blast &blast, float age)
{
    if (age > kRelicSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius, held = Swell(age, kRelicSeconds, 0.05f);
    const auto chest = blast.position + kUp * 1.0f;
    stage.Emit(Bolts(chest, age, 1.15f * size, 6, blast.seed, palette, 4.2f * held));
    stage.Emit(Halo(chest, Direction(kUp + blast.direction * 0.6f), age, 0.4f, 0.2f, 1.25f * size, blast.seed, palette, 1.8f));
    EmitInvocation(stage, blast, age);
}

// An arrow is called out of thin air.
void Conjure(VfxStage &stage, const Blast &blast, float age)
{
    if (age > kRelicSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float size = blast.radius;
    const auto chest = blast.position + kUp * 1.0f;
    for (int i = 0; i < 2; ++i)
    {
        auto ring = Halo(chest + blast.direction * (0.35f + 0.4f * static_cast<float>(i)), blast.direction, age, 0.4f, (0.95f - 0.3f * static_cast<float>(i)) * size,
            (0.55f - 0.2f * static_cast<float>(i)) * size, blast.seed + static_cast<std::uint32_t>(i), palette, 1.9f);
        stage.Emit(ring);
    }
    stage.Emit(Streak(chest + blast.direction * (0.4f + 5.0f * age), blast.direction, age, 0.28f, 0.12f, 1.0f, blast.seed, palette, 3.0f));
    EmitInvocation(stage, blast, age);
}

// The horn of the next wave: a red front runs out over the field, embers in its wake.
void Herald(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 1.4f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float reach = blast.radius * 2.2f, held = Swell(age, kSeconds, 0.05f);
    const auto ground = blast.position;
    for (int i = 0; i < 3; ++i)
        if (const float own = age - 0.16f * static_cast<float>(i); own > 0.0f)
            stage.Emit(GroundRing(ground, own, 0.8f, 0.8f, reach * (1.0f - 0.12f * static_cast<float>(i)), blast.seed + static_cast<std::uint32_t>(i), palette, 2.2f - 0.5f * static_cast<float>(i)));
    auto rush = Emitter(Motion::GroundSpray, Material::Spark, ground, {0, 0, 1}, age, 0.9f, 170, blast.seed);
    Colour(rush, palette.core, palette.body, 4.4f, 0.3f);
    rush.radius = blast.radius * 0.5f;
    rush.size_start = 0.06f;
    rush.size_end = 0.02f;
    rush.stretch_seconds = 0.06f;
    rush.motion[0] = reach * 3.2f;
    rush.motion[1] = kPi;
    rush.motion[2] = 3.2f;
    rush.motion[3] = 2.2f;
    stage.Emit(rush);
    auto embers = Rising(Material::Spark, ground, age, 1.0f, 90.0f, blast.seed + 1, reach * 0.8f, 2.4f);
    Colour(embers, palette.core, palette.body, 3.4f * held, 0.3f * held);
    embers.turbulence = 0.18f;
    stage.Emit(embers);
    stage.Emit(Dust(ground, age, blast.radius * 0.5f, reach * 1.6f, 40.0f, blast.seed, 0.26f));
    stage.Light(blast.id ^ 0x48455241ull, ground + kUp * 1.5f, 8.0f, palette.body, 38.0f * held);
    stage.Kick(kUp * -1.0f, 0.08f, age);
}

// The volley leaves for the sky before it comes down elsewhere.
void Loose(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.8f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const auto ground = blast.position, bow = ground + kUp * kBowHeight;
    for (int i = 0; i < 7; ++i)
    {
        const float own = age - 0.025f * static_cast<float>(i);
        if (own < 0.0f) continue;
        const auto up = Direction(kUp + Around(2.4f * static_cast<float>(i)) * 0.16f + blast.direction * 0.25f);
        stage.Emit(Streak(bow + up * (0.8f + 20.0f * own), up, own, 0.34f, 0.12f, 1.2f, blast.seed + static_cast<std::uint32_t>(i), palette, 3.2f));
    }
    stage.Emit(Rune(ground, age, kSeconds, 0.9f, 1.25f, 6.0f, 0.25f, blast.seed, palette, 1.5f));
    stage.Emit(Flash(bow, age, 0.18f, 0.6f, 1.5f, blast.seed, palette, 3.0f));
    stage.Emit(Halo(bow + kUp * 0.3f, kUp, age, 0.3f, 0.25f, 1.2f, blast.seed, palette, 1.8f));
    stage.Emit(Sparks(bow, kUp, age, 0.5f, 50.0f, blast.seed, palette, 4.4f, {12.0f, 0.35f, 4.0f, 3.0f}, ground.y));
    stage.Emit(Dust(ground, age, 0.4f, 3.0f, 12.0f, blast.seed, 0.22f));
    stage.Light(blast.id ^ 0x4c4f4f53ull, bow, 4.5f, palette.body, 22.0f * std::exp(-age * 8.0f));
}

// What a pickup gives off while it waits. Experience can lie around by the dozen and stays small.
void Idle(VfxStage &stage, const Attachment &pickup)
{
    constexpr float kFlight = 0.42f;
    const float landed = pickup.seconds - kFlight;
    if (landed < 0.0f) return;
    const auto &palette = Tint(pickup.tone);
    const float size = pickup.radius, grown = std::min(landed * 3.0f, 1.0f);
    const float t = landed + static_cast<float>(pickup.seed % 211u) * 0.03f;
    const auto centre = pickup.ground + kUp * 0.5f;
    if (const float phase = std::fmod(t, pickup.tone == Tone::Experience ? 2.6f : 1.7f); phase < 0.45f)
        stage.Emit(Flash(centre + kUp * (0.25f * size), phase, 0.45f, 0.2f * size, 0.9f * size, pickup.seed, palette, 1.9f, 0.2f));
    if (pickup.tone == Tone::Experience) return;

    const float breath = 0.85f + 0.15f * std::sin(t * 3.0f);
    stage.Emit(Glow(centre, 1.7f * size, pickup.seed, palette, 0.6f * breath * grown));
    auto motes = Rising(Material::Spark, pickup.ground, t, 1.1f, 9.0f + 12.0f * size, pickup.seed, 1.0f * size, 1.1f, 1.2f);
    Colour(motes, palette.core, palette.body, 2.8f * grown, 0.2f);
    stage.Emit(motes);
    switch (pickup.tone)
    {
    case Tone::Heal:
        stage.Emit(OnGround(Material::GroundInflow, pickup.ground, t * 0.4f, 1.0e6f, 0.75f, 0.75f, pickup.seed, palette, 1.2f * breath * grown, 0.15f));
        stage.Emit(RisingGlyphs(Symbol::Cross, pickup.ground + kUp * 0.4f, t, 1.4f, 4.0f, pickup.seed, 0.4f, 1.0f, 0.1f, palette, 2.0f * grown));
        break;
    case Tone::Magnet:
    {
        // Field lines keep closing on it.
        for (int i = 0; i < 2; ++i)
        {
            const float phase = std::fmod(t * 0.7f + 0.5f * static_cast<float>(i), 1.0f);
            auto ring = GroundRing(pickup.ground, 0.0f, 1.0f, 1.25f * (1.0f - phase) + 0.2f, 1.25f * (1.0f - phase) + 0.2f, pickup.seed, palette, 1.3f * phase * grown);
            stage.Emit(ring);
        }
        auto arcs = Bolts(centre + kUp * 0.3f, t, 0.36f, 2, pickup.seed, palette, 2.2f * grown);
        arcs.radius = 0.05f;
        stage.Emit(arcs);
        break;
    }
    default:
        stage.Emit(Column(pickup.ground, t, 0.5f * grown, 5.0f, pickup.seed, palette, 0.75f * breath * grown, 0.05f));
        stage.Emit(Rune(pickup.ground, t, 1.0e6f, 1.15f, 1.15f, 6.0f, 0.03f, pickup.seed, palette, 0.9f * breath * grown, std::min(landed * 1.6f, 1.0f)));
        auto stars = Rising(Material::Star, pickup.ground, t, 1.6f, 7.0f, pickup.seed + 1, 0.8f, 0.9f, 0.7f);
        Colour(stars, palette.core, palette.body, 1.6f * grown, 0.2f);
        stars.size_start = 0.05f;
        stars.size_end = 0.14f;
        stage.Emit(stars);
        stage.Light(pickup.id ^ 0x49444c45ull, centre, 3.2f, palette.body, 6.0f * breath * grown);
        break;
    }
}
}
