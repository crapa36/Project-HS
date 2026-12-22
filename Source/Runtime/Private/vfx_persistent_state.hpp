#pragma once

#include <hs/render_data/render_snapshot_values.hpp>
#include <optional>

namespace hs::runtime_detail
{
struct StatusParticleBirthRange
{
    Tick first{}, last{};
    std::uint32_t cadence{};
};

[[nodiscard]] std::optional<StatusParticleBirthRange> StatusParticleBirths(
    const PersistentVfxVisual *episode, std::uint64_t owner,
    StatusVisual status, Tick current, Tick last_submitted, bool reset,
    Tick maximum_age_ticks);

}
