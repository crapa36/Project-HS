#pragma once
#include <hs/core/types.hpp>
#include <hs/render_data/render_snapshot_values.hpp>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <variant>

namespace hs
{
using VfxEffectHandle = std::uint32_t; // One-based row of the effect catalog; zero is none.
enum class VfxQuality : std::uint8_t { Low, Medium, High };
enum class VfxGapAngleFormula : std::uint8_t { EventSpacing, OwnerNormalized };
struct VfxUniformRingGaps
{
    float offset_degrees{};
    std::uint8_t count{};
    VfxGapAngleFormula formula{VfxGapAngleFormula::EventSpacing};

    [[nodiscard]] float AngleDegrees(std::uint32_t index) const noexcept
    {
        if (formula == VfxGapAngleFormula::OwnerNormalized)
        {
            const auto degrees = offset_degrees + 360.0f * static_cast<float>(index) / static_cast<float>(count);
            return std::fmod(std::fmod(degrees, 360.0f) + 360.0f, 360.0f);
        }
        return offset_degrees + (360.0f / static_cast<float>(count)) * static_cast<float>(index);
    }
};
using VfxTransform = std::array<float, 16>;
inline constexpr VfxTransform kVfxIdentityTransform{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

// What an effect is told about its moment, in metres and degrees.
struct VfxPointPayload { Float3 direction{}; float scale{1}; };
struct VfxContextPayload { std::uint64_t owner_id{}; Float3 direction{}; float ratio01{}, radius{}; };
struct VfxProjectilePayload { Float3 velocity{}; float radius{}; };
struct VfxCirclePayload { Float3 center{}; float radius{}; };
struct VfxConePayload { Float3 origin{}, direction{}; float range{}, half_angle_degrees{}; };
struct VfxLinePayload { Float3 start{}, end{}; float width{}; };
struct VfxRingGapsPayload { Float3 center{}; float inner_radius{}, outer_radius{}, gap_half_width_degrees{}; VfxUniformRingGaps gaps{}; };
struct VfxSafeSectorPayload { Float3 center{}, direction{}; float inner_radius{}, outer_radius{}, half_angle_degrees{}; };
struct VfxEntityPayload { float footprint_radius{}; std::uint64_t render_instance_id{}; };
struct VfxLinkPayload { Float3 source_position{}, target_position{}; };
// Names the alternatives of VfxPayload in their order; the catalog stores it.
enum class VfxPayloadKind : std::uint32_t { Point, Context, Projectile, Circle, Cone, Line, RingGaps, SafeSector, Entity, Link };
using VfxPayload = std::variant<VfxPointPayload, VfxContextPayload, VfxProjectilePayload, VfxCirclePayload, VfxConePayload,
    VfxLinePayload, VfxRingGapsPayload, VfxSafeSectorPayload, VfxEntityPayload, VfxLinkPayload>;
static_assert(std::variant_size_v<VfxPayload> == static_cast<std::size_t>(VfxPayloadKind::Link) + 1);

// The gameplay object that a warning follows and ends with; none when the id is zero.
struct VfxWarningOwner
{
    std::uint64_t id{};
    PersistentVfxKind kind{};
    Tick start_tick{}, end_tick{};
    std::uint32_t sector{}; // Of a safe gap marker.
};
struct VfxEventInput
{
    VfxEffectHandle effect_handle{};
    Tick event_tick{};
    VfxTransform world_transform{kVfxIdentityTransform};
    VfxPayload payload;
    std::uint32_t stable_seed{};
    Sequence sequence{};
    std::uint64_t status_episode_generation{};
    VfxWarningOwner owner{};
};
struct VfxPersistentInput
{
    std::uint64_t stable_id{};
    std::uint64_t status_episode_generation{};
    VfxEffectHandle effect_handle{};
    PersistentVfxKind source_visual_kind{};
    std::uint8_t source_skill{0xff};
    VfxTransform current_transform{kVfxIdentityTransform}, previous_transform{kVfxIdentityTransform};
    VfxPayload payload;
    double elapsed_ticks{};
    float elapsed_seconds{};
    float normalized_age{};          // Progress that the owner reports; zero while its end is unknown.
    float source_duration_seconds{}; // Of a bow draw, which its owner may hold past the end.
    std::uint32_t stable_seed{};
};
}
