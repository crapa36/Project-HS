#pragma once

#include "simulation_thread.hpp"

#include <hs/core/result.hpp>
#include <hs/gameplay/game_simulation.hpp>
#include <hs/presentation/meadow_surface.hpp>
#include <hs/render_data/render_snapshot_values.hpp>

#include <cstddef>
#include <fstream>
#include <memory>
#include <span>
#include <vector>

namespace hs::runtime_detail
{

// The live input of one tick and the edge storage behind its span.
struct TickInput
{
    InputFrame &frame;
    std::span<ActionEdge> edges;
    std::size_t edge_count{};
};

#ifdef HS_DEVELOPMENT_TOOLS

// Everything a simulation thread does only in development builds: replays, recordings, capture fixtures and smoke runs.
class SimulationThreadDiagnostics
{
  public:
    explicit SimulationThreadDiagnostics(SimulationThreadContext &context);

    [[nodiscard]] bool Realtime() const noexcept { return context_.realtime; }
    [[nodiscard]] SimulationConfig StartupConfig() const noexcept;
    [[nodiscard]] Result PrepareFixture(GameSimulation &simulation);

    // The empty scene of the asset test room, or null in ordinary play.
    [[nodiscard]] std::shared_ptr<const StaticRenderScene> TestRoomScene() const;
    // Returns true when the test room replaced the ground.
    [[nodiscard]] bool ReplaceGround(std::shared_ptr<const MeadowGroundQuery> &ground) const;

    [[nodiscard]] Result BeforeTick(GameSimulation &simulation, TickInput input);
    [[nodiscard]] Result AfterTick(GameSimulation &simulation);
    // True once after a command or fixture changed the world outside a tick.
    [[nodiscard]] bool TakeWorldEdited() noexcept { return std::exchange(world_edited_, false); }
    [[nodiscard]] bool IsFinalSmokeTick(const TickResult &tick) const noexcept;

    [[nodiscard]] bool TracesEvents() const noexcept { return context_.capture_diagnostics; }
    [[nodiscard]] std::vector<PresentationEvent> *RecordedEvents() noexcept
    {
        return context_.config.record_playtest ? &recorded_events_ : nullptr;
    }
    [[nodiscard]] Result CheckReplay(const TickResult &tick);
    [[nodiscard]] Result RecordTick(const InputFrame &input, const TickResult &tick, const SessionProbe &probe,
                                    const GameSimulation &simulation, std::uint64_t session_id);

    void NotifyCompleted();
    void WaitForRender(Tick tick) const;

  private:
    [[nodiscard]] Result RefillEnemies(GameSimulation &simulation);
    void HoldCapturedSkill(TickInput &input) const;
    [[nodiscard]] Result DriveEnemyFixture(const GameSimulation &simulation, TickInput &input) const;
    [[nodiscard]] Result DriveSkillRotation(GameSimulation &simulation, TickInput &input);
    [[nodiscard]] Result Apply(GameSimulation &simulation, const DebugCommand &command);

    SimulationThreadContext &context_;
    SkillKind captured_skill_{SkillKind::Count};
    std::uint64_t spawn_index_{};
    bool world_edited_{};
    std::size_t next_timeline_action_{};
    std::size_t replay_frame_index_{};
    std::vector<PresentationEvent> recorded_events_;

    // One simulation.csv row; the QPC values share the clock of performance.csv and gpu_live.csv.
    struct TickCost
    {
        std::uint64_t begin_qpc{}, simulated_qpc{}, refilled_qpc{};
        SessionProbe probe;
        SkillKind cast{SkillKind::Count};
        std::uint32_t spawned{}, signals{};
    };
    TickCost cost_;
    std::ofstream cost_file_;
};

#else

class SimulationThreadDiagnostics
{
  public:
    explicit SimulationThreadDiagnostics(const SimulationThreadContext &context) noexcept : seed_(context.config.seed) {}

    [[nodiscard]] static constexpr bool Realtime() noexcept { return true; }
    [[nodiscard]] SimulationConfig StartupConfig() const noexcept
    {
        return {.seed = seed_, .start_in_main_menu = true, .capture_checksums = false,
                .capture_detailed_balance = false, .capture_hit_rates = false};
    }
    [[nodiscard]] static Result PrepareFixture(GameSimulation &) { return Result::Success(); }

    [[nodiscard]] static std::shared_ptr<const StaticRenderScene> TestRoomScene() noexcept { return nullptr; }
    [[nodiscard]] static constexpr bool ReplaceGround(std::shared_ptr<const MeadowGroundQuery> &) noexcept { return false; }

    [[nodiscard]] static Result BeforeTick(GameSimulation &, const TickInput &) { return Result::Success(); }
    [[nodiscard]] static Result AfterTick(GameSimulation &) { return Result::Success(); }
    [[nodiscard]] static constexpr bool TakeWorldEdited() noexcept { return false; }
    [[nodiscard]] static constexpr bool IsFinalSmokeTick(const TickResult &) noexcept { return false; }

    [[nodiscard]] static constexpr bool TracesEvents() noexcept { return false; }
    [[nodiscard]] static constexpr std::vector<PresentationEvent> *RecordedEvents() noexcept { return nullptr; }
    [[nodiscard]] static Result CheckReplay(const TickResult &) { return Result::Success(); }
    [[nodiscard]] static Result RecordTick(const InputFrame &, const TickResult &, const SessionProbe &,
                                           const GameSimulation &, std::uint64_t)
    {
        return Result::Success();
    }

    static void NotifyCompleted() noexcept {}
    static void WaitForRender(Tick) noexcept {}

  private:
    std::uint64_t seed_{};
};

#endif

}
