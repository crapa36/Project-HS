#pragma once

#include <hs/core/graphics_settings.hpp>
#include <hs/core/settings.hpp>
#include <hs/core/shipped_content_owner.hpp>
#include <hs/core/types.hpp>
#include <hs/jobs/task_system.hpp>
#include <hs/runtime/application.hpp>
#include <hs/runtime/prepared_content.hpp>

#include "native_input_frame.hpp"
#include "runtime_channels.hpp"
#include "runtime_diagnostics.hpp"
#include "runtime_thread_support.hpp"
#include "vfx_catalog.hpp"
#include "window.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>

namespace hs::runtime_detail
{

// Everything the Render thread may touch. Main owns every referenced object,
// keeps the window pumping until render_ready, and joins the thread after
// Simulation and before any of them is destroyed.
struct RenderThreadContext
{
    const ApplicationConfig &config;
    const std::filesystem::path &artifact_directory;
    std::shared_ptr<shipping::PreparedContent> content_owner;
    shipping::PreparedContent &prepared_content;
    const std::shared_ptr<ShippedContentOwner> &shipped_content;
    const std::string &deployment_id;
    VfxCatalog &vfx_catalog;
    TaskSystem &task_system;
    Window &window;
    RenderPorts channels;
    SettingsData initial_renderer_settings;
    GraphicsSettings startup_graphics;
    GraphicsDisplayId initial_native_output;
    NativeInputFrame &native_input_frame;
    std::atomic<Tick> &rendered_tick;
    RuntimeThreadControl control;
#ifdef HS_DEVELOPMENT_TOOLS
    const std::filesystem::path &runtime_directory;
    bool realtime{};
    bool validation_enabled{};
    bool capture_diagnostics{};
    DiagnosticClock capture_clock{};
    double capture_microseconds{};
    std::uint64_t audio_startup_ticks{};
    std::function<void(const char *, const std::string &)> log_error;
    std::mutex &smoke_mutex;
    std::condition_variable &smoke_cv;
    std::function<void()> notify_smoke;
#endif
};

} // namespace hs::runtime_detail

namespace hs
{

// Thread entry: initializes the D3D12 renderer, publishes render_ready, then
// renders the latest Simulation snapshot until Simulation is done and stop is
// requested, and shuts the renderer down.
// A stop request on the owning std::jthread (its destructor while still
// joinable, i.e. an exception unwinding RunApplication) raises the runtime stop
// signals so the thread exits and the join cannot hang.
void RunRenderThread(runtime_detail::RenderThreadContext context, std::stop_token stop);

} // namespace hs
