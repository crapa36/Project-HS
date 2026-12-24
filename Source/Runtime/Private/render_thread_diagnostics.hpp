#pragma once

#include "render_thread.hpp"

#include <hs/core/result.hpp>
#include <hs/render_data/render_package.hpp>
#include <hs/renderer/renderer.hpp>

#ifdef HS_DEVELOPMENT_TOOLS
#include "asset_test_room.hpp"
#include "preview_scene.hpp"
#include "runtime_diagnostics.hpp"
#include "translucency_diagnostics_log.hpp"

#include <array>
#include <chrono>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#endif

namespace hs::runtime_detail
{

struct VfxTypedFrameInputs;

enum class FrameWait : std::uint8_t
{
    BeginInput,
    WindowInput,
    Simulation,
    Count,
};

#ifdef HS_DEVELOPMENT_TOOLS

// Everything a render thread does only in development builds: capture files, the asset test room and preview views.
class RenderThreadDiagnostics
{
  public:
    explicit RenderThreadDiagnostics(RenderThreadContext &context);

    [[nodiscard]] bool Realtime() const noexcept { return context_.realtime; }
    [[nodiscard]] bool ValidationEnabled() const noexcept { return context_.validation_enabled; }
    [[nodiscard]] bool InTestRoom() const noexcept { return test_room_.has_value(); }

    void Configure(RendererConfig &config) const;
    void BeginRendererStartup();
    void EndRendererStartup(const D3D12Renderer &renderer, bool succeeded);
    void OpenLogs();
    [[nodiscard]] Result PrepareTestRoom(const D3D12Renderer &renderer);

    void LogGraphicsSettings(const GraphicsSettings &graphics, std::uint64_t generation,
                             const SettingsApplyResult &canonical, const GraphicsSettingsUiModel &receipt);
    void LogResizeFailure(const Result &failure) const;
    [[nodiscard]] Result CollectGpuTimings(D3D12Renderer &renderer, bool drain);

    class WaitTimer
    {
      public:
        WaitTimer(std::uint64_t *ticks) noexcept : ticks_(ticks), begin_(ticks ? ReadDiagnosticQpc() : 0) {}
        WaitTimer(const WaitTimer &) = delete;
        WaitTimer &operator=(const WaitTimer &) = delete;
        ~WaitTimer()
        {
            if (ticks_) *ticks_ = PerformanceLogState::ElapsedTicks(begin_, ReadDiagnosticQpc());
        }

      private:
        std::uint64_t *ticks_{};
        std::uint64_t begin_{};
    };
    void BeginFrame() noexcept;
    [[nodiscard]] WaitTimer Time(FrameWait wait) noexcept
    {
        return {performance_lines_ ? &wait_ticks_[static_cast<std::size_t>(wait)] : nullptr};
    }

    void LogEvent(const PresentationEvent &event);
    void ReplaceWithTestRoom(RenderSnapshotPair &snapshots, std::shared_ptr<const UiFrame> &ui_frame);
    void DescribeFrame(DevToolsFrameData &devtools) const;
    void AppendTestRoomInputs(const RenderSnapshot &snapshot, VfxTypedFrameInputs &inputs);
    void CountUnsupportedInputs(const VfxTypedFrameInputs &inputs) noexcept;
    void KeepActiveStationScreenEffects(std::vector<VfxScreenInput> &screen) const;

    void BeginRender() noexcept;
    // Returns true when the view is not the player's, so the HUD stays hidden.
    [[nodiscard]] bool OverrideView(RenderSnapshotPair &snapshots, CameraView &camera);
    void OverrideEffects(RenderPackage &package);
    [[nodiscard]] Result Render(D3D12Renderer &renderer, const RenderPackage &package, RendererFrameResult &frame);
    [[nodiscard]] Result CaptureViews(D3D12Renderer &renderer, Tick source_tick);
    [[nodiscard]] Result LogFrame(D3D12Renderer &renderer, const RendererFrameResult &frame,
                                  const RenderSnapshotPair &snapshots, const GraphicsSettings &active_graphics,
                                  std::uint64_t settings_generation, std::uint32_t active_frame_cap, bool native_latency);
    void NotifyRendered() const { context_.notify_smoke(); }
    void UpdateSettingsTelemetry(D3D12Renderer &renderer);
    void ForwardDebugCommand(const RendererFrameResult &frame) const;
    void SetRenderedTick(Tick source_tick, Tick frame_tick) noexcept
    {
        last_tick_ = context_.config.test_room_capture ? source_tick : frame_tick;
    }

    // Returns false when the run is not in lockstep with the simulation.
    [[nodiscard]] bool WaitForSimulationTick() const;
    [[nodiscard]] Result FinishSmoke(D3D12Renderer &renderer, bool has_snapshot);

    void BeforeRendererShutdown(D3D12Renderer &renderer);
    void Finish(D3D12Renderer &renderer);

  private:
    void Fail(Result failure) const { context_.control.record_failure(std::move(failure)); }
    [[nodiscard]] bool WriteStatus(std::string_view text) const;
    void AppendGpuFrame(const GpuPassTimings &gpu);

    RenderThreadContext &context_;
    std::uint64_t startup_begin_{};

    std::optional<AssetTestRoom> test_room_;
    double room_time_{};
    Tick room_previous_display_tick_{};
    std::chrono::nanoseconds room_previous_simulation_time_{};
    bool room_paused_{};
    std::chrono::steady_clock::time_point room_previous_clock_{};
    bool room_capture_{};
    std::uint64_t room_capture_index_{};
    std::chrono::system_clock::rep room_capture_session_{};
    std::uint64_t room_session_{0x7100000000000001ull};
    Sequence room_revision_{};
    std::vector<PreviewStationLabel> room_labels_;
    std::vector<std::size_t> capture_stations_;
    std::optional<std::size_t> captured_station_;
    Tick captured_station_start_{};

    bool devtools_visible_{};
    PreviewEditValues preview_edit_;
    PreviewScene preview_scene_;
    std::vector<VfxEntitySurfaceCommand> preview_surfaces_;
    std::size_t capture_view_{};
    bool smoke_finished_{};
    Tick last_tick_{};

    std::ofstream graphics_settings_file_, event_file_, performance_file_, gpu_live_file_;
    std::optional<DiagnosticLog> graphics_settings_lines_, event_lines_, performance_lines_, gpu_live_lines_;
    std::unique_ptr<TranslucencyDiagnosticsLog> hero_lines_;
    std::uint64_t graphics_config_revision_{};
    std::string graphics_config_signature_;
    std::uint64_t telemetry_completed_frame_{};
    bool status_started_{};
    bool gpu_drain_succeeded_{true};
    bool hero_drain_succeeded_{true};
    std::uint64_t invalid_gpu_frames_{};
    std::uint64_t typed_vfx_unsupported_inputs_{};
    std::string performance_row_, gpu_live_row_, gpu_live_prefix_, gpu_live_suffix_;

    PerformanceLogState performance_state_;
    bool performance_ready_published_{};
    std::uint64_t performance_frequency_{};
    RendererFrameCapture frame_capture_;
    std::array<std::uint64_t, static_cast<std::size_t>(FrameWait::Count)> wait_ticks_{};
    std::uint64_t loop_start_qpc_{}, render_start_qpc_{}, render_cpu_begin_{}, previous_capture_log_ticks_{};
    bool render_cpu_available_{};

    bool enhanced_barriers_{};
    RendererTranslucencyDiagnosticsStatus hero_status_;
    RendererLightingStatus::ShadowCacheStatus shadow_cache_;
};

#else

class RenderThreadDiagnostics
{
  public:
    explicit RenderThreadDiagnostics(RenderThreadContext &) noexcept {}

    [[nodiscard]] static constexpr bool Realtime() noexcept { return true; }
    [[nodiscard]] static constexpr bool ValidationEnabled() noexcept { return false; }
    [[nodiscard]] static constexpr bool InTestRoom() noexcept { return false; }

    static void Configure(RendererConfig &config) noexcept
    {
        config.capture_gpu_timings = false;
        config.devtools_visible = false;
    }
    static void BeginRendererStartup() noexcept {}
    static void EndRendererStartup(const D3D12Renderer &, bool) noexcept {}
    static void OpenLogs() noexcept {}
    [[nodiscard]] static Result PrepareTestRoom(const D3D12Renderer &) { return Result::Success(); }

    static void LogGraphicsSettings(const GraphicsSettings &, std::uint64_t, const SettingsApplyResult &,
                                    const GraphicsSettingsUiModel &) noexcept {}
    static void LogResizeFailure(const Result &) noexcept {}
    [[nodiscard]] static Result CollectGpuTimings(D3D12Renderer &, bool) { return Result::Success(); }

    struct WaitTimer
    {
        ~WaitTimer() {}
    };
    static void BeginFrame() noexcept {}
    [[nodiscard]] static WaitTimer Time(FrameWait) noexcept { return {}; }

    static void LogEvent(const PresentationEvent &) noexcept {}
    static void ReplaceWithTestRoom(RenderSnapshotPair &, std::shared_ptr<const UiFrame> &) noexcept {}
    static void DescribeFrame(DevToolsFrameData &) noexcept {}
    static void AppendTestRoomInputs(const RenderSnapshot &, VfxTypedFrameInputs &) noexcept {}
    static void CountUnsupportedInputs(const VfxTypedFrameInputs &) noexcept {}
    static void KeepActiveStationScreenEffects(std::vector<VfxScreenInput> &) noexcept {}

    static void BeginRender() noexcept {}
    [[nodiscard]] static constexpr bool OverrideView(RenderSnapshotPair &, CameraView &) noexcept { return false; }
    static void OverrideEffects(RenderPackage &) noexcept {}
    [[nodiscard]] static Result Render(D3D12Renderer &renderer, const RenderPackage &package,
                                       RendererFrameResult &frame)
    {
        return renderer.Render(package, frame);
    }
    [[nodiscard]] static Result CaptureViews(D3D12Renderer &, Tick) { return Result::Success(); }
    [[nodiscard]] static Result LogFrame(D3D12Renderer &, const RendererFrameResult &, const RenderSnapshotPair &,
                                         const GraphicsSettings &, std::uint64_t, std::uint32_t, bool)
    {
        return Result::Success();
    }
    static void NotifyRendered() noexcept {}
    static void UpdateSettingsTelemetry(D3D12Renderer &) noexcept {}
    static void ForwardDebugCommand(const RendererFrameResult &) noexcept {}
    static void SetRenderedTick(Tick, Tick) noexcept {}

    [[nodiscard]] static constexpr bool WaitForSimulationTick() noexcept { return false; }
    [[nodiscard]] static Result FinishSmoke(D3D12Renderer &, bool) { return Result::Success(); }

    static void BeforeRendererShutdown(D3D12Renderer &) noexcept {}
    static void Finish(D3D12Renderer &) noexcept {}
};

#endif

}
