#pragma once
#include <hs/core/presentation_event.hpp>
#include <hs/render_data/vfx_frame_input.hpp>
#include <cstdint>
#include <optional>

// Payloads made of gameplay facts. Empty when the source lacks the geometry that the effect draws.
namespace hs::runtime_detail
{
[[nodiscard]] VfxTransform Transform(const Float3 &position, float yaw) noexcept;
[[nodiscard]] std::optional<VfxPayload> EventPayload(const PresentationEvent &event, VfxPayloadKind kind) noexcept;
// Sector picks the gap that a safe gap marker stands in.
[[nodiscard]] std::optional<VfxPayload> OwnerPayload(const PersistentVfxVisual &owner, VfxPayloadKind kind,
    std::uint32_t sector = 0) noexcept;
[[nodiscard]] VfxSafeSectorPayload SafeSector(const VfxRingGapsPayload &ring, std::uint32_t gap) noexcept;
}
