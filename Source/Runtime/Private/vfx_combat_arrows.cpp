#include "vfx_cues.hpp"
#include <hs/game_domain/game_types.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace hs::runtime_detail::cue
{
using namespace authored;
namespace
{
struct ArrowStyle
{
    float width, length;                 // Head half width and half length in metres.
    float wake_seconds, wake_width;
    float vapor_width;                   // Zero: no outer veil.
    int strands;
    float helix;
    std::uint32_t shed;                  // Sparks dropped along the whole path.
    float glow, light;
    float release, hit;                  // Size of the muzzle flash and of the strike.
};
constexpr std::array<ArrowStyle, static_cast<std::size_t>(SkillKind::Count) + 1> kArrows{{
    {0.15f, 0.62f, 0.26f, 0.07f, 0.0f, 0, 0.0f, 34, 0.42f, 6.0f, 0.55f, 0.7f},
    {0.32f, 1.35f, 0.5f, 0.15f, 0.34f, 2, 0.24f, 110, 1.1f, 18.0f, 1.2f, 1.05f},
    {0.2f, 0.6f, 0.4f, 0.1f, 0.24f, 0, 0.0f, 44, 0.6f, 6.0f, 1.0f, 0.95f},
    {0.3f, 1.0f, 0.5f, 0.15f, 0.3f, 2, 0.2f, 90, 1.0f, 18.0f, 1.2f, 1.0f},
    {0.3f, 0.85f, 0.42f, 0.17f, 0.3f, 0, 0.0f, 120, 1.05f, 18.0f, 1.0f, 0.8f},
    {0.24f, 0.75f, 0.46f, 0.12f, 0.0f, 2, 0.16f, 70, 0.85f, 16.0f, 0.9f, 1.3f},
    {0.18f, 0.75f, 0.34f, 0.08f, 0.0f, 0, 0.0f, 40, 0.5f, 6.0f, 0.5f, 0.75f},
    {0.18f, 0.7f, 0.3f, 0.08f, 0.0f, 0, 0.0f, 36, 0.5f, 6.0f, 0.5f, 0.75f},
    {0.2f, 0.8f, 0.36f, 0.09f, 0.0f, 1, 0.12f, 48, 0.6f, 9.0f, 0.9f, 0.85f},
    {0.2f, 0.6f, 0.34f, 0.1f, 0.0f, 0, 0.0f, 40, 0.65f, 8.0f, 0.6f, 0.9f}, // Hostile.
}};
constexpr float kReleaseSeconds = 0.6f;
constexpr float kLongestWake = 1.6f; // Times the wake seconds of a style.
static_assert(std::ranges::all_of(kArrows, [](const ArrowStyle &style) { return style.wake_seconds * kLongestWake <= kArrowWakeSeconds; }));
constexpr const Palette &kGold = Tint(Tone::Gold);
constexpr const Palette &kRain = Tint(Tone::Rain);

const ArrowStyle &Style(Tone tone) noexcept { return kArrows[std::min(static_cast<std::size_t>(tone), kArrows.size() - 1)]; }
}

void BowDraw(VfxStage &stage, const Attachment &attachment)
{
    const auto &palette = Tint(Tone::Basic);
    const auto [grip, facing] = stage.BowAt(attachment.ground, attachment.direction);
    const float q = std::clamp(attachment.ratio, 0.0f, 1.0f), t = attachment.seconds;
    const auto tip = grip + facing * 0.12f;

    auto gather = Emitter(Motion::Gather, Material::Spark, tip, facing, t, 0.3f, 16, attachment.seed);
    Colour(gather, palette.core, palette.body, 1.2f + 2.4f * q, 0.25f);
    gather.radius = 0.6f;
    gather.size_start = 0.03f;
    gather.size_end = 0.012f;
    gather.stretch_seconds = 0.045f;
    gather.motion[0] = 0.25f;
    gather.motion[1] = 0.3f;
    stage.Emit(gather);

    auto glint = Emitter(Motion::Billboard, Material::Glow, tip, facing, 0.0f, 1.0f, 1, attachment.seed);
    Colour(glint, palette.core, palette.body, 1.6f * q * q, 0.0f);
    glint.size_start = glint.size_end = 0.16f + 0.16f * q;
    stage.Emit(glint);
}

void Empowered(VfxStage &stage, const Attachment &attachment)
{
    const auto [grip, facing] = stage.BowAt(attachment.ground, attachment.direction);
    const float t = attachment.seconds;
    const float fade = std::clamp(t * 6.0f, 0.0f, 1.0f) * std::clamp((1.0f - attachment.ratio) * 6.0f, 0.0f, 1.0f);
    for (int i = 0; i < 3; ++i)
    {
        // Three motes for the three arrows the next attack will fire.
        const float angle = t * 3.4f + 2.0943951f * static_cast<float>(i);
        const Float3 side = Direction(Float3{facing.z, 0.0f, -facing.x});
        const auto mote = grip + side * (0.34f * std::cos(angle)) + kUp * (0.34f * std::sin(angle));
        auto glint = Emitter(Motion::Billboard, Material::Star, mote, facing, 0.0f, 1.0f, 1, attachment.seed + static_cast<std::uint32_t>(i));
        Colour(glint, kGold.core, kGold.body, 1.6f * fade, 0.2f * fade);
        glint.size_start = glint.size_end = 0.17f;
        stage.Emit(glint);
    }
    auto swirl = Emitter(Motion::Gather, Material::Spark, grip, facing, t, 0.5f, 22, attachment.seed);
    Colour(swirl, kGold.core, kGold.body, 2.6f * fade, 0.25f * fade);
    swirl.radius = 0.55f;
    swirl.size_start = 0.03f;
    swirl.size_end = 0.014f;
    swirl.stretch_seconds = 0.06f;
    swirl.motion[0] = 0.8f;
    swirl.motion[1] = 0.8f;
    stage.Emit(swirl);
}

void Arrow(VfxStage &stage, const Flight &flight, double display_tick)
{
    const auto &style = Style(flight.tone);
    const auto &palette = Tint(flight.tone);
    const float age = Seconds(display_tick, flight.start_tick);
    if (age < 0) return;
    const float reach = Length(flight.head - flight.origin);
    const auto axis = Direction(flight.head - flight.origin, flight.direction);
    const float since_end = flight.end_tick ? Seconds(display_tick, *flight.end_tick) : 0.0f;
    const bool fire = flight.tone == Tone::Fire;

    const bool from_sky = axis.y < -0.7f;
    if (flight.leads && !from_sky && age < kReleaseSeconds)
    {
        const float size = style.release * (flight.from_bow ? 1.0f : 0.7f);
        const auto muzzle = flight.origin + axis * 0.2f;
        auto star = Emitter(Motion::Billboard, Material::Star, muzzle, axis, age, 0.11f, 1, flight.seed);
        Colour(star, palette.core, palette.body, 2.6f, 0.35f);
        star.size_start = 0.55f * size;
        star.size_end = 1.05f * size;
        stage.Emit(star);

        auto ring = Emitter(Motion::AxisPlane, Material::Ring, muzzle + axis * 0.25f, axis, age, 0.2f, 1, flight.seed);
        Colour(ring, palette.core, palette.body, 1.7f, 0.12f);
        ring.size_start = 0.12f;
        ring.size_end = 0.7f * size;
        ring.motion[0] = 2.2f;
        stage.Emit(ring);

        auto jet = Emitter(Motion::Burst, Material::Spark, muzzle, axis, age, 0.26f, static_cast<std::uint32_t>(12.0f + 24.0f * size), flight.seed);
        Colour(jet, palette.core, palette.body, 3.6f, 0.35f);
        jet.end.y = flight.origin.y - kBowHeight;
        jet.size_start = 0.045f;
        jet.size_end = 0.016f;
        jet.stretch_seconds = 0.04f;
        jet.motion[0] = 13.0f + 5.0f * size;
        jet.motion[1] = flight.tone == Tone::MultiShot ? 0.7f : 0.36f;
        jet.motion[2] = 7.0f;
        jet.motion[3] = 3.0f;
        stage.Emit(jet);
        stage.Light(flight.id ^ 0x4d555a5aull, muzzle, 4.0f + 2.0f * size, palette.body, 16.0f * size * std::exp(-age * 18.0f));
        if (flight.from_bow) stage.Kick(axis * -1.0f, 0.018f * size, age);
    }
    else if (flight.continues && age < 0.2f)
    {
        auto turn = Emitter(Motion::Billboard, Material::Star, flight.origin, axis, age, 0.14f, 1, flight.seed);
        Colour(turn, palette.core, palette.body, 1.3f * style.hit, 0.2f);
        turn.size_start = 0.3f * style.hit;
        turn.size_end = 0.6f * style.hit;
        stage.Emit(turn);
    }

    if (!flight.end_tick)
    {
        // The tail never reaches behind the point it left.
        const float half_length = std::min(style.length, (reach + 0.3f) / 1.62f);
        auto spear = Emitter(Motion::Billboard, Material::Spear, flight.head - axis * (half_length * 0.62f), axis, age, 1.0e6f, 1, flight.seed);
        spear.size_start = spear.size_end = style.width;
        spear.motion[0] = half_length / style.width;
        Colour(spear, palette.core, palette.body, 2.9f, 0.6f);
        stage.Emit(spear);
        auto glow = Emitter(Motion::Billboard, Material::Glow, flight.head, axis, 0.0f, 1.0f, 1, flight.seed);
        Colour(glow, palette.body, palette.edge, 0.9f, 0.0f);
        glow.size_start = glow.size_end = style.glow;
        stage.Emit(glow);
        if (flight.tone == Tone::MultiShot)
        {
            // Swept wings give the arrows of a volley a silhouette of their own.
            const auto side = Direction(Float3{axis.z, 0.0f, -axis.x});
            for (const float hand : {-1.0f, 1.0f})
                stage.Emit(Streak(flight.head - axis * 0.42f + side * (0.2f * hand), Direction(axis - side * (0.62f * hand)),
                    0.0f, 1.0f, 0.1f, 0.42f, flight.seed + 7, palette, 2.6f));
        }
    }
    stage.Light(flight.id, flight.head, 3.0f + style.glow * 2.0f, palette.body, style.light * std::exp(-since_end * 16.0f));

    if (reach / flight.speed + style.wake_seconds * kLongestWake < age) return;
    const auto ribbon = [&](Material material, float life, float start, float end, float helix, float phase, std::uint32_t salt) {
        auto e = Emitter(Motion::PathRibbon, material, flight.origin, axis, age, life,
            static_cast<std::uint32_t>(std::clamp(reach * 3.0f, 6.0f, 48.0f)), flight.seed + salt);
        e.end = flight.head;
        e.size_start = start;
        e.size_end = end;
        e.turbulence = helix;
        e.motion[0] = flight.speed;
        e.motion[1] = 1.7f;
        e.motion[2] = phase;
        e.motion[3] = flight.continues ? 0.05f : 0.8f;
        return e;
    };
    if (style.vapor_width > 0.0f)
    {
        auto veil = ribbon(Material::Vapor, style.wake_seconds * 1.5f, style.vapor_width * 0.5f, style.vapor_width * 1.3f, 0.0f, 0.0f, 11);
        Colour(veil, palette.body, palette.edge, 0.8f, 0.22f);
        stage.Emit(veil);
    }
    auto core = ribbon(Material::Plasma, style.wake_seconds, style.wake_width, style.wake_width * 0.55f, 0.0f, 0.0f, 12);
    Colour(core, Mix(palette.core, palette.body, 0.3f), palette.body, 1.9f, 0.4f);
    stage.Emit(core);
    for (int i = 0; i < style.strands; ++i)
    {
        auto strand = ribbon(Material::Plasma, style.wake_seconds * 1.2f, 0.055f, 0.035f, style.helix,
            6.2831853f * static_cast<float>(i) / static_cast<float>(style.strands), 20u + static_cast<std::uint32_t>(i));
        Colour(strand, palette.core, Mix(palette.body, palette.edge, 0.7f), 2.8f, 0.3f);
        stage.Emit(strand);
    }
    auto shed = Emitter(Motion::PathScatter, Material::Spark, flight.origin, axis, age, fire ? 0.65f : 0.4f, style.shed, flight.seed);
    shed.end = flight.head;
    Colour(shed, palette.core, palette.body, 3.0f, 0.3f);
    shed.radius = style.width * 0.5f;
    shed.size_start = 0.035f;
    shed.size_end = 0.013f;
    shed.stretch_seconds = 0.045f;
    shed.turbulence = fire ? 0.22f : 0.06f;
    shed.motion[0] = flight.speed;
    shed.motion[1] = 1.5f;
    shed.motion[2] = 5.0f;
    shed.motion[3] = 18.0f;
    stage.Emit(shed);
    if (fire)
    {
        auto smoke = Emitter(Motion::PathScatter, Material::Smoke, flight.origin, axis, age, 0.7f, 40, flight.seed + 5);
        smoke.end = flight.head;
        Colour(smoke, palette.body, {0.07f, 0.065f, 0.06f}, 1.0f, 0.3f);
        smoke.radius = 0.08f;
        smoke.size_start = 0.12f;
        smoke.size_end = 0.34f;
        smoke.motion[0] = flight.speed;
        smoke.motion[1] = 0.5f;
        smoke.motion[2] = 2.0f;
        smoke.motion[3] = 18.0f;
        stage.Emit(smoke);
    }
}

// The whole volley opens as one crescent before the arrows part.
void Fan(VfxStage &stage, const Blast &blast, float age)
{
    constexpr float kSeconds = 0.34f, kDefaultHalfAngle = 0.44f;
    if (age > kSeconds) return;
    const auto &palette = Tint(blast.tone);
    const float half_angle = blast.half_angle > 0.0f ? blast.half_angle : kDefaultHalfAngle;
    const auto ground = blast.position;
    for (int i = 0; i < 2; ++i)
    {
        const float own = age - 0.05f * static_cast<float>(i);
        if (own < 0.0f) continue;
        auto crescent = OnGround(Material::GroundRing, ground, own, kSeconds - 0.05f, 1.0f, i == 0 ? 6.5f : 4.2f,
            blast.seed + static_cast<std::uint32_t>(i), i == 0 ? palette : kGold, 3.4f, 0.12f);
        crescent.axis = blast.direction;
        crescent.motion[1] = half_angle;
        stage.Emit(crescent);
    }
    const auto [grip, facing] = stage.BowAt(ground, blast.direction);
    stage.Emit(Flash(grip, age, 0.16f, 0.7f, 1.9f, blast.seed, palette, 3.0f));
    stage.Light(blast.id ^ 0x46414e21ull, grip, 5.5f, palette.body, 30.0f * std::exp(-age * 14.0f));
}

void Hit(VfxStage &stage, const Blast &blast, float age)
{
    const auto &palette = Tint(blast.tone);
    const float size = Style(blast.tone).hit * blast.radius, share = stage.FlashShare(blast);
    const auto axis = blast.direction;
    // Pulled out of the body it struck, so the target does not swallow the flash.
    const auto contact = blast.position - axis * 0.5f + kUp * 0.2f;

    auto star = Emitter(Motion::Billboard, Material::Star, contact, axis, age, 0.12f, 1, blast.seed);
    Colour(star, palette.core, palette.body, 2.2f * share, 0.35f);
    star.size_start = 0.55f * size;
    star.size_end = 1.05f * size;
    stage.Emit(star);

    // A single cut whose slant changes from hit to hit keeps rapid attacks from stamping one image.
    const float slant = 0.6f + 0.9f * static_cast<float>(blast.seed % 7u) / 6.0f;
    const auto side = Direction(Float3{axis.z, 0.0f, -axis.x}) * ((blast.seed & 8u) ? 1.0f : -1.0f);
    auto cut = Emitter(Motion::Billboard, Material::Spear, contact + axis * 0.2f, Direction(side + kUp * slant + axis * 0.35f), age, 0.14f, 1, blast.seed);
    Colour(cut, palette.core, palette.body, 3.4f * std::sqrt(share), 0.4f);
    cut.size_start = 0.1f * size;
    cut.size_end = 0.035f * size;
    cut.motion[0] = 7.0f;
    stage.Emit(cut);

    auto ring = Emitter(Motion::AxisPlane, Material::Ring, contact, axis, age, 0.18f, 1, blast.seed);
    Colour(ring, palette.core, palette.body, 1.8f * share, 0.15f);
    ring.size_start = 0.12f;
    ring.size_end = 0.75f * size;
    stage.Emit(ring);

    // White flash first, then a hollow ring in the second colour of the skill.
    auto hollow = Emitter(Motion::Billboard, Material::Ring, contact, axis, age - 0.04f, 0.22f, 1, blast.seed + 1);
    Colour(hollow, palette.core, Mix(palette.body, palette.edge, 0.6f), 2.0f * share, 0.12f);
    hollow.size_start = 0.2f * size;
    hollow.size_end = 0.6f * size;
    if (age >= 0.04f) stage.Emit(hollow);

    auto through = Emitter(Motion::Burst, Material::Spark, contact, axis, age, 0.32f, static_cast<std::uint32_t>(26.0f * size), blast.seed);
    Colour(through, palette.core, palette.body, 4.4f, 0.4f);
    through.end.y = blast.position.y - 0.75f;
    through.size_start = 0.05f;
    through.size_end = 0.016f;
    through.stretch_seconds = 0.04f;
    through.motion[0] = 12.0f * size;
    through.motion[1] = 0.75f;
    through.motion[2] = 6.0f;
    through.motion[3] = 10.0f;
    stage.Emit(through);

    auto back = Emitter(Motion::Burst, Material::Spark, contact, Direction(axis * -1.0f + kUp * 0.5f), age, kHitSeconds, 9, blast.seed + 3);
    Colour(back, palette.body, palette.edge, 3.6f, 0.35f);
    back.end.y = blast.position.y - 0.75f;
    back.size_start = 0.04f;
    back.size_end = 0.016f;
    back.stretch_seconds = 0.035f;
    back.motion[0] = 5.0f;
    back.motion[1] = 1.1f;
    back.motion[2] = 3.0f;
    back.motion[3] = 14.0f;
    stage.Emit(back);
    stage.Light(blast.id ^ 0x48495453ull, contact, 4.5f, palette.body, 18.0f * size * share * std::exp(-age * 20.0f));
}

void Quicken(VfxStage &stage, const Blast &blast, float age)
{
    const auto ground = blast.position;
    auto rise = Emitter(Motion::Burst, Material::Spark, ground + kUp * 0.2f, kUp, age, 0.55f, 34, blast.seed);
    Colour(rise, kRain.core, kRain.body, 3.4f, 0.3f);
    rise.end.y = ground.y;
    rise.radius = 0.6f;
    rise.size_start = 0.04f;
    rise.size_end = 0.016f;
    rise.stretch_seconds = 0.07f;
    rise.motion[0] = 4.2f;
    rise.motion[1] = 0.55f;
    rise.motion[2] = 2.2f;
    stage.Emit(rise);
    auto ring = Emitter(Motion::Ground, Material::GroundRing, ground, blast.direction, age, 0.35f, 100, blast.seed);
    Colour(ring, kRain.core, kRain.body, 1.0f, 0.1f);
    ring.size_start = 1.1f;
    ring.size_end = 0.5f;
    ring.motion[0] = 1.0f;
    stage.Emit(ring);
}
}
