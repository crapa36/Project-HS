#include "gameplay_test_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <span>
#include <utility>
#include <vector>

namespace gameplay_test
{

void TestSkillMovementPauseAndResume()
{
    hs::GameSimulation simulation;
    Check(simulation.Initialize({141}, QuietGameData()).Succeeded(),
          "skill movement initialize");
    Debug(simulation, hs::DebugCommandKind::GrantSkill,
          static_cast<std::uint64_t>(hs::SkillKind::PiercingShot));

    hs::HeldInputState held;
    held.move_held = true;
    held.move_target_world = {20.0f, 0.0f, 0.0f};
    held.aim_world = {0.0f, 0.0f, 20.0f};
    (void)Tick(simulation, held);
    held.move_held = false;
    const auto before_cast = simulation.GetObservation().player_position;
    hs::Sequence sequence{};
    (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed,
                   sequence, held);
    Check(std::abs(simulation.GetObservation().player_position.x - before_cast.x) < 0.0001f,
          "successful skill pauses movement during its action delay");
    for (std::uint32_t tick = 0; tick < 15; ++tick) (void)Tick(simulation, held);
    Check(simulation.GetObservation().player_position.x > before_cast.x,
          "movement resumes toward the saved destination after skill recovery");

    const auto before_cooldown_press = simulation.GetObservation().player_position;
    (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed,
                   sequence, held);
    Check(simulation.GetObservation().player_position.x > before_cooldown_press.x,
          "cooldown skill input does not cancel or pause movement");
    Check(simulation.Shutdown().Succeeded(), "skill movement shutdown");
}

void TestChargedShotCancelsForLevelSelection()
{
    hs::GameSimulation simulation;
    Check(simulation.Initialize({131}, QuietGameData()).Succeeded(),
          "charged level-up initialize");
    Debug(simulation, hs::DebugCommandKind::GrantSkill,
          static_cast<std::uint64_t>(hs::SkillKind::ChargedShot));
    hs::HeldInputState held;
    held.aim_world = {20.0f, 0.0f, 0.0f};
    hs::Sequence sequence{};
    const auto charge_started = TickEdge(simulation, hs::GameAction::SkillQ,
                                         hs::EdgeKind::Pressed, sequence, held);
    const auto paused = TickEdge(simulation, hs::GameAction::Pause,
                                 hs::EdgeKind::Pressed, sequence, held);
    Check(paused.phase == hs::SessionPhase::Paused && paused.tick == charge_started.tick &&
              paused.world_changed &&
              HasVfx(simulation, hs::DomainSignalKind::ChargedShotCancelled),
          "same-tick pause publishes charge cancellation without advancing time");
    const auto resumed = TickEdge(simulation, hs::GameAction::Pause,
                                  hs::EdgeKind::Pressed, sequence, held);
    Check(resumed.phase == hs::SessionPhase::Playing && resumed.tick == paused.tick + 1,
          "resume advances from the held canceled-charge sample");
    Debug(simulation, hs::DebugCommandKind::GrantExperience, 20);
    (void)Tick(simulation, held);
    Check(simulation.GetObservation().phase == hs::SessionPhase::CardSelection &&
              simulation.GetObservation().cooldown_ticks[2] == 0 &&
              simulation.GetObservation().player_projectile_count == 0,
          "level selection cancels an active charge without firing or cooldown");
    (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Released,
                   sequence, held);
    Check(simulation.ApplyDebugCommand({hs::DebugCommandKind::SelectCard, 0}).Succeeded(),
          "charged level-up card selection");
    Debug(simulation, hs::DebugCommandKind::AssignStat,
          static_cast<std::uint64_t>(hs::StatKind::AttackPower));
    (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Pressed,
                   sequence, held);
    (void)TickEdge(simulation, hs::GameAction::SkillQ, hs::EdgeKind::Released,
                   sequence, held);
    Check(simulation.GetObservation().cooldown_ticks[2] > 0,
          "charged shot can start normally after level selection");
    Check(simulation.Shutdown().Succeeded(), "charged level-up shutdown");
}

} // namespace gameplay_test
