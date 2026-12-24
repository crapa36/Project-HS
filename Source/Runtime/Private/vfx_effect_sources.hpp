#pragma once
#include <hs/core/presentation_event.hpp>
#include <hs/render_data/render_snapshot_values.hpp>
#include <hs/runtime/vfx_image.hpp>
#include <cstdint>
#include <optional>

// Which effect shows which gameplay fact. Zero means that nothing is shown.
namespace hs::runtime_detail
{
// Warnings have none here: the event that announced them draws them and follows their owner.
[[nodiscard]] std::uint64_t EffectOf(const PersistentVfxVisual &visual) noexcept;
// An upgrade replaces the common effect of its event, or gives one to an event that has none.
[[nodiscard]] std::uint64_t EffectOf(const PresentationEvent &event) noexcept;
[[nodiscard]] std::optional<PersistentVfxKind> WarningOwnerKind(std::uint64_t effect_id) noexcept;
#if defined(HS_DEVELOPMENT_TOOLS)
// The owner that an exhibit of this effect has to imitate.
[[nodiscard]] std::optional<PersistentVfxKind> OwnerKindOf(const VfxEffectRecord &effect) noexcept;
#endif
}
