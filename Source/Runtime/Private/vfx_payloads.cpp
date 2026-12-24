#include "vfx_payloads.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace hs::runtime_detail
{
namespace
{
bool Apart(const Float3 &a, const Float3 &b) noexcept
{
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) > 0.0001f;
}
Float3 Facing(float yaw) noexcept { return {std::sin(yaw), 0.0f, std::cos(yaw)}; }
VfxRingGapsPayload Ring(const PersistentVfxVisual &owner) noexcept
{
    return {owner.position, owner.ring_inner_radius, owner.ring_outer_radius, owner.gap_half_angle_degrees,
        {owner.gap_offset_degrees, owner.gap_count, VfxGapAngleFormula::OwnerNormalized}};
}
}

VfxTransform Transform(const Float3 &position, float yaw) noexcept
{
    const float cosine = std::cos(yaw), sine = std::sin(yaw);
    return {cosine, 0, -sine, 0, 0, 1, 0, 0, sine, 0, cosine, 0, position.x, position.y, position.z, 1};
}

VfxSafeSectorPayload SafeSector(const VfxRingGapsPayload &ring, std::uint32_t gap) noexcept
{
    const float radians = ring.gaps.AngleDegrees(gap) * (std::numbers::pi_v<float> / 180.0f);
    return {ring.center, {std::cos(radians), 0.0f, std::sin(radians)}, ring.inner_radius, ring.outer_radius, ring.gap_half_width_degrees};
}

std::optional<VfxPayload> EventPayload(const PresentationEvent &event, VfxPayloadKind kind) noexcept
{
    using Geometry = PresentationGeometryKind;
    const auto &geometry = event.geometry;
    const auto parameters = DecodeVfxParameters(event.parameters);
    switch (kind)
    {
    case VfxPayloadKind::Point:
        if (parameters.scale > 0.0f) return VfxPointPayload{parameters.direction, parameters.scale};
        break;
    case VfxPayloadKind::Context:
        return VfxContextPayload{geometry.source_id, parameters.direction,
            event.vfx_ratio01 >= 0.0f ? event.vfx_ratio01 : std::clamp(parameters.scale, 0.0f, 1.0f)};
    case VfxPayloadKind::Projectile:
        if (geometry.kind == Geometry::Projectile && geometry.radius > 0.0f && Apart(geometry.velocity, {}))
            return VfxProjectilePayload{geometry.velocity, geometry.radius};
        break;
    case VfxPayloadKind::Circle:
        if (geometry.kind == Geometry::Circle && geometry.radius > 0.0f) return VfxCirclePayload{event.position, geometry.radius};
        break;
    case VfxPayloadKind::Cone:
        if (geometry.kind == Geometry::Cone && geometry.range > 0.0f && geometry.half_angle_degrees > 0.0f && Apart(parameters.direction, {}))
            return VfxConePayload{event.position, parameters.direction, geometry.range, geometry.half_angle_degrees};
        break;
    case VfxPayloadKind::Line:
        if (geometry.kind == Geometry::Line && geometry.width > 0.0f && Apart(event.position, geometry.end_position))
            return VfxLinePayload{event.position, geometry.end_position, geometry.width};
        break;
    case VfxPayloadKind::RingGaps:
        if (geometry.kind == Geometry::RingGaps && geometry.outer_radius > geometry.inner_radius)
            return VfxRingGapsPayload{event.position, geometry.inner_radius, geometry.outer_radius, geometry.gap_half_width_degrees,
                {geometry.gap_offset_degrees, geometry.gap_count, VfxGapAngleFormula::EventSpacing}};
        break;
    case VfxPayloadKind::Entity:
        if (geometry.kind == Geometry::EntityAttachment && geometry.radius > 0.0f)
            return VfxEntityPayload{geometry.radius, geometry.source_id};
        break;
    case VfxPayloadKind::Link:
        if (geometry.kind == Geometry::Line && Apart(event.position, geometry.end_position))
            return VfxLinkPayload{event.position, geometry.end_position};
        if ((parameters.flags & static_cast<std::uint32_t>(VfxEventFlag::HasTarget)) != 0)
            return VfxLinkPayload{event.position, parameters.target};
        break;
    case VfxPayloadKind::SafeSector: break; // Made from the gaps of a ring.
    }
    return std::nullopt;
}

std::optional<VfxPayload> OwnerPayload(const PersistentVfxVisual &owner, VfxPayloadKind kind, std::uint32_t sector) noexcept
{
    switch (kind)
    {
    case VfxPayloadKind::Context:
        return VfxContextPayload{owner.entity_render_id, {}, owner.entity_health_fraction};
    case VfxPayloadKind::Projectile:
        if (owner.radius > 0.0f) return VfxProjectilePayload{owner.velocity, owner.radius};
        break;
    case VfxPayloadKind::Circle:
        if (owner.radius > 0.0f) return VfxCirclePayload{owner.position, owner.radius};
        break;
    case VfxPayloadKind::Cone:
        if (owner.radius > 0.0f && owner.cone_half_angle_degrees > 0.0f)
            return VfxConePayload{owner.position, Facing(owner.yaw), owner.radius, owner.cone_half_angle_degrees};
        break;
    case VfxPayloadKind::Line:
        if (owner.radius > 0.0f && owner.length > 0.0f)
        {
            const auto facing = Facing(owner.yaw);
            const float half = owner.length * 0.5f;
            const auto &middle = owner.position;
            return VfxLinePayload{{middle.x - facing.x * half, middle.y, middle.z - facing.z * half},
                {middle.x + facing.x * half, middle.y, middle.z + facing.z * half}, owner.radius * 2.0f};
        }
        break;
    case VfxPayloadKind::RingGaps:
        if (owner.ring_outer_radius > owner.ring_inner_radius) return Ring(owner);
        break;
    case VfxPayloadKind::SafeSector:
        if (sector < owner.gap_count) return SafeSector(Ring(owner), sector);
        break;
    case VfxPayloadKind::Entity:
        if (owner.radius > 0.0f) return VfxEntityPayload{owner.radius, owner.entity_render_id};
        break;
    case VfxPayloadKind::Link:
        if (Apart(owner.position, owner.link_target_position)) return VfxLinkPayload{owner.position, owner.link_target_position};
        break;
    case VfxPayloadKind::Point: break;
    }
    return std::nullopt;
}
}
