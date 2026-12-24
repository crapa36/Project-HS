#pragma once
#include <hs/render_data/vfx_emitter_input.hpp>
#include <hs/render_data/vfx_frame_input.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

// Vocabulary shared by the code-authored combat effects.
namespace hs::runtime_detail::authored
{
using Motion = VfxEmitterMotion;
using Material = VfxEmitterMaterial;
using Symbol = VfxSymbol;
inline constexpr float kBowHeight = 1.12f;

struct Palette
{
    Float3 core, body, edge, lane;
};
// Who or what an effect belongs to. The first entries are the skills, in the order of SkillKind.
enum class Tone : std::uint8_t
{
    Basic, Piercing, MultiShot, Charged, Fire, Ricochet, Rain, Trap, Gale,
    Blood, Frost, Mark, Heal, Magnet, Relic, Experience, Gold, Enemy, Boss, Count
};
inline constexpr std::array<Palette, static_cast<std::size_t>(Tone::Count)> kPalettes{{
    {{1.35f, 1.2f, 0.9f}, {0.80f, 0.50f, 0.16f}, {0.42f, 0.24f, 0.10f}, {0.9f, 0.6f, 0.2f}},
    {{1.0f, 1.45f, 0.95f}, {0.03f, 0.85f, 0.30f}, {0.02f, 0.45f, 0.35f}, {0.05f, 0.9f, 0.4f}},
    {{1.6f, 1.25f, 0.6f}, {0.58f, 0.14f, 1.25f}, {0.26f, 0.04f, 0.95f}, {0.6f, 0.25f, 1.3f}},
    {{0.85f, 1.2f, 1.5f}, {0.035f, 0.30f, 1.25f}, {0.24f, 0.06f, 1.05f}, {0.05f, 0.62f, 1.35f}},
    {{1.6f, 1.05f, 0.45f}, {1.35f, 0.30f, 0.035f}, {0.75f, 0.07f, 0.02f}, {1.35f, 0.42f, 0.05f}},
    {{1.45f, 0.95f, 1.35f}, {1.05f, 0.10f, 0.68f}, {0.38f, 0.05f, 0.95f}, {1.0f, 0.15f, 0.75f}},
    {{0.95f, 1.35f, 1.45f}, {0.05f, 0.58f, 0.95f}, {0.05f, 0.20f, 0.80f}, {0.08f, 0.7f, 1.0f}},
    {{1.55f, 1.25f, 0.6f}, {1.2f, 0.52f, 0.05f}, {0.65f, 0.18f, 0.03f}, {1.15f, 0.6f, 0.1f}},
    {{1.15f, 1.45f, 1.1f}, {0.28f, 0.88f, 0.42f}, {0.06f, 0.42f, 0.38f}, {0.3f, 0.95f, 0.5f}},
    {{1.35f, 0.40f, 0.32f}, {0.90f, 0.02f, 0.03f}, {0.35f, 0.00f, 0.02f}, {1.0f, 0.05f, 0.05f}},
    {{1.15f, 1.4f, 1.6f}, {0.20f, 0.72f, 1.25f}, {0.10f, 0.28f, 0.85f}, {0.25f, 0.8f, 1.3f}},
    {{1.5f, 1.15f, 1.6f}, {0.72f, 0.14f, 1.30f}, {0.32f, 0.03f, 0.80f}, {0.75f, 0.2f, 1.3f}},
    {{1.1f, 1.55f, 0.95f}, {0.16f, 1.00f, 0.24f}, {0.05f, 0.48f, 0.28f}, {0.2f, 1.0f, 0.35f}},
    {{0.95f, 1.2f, 1.6f}, {0.10f, 0.34f, 1.40f}, {0.10f, 0.08f, 0.90f}, {0.12f, 0.45f, 1.4f}},
    {{1.65f, 1.15f, 0.95f}, {1.25f, 0.20f, 0.72f}, {0.55f, 0.08f, 0.95f}, {1.25f, 0.35f, 0.75f}},
    {{0.95f, 1.4f, 1.5f}, {0.08f, 0.72f, 1.05f}, {0.05f, 0.30f, 0.85f}, {0.1f, 0.8f, 1.1f}},
    {{1.55f, 1.3f, 0.65f}, {1.15f, 0.60f, 0.06f}, {0.70f, 0.20f, 0.03f}, {1.1f, 0.65f, 0.1f}},
    {{1.6f, 0.90f, 0.65f}, {1.40f, 0.12f, 0.05f}, {0.60f, 0.02f, 0.04f}, {1.4f, 0.13f, 0.06f}},
    {{1.65f, 0.7f, 0.3f}, {1.25f, 0.045f, 0.04f}, {0.45f, 0.01f, 0.14f}, {1.35f, 0.07f, 0.08f}},
}};
inline constexpr const Palette &Tint(Tone tone) noexcept { return kPalettes[static_cast<std::size_t>(tone)]; }
inline constexpr const Palette &kCharged = Tint(Tone::Charged);
inline constexpr Float3 kDust{0.15f, 0.125f, 0.10f};
inline constexpr Float3 kUp{0, 1, 0};
inline constexpr float kPi = std::numbers::pi_v<float>;
inline constexpr float kFullTurn = 2.0f * kPi;

inline Float3 operator+(Float3 a, Float3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Float3 operator-(Float3 a, Float3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Float3 operator*(Float3 a, float s) noexcept { return {a.x * s, a.y * s, a.z * s}; }
inline float Length(Float3 v) noexcept { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
inline Float3 Direction(Float3 v, Float3 fallback = {0, 0, 1}) noexcept
{
    const float length = Length(v);
    return length > 0.0001f ? v * (1.0f / length) : fallback;
}
inline Float3 Translation(const VfxTransform &transform) noexcept { return {transform[12], transform[13], transform[14]}; }
inline Float3 Forward(const VfxTransform &transform) noexcept
{
    return Direction({transform[8], transform[9], transform[10]});
}
inline Float3 Mix(Float3 a, Float3 b, float t) noexcept { return a + (b - a) * t; }
inline Float3 Around(float angle) noexcept { return {std::sin(angle), 0.0f, std::cos(angle)}; }
// Falls from one to zero over the given seconds.
inline float Fade(float age, float seconds) noexcept { return std::clamp(1.0f - age / seconds, 0.0f, 1.0f); }
inline float Seconds(double display_tick, double start) noexcept { return static_cast<float>((display_tick - start) / 60.0); }

inline VfxEmitterInput Emitter(Motion motion, Material material, Float3 origin, Float3 axis, float age, float lifetime,
    std::uint32_t count, std::uint32_t seed) noexcept
{
    VfxEmitterInput e;
    e.behavior = motion;
    e.material = material;
    e.origin = origin;
    e.axis = axis;
    e.age = age;
    e.lifetime = lifetime;
    e.count = count;
    e.seed = seed * 31u + static_cast<std::uint32_t>(material) * 7919u + static_cast<std::uint32_t>(motion) * 104729u;
    e.end = {origin.x, origin.y - kBowHeight, origin.z};
    return e;
}

inline void Colour(VfxEmitterInput &e, Float3 hot, Float3 cool, float intensity, float opacity) noexcept
{
    e.hot = hot;
    e.cool = cool;
    e.intensity = intensity;
    e.opacity = opacity;
}

inline VfxEmitterInput Flash(Float3 origin, float age, float lifetime, float start, float end, std::uint32_t seed,
    const Palette &palette, float intensity, float opacity = 0.35f) noexcept
{
    auto e = Emitter(Motion::Billboard, Material::Star, origin, kUp, age, lifetime, 1, seed);
    Colour(e, palette.core, palette.body, intensity, opacity);
    e.size_start = start;
    e.size_end = end;
    return e;
}

// A steady light without its own age.
inline VfxEmitterInput Glow(Float3 origin, float size, std::uint32_t seed, const Palette &palette, float intensity) noexcept
{
    auto e = Emitter(Motion::Billboard, Material::Glow, origin, kUp, 0.0f, 1.0f, 1, seed);
    Colour(e, palette.body, palette.edge, intensity, 0.0f);
    e.size_start = e.size_end = size;
    return e;
}

struct Throw
{
    float speed, cone, drag, gravity;
};
inline VfxEmitterInput Sparks(Float3 origin, Float3 axis, float age, float lifetime, float count, std::uint32_t seed,
    const Palette &palette, float intensity, Throw thrown, float floor) noexcept
{
    auto e = Emitter(Motion::Burst, Material::Spark, origin, axis, age, lifetime, static_cast<std::uint32_t>(count), seed);
    Colour(e, palette.core, palette.body, intensity, 0.35f);
    e.end.y = floor;
    e.size_start = 0.05f;
    e.size_end = 0.017f;
    e.stretch_seconds = 0.045f;
    e.motion[0] = thrown.speed;
    e.motion[1] = thrown.cone;
    e.motion[2] = thrown.drag;
    e.motion[3] = thrown.gravity;
    return e;
}

inline VfxEmitterInput Chips(Float3 origin, Float3 axis, float age, float lifetime, float count, std::uint32_t seed,
    Float3 glow, Float3 albedo, float size, Throw thrown, float floor) noexcept
{
    auto e = Sparks(origin, axis, age, lifetime, count, seed, Tint(Tone::Basic), 1.0f, thrown, floor);
    e.material = Material::Shard;
    Colour(e, glow, albedo, 2.2f, 1.0f);
    e.size_start = size;
    e.size_end = size * 0.6f;
    e.stretch_seconds = 0.0f;
    return e;
}

inline VfxEmitterInput OnGround(Material material, Float3 ground, float age, float lifetime, float start, float end,
    std::uint32_t seed, const Palette &palette, float intensity, float opacity) noexcept
{
    // Cells of about half a metre follow the relief.
    const auto cells = static_cast<std::uint32_t>(std::clamp(std::ceil(std::max(start, end) * 4.0f), 6.0f, 32.0f));
    auto e = Emitter(Motion::Ground, material, ground, {0, 0, 1}, age, lifetime, cells * cells, seed);
    Colour(e, palette.core, material == Material::GroundZone || material == Material::GroundLane ? palette.lane : palette.body,
        intensity, opacity);
    e.size_start = start;
    e.size_end = end;
    e.motion[0] = 1.0f;
    return e;
}

inline VfxEmitterInput Dust(Float3 ground, float age, float radius, float speed, float count, std::uint32_t seed, float opacity) noexcept
{
    auto e = Emitter(Motion::GroundSpray, Material::Smoke, ground, {0, 0, 1}, age, 1.0f, static_cast<std::uint32_t>(count), seed);
    Colour(e, {}, kDust, 1.0f, opacity);
    e.radius = radius;
    e.size_start = 0.22f;
    e.size_end = 0.45f + radius * 0.3f;
    e.motion[0] = speed;
    e.motion[1] = kPi;
    e.motion[2] = 4.2f;
    e.motion[3] = 0.6f;
    return e;
}

// Elements that keep climbing from a disc.
inline VfxEmitterInput Rising(Material material, Float3 ground, float age, float lifetime, float count, std::uint32_t seed,
    float radius, float speed, float swirl = 0.0f) noexcept
{
    auto e = Emitter(Motion::Rise, material, ground, kUp, age, lifetime, static_cast<std::uint32_t>(count), seed);
    e.radius = radius;
    e.size_start = 0.045f;
    e.size_end = 0.015f;
    e.stretch_seconds = material == Material::Spark ? 0.05f : 0.0f;
    e.motion[0] = speed;
    e.motion[1] = swirl;
    return e;
}

inline VfxEmitterInput Streak(Float3 centre, Float3 along, float age, float lifetime, float half_width, float half_length,
    std::uint32_t seed, const Palette &palette, float intensity, float opacity = 0.35f) noexcept
{
    auto e = Emitter(Motion::Billboard, Material::Spear, centre, along, age, lifetime, 1, seed);
    Colour(e, palette.core, palette.body, intensity, opacity);
    e.size_start = half_width;
    e.size_end = half_width * 0.4f;
    e.motion[0] = half_length / half_width;
    return e;
}

inline VfxEmitterInput Glyph(Symbol symbol, Float3 centre, float age, float lifetime, float start, float end, std::uint32_t seed,
    const Palette &palette, float intensity, float opacity = 0.3f) noexcept
{
    auto e = Flash(centre, age, lifetime, start, end, seed, palette, intensity, opacity);
    e.material = Material::Glyph;
    e.end.x = static_cast<float>(symbol);
    return e;
}

inline VfxEmitterInput RisingGlyphs(Symbol symbol, Float3 ground, float age, float lifetime, float count, std::uint32_t seed,
    float radius, float speed, float size, const Palette &palette, float intensity) noexcept
{
    auto e = Rising(Material::Glyph, ground, age, lifetime, count, seed, radius, speed);
    Colour(e, palette.core, palette.body, intensity, 0.3f);
    e.end.x = static_cast<float>(symbol);
    e.size_start = size * 0.7f;
    e.size_end = size;
    e.motion[2] = 1.6f;
    return e;
}

// A shaft of light that stands on the ground. The caller animates its width, so the foot stays where it is.
inline VfxEmitterInput Column(Float3 ground, float seconds, float half_width, float height, std::uint32_t seed,
    const Palette &palette, float intensity, float opacity = 0.12f) noexcept
{
    auto e = Emitter(Motion::Billboard, Material::Column, ground + kUp * (height * 0.5f), kUp, seconds, 1.0e6f, 1, seed);
    Colour(e, palette.core, palette.body, intensity, opacity);
    e.size_start = e.size_end = std::max(half_width, 0.01f);
    e.motion[0] = height * 0.5f / e.size_start;
    return e;
}

inline VfxEmitterInput Rune(Float3 ground, float age, float lifetime, float start, float end, float points, float spin,
    std::uint32_t seed, const Palette &palette, float intensity, float drawn = 0.0f) noexcept
{
    auto e = OnGround(Material::GroundRune, ground, age, lifetime, start, end, seed, palette, intensity, 0.1f);
    e.motion[1] = points;
    e.motion[2] = spin;
    e.motion[3] = drawn;
    return e;
}

// A strand that winds upward around an axis.
inline VfxEmitterInput Coil(Float3 foot, float height, float radius, float turns, float phase, float age, float climb_seconds,
    float lifetime, float width, std::uint32_t seed, const Palette &palette, float intensity) noexcept
{
    auto e = Emitter(Motion::PathRibbon, Material::Plasma, foot, kUp, age, lifetime, 40, seed);
    e.end = foot + kUp * (height * std::clamp(age / climb_seconds, 0.03f, 1.0f));
    Colour(e, palette.core, palette.body, intensity, 0.25f);
    e.size_start = width;
    e.size_end = width * 0.5f;
    e.turbulence = radius;
    e.motion[0] = height / climb_seconds;
    e.motion[1] = turns * 2.0f * std::numbers::pi_v<float> / height;
    e.motion[2] = phase;
    e.motion[3] = 0.25f;
    return e;
}

// Loose matter drawn in to one point; loops.
inline VfxEmitterInput Drawn(Float3 centre, float seconds, float lifetime, float count, std::uint32_t seed, float radius,
    float swirl, float flat, const Palette &palette, float intensity) noexcept
{
    auto e = Emitter(Motion::Gather, Material::Spark, centre, kUp, seconds, lifetime, static_cast<std::uint32_t>(count), seed);
    Colour(e, palette.core, palette.body, intensity, 0.3f);
    e.radius = radius;
    e.size_start = 0.05f;
    e.size_end = 0.02f;
    e.stretch_seconds = 0.05f;
    e.motion[0] = swirl;
    e.motion[1] = flat;
    return e;
}
}
