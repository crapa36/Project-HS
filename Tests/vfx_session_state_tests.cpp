#include "vfx_session_state.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

namespace
{
void Check(bool value, const char *message)
{
    if (!value) throw std::runtime_error(message);
}
}

void CheckRawIngressDrain()
{
    using Scheduler = hs::runtime_detail::VfxSessionState::RawEventScheduler;
    using Queue = hs::BoundedSpscQueue<hs::PresentationEvent, 1024>;
    auto ingress = std::make_unique<Queue>();
    Scheduler scheduler;
    for (std::uint64_t sequence = 1; sequence <= 600; ++sequence)
        Check(ingress->TryPush({.sequence = sequence, .tick = 1,
            .kind = hs::PresentationKind::Vfx, .session_id = 1}), "burst ingress enqueue");
    std::uint64_t observed{};
    const auto observe = [&](const hs::PresentationEvent &event) {
        Check(event.sequence == ++observed, "ingress drain changed source order");
    };
    scheduler.DrainIngress(*ingress, observe);
    Check(observed == 600 && ingress->Size() == 0 && scheduler.PendingCount() == 600,
        "a published burst was throttled to an arbitrary frame quota");
    const auto &ready = scheduler.Prepare(1, 1);
    Check(ready.events.size() == 600, "ingress burst lost activation rows");
    for (std::size_t row = 0; row < ready.events.size(); ++row)
        Check(ready.events[row].sequence == row + 1, "ingress burst reordered activation");
    scheduler.AcknowledgeActivation();

    for (std::uint64_t sequence = 1; sequence <= Scheduler::kCapacity; ++sequence)
        Check(scheduler.Enqueue({.sequence = sequence, .tick = 1, .session_id = 1}), "fill raw ingress");
    Check(scheduler.Prepare(1, 1).events.size() == Scheduler::kCapacity && !scheduler.HasCapacity(),
        "in-flight raw rows must continue to occupy ingress capacity");
    for (const auto kind : {hs::PresentationKind::Ui, hs::PresentationKind::Audio,
             hs::PresentationKind::Vfx, hs::PresentationKind::Ui})
        Check(ingress->TryPush({.sequence = 601 + ingress->Size(), .tick = 1,
            .kind = kind, .session_id = 1}), "mixed ingress enqueue");
    scheduler.DrainIngress(*ingress, observe);
    Check(observed == 602 && ingress->Size() == 2 && !scheduler.HasCapacity(),
        "full raw ingress must drain a non-VFX prefix and retain the first blocked VFX");
    scheduler.DrainIngress(*ingress, observe);
    Check(observed == 602 && ingress->Size() == 2,
        "a blocked VFX must not be dropped, duplicated or bypassed");
    scheduler.AcknowledgeActivation();
    scheduler.DrainIngress(*ingress, observe);
    Check(observed == 604 && ingress->Size() == 0 && scheduler.PendingCount() == 1 &&
        scheduler.PendingFront()->event.sequence == 603,
        "acknowledged capacity must resume the original FIFO prefix");

    Scheduler growing;
    Check(ingress->TryPush({.sequence = 605, .tick = 2,
        .kind = hs::PresentationKind::Vfx, .session_id = 1}), "retry ingress enqueue");
    growing.DrainIngress(*ingress, observe);
    Check(observed == 605 && ingress->Size() == 0 && growing.PendingCount() == 1,
        "raw drain lost or duplicated an event");

    Check(ingress->TryPush({.sequence = 606, .kind = hs::PresentationKind::Ui}),
        "bounded drain fixture enqueue");
    growing.DrainIngress(*ingress, [&](const hs::PresentationEvent &event) {
        observe(event);
        Check(ingress->TryPush({.sequence = 607, .kind = hs::PresentationKind::Ui}),
            "concurrent publication fixture enqueue");
    });
    Check(observed == 606 && ingress->Size() == 1,
        "a drain must finish its initial prefix despite newer publications");
    growing.DrainIngress(*ingress, observe);
    Check(observed == 607 && ingress->Size() == 0, "later publication did not survive the bounded drain");
}

void CheckRawSchedulerRing()
{
    using Scheduler = hs::runtime_detail::VfxSessionState::RawEventScheduler;
    Scheduler scheduler;
    Check(scheduler.PendingCount() == 0 && !scheduler.PendingFront(), "new raw FIFO must be empty");
    std::uint64_t next_sequence = 1;
    std::uint64_t session = 1;
    const auto enqueue = [&](hs::Tick tick, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i)
        {
            hs::PresentationEvent event;
            event.session_id = session; event.tick = tick; event.sequence = next_sequence++;
            Check(scheduler.Enqueue(event), "raw ring rejected an available slot");
        }
    };
    constexpr auto half = Scheduler::kCapacity / 2;
    enqueue(1, half);
    enqueue(2, half);
    Check(!scheduler.HasCapacity(), "raw ring must count all pending slots");
    const auto &first = scheduler.Prepare(1, 1);
    Check(first.events.size() == half && first.events.front().sequence == 1 &&
        first.events.back().sequence == half && scheduler.PendingCount() == half,
        "raw ring first ready prefix must preserve event order");
    Check(!scheduler.HasCapacity(), "in-flight ownership must retain its ingress slots");
    Check(scheduler.Prepare(99, 1).events.size() == half && scheduler.PendingCount() == half,
        "unacknowledged batch must not drain newer raw events");
    scheduler.AcknowledgeActivation();
    for (hs::Tick tick = 2; tick <= 7; ++tick)
    {
        enqueue(tick + 1, half);
        const auto &batch = scheduler.Prepare(tick, 1);
        Check(batch.events.size() == half && batch.events.front().sequence ==
            (tick - 1) * half + 1 && batch.events.back().sequence == tick * half,
            "raw ring wraparound changed FIFO order");
        Check(scheduler.PendingCount() == half, "raw FIFO must retain the pending suffix");
        scheduler.AcknowledgeActivation();
    }
    scheduler.DiscardBeforeSession(2);
    Check(!scheduler.PendingFront() && scheduler.PendingCount() == 0,
        "session discard must clear the pending FIFO");
    session = 2;
    enqueue(9, 1);
    Check(scheduler.Prepare(9, 2).events.front().sequence == next_sequence - 1,
        "discarded wrapped FIFO must accept the next event without stale slots");
}

int main()
{
    try
    {
        CheckRawIngressDrain();
        CheckRawSchedulerRing();
        using hs::SessionPhase;
        using Clock = hs::FixedStepClock;
        hs::runtime_detail::VfxSessionState state;
        Check(state.Synchronize(10), "initial session");
        const auto start = Clock::Clock::time_point{};
        Check(state.UpdateTerminalClock(120, SessionPhase::Victory, start) == 120,
              "terminal episode starts on snapshot tick");
        state.low_health_pulse.stable_id = 77;
        state.screen_hits.resize(1);
        state.surfaces.resize(1);
        Check(state.UpdateTerminalClock(120, SessionPhase::Victory,
                  start + Clock::kFixedStep * 5) == 125,
              "terminal presentation clock advances from the held snapshot tick");
        Check(state.Synchronize(11), "new session");
        Check(!state.terminal_clock && state.low_health_pulse.stable_id == 0 &&
                  state.screen_hits.empty() && state.surfaces.empty(),
              "session restart clears episode state");
        Check(state.UpdateTerminalClock(240, SessionPhase::Defeat, start) == 240 &&
                  state.UpdateTerminalClock(240, SessionPhase::Defeat,
                      start - Clock::kFixedStep) == 240,
              "backwards wall time cannot advance terminal time");
        Check(state.UpdateTerminalClock(240, SessionPhase::Victory,
                  start + Clock::kFixedStep * 8) == 240,
              "terminal phase change starts a new clock");
        Check(state.UpdateTerminalClock(241, SessionPhase::Victory,
                  start + Clock::kFixedStep * 9) == 241,
              "new authoritative terminal tick restarts presentation clock");
        Check(state.UpdateTerminalClock(241, SessionPhase::Paused, start) == 241 &&
                  !state.terminal_clock, "nonterminal phases stay on authoritative time");
        const auto maximum = std::numeric_limits<hs::Tick>::max();
        state.UpdateTerminalClock(maximum - 1, SessionPhase::Victory, start);
        Check(state.UpdateTerminalClock(maximum - 1, SessionPhase::Victory,
                  start + Clock::kFixedStep * 4) == maximum,
              "terminal clock saturates without overflow");
        hs::runtime_detail::VfxSessionState::RawEventScheduler scheduler;
        for (std::uint64_t i = 1; i <= scheduler.kCapacity; ++i)
        {
            hs::PresentationEvent ordered;
            ordered.session_id = 1;
            ordered.tick = i <= scheduler.kCapacity / 2 ? 4 : 5;
            ordered.sequence = (i + 1) / 2;
            ordered.asset = hs::AssetId{i};
            Check(scheduler.Enqueue(ordered), "bounded scheduler rejected in-capacity event");
        }
        hs::PresentationEvent overflow;
        overflow.session_id = 1;
        Check(!scheduler.Enqueue(overflow), "bounded scheduler exceeded capacity");
        const auto &ordered = scheduler.Prepare(5, 1);
        Check(ordered.events.size() == scheduler.kCapacity, "raw FIFO missed ready entries");
        for (std::size_t i = 0; i < ordered.events.size(); ++i)
            Check(ordered.events[i].asset.value == i + 1,
                  "raw FIFO reordered same-tick projector fanout");
        scheduler.AcknowledgeActivation();
        hs::PresentationEvent future;
        future.session_id = 3; future.tick = 0; future.sequence = 3;
        hs::PresentationEvent current = future;
        current.session_id = 2; current.tick = 120; current.sequence = 2;
        Check(scheduler.Enqueue(current) && scheduler.Enqueue(future), "cross-session enqueue");
        const auto &current_batch = scheduler.Prepare(120, 2);
        Check(current_batch.events.size() == 1 && current_batch.events[0].sequence == 2 &&
              scheduler.PendingCount() == 1 && scheduler.PendingFront()->event.session_id == 3,
              "future session must neither block nor activate in the current session");
        scheduler.AcknowledgeActivation();
        Check(scheduler.Prepare(200, 2).events.empty() && scheduler.PendingCount() == 1,
              "future session must retain ownership while the current session advances");
        scheduler.DiscardBeforeSession(3);
        Check(scheduler.Prepare(0, 3).events.size() == 1,
              "retained future event must activate when its session begins");
        scheduler.AcknowledgeActivation();
        std::puts("VFX session state tests passed.");
        return 0;
    }
    catch (const std::exception &error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
