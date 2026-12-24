#include "render_thread.hpp"

#include <hs/runtime/application.hpp>
#include <hs/render_data/render_snapshot_storage.hpp>
#include <hs/runtime/shipping_content.hpp>
#include <hs/runtime/prepared_content.hpp>
#include <hs/runtime/vfx_image_io.hpp>
#include <hs/core/shipped_content_owner.hpp>
#ifdef HS_DEVELOPMENT_TOOLS
#include <hs/game_rules/simulation_rules_io.hpp>
#include <hs/asset_manifest/selected_generation.hpp>
#endif
#include <hs/presentation/projector.hpp>
#include <hs/presentation/meadow_surface.hpp>
#include <hs/presentation/process_scene.hpp>

#include "runtime_channels.hpp"
#if defined(HS_DEVELOPMENT_TOOLS)
#include "preview_scene.hpp"
#include "asset_test_room.hpp"
#endif
#include "native_input_frame.hpp"
#include "precise_sleep.hpp"
#include "runtime_thread_support.hpp"
#include "simulation_thread.hpp"
#include "ui_command_admission.hpp"
#include "runtime_diagnostics.hpp"
#include "translucency_diagnostics_log.hpp"
#include "audio_session.hpp"
#include "vfx_combat_director.hpp"
#include "vfx_typed_frame_adapter.hpp"
#include "vfx_typed_screen_commands.hpp"
#include "frame_performance_schema.hpp"
#include "vfx_session_state.hpp"
#include "renderer_receipts.hpp"
#include "renderer_settings_projection.hpp"
#include "startup_graphics_settings.hpp"
#include "window.hpp"
#include "display_output.hpp"
#include "camera_pose.hpp"

#include <hs/core/fixed_step_clock.hpp>
#include <hs/gameplay/game_simulation.hpp>
#include <hs/jobs/task_system.hpp>
#include <hs/renderer/renderer.hpp>
#include <hs/render_data/render_package.hpp>
#include <hs/runtime/audio_engine.hpp>
#ifdef HS_DEVELOPMENT_TOOLS
#include <hs/runtime/playtest_recording.hpp>
#endif
#include <hs/runtime/save_store.hpp>
#include <hs/runtime/settings_projection.hpp>

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <stop_token>
#include <utility>
#include <vector>

namespace hs
{
namespace
{

constexpr auto kMinimizedFrameInterval = std::chrono::milliseconds(100);

using runtime_detail::GraphicsUiPhase;
using runtime_detail::ResolveGraphicsDisplayOutput;
using runtime_detail::SetThreadName;
#ifdef HS_DEVELOPMENT_TOOLS
using runtime_detail::ReadDiagnosticQpc;
using runtime_detail::WriteText;

Result WriteRendererStartup(const std::filesystem::path &path, double initialize_us, double audio_startup_us,
    bool succeeded, const RendererStartupTimings &timings,
    const RendererPsoCacheStats &cache)
{
    std::uint64_t step_ns{};
    for (const auto &sample : timings.steps) step_ns += sample.nanoseconds;
    std::string text = std::format(
        "{{\"initialize_us\":{},\"audio_startup_us\":{},\"succeeded\":{},\"detail_available\":{},"
        "\"completed\":{},\"begin_qpc\":{},\"end_qpc\":{},\"qpc_frequency\":{},"
        "\"initialize_ns\":{},\"step_wall_ns\":{},\"unclassified_wall_ns\":{},\"steps\":{{",
        initialize_us, audio_startup_us, succeeded, timings.captured, timings.completed,
        timings.begin_qpc, timings.end_qpc, timings.qpc_frequency, timings.total_ns,
        step_ns, timings.total_ns >= step_ns ? timings.total_ns - step_ns : 0);
    const auto append_samples = [&](const auto &names, const auto &samples) {
        for (std::size_t index = 0; index < names.size(); ++index)
        {
            if (index) text += ',';
            text += std::format("\"{}\":{{\"ns\":{},\"calls\":{}}}", names[index],
                samples[index].nanoseconds, samples[index].calls);
        }
    };
    append_samples(kRendererStartupStepNames, timings.steps);
    text += "},\"nested_operations\":{";
    append_samples(kRendererStartupOperationNames, timings.operations);
    text += std::format(
        "}},\"pso_at_initialize_return\":{{\"capture_timings\":{},\"hits\":{},\"misses\":{},"
        "\"native_creates\":{},\"loaded_bytes\":{},\"key_build_ns\":{},\"key_build_max_ns\":{},"
        "\"library_load_ns\":{},\"library_load_max_ns\":{},\"native_create_ns\":{},\"native_create_max_ns\":{},"
        "\"library_store_ns\":{},\"library_store_max_ns\":{},\"serialize_ns\":{},\"cache_write_ns\":{},"
        "\"mutex_wait_ns\":{},\"mutex_wait_max_ns\":{}}},",
        cache.capture_timings, cache.hits, cache.misses, cache.native_creates, cache.loaded_bytes,
        cache.key_build_ns, cache.key_build_max_ns, cache.library_load_ns, cache.library_load_max_ns,
        cache.native_create_ns, cache.native_create_max_ns, cache.library_store_ns, cache.library_store_max_ns,
        cache.serialize_ns, cache.cache_write_ns, cache.mutex_wait_ns, cache.mutex_wait_max_ns);
    text += "\"semantics\":\"wall ns; steps are sequential synchronous call intervals; nested operations and PSO intervals overlap steps and each other; do not sum with steps\","
        "\"read_coverage\":\"ReadBinary checked whole-file read plus local-probe and atlas reads; includes bounds/open/host allocation\","
        "\"hash_coverage\":\"explicit local-probe SHA256 only; package-internal validation/hash remains in decode; Runtime Generation verification precedes this Initialize\","
        "\"leaf_coverage\":\"character/environment decoders and geometry preparation; monster palette adoption and named animation decode; Impl allocation plus probe allocation; canonical/asset descriptors; host packing; utility submit and completion admission\","
        "\"leaf_limits\":\"other native service allocations/decoders remain inside their named step; async-worker internal work is not propagated into thread-local leaf samples; GPU/driver busy time unavailable\","
        "\"gpu_wait_semantics\":\"completion_admission includes fence setup/queue drain; gpu_fence_wait is only actual WaitForSingleObject calls; neither is GPU elapsed\","
        "\"native_device_internal_ns\":null,\"process_cold\":null,\"disk_cache_state\":\"unobserved\","
        "\"native_pipeline_cache_state\":\"observe loaded_bytes/hits/misses; cold/warm not forced or inferred\"}\n";
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    stream.close();
    return stream ? Result::Success() : Result::Failure(ErrorCode::InvalidState, "hs_runtime",
        "Could not write renderer initialization diagnostics.");
}

bool ReadRenderThreadCpuTicks(std::uint64_t &ticks) noexcept
{
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return false;
    ticks = (static_cast<std::uint64_t>(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) +
        (static_cast<std::uint64_t>(user.dwHighDateTime) << 32 | user.dwLowDateTime);
    return true;
}
#endif

// The main thread pumps messages until readiness is published, so leaving startup by any path must publish it.
class StartupReadySignal
{
  public:
    explicit StartupReadySignal(RenderPorts &channels) noexcept : channels_(channels) {}
    StartupReadySignal(const StartupReadySignal &) = delete;
    StartupReadySignal &operator=(const StartupReadySignal &) = delete;
    ~StartupReadySignal() { Publish(); }
    void Publish() noexcept
    {
        if (std::exchange(published_, true)) return;
        channels_.render_ready.store(true, std::memory_order_release);
        channels_.NotifyMain();
    }

  private:
    RenderPorts &channels_;
    bool published_{};
};

// The producer pushes a tick's events before publishing its snapshot; draining second makes all of them visible.
RenderSnapshotExchange::ReadPair AcquireSnapshotThenDrainEvents(RenderSnapshotExchange::Consumer &snapshots,
    auto &pending, auto &queue, auto &&observe)
{
    auto pair = snapshots.AcquireLatest();
    pending.DrainIngress(queue, observe);
    return pair;
}

void RunRenderThreadBody(runtime_detail::RenderThreadContext &context)
{
    auto &channels = context.channels;
    const auto &config = context.config;
    const auto &artifact_directory = context.artifact_directory;
    const auto &content_owner = context.content_owner;
    auto &prepared_content = context.prepared_content;
    const auto &shipped_content = context.shipped_content;
    const auto &deployment_id = context.deployment_id;
    const auto &vfx_image = context.vfx_image;
    auto &task_system = context.task_system;
    auto &window = context.window;
    const auto &initial_renderer_settings = context.initial_renderer_settings;
    const auto &startup_graphics = context.startup_graphics;
    const auto &initial_native_output = context.initial_native_output;
    auto &native_input_frame = context.native_input_frame;
    auto &rendered_tick = context.rendered_tick;
    const auto record_thread_failure = [&](Result failure) { context.control.record_failure(std::move(failure)); };
#ifdef HS_DEVELOPMENT_TOOLS
    const auto &runtime_directory = context.runtime_directory;
    const bool realtime = context.realtime;
    const bool validation_enabled = context.validation_enabled;
    const bool capture_diagnostics = context.capture_diagnostics;
    const auto capture_clock = context.capture_clock;
    const auto capture_microseconds = context.capture_microseconds;
    const auto audio_startup_ticks = context.audio_startup_ticks;
    const auto request_stop = [&] { context.control.request_stop(); };
    const auto log_error = [&](const char *file, const std::string &message) { context.log_error(file, message); };
    auto &smoke_mutex = context.smoke_mutex;
    auto &smoke_cv = context.smoke_cv;
    const auto notify_smoke = [&] { context.notify_smoke(); };
#else
    constexpr bool realtime = true;
    constexpr bool validation_enabled = false;
#endif
    SetThreadName(L"HS Render");
    StartupReadySignal startup_ready(channels);
    try
    {
    const std::shared_ptr<const void> render_content_owner = content_owner;
    D3D12Renderer renderer;
    RendererConfig renderer_config = ProjectRendererConfig(initial_renderer_settings, startup_graphics);
    const auto user_data_root = SaveStore::DefaultRoot();
    if (!user_data_root.empty())
        renderer_config.pipeline_cache_directory = user_data_root / L"Cache" / L"Pipeline";
    std::vector<std::byte> startup_font;
    const auto font_result = [&]() -> Result {
#if defined(HS_DEVELOPMENT_TOOLS)
        if (!shipped_content)
        {
            ShippedContentOwner font_file;
            if (auto opened = ShippedContentOwner::Open(runtime_directory / L"Fonts" / L"NotoSansKR.ttf", font_file); !opened) return opened;
            if (!font_file.Size() || font_file.Size() > UINT32_MAX)
                return Result::Failure(ErrorCode::InvalidArgument, "hs_runtime", "Developer font extent is invalid.");
            startup_font.resize(static_cast<std::size_t>(font_file.Size()));
            return font_file.ReadExact(0, startup_font);
        }
#endif
        return shipping::ReadFont(*shipped_content, shipping::ImageInfo(), startup_font);
    }();
    if (!font_result)
    {
        record_thread_failure(font_result);
        return;
    }
    renderer_config.font_bytes = startup_font;
    renderer_config.display_output = initial_native_output;
    renderer_config.task_system = &task_system;
    renderer_config.window = window.Handle();
#ifdef HS_DEVELOPMENT_TOOLS
    renderer_config.warp = config.warp;
    renderer_config.validation = validation_enabled;
    renderer_config.gpu_validation = config.gpu_validation;
#else
    renderer_config.warp = false;
    renderer_config.validation = false;
    renderer_config.gpu_validation = false;
#endif
    renderer_config.surface_frontend = config.surface_frontend.value_or(SurfaceFrontend::VisibilityBuffer);
    if (config.geometry_frontend) renderer_config.geometry_frontend = *config.geometry_frontend;
#ifdef HS_DEVELOPMENT_TOOLS
    renderer_config.capture_timing_stream = config.capture_diagnostics;
    renderer_config.capture_gpu_timings = config.capture_gpu_timings;
    renderer_config.capture_translucency_diagnostics = config.capture_translucency_diagnostics;
    renderer_config.translucency_diagnostics_mode = config.translucency_diagnostics_mode;
#else
    renderer_config.capture_timing_stream = false;
    renderer_config.capture_gpu_timings = false;
    renderer_config.capture_translucency_diagnostics = false;
#endif
    renderer_config.frame_generation_allowed = false;
    renderer_config.interpolate = realtime;
#ifdef HS_DEVELOPMENT_TOOLS
    const bool devtools_visible = !config.smoke && config.skill_vfx_capture >= kCombatSkillCount;
    renderer_config.devtools_visible = devtools_visible;
#else
    renderer_config.devtools_visible = false;
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    renderer_config.barrier_mode = config.barrier_mode;
#else
    renderer_config.barrier_mode = BarrierMode::Automatic;
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    renderer_config.artifact_directory = artifact_directory;
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    if (prepared_content.generation)
    {
        renderer_config.product_paths = prepared_content.generation->product_paths;
        renderer_config.product_digests = prepared_content.generation->product_digests;
    }
#endif
    renderer_config.content_generation_id = deployment_id;
    renderer_config.content_generation_lease = content_owner;
    renderer_config.packed_content = shipped_content;
    if (shipped_content) renderer_config.UseRendererCatalog(prepared_content.renderer);

#ifdef HS_DEVELOPMENT_TOOLS
    const auto renderer_startup_begin = capture_clock ? capture_clock() : 0;
#endif
    auto initialized = renderer.Initialize(std::move(renderer_config));
#ifdef HS_DEVELOPMENT_TOOLS
    const auto renderer_startup_ticks = capture_clock
        ? runtime_detail::PerformanceLogState::ElapsedTicks(renderer_startup_begin, capture_clock()) : 0;
    if (capture_clock)
        if (auto written = WriteRendererStartup(artifact_directory / "renderer_startup.json",
                renderer_startup_ticks * capture_microseconds, audio_startup_ticks * capture_microseconds, initialized.Succeeded(),
                renderer.GetStartupTimings(), renderer.GetPipelineCacheStats()); !written)
            record_thread_failure(written);
#endif
    std::vector<std::byte>().swap(startup_font);
    if (!initialized)
    {
        record_thread_failure(initialized);
        return;
    }
    GraphicsSettings active_graphics = startup_graphics;
    SettingsData active_renderer_settings = initial_renderer_settings;
    GraphicsDisplayId active_native_output = initial_native_output;
    std::uint64_t active_settings_generation{};
    const auto restore_renderer_settings = [&] {
        GraphicsDisplayId restored_output;
        if (auto resolved = ResolveGraphicsDisplayOutput(window.Handle(),
                                                         active_native_output,
                                                         restored_output); !resolved)
            return resolved;
        auto restored = renderer.Resize(active_renderer_settings.width, active_renderer_settings.height);
        if (restored) restored = renderer.RequestGraphicsSettings(
            GraphicsSettingsRequest{active_settings_generation,
                GraphicsSettingsRequestCause::Recovery, active_graphics, restored_output});
        if (restored) active_native_output = std::move(restored_output);
        return restored;
    };
#ifdef HS_DEVELOPMENT_TOOLS
    std::ofstream graphics_settings_file;
    std::optional<runtime_detail::DiagnosticLog> graphics_settings_lines;
    std::uint64_t graphics_config_revision{};
    std::string graphics_config_signature;
    if (config.capture_diagnostics)
    {
        graphics_settings_file.open(artifact_directory / "graphics_settings.csv", std::ios::binary);
        if (!graphics_settings_file)
            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                "Could not initialize graphics settings capture."));
        graphics_settings_lines.emplace(graphics_settings_file, true,
            "config_revision,settings_generation,setting_id,key,requested,effective,requested_available,native_effective,native_reason\n");
    }
#endif
    bool execution_receipt_pending{true};
    const auto publish_graphics_receipt = [&]() {
        execution_receipt_pending = true;
        const auto canonical = renderer.GetGraphicsSettingsStatus();
        const auto receipt = RendererGraphicsReceipt(renderer, active_graphics, active_settings_generation,
            canonical, static_cast<HWND>(window.Handle()), validation_enabled);
        channels.renderer_graphics_ui.store(receipt, std::memory_order_release);
        channels.NotifyMain();
#ifdef HS_DEVELOPMENT_TOOLS
        if (graphics_settings_lines)
        {
            std::vector<std::string> rows;
            std::string signature = std::format("{}\n", active_settings_generation);
            for (const auto &descriptor : GraphicsSettingDescriptors())
            {
                const auto requested = GraphicsSettingToken(active_graphics, descriptor.id);
                const auto effective = canonical.actual_applied_available
                    ? GraphicsSettingToken(canonical.actual_applied, descriptor.id) : std::string{};
                const auto choice = std::ranges::find_if(receipt->choices, [&](const auto &entry) {
                    return entry.setting == descriptor.id && entry.token == requested;
                });
                constexpr std::array capability_settings{SettingId::ReconstructionProvider,
                    SettingId::ReconstructionQuality, SettingId::FrameGenerationProvider,
                    SettingId::FrameGenerationMode, SettingId::FrameGenerationMultiplier,
                    SettingId::HdrMode, SettingId::LowLatency,
                    SettingId::AoMode, SettingId::GiMode, SettingId::ReflectionMode, SettingId::ShadowMode,
                    SettingId::AdaptiveShading};
                const bool capability_reported = std::ranges::find(capability_settings, descriptor.id) != capability_settings.end();
                const auto native = std::ranges::find(receipt->resolved, descriptor.id, &GraphicsUiStatus::setting);
                rows.push_back(std::format("{},{},{},{},{},{},{}\n",
                    static_cast<unsigned>(descriptor.id), runtime_detail::CsvField(descriptor.key),
                    runtime_detail::CsvField(requested), runtime_detail::CsvField(effective),
                    !capability_reported || choice == receipt->choices.end() ? -1 : choice->available ? 1 : 0,
                    runtime_detail::CsvField(native == receipt->resolved.end() ? std::string_view{} : native->effective),
                    runtime_detail::CsvField(native == receipt->resolved.end() ? std::string_view{} : native->reason)));
                signature += rows.back();
            }
            if (signature != graphics_config_signature)
            {
                ++graphics_config_revision;
                graphics_config_signature = std::move(signature);
                for (const auto &row : rows)
                    graphics_settings_lines->Append(std::format("{},{},{}", graphics_config_revision,
                        active_settings_generation, row));
            }
        }
#endif
    };
    publish_graphics_receipt();
    auto previous_ui_presentation = renderer.GetPresentationStatus();
    auto previous_receipt_phase = channels.session_phase.load(std::memory_order_acquire);
    bool settings_was_open{};
#ifdef HS_DEVELOPMENT_TOOLS
    std::uint64_t telemetry_completed_frame{};
#endif
    startup_ready.Publish();

    auto active_frame_cap = initial_renderer_settings.frame_cap;
    auto active_borderless = initial_renderer_settings.borderless;
    auto active_vfx_quality = active_graphics.particle_quality == GraphicsQuality::Low
        ? VfxQuality::Low
        : active_graphics.particle_quality == GraphicsQuality::Medium
            ? VfxQuality::Medium : VfxQuality::High;
    bool renderer_settings_suspended{};

#if defined(HS_DEVELOPMENT_TOOLS)
    PreviewEditValues preview_edit;
    preview_edit.enabled = config.character_preview;
    std::optional<runtime_detail::AssetTestRoom> asset_test_room;
    if (config.test_room) asset_test_room.emplace(renderer.GetCharacterAnimationClips(),
        renderer.GetLegacyCharacterAnimationClips(), vfx_image);
    double room_time{};
    Tick room_previous_display_tick{};
    std::chrono::nanoseconds room_previous_simulation_time{};
    bool room_paused{};
    auto room_previous_clock = std::chrono::steady_clock::now();
    bool room_capture{};
    std::uint64_t room_capture_index{};
    const auto room_capture_session = std::chrono::system_clock::now().time_since_epoch().count();
    std::uint64_t room_session = 0x7100000000000001ull;
    Sequence room_revision{};
    std::vector<PreviewStationLabel> room_labels;
    std::vector<std::size_t> capture_stations;
    std::optional<std::size_t> captured_station;
    Tick captured_station_start{};
    const auto prepare_room_catalog = [&]() -> Result {
        if (!asset_test_room) return Result::Success();
        if (config.test_room_capture && (*config.test_room_capture == 0 ||
            *config.test_room_capture > asset_test_room->entries.size()))
            return Result::Failure(ErrorCode::InvalidArgument, "hs_runtime",
                std::format("Test room station must be between 1 and {}.", asset_test_room->entries.size()));
        for (const auto &view : config.capture_plan)
        {
            if (!view.effect.value) break;
            const auto station = asset_test_room->FindEffect(view.effect);
            if (!station) return Result::Failure(ErrorCode::InvalidArgument, "hs_runtime",
                std::format("Capture view '{}' names an effect without a test room exhibit.", view.name));
            capture_stations.push_back(*station);
        }
        auto ground = std::make_shared<MeadowGroundQuery>();
        if (auto prepared = asset_test_room->PrepareGround(*ground); !prepared) return prepared;
        channels.room_ground.store(std::move(ground), std::memory_order_release);
        room_labels.clear();
        room_labels.reserve(asset_test_room->entries.size());
        std::string catalog = "station,group,label,x,y,z,capture_distance,duration\n";
        std::string catalog_row;
        constexpr std::array groups{"animation", "model", "vfx"};
        std::size_t index{};
        for (const auto &entry : asset_test_room->entries)
        {
            auto anchor = entry.position;
            anchor.y += .15f;
            room_labels.push_back({anchor, entry.name});
            catalog_row.clear();
            runtime_detail::AppendCsvValues(catalog_row, ++index);
            runtime_detail::AppendCsvText(catalog_row, groups[static_cast<std::size_t>(entry.group)]);
            runtime_detail::AppendCsvText(catalog_row, entry.name);
            runtime_detail::AppendCsvValues(catalog_row, entry.position.x, entry.position.y,
                entry.position.z, entry.capture_distance, entry.duration);
            catalog += catalog_row;
            catalog += '\n';
        }
        std::error_code directory_error;
        std::filesystem::create_directories(artifact_directory, directory_error);
        if (directory_error)
            return Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Cannot create test room capture directory.");
        std::ofstream output(artifact_directory / "test-room-catalog.csv", std::ios::binary | std::ios::trunc);
        output << catalog;
        output.close();
        if (!output)
            return Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Cannot write test room station catalog.");
        const auto title = std::format("Project HS gallery - {} simultaneous exhibits [right mouse: walk; Space: freeze; R: view; F12: capture]",
            asset_test_room->entries.size());
        const std::wstring wide(title.begin(), title.end());
        SetWindowTextW(window.Handle(), wide.c_str());
        return Result::Success();
    };
    if (auto catalog_result = prepare_room_catalog(); !catalog_result)
    { record_thread_failure(catalog_result); return; }
#endif
    RenderSnapshotExchange::Consumer snapshot_consumer(channels.snapshots);
    runtime_detail::VfxSessionState vfx_session;
    runtime_detail::PreparedPairFacts vfx_pair_facts;
    runtime_detail::VfxTypedFrameInputs typed_vfx;
        std::vector<VfxScreenInput> typed_screen;
    std::vector<VfxLightInput> typed_lights;
    std::vector<VfxEntitySurfaceCommand> typed_surfaces;
    std::vector<runtime_detail::VfxEntitySurfacePersistentCapture> surface_persistent;
    runtime_detail::VfxEventTraces vfx_traces;
    runtime_detail::VfxCombatDirector combat_director;
    combat_director.Prepare(vfx_image);
#ifdef HS_DEVELOPMENT_TOOLS
    const auto write_diagnostics_status = [&](std::string_view text) {
        std::ofstream status(artifact_directory / "diagnostics.json", std::ios::binary);
        status.write(text.data(), static_cast<std::streamsize>(text.size()));
        status.close();
        return !status.fail();
    };
    const bool status_started = !capture_diagnostics || write_diagnostics_status(
        "{\"complete\":false,\"reason\":\"running\"}\n");
    if (!status_started)
        record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
            "Could not initialize diagnostic status."));
    std::ofstream event_file;
    if (capture_diagnostics)
        event_file.open(artifact_directory / "events.ndjson", std::ios::binary);
    runtime_detail::DiagnosticLog event_lines(event_file, capture_diagnostics);
    std::ofstream performance_file, gpu_live_file;
    std::optional<runtime_detail::DiagnosticLog> performance_lines, gpu_live_lines;
    runtime_detail::PerformanceLogState performance_state;
    bool performance_ready_published{};
    std::uint64_t performance_frequency{};
    if (config.capture_diagnostics)
    {
        LARGE_INTEGER frequency{};
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                "Could not calibrate performance capture clock."));
        else
            performance_frequency = static_cast<std::uint64_t>(frequency.QuadPart);
        performance_file.open(artifact_directory / "performance.csv", std::ios::binary);
        if (!performance_file)
            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                "Could not initialize performance capture files."));
        performance_lines.emplace(performance_file, true,
            runtime_detail::FramePerformanceCsvHeader() + "\n");
        if (config.capture_gpu_timings)
        {
            gpu_live_file.open(artifact_directory / "gpu_live.csv", std::ios::binary);
            if (!gpu_live_file)
                record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                    "Could not initialize GPU timing capture."));
            gpu_live_lines.emplace(gpu_live_file, true,
                "completed_frame,view_id,critical_path_ms,critical_path_valid,fence_completed,pass_id,queue,nanoseconds,measured,timestamp_frequency,begin_qpc,end_qpc,qpc_frequency,clock_calibrated,pass_name,gpu_timings_valid,cpu_qpc_frequency,cpu_record_begin_qpc,cpu_record_end_qpc,cpu_record_valid,cpu_provider_submit_begin_qpc,cpu_provider_submit_end_qpc,cpu_provider_submit_valid,frame_metric_kind,source_frame_sequence,is_generated_frame,source_ready_cadence_ms,calibration_valid,cadence_valid,gpu_backlog_proven,cadence_gap,cadence_exclusions_valid\n");
        }
    }
    bool gpu_drain_succeeded{true};
    std::string gpu_live_row, gpu_live_prefix, gpu_live_suffix;
    bool hero_drain_succeeded{true};
    std::unique_ptr<runtime_detail::TranslucencyDiagnosticsLog> hero_lines;
    if (config.capture_translucency_diagnostics)
    {
        hero_lines = std::make_unique<runtime_detail::TranslucencyDiagnosticsLog>(artifact_directory);
        if (hero_lines->Failed()) record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Could not initialize isolated Hero work capture."));
    }
    std::uint64_t invalid_gpu_frames{};
    const auto append_gpu_capture = [&](const GpuPassTimings &gpu) {
        if (!performance_state.AcceptGpuFrame(gpu.completed_frame_id, !gpu.passes.empty(), gpu.fence_completed)) return;
        if (!gpu.valid) ++invalid_gpu_frames;
        gpu_live_prefix.clear();
        runtime_detail::AppendCsvValues(gpu_live_prefix,
            gpu.completed_frame_id,
            gpu.view_id,
            gpu.critical_path_ms,
            static_cast<unsigned>(gpu.critical_path_valid),
            static_cast<unsigned>(gpu.fence_completed));
        gpu_live_suffix.clear();
        runtime_detail::AppendCsvText(gpu_live_suffix,
            gpu.metric_kind == GpuFrameTimingKind::ReferenceGraphSpan ? "reference_graph_span" :
                gpu.metric_kind == GpuFrameTimingKind::OutputDependencyInterval ? "output_dependency_interval" :
                gpu.metric_kind == GpuFrameTimingKind::SourceOutputReady ? "source_output_ready" : "unavailable");
        runtime_detail::AppendCsvValues(gpu_live_suffix,
            gpu.source_frame_sequence,
            static_cast<unsigned>(gpu.generated_frame), gpu.source_ready_cadence_ms,
            static_cast<unsigned>(gpu.calibration_valid), static_cast<unsigned>(gpu.cadence_valid),
            static_cast<unsigned>(gpu.gpu_backlog_proven), static_cast<unsigned>(gpu.cadence_gap),
            static_cast<unsigned>(gpu.cadence_exclusions_valid));
        gpu_live_suffix += '\n';
        for (const auto &pass : gpu.passes)
        {
            gpu_live_row = gpu_live_prefix;
            runtime_detail::AppendCsvValues(gpu_live_row,
                pass.pass_id,
                static_cast<unsigned>(pass.queue),
                pass.nanoseconds,
                static_cast<unsigned>(pass.measured),
                pass.timestamp_frequency,
                pass.begin_qpc,
                pass.end_qpc,
                pass.qpc_frequency,
                static_cast<unsigned>(pass.clock_calibrated));
            runtime_detail::AppendCsvText(gpu_live_row, pass.name);
            runtime_detail::AppendCsvValues(gpu_live_row,
                static_cast<unsigned>(gpu.valid),
                gpu.cpu_qpc_frequency,
                pass.cpu_record_begin_qpc,
                pass.cpu_record_end_qpc,
                static_cast<unsigned>(pass.cpu_record_valid),
                pass.cpu_provider_submit_begin_qpc,
                pass.cpu_provider_submit_end_qpc,
                static_cast<unsigned>(pass.cpu_provider_submit_valid));
            gpu_live_row += ',';
            gpu_live_row += gpu_live_suffix;
            gpu_live_lines->Append(gpu_live_row);
            if (&pass == gpu.passes.data())
            {
                const auto comma_count = std::count(gpu_live_suffix.begin(), gpu_live_suffix.end(), ',');
                gpu_live_suffix.assign(static_cast<std::size_t>(comma_count), ',');
                gpu_live_suffix += '\n';
            }
        }
    };
    const auto collect_gpu_capture = [&](bool drain) -> Result {
        if (gpu_live_lines)
        {
            std::vector<GpuPassTimings> completed;
            const auto collected = drain ? renderer.DrainGpuPassTimings(completed)
                                         : renderer.ConsumeCompletedGpuPassTimings(completed);
            if (!collected)
            {
                gpu_drain_succeeded = false;
                return collected;
            }
            for (const auto &gpu : completed) append_gpu_capture(gpu);
        }
        if (hero_lines)
        {
            try
            {
                std::vector<RendererTranslucencyDiagnosticsSample> samples;
                const auto captured = drain ? renderer.DrainTranslucencyDiagnostics(samples) : renderer.ConsumeCompletedTranslucencyDiagnostics(samples);
                if (!captured) { hero_drain_succeeded = false; return captured; }
                for (const auto &sample : samples) hero_lines->Append(sample);
                if (hero_lines->Failed()) return Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Hero work capture write failed.");
            }
            catch (const std::exception &error)
            {
                hero_drain_succeeded = false;
                return Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Hero work capture failed: " + std::string(error.what()));
            }
        }
        return Result::Success();
    };
#else
    const auto collect_gpu_capture = [](bool) { return Result::Success(); };
#endif
    const auto drain_gpu_capture = [&]() -> Result {
        return collect_gpu_capture(true);
    };
    bool frame_generation_allowed{};
    const auto set_frame_generation_allowed = [&](bool allowed) -> Result {
        if (frame_generation_allowed == allowed) return Result::Success();
        if (renderer.GetPresentationStatus().requested.mode != GraphicsFrameGenerationMode::Off)
            if (auto drained = drain_gpu_capture(); !drained) return drained;
        if (auto changed = renderer.SetFrameGenerationAllowed(allowed); !changed) return changed;
        frame_generation_allowed = allowed;
        publish_graphics_receipt();
        return Result::Success();
    };
    Tick last_tick{};
#ifdef HS_DEVELOPMENT_TOOLS
    std::uint64_t typed_vfx_unsupported_inputs{};
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    bool smoke_finished{};
    std::size_t capture_view{};
#endif
    bool resized{};
    const auto log_resize_failure = [&](const Result &failure) {
#ifdef HS_DEVELOPMENT_TOOLS
        const auto message = std::format("Recoverable display resize failed: {}\n",
                                         failure.Message());
        log_error("resize_errors.log", message);
#else
        (void)failure;
#endif
    };
    runtime_detail::PreciseSleeper render_sleeper;
    auto next_frame = std::chrono::steady_clock::now();
#ifdef HS_DEVELOPMENT_TOOLS
    std::uint64_t previous_capture_log_ticks{};
    std::string performance_row;
    RendererFrameCapture frame_capture;
#endif
    RendererFrameResult frame;
    for (;;)
    {
#ifdef HS_DEVELOPMENT_TOOLS
        const auto loop_start_qpc = performance_lines ? ReadDiagnosticQpc() : 0;
#endif
        GraphicsSettingsCommitRequest renderer_settings;
        bool apply_renderer_settings{};
        while (channels.renderer_settings.TryPop(renderer_settings))
            apply_renderer_settings = true;
        NativeWindowMessage window_message;
        bool display_receipt_changed{};
        while (channels.window_messages.TryPop(window_message))
        {
            renderer.HandleWindowMessage(window_message);
            display_receipt_changed |= window_message.message == WM_DISPLAYCHANGE;
        }
        if (display_receipt_changed) publish_graphics_receipt();
        ResizeCommand resize;
        const bool has_resize = channels.resize_commands.TryPop(resize);
        if (apply_renderer_settings || has_resize)
            if (auto drained = drain_gpu_capture(); !drained)
            {
                record_thread_failure(drained);
                break;
            }
        auto resize_error = ErrorCode::None;
        if (has_resize)
        {
            if (auto resize_result = renderer.Resize(resize.width, resize.height);
                !resize_result)
            {
                if (resize_result.Code() != ErrorCode::TaskFailed)
                {
                    record_thread_failure(resize_result);
                    break;
                }
                log_resize_failure(resize_result);
                resize_error = resize_result.Code();
            }
            else if (!apply_renderer_settings)
            {
                active_renderer_settings.width = resize.width;
                active_renderer_settings.height = resize.height;
                publish_graphics_receipt();
            }
        }
        if (apply_renderer_settings)
        {
            const auto &effective = renderer_settings.effective;
            bool display_target_changed{};
            if (resize_error == ErrorCode::None &&
                effective.borderless != active_borderless)
            {
                if (auto resize_result = renderer.Resize(effective.width,
                                                          effective.height);
                    !resize_result)
                {
                    if (resize_result.Code() != ErrorCode::TaskFailed)
                    {
                        record_thread_failure(resize_result);
                        break;
                    }
                    log_resize_failure(resize_result);
                    resize_error = resize_result.Code();
                }
                else
                    active_borderless = effective.borderless;
            }
            auto settings_error = resize_error;
            if (settings_error == ErrorCode::None)
            {
                auto next_graphics = renderer_settings.graphics_until_ack ? *renderer_settings.graphics_until_ack : active_graphics;
                GraphicsDisplayId next_native_output;
                display_target_changed = next_graphics.display_output.value != "auto" &&
                    next_graphics.display_output != active_native_output;
                auto applied = ResolveGraphicsDisplayOutput(window.Handle(),
                                                            next_graphics.display_output,
                                                            next_native_output);
                if (applied)
                {
                    display_target_changed = next_native_output != active_native_output;
                    applied = renderer.RequestGraphicsSettings(
                        GraphicsSettingsRequest{renderer_settings.generation,
                            renderer_settings.cause, next_graphics, next_native_output});
                }
                settings_error = applied.Code();
                if (applied)
                {
                    active_graphics = std::move(next_graphics);
                    active_native_output = std::move(next_native_output);
                    active_settings_generation = renderer_settings.generation;
                    active_renderer_settings = effective;
                    if (renderer_settings.cause == GraphicsSettingsRequestCause::Recovery)
                        renderer_settings_suspended = false;
                    active_frame_cap = effective.frame_cap;
                    active_vfx_quality = active_graphics.particle_quality == GraphicsQuality::Low
                        ? VfxQuality::Low
                        : active_graphics.particle_quality == GraphicsQuality::Medium
                            ? VfxQuality::Medium : VfxQuality::High;
                    publish_graphics_receipt();
                }
                else
                {
                    if (display_target_changed)
                        renderer_settings_suspended = true;
                    else
                    {
                        auto restored = restore_renderer_settings();
                        if (!restored) { record_thread_failure(restored); break; }
                        active_borderless = active_renderer_settings.borderless;
                        publish_graphics_receipt();
                    }
                }
            }
            if (!channels.renderer_settings_acks.TryPush(
                    {renderer_settings.generation, settings_error}))
            {
                record_thread_failure(Result::Failure(
                    ErrorCode::InvalidState, "hs_runtime",
                    "Renderer settings acknowledgment queue capacity exceeded."));
                break;
            }
            channels.NotifyMain();
        }

        if (!config.smoke && channels.resize_commands.Minimized() &&
            !channels.stop_requested.load(std::memory_order_acquire))
            std::this_thread::sleep_for(kMinimizedFrameInterval);
        const bool active_gameplay = AllowGameplayFrameGeneration(static_cast<SessionPhase>(
            channels.session_phase.load(std::memory_order_acquire)));
        if (auto policy = set_frame_generation_allowed(active_gameplay); !policy)
        { record_thread_failure(policy); break; }
        const bool has_current_snapshot = !renderer_settings_suspended && snapshot_consumer.AcquireLatest().has_current;
        std::uint64_t input_token{};
#ifdef HS_DEVELOPMENT_TOOLS
        const auto latency_begin_qpc = performance_lines ? ReadDiagnosticQpc() : 0;
        std::uint64_t input_wait_ticks{}, simulation_wait_ticks{};
#endif
        if (has_current_snapshot)
            if (auto begun = renderer.BeginInputFrame(input_token); !begun)
            { record_thread_failure(begun); break; }
#ifdef HS_DEVELOPMENT_TOOLS
        const auto latency_begin_ticks = performance_lines
            ? runtime_detail::PerformanceLogState::ElapsedTicks(latency_begin_qpc, ReadDiagnosticQpc()) : 0;
#endif
        auto current_presentation = renderer.GetPresentationStatus();
        const bool native_latency = current_presentation.low_latency_active;
        if (current_presentation.effective_provider != previous_ui_presentation.effective_provider ||
            current_presentation.active_mode != previous_ui_presentation.active_mode ||
            current_presentation.maximum_multiplier != previous_ui_presentation.maximum_multiplier ||
            current_presentation.low_latency_active != previous_ui_presentation.low_latency_active ||
            current_presentation.availability != previous_ui_presentation.availability ||
            current_presentation.fallback_reason != previous_ui_presentation.fallback_reason)
        {
            previous_ui_presentation = std::move(current_presentation);
            publish_graphics_receipt();
        }
        const bool has_native_snapshot = native_latency && has_current_snapshot;
        if (native_latency && has_native_snapshot && config.smoke)
        {
            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                "Native input latency requires actual window input; smoke playback has stopped that input source."));
            break;
        }
        native_input_frame.SetEnabled(native_latency && has_native_snapshot);
        if (native_latency && has_native_snapshot)
        {
            const auto token = input_token;
            if (!native_input_frame.RequestInput(token))
            {
                if (!channels.stop_requested.load(std::memory_order_acquire))
                    record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Native input frame request violated its acknowledged token order."));
                break;
            }
#ifdef HS_DEVELOPMENT_TOOLS
            const auto input_wait_begin = performance_lines ? ReadDiagnosticQpc() : 0;
#endif
            if (!native_input_frame.WaitInput(token)) break;
#ifdef HS_DEVELOPMENT_TOOLS
            if (performance_lines) input_wait_ticks = runtime_detail::PerformanceLogState::ElapsedTicks(input_wait_begin, ReadDiagnosticQpc());
#endif
            if (auto sampled = renderer.InputSampled(token); !sampled) { record_thread_failure(sampled); break; }
            if (!native_input_frame.RequestSimulation(token))
            {
                if (!channels.stop_requested.load(std::memory_order_acquire))
                    record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Native simulation request did not match acknowledged input."));
                break;
            }
#ifdef HS_DEVELOPMENT_TOOLS
            const auto simulation_wait_begin = performance_lines ? ReadDiagnosticQpc() : 0;
#endif
            if (!native_input_frame.WaitSimulation(token)) break;
#ifdef HS_DEVELOPMENT_TOOLS
            if (performance_lines) simulation_wait_ticks = runtime_detail::PerformanceLogState::ElapsedTicks(simulation_wait_begin, ReadDiagnosticQpc());
#endif
            if (auto simulated = renderer.SimulationCompleted(token); !simulated) { record_thread_failure(simulated); break; }
        }
        auto snapshots = AcquireSnapshotThenDrainEvents(
            snapshot_consumer, vfx_session.raw_events, channels.presentation_events, [&](const PresentationEvent &event) {
#ifdef HS_DEVELOPMENT_TOOLS
            if (capture_diagnostics) event_lines.Append(
                std::format("{{\"sequence\":{},\"tick\":{},\"kind\":{},"
                            "\"asset\":{},\"position\":[{},{},{}]}}\n",
                            event.sequence, event.tick, static_cast<unsigned>(event.kind),
                            event.asset.value, event.position.x, event.position.y,
                            event.position.z));
#else
            (void)event;
#endif
        });
        if (renderer_settings_suspended)
        {
            if (channels.stop_requested.load(std::memory_order_acquire) &&
                channels.simulation_done.load(std::memory_order_acquire))
                break;
            std::this_thread::yield();
            continue;
        }
        if (snapshots.has_current &&
            (!config.smoke_render_lockstep ||
             snapshots.current.header.tick > rendered_tick.load(std::memory_order_acquire)))
        {
#if defined(HS_DEVELOPMENT_TOOLS)
            const Tick source_snapshot_tick = snapshots.current.header.tick;
            const std::uint64_t source_snapshot_session = snapshots.current.header.session_id;
            if (asset_test_room)
            {
                const auto now = std::chrono::steady_clock::now();
                const auto actions = window.ConsumeTestRoomActions();
                if (actions & 1u) room_paused = !room_paused;
                room_capture = (actions & 4u) != 0;
                if (config.test_room_capture)
                {
                    const auto station = capture_stations.empty() ? *config.test_room_capture - 1
                        : capture_stations[std::min(capture_view, capture_stations.size() - 1)];
                    if (captured_station != station)
                    {
                        if (captured_station) ++room_session;
                        captured_station = station;
                        captured_station_start = source_snapshot_tick;
                        asset_test_room->RestartCycles();
                    }
                    room_time = (static_cast<double>(source_snapshot_tick - captured_station_start) -
                        static_cast<double>(kTestRoomCaptureLeadTicks)) / 60.0;
                }
                else if (!room_paused)
                    room_time += std::chrono::duration<double>(now - room_previous_clock).count();
                room_previous_clock = now;
                const double display_seconds = captured_station ? static_cast<double>(source_snapshot_tick) / 60.0 : room_time;
                snapshots.current.header.tick = captured_station ? source_snapshot_tick : 1 + static_cast<Tick>(room_time * 60.0);
                snapshots.current.header.simulation_time = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::duration<double>(display_seconds));
                if (snapshots.has_previous)
                {
                    snapshots.previous.header.tick = room_previous_display_tick ? room_previous_display_tick : snapshots.current.header.tick;
                    snapshots.previous.header.simulation_time = room_previous_display_tick
                        ? room_previous_simulation_time : snapshots.current.header.simulation_time;
                }
                room_previous_display_tick = snapshots.current.header.tick;
                room_previous_simulation_time = snapshots.current.header.simulation_time;
                snapshots.current.header.session_id = room_session;
                if (snapshots.has_previous) snapshots.previous.header.session_id = room_session;
                asset_test_room->Prepare(room_time, snapshots.current.header.tick, snapshots, captured_station);
                snapshots.ui_frame.reset();
                if (room_paused) snapshots.current.header.clock.mode = RenderClockMode::Frozen;
                snapshots.current.header.dynamic_pair_revision = ++room_revision;
                if (snapshots.has_previous) snapshots.previous.header.dynamic_pair_revision = room_revision > 1 ? room_revision - 1 : room_revision;
            }
#endif
            const auto &current_snapshot = snapshots.current;
            const auto sample_time = std::chrono::steady_clock::now();
            const auto sample_alpha = RenderSnapshotInterpolation(snapshots, sample_time, realtime);
            const double display_tick = static_cast<double>(current_snapshot.header.tick) -
                (snapshots.has_previous && sample_alpha < 1.0f ? 1.0 - sample_alpha : 0.0);
            if (vfx_session.Synchronize(current_snapshot.header.session_id))
            {
                vfx_traces.Clear();
                combat_director.Clear();
            }
            const auto &ready_batch = vfx_session.raw_events.Prepare(
                current_snapshot.header.tick, vfx_session.session_id);
            if (config.resize_test && !resized &&
                snapshots.current.header.tick >= config.maximum_ticks / 2)
            {
                if (auto drained = drain_gpu_capture(); !drained)
                {
                    record_thread_failure(drained);
                    break;
                }
                if (auto resize_result =
                        renderer.Resize(config.width + 64, config.height + 36);
                    !resize_result)
                {
                    record_thread_failure(resize_result);
                    break;
                }
                resized = true;
            }
            DevToolsFrameData devtools{};
#if defined(HS_DEVELOPMENT_TOOLS)
            if (devtools_visible)
            {
                devtools.worker_count = static_cast<std::uint32_t>(task_system.WorkerCount());
                devtools.input_queue_depth = static_cast<std::uint32_t>(channels.action_edges.Size());
                devtools.presentation_queue_depth = static_cast<std::uint32_t>(channels.presentation_events.Size());
                devtools.resize_queue_depth = static_cast<std::uint32_t>(channels.resize_commands.Size());
                devtools.debug_queue_depth = static_cast<std::uint32_t>(channels.debug_commands.Size());
                devtools.dropped_input = channels.dropped_input_edges.load(std::memory_order_relaxed);
                devtools.dropped_presentation = channels.dropped_presentation_events.load(std::memory_order_relaxed);
            }
            devtools.preview = preview_edit;
            devtools.test_room = asset_test_room.has_value();
            devtools.station_labels = room_labels;
            if (config.smoke_render_lockstep)
                devtools.delta_seconds =
                    std::chrono::duration<float>(FixedStepClock::kFixedStep).count();
            devtools.wait_for_streaming = config.smoke_render_lockstep;
#endif
            const auto current_vfx = snapshots.has_current
                ? snapshots.current.persistent_vfx
                : std::span<const PersistentVfxVisual>{};
            const auto previous_vfx = snapshots.has_previous &&
                snapshots.previous.header.session_id == snapshots.current.header.session_id
                ? snapshots.previous.persistent_vfx
                : std::span<const PersistentVfxVisual>{};
            vfx_pair_facts.Prepare({
                .session_id = snapshots.current.header.session_id,
                .previous_publication = snapshots.has_previous
                    ? snapshots.previous.header.dynamic_pair_revision
                    : Sequence{},
                .current_publication = snapshots.current.header.dynamic_pair_revision},
                previous_vfx, current_vfx, snapshots.current.instances,
                snapshots.current.captured_instances);
            const runtime_detail::VfxOwnerFrame vfx_owners{current_vfx, previous_vfx, vfx_pair_facts,
                snapshots.current.header.tick, display_tick, sample_alpha};
            typed_vfx.Clear();
            runtime_detail::AppendEventInputs(vfx_image, ready_batch.events, typed_vfx);
#if defined(HS_DEVELOPMENT_TOOLS)
            if (!asset_test_room)
#endif
                runtime_detail::AppendOwnerInputs(vfx_image, vfx_owners, typed_vfx);
            vfx_traces.Append(vfx_image, ready_batch.events, snapshots.current.header.tick, display_tick, typed_vfx.persistent);
#if defined(HS_DEVELOPMENT_TOOLS)
            const bool in_test_room = asset_test_room.has_value();
            if (asset_test_room)
                asset_test_room->AppendInputs(vfx_image, room_time,
                    snapshots.current.header.tick, typed_vfx,
                    snapshots.current.instances.empty() ? Float3{} : snapshots.current.instances.front().position,
                    captured_station);
#else
            constexpr bool in_test_room = false;
#endif
            if (const auto tick = static_cast<double>(current_snapshot.header.tick); combat_director.BowTick() != tick)
            {
                std::optional<runtime_detail::VfxCombatDirector::BowPose> bow;
                const auto archer = std::ranges::find(current_snapshot.instances, RenderMesh::Archer, &RenderInstance::mesh);
                if (!in_test_room && archer != current_snapshot.instances.end())
                {
                    const auto index = static_cast<std::uint32_t>(archer - current_snapshot.instances.begin());
                    const auto pose = std::ranges::find(current_snapshot.poses, index, &AnimationPoseRef::instance_index);
                    if (const auto sampled = renderer.SampleBowPose(*archer,
                            pose == current_snapshot.poses.end() ? nullptr : &*pose))
                        bow = {sampled->grip, sampled->direction};
                }
                combat_director.TrackBow(tick, bow);
            }
            combat_director.Consume(typed_vfx, static_cast<double>(snapshots.current.header.tick), display_tick, sample_alpha,
                [&](VfxEventInput &warning) { return runtime_detail::FollowWarningOwner(warning, vfx_owners); });
            combat_director.Build(display_tick);
            for (const auto &input : combat_director.SurfaceEvents())
                vfx_session.surfaces.push_back({.input = input});
            for (const auto &input : typed_vfx.events)
                if (vfx_image.IsScreenEffect(input.effect_handle))
                    vfx_session.screen_hits.push_back(input);
            vfx_session.raw_events.AcknowledgeActivation();

            const Tick surface_tick = snapshots.current.header.tick;
            const auto surface_instance = [&](std::uint64_t id) -> const RenderInstance * {
                if (const auto *instance = vfx_pair_facts.Instance(id, snapshots.current.instances))
                    return instance;
                if (sample_alpha < 1.0f && snapshots.has_previous)
                {
                    const auto found = std::find_if(snapshots.previous.instances.begin(), snapshots.previous.instances.end(),
                        [id](const auto &instance) { return instance.stable_id == id; });
                    if (found != snapshots.previous.instances.end()) return &*found;
                }
                return nullptr;
            };
            const auto terminal_phase = static_cast<SessionPhase>(
                channels.session_phase.load(std::memory_order_acquire));
            const auto terminal_tick = vfx_session.UpdateTerminalClock(
                surface_tick, terminal_phase, sample_time);
            const double death_current_tick = terminal_phase == SessionPhase::Victory || terminal_phase == SessionPhase::Defeat
                ? static_cast<double>(terminal_tick) : display_tick;
            std::erase_if(vfx_session.surfaces, [&](auto &surface) {
                const auto &input = surface.input;
                const auto *context = std::get_if<VfxContextPayload>(&input.payload);
                if (!context || context->owner_id == 0) return true;
                const bool death = vfx_image.FindEntitySurface(input.effect_handle)->outlives_body != 0;
                const double age = (death ? death_current_tick : display_tick) - static_cast<double>(input.event_tick);
                if (age >= static_cast<double>(vfx_image.Effect(input.effect_handle)->seconds) * 60.0) return true;
                if (surface.captured) return false;
                if (death)
                {
                    if (const auto *body = vfx_pair_facts.Capture(snapshots.current.header.session_id, input.sequence,
                            input.event_tick, context->owner_id, snapshots.current.captured_instances))
                    {
                        surface.instance = body->instance;
                        surface.animation_pose = body->animation_pose;
                        surface.captured = surface.has_animation_pose = true;
                    }
                }
                else if (const auto *body = surface_instance((2ull << 60) | context->owner_id))
                {
                    surface.instance = *body;
                    surface.captured = true;
                }
                return false;
            });
            surface_persistent.clear();
            for (const auto &input : combat_director.SurfaceStates())
            {
                const auto *entity = std::get_if<VfxEntityPayload>(&input.payload);
                if (!entity) continue;
                const auto *actual = surface_instance(entity->render_instance_id);
                const auto *visual = vfx_pair_facts.Current(
                    input.stable_id, PersistentVfxKind::BossPhaseTransition, current_vfx);
                if (!visual || visual->status_episode_generation != input.status_episode_generation)
                    visual = vfx_pair_facts.Previous(
                        input.stable_id, PersistentVfxKind::BossPhaseTransition, previous_vfx);
                if (visual && visual->status_episode_generation != input.status_episode_generation)
                    visual = nullptr;
                if (actual && visual)
                    surface_persistent.push_back({input, *actual, visual->active_tick, visual->expires});
            }
            typed_surfaces.clear();
            runtime_detail::AppendVfxTypedEntitySurfaceCommands(vfx_image,
                vfx_session.surfaces, surface_persistent, active_vfx_quality, display_tick,
                death_current_tick, typed_surfaces);
#ifdef HS_DEVELOPMENT_TOOLS
            if (capture_diagnostics) typed_vfx_unsupported_inputs += typed_vfx.unsupported_input_count;
#endif
            std::erase_if(vfx_session.screen_hits, [&](const VfxEventInput &input) {
                return (display_tick - static_cast<double>(input.event_tick)) / 60.0 >= vfx_image.Effect(input.effect_handle)->seconds;
            });
            runtime_detail::BuildVfxTypedScreenCommands(vfx_image, vfx_session.screen_hits, typed_vfx.persistent,
                current_snapshot.header.tick, display_tick, vfx_session.low_health_pulse, typed_screen);
#if defined(HS_DEVELOPMENT_TOOLS)
            if (asset_test_room)
                std::erase_if(typed_screen, [&](const VfxScreenInput &input) {
                    const auto identity = input.event_sequence ? input.event_sequence : input.owner_id;
                    const auto domain = identity >> 60;
                    if (domain != 6 && domain != 7) return false;
                    const auto station = static_cast<std::size_t>((identity >> 32) & 0xfffff);
                    return station == 0 || asset_test_room->active_screen_station != station - 1;
                });
#endif
            typed_lights.assign(combat_director.Lights().begin(), combat_director.Lights().end());
#ifdef HS_DEVELOPMENT_TOOLS
            const auto render_start_qpc = performance_lines ? ReadDiagnosticQpc() : 0;
#endif
#ifdef HS_DEVELOPMENT_TOOLS
            std::uint64_t render_cpu_begin{};
            const bool render_cpu_available = performance_lines && ReadRenderThreadCpuTicks(render_cpu_begin);
#endif
            auto package_snapshots = snapshots;
            auto camera = InterpolateRenderCamera(snapshots, sample_alpha);
            const auto camera_kick = combat_director.CameraKick();
            camera.target = {camera.target.x + camera_kick.x, camera.target.y + camera_kick.y, camera.target.z + camera_kick.z};
#if defined(HS_DEVELOPMENT_TOOLS)
            runtime_detail::PreviewScene preview_scene;
            if (!asset_test_room) preview_scene.Prepare(config, preview_edit, package_snapshots);
            if (asset_test_room && captured_station)
            {
                const auto &subject = asset_test_room->entries[*captured_station];
                camera.target = subject.position;
                camera.target.y += runtime_detail::PreviewScene::TargetHeight(subject.mesh);
                camera.distance = subject.capture_distance;
                camera.yaw_degrees = 180.0f; camera.pitch_degrees = 25.0f;
            }
            const auto *preview_camera = capture_view < config.capture_plan.size()
                ? &config.capture_plan[capture_view].camera
                : config.preview_camera ? &*config.preview_camera : nullptr;
            camera = runtime_detail::PreviewScene::Camera(config, preview_camera, preview_edit, camera);
#endif
            const auto *displayed_ui =
#if defined(HS_DEVELOPMENT_TOOLS)
                asset_test_room || preview_camera ? nullptr :
#endif
                snapshots.ui_frame.get();
            RenderPackage render_input{
                .camera = camera,
                .snapshots = package_snapshots,
                .vfx = {
                    .emitters = combat_director.Emitters(),
                    .lights = typed_lights,
                    .screen = typed_screen,
                    .entity_surfaces = typed_surfaces,
                },
                .devtools = devtools,
                .ui_draw_content = displayed_ui && displayed_ui->draw_content
                    ? displayed_ui->draw_content : EmptyUiDrawContent(),
                .ui_packet_generation = displayed_ui ? displayed_ui->generation : 0,
                .display_sample = RenderDisplaySample{sample_time, sample_alpha},
            };
#if defined(HS_DEVELOPMENT_TOOLS)
            if (config.slime_family_preview_count)
            {
                render_input.vfx.emitters = {};
                render_input.vfx.lights = {};
            }
            std::vector<VfxEntitySurfaceCommand> preview_surfaces;
            if (config.slime_family_preview_count || config.monster_preview_asset < kEnemyArchetypeCount || config.environment_preview)
            {
                for (const auto &surface : typed_surfaces)
                    if (std::ranges::any_of(package_snapshots.current.instances, [&](const auto &instance) {
                        return instance.stable_id == surface.render_instance_id;
                    })) preview_surfaces.push_back(surface);
                render_input.vfx.entity_surfaces = preview_surfaces;
            }
#endif
            if (!AllowGameplayFrameGeneration(static_cast<SessionPhase>(channels.session_phase.load(std::memory_order_acquire))))
                if (auto policy = set_frame_generation_allowed(false); !policy)
                { record_thread_failure(policy); break; }
#ifdef HS_DEVELOPMENT_TOOLS
            const auto frame_config_revision = graphics_config_revision;
            const auto frame_settings_generation = active_settings_generation;
            const auto rendered = capture_diagnostics ? renderer.Render(render_input, frame, frame_capture)
                                                      : renderer.Render(render_input, frame);
            preview_edit = frame.preview;
#else
            const auto rendered = renderer.Render(render_input, frame);
#endif
            const auto receipts = runtime_detail::AcceptRendererReceipts(frame,
                channels.ui_packets, snapshots.ui_frame,
                snapshots.current.header.session_id);
#ifdef HS_DEVELOPMENT_TOOLS
            if (receipts.ui_receipt_rejected)
                OutputDebugStringA("Presented UI receipt did not match the retained packet; prior accepted frame retained.\n");
#endif
            if (!rendered)
            {
                record_thread_failure(rendered);
                break;
            }
#if defined(HS_DEVELOPMENT_TOOLS)
            if (room_capture)
            {
                room_capture = false;
                if (auto captured_room = renderer.Capture({.path = artifact_directory /
                        std::format("test-room-{}-{:05}.png", room_capture_session, ++room_capture_index)}); !captured_room)
                { record_thread_failure(captured_room); break; }
            }
            if (capture_view < config.capture_plan.size() &&
                source_snapshot_tick >= config.capture_plan[capture_view].tick)
            {
                const auto &view = config.capture_plan[capture_view++];
                if (auto captured = renderer.Capture({.path = artifact_directory / (view.name + ".png")}); !captured)
                { record_thread_failure(captured); break; }
            }
#endif
#if defined(HS_DEVELOPMENT_TOOLS)
            if (asset_test_room)
            {
                if (frame.identity.presentation_id != 0)
                    native_input_frame.PresentedSession(source_snapshot_session, source_snapshot_tick);
            }
            else
#endif
            if (frame.presented_ui_packet_generation)
                native_input_frame.PresentedSession(snapshots.current.header.session_id, frame.rendered_tick);
#ifdef HS_DEVELOPMENT_TOOLS
            if (performance_lines)
            {
                const auto render_end_qpc = ReadDiagnosticQpc();
                std::uint64_t render_cpu_end{};
                const bool render_thread_cpu_valid = render_cpu_available &&
                    ReadRenderThreadCpuTicks(render_cpu_end) && render_cpu_end >= render_cpu_begin;
                const double render_thread_cpu_us = render_thread_cpu_valid
                    ? static_cast<double>(render_cpu_end - render_cpu_begin) * 0.1 : 0.0;
                const auto qpc_microseconds = performance_frequency
                    ? 1'000'000.0 / static_cast<double>(performance_frequency) : 0.0;
                const auto &cpu = frame_capture.cpu_timings;
                const auto &gpu = renderer.LastCompletedGpuFrameTiming();
                const auto &diagnostic = renderer.LastRenderedFrameDiagnostics();
                const auto &memory = diagnostic.memory;
                const auto &queues = diagnostic.queues;
                const auto capture_log_begin = ReadDiagnosticQpc();
                performance_row.clear();
#define HS_FRAME_PERFORMANCE_FIELD(name, expression) \
                runtime_detail::AppendCsvValue(performance_row, expression);
#include "frame_performance_fields.inc"
#undef HS_FRAME_PERFORMANCE_FIELD
                performance_row += '\n';
                performance_lines->Append(performance_row);
                if (!performance_ready_published && (!config.capture_gpu_timings || (gpu.valid && gpu.fence_completed)))
                {
                    performance_ready_published = true;
                    if (!performance_lines->Flush())
                    {
                        record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                            "Could not publish GPU-ready performance capture."));
                        break;
                    }
                }
                if (auto collected = collect_gpu_capture(false); !collected)
                {
                    record_thread_failure(collected);
                    break;
                }
                const auto capture_log_end = ReadDiagnosticQpc();
                previous_capture_log_ticks = runtime_detail::PerformanceLogState::ElapsedTicks(
                    capture_log_begin, capture_log_end);
            }
#endif
            if (config.smoke_render_lockstep)
            {
                rendered_tick.store(
#ifdef HS_DEVELOPMENT_TOOLS
                    config.test_room_capture ? source_snapshot_tick :
#endif
                    snapshots.current.header.tick, std::memory_order_release);
#ifdef HS_DEVELOPMENT_TOOLS
                notify_smoke();
#endif
            }
            const auto receipt_phase = channels.session_phase.load(std::memory_order_acquire);
            if (execution_receipt_pending || receipt_phase != previous_receipt_phase)
            {
                publish_graphics_receipt();
                execution_receipt_pending = false;
                previous_receipt_phase = receipt_phase;
            }
            const auto settings_page = static_cast<UiPage>(channels.ui_page.load(std::memory_order_acquire));
            const auto settings_phase = static_cast<SessionPhase>(receipt_phase);
            const bool settings_open = (settings_phase == SessionPhase::MainMenu && settings_page == UiPage::MainMenuSettings) ||
                                       (settings_phase == SessionPhase::Paused && settings_page == UiPage::PauseSettings);
            if (settings_open && !settings_was_open) publish_graphics_receipt();
            settings_was_open = settings_open;
#ifdef HS_DEVELOPMENT_TOOLS
            if (settings_open && config.capture_diagnostics)
            {
                const auto diagnostics = renderer.GetDiagnostics();
                const auto receipt = channels.renderer_graphics_ui.load(std::memory_order_acquire);
                if (receipt && diagnostics.newest_presented_frame_id > telemetry_completed_frame)
                {
                    auto updated = std::make_shared<GraphicsSettingsUiModel>(*receipt);
                    UpdateGraphicsTelemetry(*updated, diagnostics, validation_enabled);
                    channels.renderer_graphics_ui.store(std::move(updated), std::memory_order_release);
                    channels.NotifyMain();
                    telemetry_completed_frame = diagnostics.newest_presented_frame_id;
                }
            }
#endif
            channels.rendered_frames.store(frame.frame, std::memory_order_release);
            channels.devtools_capture_mouse.store(frame.capture_mouse,
                                                   std::memory_order_release);
            channels.devtools_capture_keyboard.store(frame.capture_keyboard,
                                                      std::memory_order_release);
#ifdef HS_DEVELOPMENT_TOOLS
            if (frame.debug_command != 0)
            {
                (void)channels.debug_commands.TryPush(
                    {static_cast<DebugCommandKind>(frame.debug_command - 1),
                     frame.debug_value, frame.debug_secondary, {}});
            }
#endif
#if defined(HS_DEVELOPMENT_TOOLS)
            last_tick = config.test_room_capture ? source_snapshot_tick : frame.rendered_tick;
#else
            last_tick = frame.rendered_tick;
#endif
            if (active_frame_cap != 0 && realtime && !renderer.UsesNativeFrameLimiter())
            {
                next_frame += std::chrono::nanoseconds(
                    1'000'000'000ull * renderer.OutputFramesPerRender() / std::clamp(active_frame_cap, 1u, 1000u));
                render_sleeper.SleepUntil(next_frame);
                if (std::chrono::steady_clock::now() > next_frame +
                                                               std::chrono::milliseconds(100))
                {
                    next_frame = std::chrono::steady_clock::now();
                }
            }

        }
        else
        {
#ifdef HS_DEVELOPMENT_TOOLS
            if (config.smoke_render_lockstep)
            {
                std::unique_lock lock(smoke_mutex);
                smoke_cv.wait(lock, [&] {
                    return channels.completed_tick.load(std::memory_order_acquire) >
                               rendered_tick.load(std::memory_order_acquire) ||
                        channels.stop_requested.load(std::memory_order_acquire) ||
                        channels.simulation_done.load(std::memory_order_acquire);
                });
            }
            else
#endif
            render_sleeper.SleepFor(std::chrono::milliseconds(1));
        }

#ifdef HS_DEVELOPMENT_TOOLS
        if (config.smoke && snapshots.has_current && !smoke_finished &&
            channels.simulation_done.load(std::memory_order_acquire) &&
            last_tick >= channels.completed_tick.load(std::memory_order_acquire))
        {
            if (config.capture_smoke_frame)
            {
                auto capture_name = config.smoke_capture_name;
                if (config.test_room_capture)
                    capture_name = std::format("test-room-station-{}-time-{:.3f}.png", *config.test_room_capture, config.test_room_time);
                else if (capture_name.empty())
                    capture_name = std::format("capture_tick_{}.png", last_tick);
                if (auto capture = renderer.Capture({.path = artifact_directory / capture_name});
                    !capture)
                {
                    record_thread_failure(capture);
                    break;
                }
                if (config.capture_diagnostics)
                    if (auto surfaces = renderer.Capture({.path = artifact_directory / "surfaces" / "surfaces.json",
                            .kind = CaptureKind::SurfaceDiagnostics}); !surfaces)
                    {
                        record_thread_failure(surfaces);
                        break;
                    }
                if (config.test_room_capture)
                {
                    std::ofstream receipt(artifact_directory / "test-room-capture.json", std::ios::binary | std::ios::trunc);
                    receipt << std::format(
                        "{{\"scene\":\"asset-test-room\",\"station\":{},\"requested_time_seconds\":{},\"effective_time_seconds\":{},\"generation\":\"{}\",\"image\":\"{}\"}}\n",
                        *config.test_room_capture, config.test_room_time, room_time, deployment_id, capture_name);
                    receipt.close();
                    if (!receipt)
                    { record_thread_failure(Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Cannot write test room capture receipt.")); break; }
                }
            }
            smoke_finished = true;
        }

        if (config.smoke && smoke_finished)
        {
            request_stop();
        }
#endif
        if (channels.stop_requested.load(std::memory_order_acquire) &&
            channels.simulation_done.load(std::memory_order_acquire) &&
            channels.presentation_events.Size() == 0)
        {
            break;
        }
    }

    native_input_frame.Cancel();
#ifdef HS_DEVELOPMENT_TOOLS
    const auto enhanced = renderer.UsesEnhancedBarriers();
    RendererTranslucencyDiagnosticsStatus hero_status;
    RendererLightingStatus::ShadowCacheStatus shadow_cache;
#endif
    // Shutdown releases the query readbacks, so the last in-flight captures are collected first.
    const auto shutdown_renderer = [&] {
        if (auto drained = drain_gpu_capture(); !drained) record_thread_failure(drained);
#ifdef HS_DEVELOPMENT_TOOLS
        if (config.capture_translucency_diagnostics) hero_status = renderer.TranslucencyDiagnosticsStatus();
        if (capture_diagnostics) shadow_cache = renderer.GetLightingStatus().shadow_cache;
#endif
        if (auto shutdown = renderer.Shutdown(); !shutdown) record_thread_failure(shutdown);
    };
    shutdown_renderer();
#ifdef HS_DEVELOPMENT_TOOLS
    if (config.capture_diagnostics)
    {
        const auto cache_stats = renderer.GetPipelineCacheStats();
        WriteText(artifact_directory / "pipeline_cache.json", std::format(
            "{{\"hits\":{},\"misses\":{},\"native_creates\":{},\"stores\":{},\"store_failures\":{},"
            "\"load_failures\":{},\"io_failures\":{},\"discarded_files\":{},\"unsupported_libraries\":{},"
            "\"uncached_mesh_creates\":{},\"root_registrations\":{},\"loaded_bytes\":{},\"serialized_bytes\":{},"
            "\"last_cache_hresult\":{},\"last_io_error\":{},"
            "\"key_build_ns\":{},\"key_build_max_ns\":{},\"library_load_ns\":{},\"library_load_max_ns\":{},"
            "\"native_create_ns\":{},\"native_create_max_ns\":{},\"library_store_ns\":{},\"library_store_max_ns\":{},"
            "\"serialize_ns\":{},\"cache_write_ns\":{},\"mutex_wait_ns\":{},\"mutex_wait_max_ns\":{},"
            "\"capture_timings\":{}}}\n",
            cache_stats.hits, cache_stats.misses, cache_stats.native_creates, cache_stats.stores,
            cache_stats.store_failures, cache_stats.load_failures, cache_stats.io_failures, cache_stats.discarded_files,
            cache_stats.unsupported_libraries, cache_stats.uncached_mesh_creates, cache_stats.root_registrations,
            cache_stats.loaded_bytes, cache_stats.serialized_bytes, cache_stats.last_cache_hresult, cache_stats.last_io_error,
            cache_stats.key_build_ns, cache_stats.key_build_max_ns, cache_stats.library_load_ns, cache_stats.library_load_max_ns,
            cache_stats.native_create_ns, cache_stats.native_create_max_ns, cache_stats.library_store_ns, cache_stats.library_store_max_ns,
            cache_stats.serialize_ns, cache_stats.cache_write_ns, cache_stats.mutex_wait_ns, cache_stats.mutex_wait_max_ns, cache_stats.capture_timings));
    }
    const auto validation_errors = renderer.ValidationErrorCount();
    const auto validation_status = renderer.ValidationStatus();
    if (!validation_status.MessageCollectionValid())
    {
        record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
            "D3D12 validation message collection was incomplete."));
    }
    else if (validation_errors != 0)
    {
        record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_renderer_d3d12",
                                    std::format("{} validation errors.", validation_errors)));
    }

    if (capture_diagnostics)
    {
        const bool events_written = event_lines.Finish();
        const bool performance_written = !performance_lines || performance_lines->Finish();
        const bool gpu_live_written = !gpu_live_lines || gpu_live_lines->Finish();
        const bool graphics_settings_written = !graphics_settings_lines || graphics_settings_lines->Finish();
        bool hero_written = true;
#if defined(HS_DEVELOPMENT_TOOLS)
        if (hero_lines)
        {
            try { hero_written = hero_lines->Finish(hero_status, hero_drain_succeeded); }
            catch (const std::exception &) { hero_written = false; }
        }
#endif
        event_file.close();
        if (performance_lines) performance_file.close();
        if (gpu_live_lines) gpu_live_file.close();
        if (graphics_settings_lines) graphics_settings_file.close();
        const bool io_ok = events_written &&
            performance_written && gpu_live_written && graphics_settings_written && hero_written &&
            !event_file.fail() &&
            !performance_file.fail() && !gpu_live_file.fail() &&
            (!graphics_settings_lines || !graphics_settings_file.fail());
        const auto expected_gpu_frames = gpu_live_lines ? performance_lines->Records() : 0;
        const bool gpu_frame_coverage_complete = !gpu_live_lines ||
            performance_state.GpuFrameCoverageComplete(expected_gpu_frames);
        const bool complete = io_ok && gpu_drain_succeeded && gpu_frame_coverage_complete &&
            event_lines.Complete() &&
            (!performance_lines || performance_lines->Complete()) &&
            (!gpu_live_lines || gpu_live_lines->Complete()) &&
            (!graphics_settings_lines || graphics_settings_lines->Complete());
        const bool status_written = write_diagnostics_status(std::format(
            "{{\"schema\":1,\"mode\":\"{}\",\"complete\":{},\"io_failed\":{},"
            "\"event_records\":{},\"event_dropped\":{},"
            "\"performance_records\":{},\"gpu_live_records\":{},\"graphics_settings_records\":{},"
            "\"gpu_frames_written\":{},\"gpu_expected_frames\":{},\"gpu_last_frame\":{},\"gpu_timing_requested\":{},"
            "\"gpu_frame_coverage_complete\":{},\"gpu_drain_succeeded\":{},\"gpu_invalid_frames\":{}}}\n",
            "capture", complete ? "true" : "false",
            io_ok ? "false" : "true", event_lines.Records(), event_lines.Dropped(),
            performance_lines ? performance_lines->Records() : 0,
            gpu_live_lines ? gpu_live_lines->Records() : 0,
            graphics_settings_lines ? graphics_settings_lines->Records() : 0,
            performance_state.GpuFrames(), expected_gpu_frames, performance_state.LastGpuFrame(),
            gpu_live_lines ? "true" : "false",
            gpu_frame_coverage_complete ? "true" : "false", gpu_drain_succeeded ? "true" : "false", invalid_gpu_frames));
        if (!status_started || !status_written || !complete)
            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                "Diagnostic output incomplete: GPU frame coverage, metadata, write, flush or close failed."));
        WriteText(artifact_directory / "render.json",
                  std::format("{{\"enhanced_barriers\":{},\"validation_errors\":{},"
                              "\"validation_message_collection_attempted\":{},"
                              "\"validation_message_collection_hresult\":{},"
                              "\"last_tick\":{},"
                              "\"virtual_shadow_cpu_plan_prepared\":{},"
                              "\"typed_vfx_unsupported_inputs\":{}}}\n",
                              enhanced ? "true" : "false", validation_errors,
                              validation_status.message_collection_attempted ? "true" : "false",
                              validation_status.message_collection_hresult, last_tick,
                              shadow_cache.cpu_plan_prepared,
                              typed_vfx_unsupported_inputs));
    }
#endif
    }
    catch (const std::bad_alloc &)
    {
        record_thread_failure(Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Out of memory"));
    }
}

}

void RunRenderThread(runtime_detail::RenderThreadContext context, std::stop_token stop)
{
    const std::stop_callback on_owner_stop(stop, [&] {
        context.control.request_stop();
        context.control.finish_simulation();
    });
    RunRenderThreadBody(context);
}

}
