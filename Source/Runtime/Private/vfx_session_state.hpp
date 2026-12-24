#pragma once

#include <hs/core/bounded_spsc_queue.hpp>
#include <hs/core/fixed_step_clock.hpp>
#include <hs/core/presentation_event.hpp>
#include <hs/game_domain/game_types.hpp>
#include "vfx_typed_entity_surface_commands.hpp"
#include "vfx_typed_screen_commands.hpp"
#include <hs/render_data/render_package.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace hs::runtime_detail
{
struct TerminalPresentationClock
{
    Tick source_tick{};
    SessionPhase phase{};
    FixedStepClock::Clock::time_point started_at{};
};

struct VfxSessionState
{
    struct RawEventScheduler
    {
        static constexpr std::size_t kCapacity = 4096;
        struct Entry
        {
            PresentationEvent event;
        };
        struct ReadyBatch
        {
            std::vector<PresentationEvent> events;
        };

        RawEventScheduler() = default;
        RawEventScheduler(const RawEventScheduler &) = default;
        RawEventScheduler &operator=(const RawEventScheduler &) = default;
        RawEventScheduler(RawEventScheduler &&) noexcept = default;
        RawEventScheduler &operator=(RawEventScheduler &&) noexcept = default;

        [[nodiscard]] bool HasCapacity() const noexcept
        {
            return pending_count_ + in_flight.events.size() < kCapacity;
        }

        [[nodiscard]] std::size_t PendingCount() const noexcept { return pending_count_; }
        [[nodiscard]] const Entry *PendingFront() const noexcept
        { return pending_count_ ? &pending_[pending_head_] : nullptr; }

        [[nodiscard]] bool Enqueue(PresentationEvent event)
        {
            if (!HasCapacity()) return false;
            if (pending_count_ == pending_.size()) GrowPending();
            pending_[(pending_head_ + pending_count_) % pending_.size()] = {std::move(event)};
            ++pending_count_;
            return true;
        }

        template <std::size_t Capacity>
        void DrainIngress(BoundedSpscQueue<PresentationEvent, Capacity> &ingress, auto &&observe)
        {
            PresentationEvent event;
            for (auto remaining = ingress.Size(); remaining != 0; --remaining)
            {
                if (!ingress.TryPopIf(event, [this](const PresentationEvent &front) {
                        return front.kind != PresentationKind::Vfx || Enqueue(front);
                    })) break;
                observe(event);
            }
        }

        [[nodiscard]] const ReadyBatch &Prepare(Tick tick, std::uint64_t session)
        {
            if (!in_flight.events.empty()) return in_flight;
            const auto ready = [&](const Entry &entry) {
                return entry.event.session_id < session ||
                    (entry.event.session_id == session && entry.event.tick <= tick);
            };
            if (!pending_count_ || !ready(pending_[pending_head_])) return in_flight;
            static_assert(std::is_trivially_copyable_v<Entry>);
            std::size_t consumed{};
            while (consumed < pending_count_)
            {
                const auto &entry = pending_[(pending_head_ + consumed) % pending_.size()];
                if (!ready(entry)) break;
                ++consumed;
                if (entry.event.session_id < session) continue;
                if (in_flight.events.size() == in_flight.events.capacity())
                {
                    const auto capacity = in_flight.events.capacity();
                    in_flight.events.reserve(std::min(kCapacity,
                        capacity == 0 ? std::size_t{8} : capacity + capacity / 2 + 1));
                }
                in_flight.events.push_back(entry.event);
            }
            pending_head_ = (pending_head_ + consumed) % pending_.size();
            pending_count_ -= consumed;
            return in_flight;
        }

        void AcknowledgeActivation() noexcept
        {
            in_flight.events.clear();
        }

        void DiscardBeforeSession(std::uint64_t session)
        {
            while (pending_count_ && pending_[pending_head_].event.session_id < session)
                PopPending();
            std::erase_if(in_flight.events, [session](const PresentationEvent &event) {
                return event.session_id < session;
            });
        }


        ReadyBatch in_flight;

      private:
        void GrowPending()
        {
            const auto size = pending_.empty() ? std::size_t{8} :
                std::min(kCapacity, pending_.size() * 2);
            std::vector<Entry> grown(size);
            static_assert(std::is_nothrow_move_assignable_v<Entry>);
            for (std::size_t index = 0; index < pending_count_; ++index)
                grown[index] = std::move(pending_[(pending_head_ + index) % pending_.size()]);
            pending_.swap(grown);
            pending_head_ = 0;
        }
        void PopPending() noexcept
        {
            pending_head_ = (pending_head_ + 1) % pending_.size();
            --pending_count_;
        }
        std::vector<Entry> pending_;
        std::size_t pending_head_{}, pending_count_{};
    };
    std::uint64_t session_id{};
    VfxLowHealthPulseState low_health_pulse;
    std::optional<TerminalPresentationClock> terminal_clock;
    RawEventScheduler raw_events;
    // Moments that outlive the frame they arrived in.
    std::vector<VfxEventInput> screen_hits;
    std::vector<VfxEntitySurfaceEventCapture> surfaces;

    double UpdateTerminalClock(Tick snapshot_tick, SessionPhase phase,
                             FixedStepClock::Clock::time_point now) noexcept
    {
        const bool terminal = phase == SessionPhase::Victory || phase == SessionPhase::Defeat;
        if (!terminal)
        {
            terminal_clock.reset();
            return snapshot_tick;
        }
        if (!terminal_clock ||
            terminal_clock->source_tick != snapshot_tick || terminal_clock->phase != phase)
        {
            terminal_clock = TerminalPresentationClock{snapshot_tick, phase, now};
            return snapshot_tick;
        }
        if (now <= terminal_clock->started_at) return terminal_clock->source_tick;
        const auto elapsed = now - terminal_clock->started_at;
        const auto elapsed_ticks = elapsed / FixedStepClock::kFixedStep;
        const auto advance = static_cast<Tick>(elapsed_ticks);
        const auto remaining = std::numeric_limits<Tick>::max() - terminal_clock->source_tick;
        if (advance >= remaining) return static_cast<double>(std::numeric_limits<Tick>::max());
        const double fraction = std::chrono::duration<double>(elapsed % FixedStepClock::kFixedStep).count() /
            std::chrono::duration<double>(FixedStepClock::kFixedStep).count();
        return static_cast<double>(terminal_clock->source_tick + advance) + fraction;
    }

    bool Synchronize(std::uint64_t current_session)
    {
        if (session_id == current_session) return false;
        session_id = current_session;
        low_health_pulse.Clear();
        terminal_clock.reset();
        screen_hits.clear();
        surfaces.clear();
        raw_events.DiscardBeforeSession(session_id);
        return true;
    }
};
}
