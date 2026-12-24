#pragma once
#include "prepared_pair_facts.hpp"
#include <hs/core/presentation_event.hpp>
#include <hs/render_data/vfx_frame_input.hpp>
#include <hs/runtime/vfx_image.hpp>
#include <cstddef>
#include <span>
#include <vector>

// Turns what gameplay reported into effect inputs for the shown moment.
namespace hs::runtime_detail
{
struct VfxTypedFrameInputs
{
    std::vector<VfxEventInput> events;
    std::vector<VfxPersistentInput> persistent;
    std::size_t unsupported_input_count{};

    void Clear() noexcept
    {
        events.clear();
        persistent.clear();
        unsupported_input_count = 0;
    }
};

// The gameplay owners around the shown moment.
struct VfxOwnerFrame
{
    std::span<const PersistentVfxVisual> current, previous;
    const PreparedPairFacts &facts;
    Tick current_tick{};
    double display_tick{};
    float interpolation{1};
};

void AppendEventInputs(const VfxImage &image, std::span<const PresentationEvent> events, VfxTypedFrameInputs &result);
void AppendOwnerInputs(const VfxImage &image, const VfxOwnerFrame &frame, VfxTypedFrameInputs &result);
// Moves a warning with its owner; false once that owner is gone.
[[nodiscard]] bool FollowWarningOwner(VfxEventInput &warning, const VfxOwnerFrame &frame);

// Lasting effects that an event leaves behind without a gameplay owner.
class VfxEventTraces
{
  public:
    void Append(const VfxImage &image, std::span<const PresentationEvent> events, Tick current_tick, double display_tick,
        std::vector<VfxPersistentInput> &output);
    void Clear() noexcept { traces_.clear(); }

  private:
    struct Trace
    {
        VfxPersistentInput input;
        Tick started{};
        float seconds{};
    };
    std::vector<Trace> traces_;
};
}
