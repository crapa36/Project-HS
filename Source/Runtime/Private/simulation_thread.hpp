#pragma once

#include <hs/core/settings.hpp>
#include <hs/core/types.hpp>
#include <hs/game_rules/simulation_rules.hpp>
#include <hs/presentation/presentation_catalog.hpp>
#include <hs/runtime/application.hpp>
#ifdef HS_DEVELOPMENT_TOOLS
#include <hs/runtime/playtest_recording.hpp>
#endif

#include "native_input_frame.hpp"
#include "runtime_channels.hpp"
#include "runtime_thread_support.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>

namespace hs::runtime_detail
{

// Everything the Simulation thread may touch. Main owns every referenced
// object and joins the thread before any of them is destroyed.
struct SimulationThreadContext
{
    const ApplicationConfig &config;
    const SimulationRules &simulation_rules;
    const PresentationCatalog &presentation_catalog;
    PresentationCamera runtime_camera;
    const std::string &deployment_id;
    SimulationPorts channels;
    SettingsData initial_projection_settings;
    NativeInputFrame &native_input_frame;
    std::atomic<Tick> &rendered_tick;
    const std::atomic<GraphicsUiPhase> &display_modal_phase;
    RuntimeThreadControl control;
#ifdef HS_DEVELOPMENT_TOOLS
    bool realtime{};
    bool capture_diagnostics{};
    bool replaying{};
    std::uint64_t effective_seed{};
    PlaytestReplay &replay;
    PlaytestRecorder &playtest_recorder;
    std::mutex &smoke_mutex;
    std::condition_variable &smoke_cv;
    std::function<void()> notify_smoke;
#endif
};

} // namespace hs::runtime_detail

namespace hs
{

// Thread entry: owns the GameSimulation, runs fixed ticks, publishes
// snapshots and events until stop is requested, then finishes Simulation.
// A stop request on the owning std::jthread (its destructor while still
// joinable, i.e. an exception unwinding RunApplication) raises the runtime stop
// signals so the thread exits and the join cannot hang.
void RunSimulationThread(runtime_detail::SimulationThreadContext context, std::stop_token stop);

} // namespace hs
