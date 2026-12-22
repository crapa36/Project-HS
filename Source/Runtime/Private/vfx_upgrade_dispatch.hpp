#pragma once
#include <hs/core/presentation_event.hpp>
#include <hs/core/result.hpp>
#include <hs/renderer/vfx_program.hpp>
#include <span>
#include <vector>

namespace hs::runtime_detail
{
Result DispatchVfxUpgradeEvents(const VfxProgramView &program,
                                std::span<const PresentationEvent> events,
                                std::vector<PresentationEvent> &output,
                                std::vector<PresentationEvent> *staging = nullptr);
}
