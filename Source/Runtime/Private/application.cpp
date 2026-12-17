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
#include <hs/presentation/ui_layout.hpp>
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
#include "render_thread.hpp"
#include "ui_command_admission.hpp"
#include "runtime_diagnostics.hpp"
#include "translucency_diagnostics_log.hpp"
#include "audio_session.hpp"
#include "vfx_catalog.hpp"
#include "vfx_typed_frame_adapter.hpp"
#include "vfx_typed_ground_commands.hpp"
#include "vfx_upgrade_dispatch.hpp"
#include "vfx_typed_light_commands.hpp"
#include "vfx_typed_distortion_commands.hpp"
#include "vfx_typed_decal_commands.hpp"
#include "vfx_typed_volume_commands.hpp"
#include "vfx_typed_screen_commands.hpp"
#include "vfx_typed_mesh_commands.hpp"
#include "vfx_typed_fresnel_commands.hpp"
#include "vfx_typed_ribbon_commands.hpp"
#include "vfx_typed_flash_commands.hpp"
#include "vfx_typed_mote_commands.hpp"
#include "vfx_typed_ballistic_commands.hpp"
#include "vfx_birth_admission.hpp"
#include "vfx_profile_admission.hpp"
#include "vfx_birth_retirement.hpp"
#include "vfx_visible_outputs.hpp"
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
#include <utility>
#include <vector>


namespace hs
{
namespace
{

using runtime_detail::GraphicsUiPhase;
using runtime_detail::SetThreadName;
using runtime_detail::SettingsConfirmButton;
using runtime_detail::SettingsStatusText;
using runtime_detail::ResolveGraphicsDisplayOutput;
#ifdef HS_DEVELOPMENT_TOOLS
using runtime_detail::ReadDiagnosticQpc;
using runtime_detail::WriteText;
#endif

PresentationEvent MakeAudioEvent(std::string_view cue, Sequence sequence) noexcept
{
    PresentationEvent event;
    event.sequence = sequence;
    event.kind = PresentationKind::Audio;
    event.asset = MakeAssetId(cue);
    event.parameters = EncodeAudioAction(AudioEventAction::Play);
    return event;
}

} // namespace

ApplicationResult RunApplication(const ApplicationConfig &config, const std::filesystem::path &runtime_directory)
{
#ifdef HS_DEVELOPMENT_TOOLS
    // Visible performance experiments use the same clock and interpolation as interactive play.
    const bool realtime = !config.smoke || config.visible;
    // Smoke, experiment, recording and replay consumers require complete diagnostic artifacts.
    const bool capture_diagnostics = config.capture_diagnostics || (config.smoke && !config.test_room_capture) ||
        config.record_playtest || config.replay_compare || !config.replay_directory.empty();
    const bool validation_enabled = config.validation || config.gpu_validation;
#else
    constexpr bool realtime = true;
    constexpr bool capture_diagnostics = false;
    constexpr bool validation_enabled = false;
    if (config.test_room || config.test_room_capture || config.smoke || config.smoke_render_lockstep || config.capture_diagnostics ||
        config.capture_translucency_diagnostics || config.diagnostic_enemy_count || config.record_playtest ||
        config.replay_compare || !config.replay_directory.empty() || config.resize_test ||
        config.monster_preview_asset != kNoConfigIndex || config.boss_vfx_capture != kNoConfigIndex ||
        config.boss_phase2_capture || config.slime_family_preview_count || config.environment_preview ||
        config.character_preview || config.vfx_showcase || config.skill_vfx_capture != kNoConfigIndex ||
        config.preview_camera || !config.capture_plan.empty() ||
        !config.timeline_actions.empty())
        return {Result::Failure(ErrorCode::InvalidState, "hs_runtime",
            "Smoke, preview, replay, recording, and capture modes require a development executable.")};
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    if (config.test_room && ((config.smoke && !config.test_room_capture) || config.record_playtest || config.replay_compare ||
        !config.replay_directory.empty() || config.skill_vfx_capture < kCombatSkillCount ||
        config.monster_preview_asset < kEnemyArchetypeCount || config.environment_preview || config.character_preview ||
        config.vfx_showcase || config.slime_family_preview_count || config.boss_vfx_capture < kBossKindCount ||
        config.boss_phase2_capture))
        return {Result::Failure(ErrorCode::InvalidArgument, "hs_runtime",
            "The asset test room cannot be combined with replay or another preview mode; smoke requires a capture target.")};
    if (config.smoke_render_lockstep && !config.smoke)
        return {Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                "Smoke render lockstep requires --smoke.")};
    if (config.diagnostic_enemy_count &&
        (!config.smoke || !config.capture_diagnostics || config.diagnostic_enemy_count > 10'000 ||
         config.record_playtest || config.replay_compare || !config.replay_directory.empty() ||
         config.skill_vfx_capture < kCombatSkillCount || config.monster_preview_asset < kEnemyArchetypeCount ||
         config.boss_vfx_capture < kBossKindCount || config.boss_phase2_capture))
        return {Result::Failure(ErrorCode::InvalidState, "hs_runtime",
            "Diagnostic enemy fixture requires smoke + diagnostics, at most 10000 enemies, and no replay, recording or preview.")};
    if (config.translucency_diagnostics_mode > TranslucencyDiagnosticsMode::CoverageOnly ||
        (!config.capture_translucency_diagnostics && config.translucency_diagnostics_mode != TranslucencyDiagnosticsMode::Full))
        return {Result::Failure(ErrorCode::InvalidArgument, "hs_runtime", "Hero work diagnostic mode requires its explicit capture flag.")};
    if (config.capture_translucency_diagnostics && !config.capture_diagnostics)
        return {Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Hero work capture requires explicit diagnostics.")};
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    const runtime_detail::DiagnosticClock capture_clock = config.capture_diagnostics ? ReadDiagnosticQpc : nullptr;
    LARGE_INTEGER capture_frequency{};
    if (capture_clock && (!QueryPerformanceFrequency(&capture_frequency) || capture_frequency.QuadPart <= 0))
        return {Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Diagnostic clock calibration failed.")};
    const auto capture_microseconds = capture_clock ? 1'000'000.0 / static_cast<double>(capture_frequency.QuadPart) : 0.0;
#else
    constexpr runtime_detail::DiagnosticClock capture_clock = nullptr;
#endif
    if (runtime_directory.empty())
    {
        return {Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                "Cannot resolve the runtime directory.")};
    }
    const auto artifact_directory = config.artifact_directory.empty()
        ? runtime_directory / "Artifacts" / "runtime" : config.artifact_directory;
    auto content_owner = std::make_shared<shipping::PreparedContent>();
    auto &prepared_content = *content_owner;
#ifdef HS_DEVELOPMENT_TOOLS
    if (!config.generation_pointer.empty())
    {
        SelectedGeneration selected_generation;
        if (auto loaded = LoadSelectedGeneration(config.generation_pointer, selected_generation); !loaded)
            return {loaded};
        if (auto loaded = shipping::LoadPreparedContent(std::move(selected_generation), prepared_content); !loaded)
            return {loaded};
    }
    else
#endif
    {
        if (auto loaded = shipping::LoadPreparedContent(runtime_directory, shipping::ImageInfo(), prepared_content); !loaded)
            return {loaded};
    }
    const auto &shipped_content = prepared_content.owner;
    std::string deployment_id;
#ifdef HS_DEVELOPMENT_TOOLS
    if (prepared_content.generation) deployment_id = prepared_content.generation->id;
    else
#endif
    {
        deployment_id.reserve(64);
        constexpr char hex[] = "0123456789abcdef";
        for (std::size_t i = 16; i != 48; ++i)
        {
            const auto byte = std::to_integer<unsigned>(shipping::ImageInfo().header[i]);
            deployment_id += hex[byte >> 4]; deployment_id += hex[byte & 15];
        }
    }
    const auto &presentation_catalog = prepared_content.presentation;
    auto runtime_camera = presentation_catalog.camera;
#if defined(HS_DEVELOPMENT_TOOLS)
    if (config.test_room) runtime_camera.yaw_degrees = 0.0f;
    std::unique_ptr<SimulationRules> room_rules;
    if (config.test_room)
    {
        room_rules = std::make_unique<SimulationRules>(*prepared_content.simulation);
        room_rules->arena_half_extent = 512.0f;
        room_rules->arena_boundary.count = 4;
        room_rules->arena_boundary.points[0] = {-512, -512};
        room_rules->arena_boundary.points[1] = {-512, 512};
        room_rules->arena_boundary.points[2] = {512, 512};
        room_rules->arena_boundary.points[3] = {512, -512};
        room_rules->arena_obstacle_count = 0;
    }
    const auto &simulation_rules = room_rules ? *room_rules : *prepared_content.simulation;
#else
    const auto &simulation_rules = *prepared_content.simulation;
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    const auto content_hash = prepared_content.content_hash;
#endif
    VfxCatalog vfx_catalog;
    if (auto bound = vfx_catalog.Bind(prepared_content.vfx.View()); !bound)
        return {bound};
#ifdef HS_DEVELOPMENT_TOOLS
    PlaytestReplay replay;
    const auto replaying = !config.replay_directory.empty();
    const auto simulation_rules_hash = config.record_playtest || (replaying && !config.replay_compare)
        ? SimulationRulesHash(simulation_rules) : 0;
    if (replaying)
    {
        if (auto loaded = LoadPlaytestReplay(config.replay_directory, replay); !loaded)
            return {loaded};
        if (!config.replay_compare &&
            replay.header.simulation_rules_hash != simulation_rules_hash)
            return {Result::Failure(ErrorCode::InvalidState, "hs_playtest",
                                    "Replay content hash differs from the current content.")};
    }
    const auto effective_seed = replaying ? replay.header.seed : config.seed;
    PlaytestRecorder playtest_recorder;
    if (config.record_playtest)
    {
        if (auto started = playtest_recorder.Start(
                {config.playtest_output_directory, effective_seed,
                 simulation_rules_hash, content_hash}); !started)
            return {started};
    }
#else
    constexpr bool replaying = false;
#endif
    const auto settings_root = (config.smoke || config.test_room)
        ? std::optional<std::filesystem::path>(artifact_directory / "Profile")
        : std::nullopt;
    SaveStore save_store(settings_root);
    SettingsDocument requested_settings;
    bool loaded_from_file{};
    auto settings_loaded = Result::Success();
#if defined(HS_DEVELOPMENT_TOOLS)
    if (config.test_room)
    {
        SaveStore game_settings_reader;
        settings_loaded = game_settings_reader.LoadSettingsV2(requested_settings, &loaded_from_file);
    }
    else
#endif
        settings_loaded = save_store.LoadSettingsV2(requested_settings, &loaded_from_file);
    if (!settings_loaded)
    {
        return {settings_loaded};
    }
    if (!loaded_from_file)
        requested_settings = LegacyDefaultSettingsDocument();
#if defined(HS_DEVELOPMENT_TOOLS)
    std::optional<ApplicationConfig> room_startup;
    if (config.test_room_capture)
    {
        room_startup.emplace(config);
        room_startup->smoke = false;
        room_startup->borderless_explicit = true;
        room_startup->borderless = false;
        room_startup->vsync_explicit = true;
        room_startup->vsync = false;
        room_startup->frame_cap_explicit = true;
        room_startup->frame_cap = 0;
    }
    const auto initial_settings = PrepareStartupGraphicsSettings(requested_settings, room_startup ? *room_startup : config);
#else
    const auto initial_settings = PrepareStartupGraphicsSettings(requested_settings, config);
#endif
    const bool mute_audio = config.mute_audio || capture_diagnostics || config.environment_preview ||
        config.character_preview || config.vfx_showcase || config.preview_camera
#if defined(HS_DEVELOPMENT_TOOLS)
        || config.test_room
#endif
        ;
    GraphicsSettingsCommit settings_commit(std::move(requested_settings),
                                           initial_settings, mute_audio);
    SettingsData &settings = settings_commit.Effective();
    ProfileData profile;
    if (auto loaded = save_store.LoadProfile(profile); !loaded)
    {
        return {loaded};
    }
    runtime_detail::MainWake main_wake;
    if (!main_wake.Handle())
        return {Result::Failure(ErrorCode::InvalidState, "hs_runtime", "Cannot create Main wake event.")};
#ifdef HS_DEVELOPMENT_TOOLS
    const auto audio_startup_begin = capture_clock ? capture_clock() : 0;
#endif
    AudioEngine audio;
    audio.SetWakeCallback(runtime_detail::MainWake::NotifyOpaque, &main_wake);
    if (auto initialized = audio.Initialize(settings, prepared_content.prepared_audio, content_owner); !initialized)
    {
        return {initialized};
    }

#ifdef HS_DEVELOPMENT_TOOLS
    const auto audio_startup_ticks = capture_clock
        ? runtime_detail::PerformanceLogState::ElapsedTicks(audio_startup_begin, capture_clock()) : 0;
#endif
    // No window owns the foreground yet; suppress even the initial menu cue.
    audio.SetBackgroundMuted(true);

    // Bounded event queues carry full gameplay geometry and exceed the default
    // Windows stack reserve; their lifetime still spans all joined workers.
    auto channel_storage = std::make_unique<RuntimeChannels>(&main_wake);
    auto &channels = *channel_storage;
    channels.camera_zoom_percent.store(std::clamp(config.camera_zoom_percent, 15u, 120u));
    channels.best_level = profile.best_level;
    TaskSystem task_system;
    Window window(channels, settings.skill_virtual_keys, runtime_camera);
#if defined(HS_DEVELOPMENT_TOOLS)
    if (config.test_room) window.EnableTestRoom();
#endif
    Sequence ui_audio_sequence{};
    auto main_audio = std::make_unique<runtime_detail::MainAudioSession>(audio, ui_audio_sequence);
    SettingsData ui_click_settings = settings_commit.UiInput();
    SettingsDocument ui_click_document = settings_commit.Requested();
    GraphicsSettingsUiModel ui_click_model;
    ui_click_model.requested = ui_click_document.graphics;
    ui_click_model.transaction_state = "렌더러를 준비하는 중입니다";
    channels.presentation_graphics_ui.store(std::make_shared<const GraphicsSettingsUiModel>(ui_click_model), std::memory_order_release);
    bool ui_command_queue_full{};
    bool ui_callback_out_of_memory{};
    std::uint64_t consumed_selection_packet_generation{};
    std::atomic graphics_ui_phase{GraphicsUiPhase::Applied};
    std::atomic settings_save_failed{false};
    std::atomic display_modal_phase{GraphicsUiPhase::Applied};
    bool display_confirm_clicked{};
    bool display_cancel_clicked{};
    window.SetUiClickHandler([&](Float2 client_pixels, ViewExtent client_extent) {
        try
        {
            const auto receipt = channels.ui_packets.presented_ui_packet.load(std::memory_order_acquire);
            if (!receipt) return;
            const auto &displayed = receipt->frame;
            if (!runtime_detail::UiFrameExtentMatches(receipt->presented_extent, client_extent))
            {
                channels.ui_input_rejected.store(true, std::memory_order_release);
                return; // Wait until the resized target has an accepted UI frame.
            }
            const auto cursor = ReferenceUiCursor(client_pixels,
                {receipt->presented_extent.width, receipt->presented_extent.height});
            if (!displayed->draw_content ||
                !runtime_detail::PointHitsUiDrawButton(displayed->draw_content->models, cursor)) return;
            const auto modal = static_cast<GraphicsUiPhase>(displayed->modal_phase);
            if (modal != GraphicsUiPhase::Applied)
            {
                if (modal == GraphicsUiPhase::AwaitingDisplayConfirmation)
                {
                    const auto point = ToReferenceUiPixels(cursor);
                    if (runtime_detail::kDisplayKeepButton.Contains(point))
                        display_confirm_clicked = true;
                    else if (runtime_detail::kDisplayCancelButton.Contains(point))
                        display_cancel_clicked = true;
                }
                return;
            }
            const auto live_session = channels.ReadSessionProbe();
            const auto live_page = static_cast<UiPage>(channels.ui_page.load(std::memory_order_acquire));
            const PresentationUiState live_ui{
                live_page,
                channels.collection_skill.load(std::memory_order_acquire),
                channels.character_skill.load(std::memory_order_acquire),
                channels.loadout_source.load(std::memory_order_acquire),
                channels.settings_group.load(std::memory_order_acquire),
                channels.settings_page.load(std::memory_order_acquire),
                channels.character_details_page.load(std::memory_order_acquire)};
            const bool selection_phase = displayed->session.phase == SessionPhase::CardSelection ||
                displayed->session.phase == SessionPhase::RelicSelection ||
                displayed->session.phase == SessionPhase::StatAllocation;
            if (channels.current_session_id.load(std::memory_order_acquire) != displayed->session_id ||
                live_session.phase != displayed->session.phase || !runtime_detail::SameUiState(live_ui, displayed->ui) ||
                (selection_phase && (!runtime_detail::SameUiSelection(live_session, displayed->session) ||
                    consumed_selection_packet_generation == displayed->generation)))
            {
                channels.ui_input_rejected.store(true, std::memory_order_release);
                return;
            }
            auto ui = displayed->ui;
            const auto previous_ui = ui;
            const auto current_graphics_ui = channels.presentation_graphics_ui.load(std::memory_order_acquire);
            if ((displayed->graphics_model && current_graphics_ui &&
                 displayed->graphics_model->generation != current_graphics_ui->generation) ||
                ((displayed->ui.page == UiPage::MainMenuSettings ||
                  displayed->ui.page == UiPage::PauseSettings) &&
                 !runtime_detail::SameUiSettings(displayed->settings, ui_click_settings)))
            {
                channels.ui_input_rejected.store(true, std::memory_order_release);
                return;
            }
            auto interaction = ResolveUiInteraction(displayed->session, ui, displayed->settings,
                cursor, displayed->graphics_model.get());
            const bool admitted = runtime_detail::AdmitPresentedUiInteraction(interaction, ui,
                previous_ui, *displayed, channels.ui_actions, channels.ui_commands,
                channels.rejected_ui_commands);
            if (admitted && selection_phase && interaction.gameplay_action)
                consumed_selection_packet_generation = displayed->generation;
            channels.ui_input_rejected.store(!admitted, std::memory_order_release);
            if (!admitted) ui_command_queue_full = true;
            channels.ui_page.store(static_cast<std::uint8_t>(ui.page),
                                   std::memory_order_release);
            channels.collection_skill.store(ui.selected_collection_skill, std::memory_order_release);
            channels.character_skill.store(ui.selected_character_skill, std::memory_order_release);
            channels.loadout_source.store(ui.loadout_source_slot, std::memory_order_release);
            channels.settings_group.store(ui.settings_group, std::memory_order_release);
            channels.settings_page.store(ui.settings_page, std::memory_order_release);
            channels.character_details_page.store(ui.character_details_page, std::memory_order_release);
            if (interaction.runtime_command &&
                ApplySettingsEdit(ui_click_document, *interaction.runtime_command))
            {
                ui_click_settings = ProjectSettingsDocument(ui_click_document);
                if (mute_audio) ui_click_settings.master_volume = 0;
                ui_click_model.requested = ui_click_document.graphics;
            }
            std::string_view cue;
            if (interaction.invalid)
                cue = "audio.ui.invalid";
            if (interaction.gameplay_action)
            {
                switch (interaction.gameplay_action->kind)
                {
                case UiActionKind::StartSession: cue = "audio.ui.confirm"; break;
                case UiActionKind::Quit:
                case UiActionKind::ReturnToMainMenu: cue = "audio.ui.cancel"; break;
                case UiActionKind::Reroll: cue = "audio.ui.reroll"; break;
                case UiActionKind::SelectCard: cue = "audio.ui.card_select"; break;
                case UiActionKind::AssignStat: cue = "audio.ui.stat_allocate"; break;
                case UiActionKind::Resume: cue = "audio.ui.pause_close"; break;
                case UiActionKind::SwapLoadoutSlots: cue = "audio.ui.tab"; break;
                }
            }
            if (interaction.runtime_command)
            {
                switch (interaction.runtime_command->kind)
                {
                case UiCommandKind::BeginSkillRebind: cue = "audio.ui.rebind_start"; break;
                case UiCommandKind::CancelSkillRebind: cue = "audio.ui.cancel"; break;
                case UiCommandKind::SetMasterVolumePercent:
                case UiCommandKind::SetBgmVolumePercent:
                case UiCommandKind::SetSfxVolumePercent:
                case UiCommandKind::SetUiVolumePercent: cue = "audio.ui.slider_tick"; break;
                default: if (cue.empty()) cue = "audio.ui.confirm"; break;
                }
            }
            if (!cue.empty())
                audio.Play(MakeAudioEvent(cue, ++ui_audio_sequence));
        }
        catch (const std::bad_alloc &)
        {
            ui_callback_out_of_memory = true;
            // A Win32 callback cannot unwind into the owning Main boundary.
            window.StopInput();
            channels.stop_requested.store(true, std::memory_order_release);
            channels.NotifyMain();
        }
    });
    std::uint32_t hover_target = 0;
    std::uint32_t previous_hover_target = 0;
    window.SetUiHoverHandler([&](Float2 cursor) {
        const auto phase = static_cast<SessionPhase>(
            channels.session_phase.load(std::memory_order_acquire));
        const auto page = static_cast<UiPage>(
            channels.ui_page.load(std::memory_order_acquire));
        const auto point = ToReferenceUiPixels(cursor);
        // Nonzero ids name the hovered button; 0 is none.
        hover_target = [&]() -> std::uint32_t {
            if (phase == SessionPhase::MainMenu && page == UiPage::Root)
                for (std::uint32_t i = 0; i < ui_layout::kMainMenuButtonCount; ++i)
                    if (ui_layout::MainMenuButton(i).Contains(point)) return i + 1;
            if ((phase == SessionPhase::CardSelection || phase == SessionPhase::RelicSelection) &&
                ui_layout::kSelectionReroll.Contains(point))
                return 20;
            if (phase == SessionPhase::Paused && page == UiPage::Root)
                for (std::uint32_t i = 0; i < ui_layout::kPauseButtonCount; ++i)
                    if (ui_layout::PauseButton(i).Contains(point)) return 30 + i;
            if ((phase == SessionPhase::Victory || phase == SessionPhase::Defeat) &&
                ui_layout::kResultMainMenu.Contains(point))
                return 40;
            return 0;
        }();
        if (hover_target != previous_hover_target)
        {
            previous_hover_target = hover_target;
            if (hover_target != 0)
                audio.Play(MakeAudioEvent("audio.ui.hover", ++ui_audio_sequence));
        }
    });
    auto result =
        window.Create(settings.width, settings.height, config.visible, settings.borderless);
    if (!result)
    {
        return {result};
    }
    GraphicsSettings window_display_graphics = settings_commit.Requested().graphics;
    GraphicsExtent windowed_client_extent = window_display_graphics.output_extent.value_or(
        GraphicsExtent{settings.width, settings.height});
    bool window_borderless = settings.borderless;
    GraphicsDisplayId initial_native_output;
    if (auto resolved = ResolveGraphicsDisplayOutput(window.Handle(),
                                                     window_display_graphics.display_output,
                                                     initial_native_output); !resolved)
        return {resolved};
    if (auto placed = window.ApplyDisplayPlacement(initial_native_output,
            window_borderless, windowed_client_extent.width, windowed_client_extent.height); !placed)
        return {placed};
    GraphicsDisplayId window_native_output = initial_native_output;
    RECT initial_client{};
    if (!GetClientRect(window.Handle(), &initial_client) ||
        initial_client.right <= initial_client.left || initial_client.bottom <= initial_client.top)
        return {Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                "Cannot query the placed window client extent.")};
    settings.width = static_cast<std::uint32_t>(initial_client.right - initial_client.left);
    settings.height = static_cast<std::uint32_t>(initial_client.bottom - initial_client.top);
    settings_commit.SetDesiredOutputExtent(settings.width, settings.height);
    if (config.smoke)
    {
        window.StopInput();
    }

#ifdef HS_DEVELOPMENT_TOOLS
    if (capture_diagnostics || validation_enabled || config.test_room)
    {
        std::error_code error;
        std::filesystem::create_directories(artifact_directory, error);
        if (error) return {Result::Failure(ErrorCode::InvalidState, "hs_runtime", error.message())};
    }
#endif

    std::mutex result_mutex;
    Result thread_result = Result::Success();
    std::atomic<Tick> rendered_tick{};
    NativeInputFrame native_input_frame;
    native_input_frame.BindMainWake(runtime_detail::MainWake::NotifyOpaque, &main_wake);
#ifdef HS_DEVELOPMENT_TOOLS
    std::mutex smoke_mutex;
    std::condition_variable smoke_cv;
    const auto notify_smoke = [&] {
        if (!config.smoke_render_lockstep) return;
        std::lock_guard lock(smoke_mutex);
        smoke_cv.notify_all();
    };
#endif
    const auto request_stop = [&] {
        channels.stop_requested.store(true, std::memory_order_release);
#ifdef HS_DEVELOPMENT_TOOLS
        notify_smoke();
#endif
        native_input_frame.Cancel();
    };
    const auto finish_simulation = [&] {
        channels.simulation_done.store(true, std::memory_order_release);
#ifdef HS_DEVELOPMENT_TOOLS
        notify_smoke();
#endif
    };
    auto record_thread_failure = [&](Result failure) {
        std::lock_guard lock(result_mutex);
        if (thread_result)
        {
            thread_result = std::move(failure);
        }
        request_stop();
    };
#ifdef HS_DEVELOPMENT_TOOLS
    const auto log_error = [&](const char *file, const std::string &message) {
        OutputDebugStringA(message.c_str());
        std::error_code error;
        std::filesystem::create_directories(artifact_directory, error);
        std::ofstream(artifact_directory / file, std::ios::app) << message;
    };
#endif
    const auto log_settings_save_failure = [&](const Result &failure) {
        settings_save_failed.store(true, std::memory_order_release);
#ifdef HS_DEVELOPMENT_TOOLS
        const auto message = std::format("Settings save failed (code {}): {}\n",
                                         static_cast<unsigned>(failure.Code()),
                                         failure.Message());
        log_error("settings_save_errors.log", message);
#else
        (void)failure;
#endif
    };
    const auto save_committed_settings = [&] {
        auto confirmation = settings_commit.Committed();
        if (auto saved = save_store.SaveSettingsV2(confirmation); !saved)
        {
            log_settings_save_failure(saved);
        }
        else
        {
            settings_commit.ConfirmPersisted(std::move(confirmation));
            settings_save_failed.store(false, std::memory_order_release);
        }
    };


    const runtime_detail::RuntimeThreadControl thread_control{
        record_thread_failure, request_stop, finish_simulation};
    auto render_ports = channels.ForRender();
    const SettingsData initial_renderer_settings = settings;
    const GraphicsSettings startup_graphics = settings_commit.Requested().graphics;
    std::jthread render_thread([context = runtime_detail::RenderThreadContext{
            .config = config,
            .artifact_directory = artifact_directory,
            .content_owner = content_owner,
            .prepared_content = prepared_content,
            .shipped_content = shipped_content,
            .deployment_id = deployment_id,
            .vfx_catalog = vfx_catalog,
            .task_system = task_system,
            .window = window,
            .channels = render_ports,
            .initial_renderer_settings = initial_renderer_settings,
            .startup_graphics = startup_graphics,
            .initial_native_output = initial_native_output,
            .native_input_frame = native_input_frame,
            .rendered_tick = rendered_tick,
            .control = thread_control,
#ifdef HS_DEVELOPMENT_TOOLS
            .runtime_directory = runtime_directory,
            .realtime = realtime,
            .validation_enabled = validation_enabled,
            .capture_diagnostics = capture_diagnostics,
            .capture_clock = capture_clock,
            .capture_microseconds = capture_microseconds,
            .audio_startup_ticks = audio_startup_ticks,
            .log_error = log_error,
            .smoke_mutex = smoke_mutex,
            .smoke_cv = smoke_cv,
            .notify_smoke = notify_smoke,
#endif
        }](std::stop_token stop) { RunRenderThread(context, stop); });

    // Renderer initialization may call DXGI with this HWND from the render
    // thread. Keep its owner thread dispatching window/system messages until
    // the renderer publishes readiness instead of blocking in atomic::wait.
    while (!channels.render_ready.load(std::memory_order_acquire))
    {
        const auto processed_wake_sequence = main_wake.Sequence();
        Result window_failure = Result::Success();
        if (!window.PumpMessages(&window_failure, false))
        {
            if (!window_failure) record_thread_failure(std::move(window_failure));
            request_stop();
        }
#ifdef HS_DEVELOPMENT_TOOLS
        if (config.smoke_render_lockstep && channels.stop_requested.load(std::memory_order_acquire))
            request_stop();
#endif
        if (channels.render_ready.load(std::memory_order_acquire)) break;

        const auto pending_startup = [&]() noexcept {
            MSG pending{};
            return channels.render_ready.load(std::memory_order_acquire) ||
                runtime_detail::PeekMainMessage(pending, false, PM_NOREMOVE);
        };
        if (main_wake.PrepareWait(pending_startup, processed_wake_sequence) &&
            !pending_startup())
        {
            const auto handle = main_wake.Handle();
            const auto wait_result = MsgWaitForMultipleObjectsEx(1, &handle, INFINITE,
                runtime_detail::MainMessageMask(false),
                runtime_detail::MainMessageFlags(false));
            if (wait_result == WAIT_FAILED)
                record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                    std::format("Main startup message/event wait failed: {}.", GetLastError())));
        }
        if (const auto error = main_wake.Error())
            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                std::format("Main startup wake event failed: {}.", error)));
    }
    {
        std::lock_guard lock(result_mutex);
        result = thread_result;
    }
    if (!result)
    {
        // Simulation was never started; let Render finish its normal drain.
        finish_simulation();
        // Teardown can publish another failure through result_mutex.
        render_thread.join();
        return {result};
    }

    auto simulation_ports = channels.ForSimulation();
    const SettingsData initial_projection_settings = settings;
    std::jthread simulation_thread;
    try
    {
    simulation_thread = std::jthread([context = runtime_detail::SimulationThreadContext{
            .config = config,
            .simulation_rules = simulation_rules,
            .presentation_catalog = presentation_catalog,
            .runtime_camera = runtime_camera,
            .deployment_id = deployment_id,
            .channels = simulation_ports,
            .initial_projection_settings = initial_projection_settings,
            .native_input_frame = native_input_frame,
            .rendered_tick = rendered_tick,
            .display_modal_phase = display_modal_phase,
            .control = thread_control,
#ifdef HS_DEVELOPMENT_TOOLS
            .realtime = realtime,
            .capture_diagnostics = capture_diagnostics,
            .replaying = replaying,
            .effective_seed = effective_seed,
            .replay = replay,
            .playtest_recorder = playtest_recorder,
            .smoke_mutex = smoke_mutex,
            .smoke_cv = smoke_cv,
            .notify_smoke = notify_smoke,
#endif
        }](std::stop_token stop) { RunSimulationThread(context, stop); });

    bool display_start_deferred{};
    bool display_previous_borderless{};
    GraphicsSettings display_previous_graphics = window_display_graphics;
    GraphicsExtent display_previous_windowed_extent = windowed_client_extent;
    GraphicsDisplayId display_previous_native_output;
    bool display_restoring{};
    std::uint64_t display_generation{};
    auto display_confirmation_deadline = std::chrono::steady_clock::time_point{};
    const auto capture_display_placement = [&] {
        MONITORINFO monitor{sizeof(MONITORINFO)};
        if (!GetMonitorInfoW(MonitorFromWindow(window.Handle(), MONITOR_DEFAULTTONEAREST), &monitor))
            return Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                   "Cannot capture the current display for rollback.");
        std::vector<RendererDisplayOutput> displays;
        if (auto enumerated = EnumerateRendererDisplays(displays); !enumerated) return enumerated;
        const auto selected = std::ranges::find_if(displays, [&](const auto &output) {
            return output.left == monitor.rcMonitor.left && output.top == monitor.rcMonitor.top &&
                static_cast<std::int64_t>(output.left) + output.width == monitor.rcMonitor.right &&
                static_cast<std::int64_t>(output.top) + output.height == monitor.rcMonitor.bottom;
        });
        if (selected == displays.end())
            return Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                   "The current window display is not exposed by DXGI.");
        display_previous_native_output.value = selected->id;
        display_previous_borderless = window_borderless;
        display_previous_graphics = window_display_graphics;
        display_previous_graphics.display_mode = window_borderless
            ? GraphicsDisplayMode::BorderlessFullscreen : GraphicsDisplayMode::Windowed;
        display_previous_windowed_extent = windowed_client_extent;
        return Result::Success();
    };
    const auto set_desired_client_extent = [&] {
        RECT client{};
        if (!GetClientRect(window.Handle(), &client))
            return Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                   "Cannot query display confirmation client extent.");
        if (client.right <= client.left || client.bottom <= client.top)
            return Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                                   "Display confirmation client extent is empty.");
        settings_commit.SetDesiredOutputExtent(
            static_cast<std::uint32_t>(client.right - client.left),
            static_cast<std::uint32_t>(client.bottom - client.top));
        return Result::Success();
    };
    const auto rollback_window_placement = [&] {
        // Requested Auto remains Auto in the document, but rollback must restore
        // the monitor captured before the move, not the new current monitor.
        GraphicsDisplayId restored_output;
        if (auto resolved = ResolveGraphicsDisplayOutput(window.Handle(),
                                                         display_previous_native_output,
                                                         restored_output); !resolved)
        {
            record_thread_failure(resolved);
            return false;
        }
        auto restored_graphics = display_previous_graphics;
        auto restored_tracking = restored_output;
        if (auto restored = window.ApplyDisplayPlacement(restored_output,
                display_previous_borderless, display_previous_windowed_extent.width,
                display_previous_windowed_extent.height); !restored)
        {
            record_thread_failure(restored);
            return false;
        }
        window_display_graphics = std::move(restored_graphics);
        window_native_output = std::move(restored_tracking);
        windowed_client_extent = display_previous_windowed_extent;
        window_borderless = display_previous_borderless;
        if (auto extent = set_desired_client_extent(); !extent)
        {
            record_thread_failure(extent);
            return false;
        }
        return true;
    };
    const auto restore_display_mode = [&] {
        if (!rollback_window_placement()) return false;
        settings_commit.RestoreDisplay(display_previous_graphics);
        display_restoring = true;
        display_generation = 0;
        display_modal_phase.store(GraphicsUiPhase::RestoringDisplay,
                                  std::memory_order_release);
        graphics_ui_phase.store(GraphicsUiPhase::RestoringDisplay,
                                 std::memory_order_release);
        return true;
    };
    std::shared_ptr<const GraphicsSettingsUiModel> last_renderer_receipt;
    auto last_published_phase = GraphicsUiPhase::Applied;
    bool last_published_pending{}, last_published_save_failure{};
    auto settings_request_deadline = std::chrono::steady_clock::time_point{};
    while (!channels.stop_requested.load(std::memory_order_acquire))
    {
        const auto processed_wake_sequence = main_wake.Sequence();
        ui_click_settings = settings_commit.UiInput();
        std::uint64_t sampled_token{};
        Result window_failure = Result::Success();
        const bool sample_input = native_input_frame.ShouldPump(sampled_token);
        if (!window.PumpMessages(&window_failure, sample_input))
        {
            if (!window_failure) record_thread_failure(std::move(window_failure));
            request_stop();
            break;
        }
#ifdef HS_DEVELOPMENT_TOOLS
        if (config.smoke_render_lockstep && channels.stop_requested.load(std::memory_order_acquire))
        {
            request_stop();
            break;
        }
#endif
        if (sampled_token) native_input_frame.Sampled(sampled_token);
        if (ui_command_queue_full)
        {
#ifdef HS_DEVELOPMENT_TOOLS
            OutputDebugStringA("UI command rejected: queue full. Retry with a new input.\n");
#endif
            ui_command_queue_full = false;
        }
        audio.SetBackgroundMuted(GetForegroundWindow() != window.Handle());
        bool presentation_settings_changed = false;
        GraphicsSettingsAck settings_ack;
        while (channels.renderer_settings_acks.TryPop(settings_ack))
        {
            const auto display_ack = display_generation != 0 &&
                                     settings_ack.generation == display_generation;
            const auto recovery_ack = settings_commit.IsRecovering();
            const auto outcome = settings_commit.Acknowledge(settings_ack);
            if (outcome == GraphicsSettingsCommit::AckOutcome::Ignored)
                continue;
            presentation_settings_changed = true;
            if (outcome == GraphicsSettingsCommit::AckOutcome::Recovering)
            {
                if (display_ack) { display_generation = 0; (void)rollback_window_placement(); }
                graphics_ui_phase.store(GraphicsUiPhase::RestoringDisplay, std::memory_order_release);
                continue;
            }
            if (outcome == GraphicsSettingsCommit::AckOutcome::Restored)
            {
                display_generation = 0;
                display_restoring = false;
                display_modal_phase.store(GraphicsUiPhase::Applied, std::memory_order_release);
                graphics_ui_phase.store(GraphicsUiPhase::ApplyFailed, std::memory_order_release);
                continue;
            }
            if (outcome == GraphicsSettingsCommit::AckOutcome::Rejected && recovery_ack)
            {
                record_thread_failure(Result::Failure(settings_ack.error, "hs_runtime",
                    "Renderer could not restore the last persisted graphics profile."));
                break;
            }
            if (outcome == GraphicsSettingsCommit::AckOutcome::Applied)
            {
                if (display_ack)
                {
                    display_generation = 0;
                    if (display_restoring)
                    {
                        display_restoring = false;
                        display_modal_phase.store(GraphicsUiPhase::Applied,
                                                  std::memory_order_release);
                        graphics_ui_phase.store(GraphicsUiPhase::Applied,
                                                std::memory_order_release);
                        save_committed_settings();
                    }
                    else
                    {
                        display_confirmation_deadline =
                            std::chrono::steady_clock::now() + std::chrono::seconds(15);
                        display_modal_phase.store(
                            GraphicsUiPhase::AwaitingDisplayConfirmation,
                            std::memory_order_release);
                        graphics_ui_phase.store(
                            GraphicsUiPhase::AwaitingDisplayConfirmation,
                            std::memory_order_release);
                    }
                }
                else if (const auto modal = display_modal_phase.load(
                             std::memory_order_acquire);
                         modal == GraphicsUiPhase::Applied ||
                         (modal == GraphicsUiPhase::Pending && display_start_deferred))
                {
                    graphics_ui_phase.store(GraphicsUiPhase::Applied,
                                            std::memory_order_release);
                    // This ack belongs to the earlier graphics request. The
                    // deferred display switch has not touched the window yet.
                    save_committed_settings();
                }
            }
            else if (display_ack)
            {
                display_generation = 0;
                if (display_restoring)
                {
                    display_restoring = false;
                    display_modal_phase.store(GraphicsUiPhase::Applied,
                                              std::memory_order_release);
                    graphics_ui_phase.store(GraphicsUiPhase::ApplyFailed,
                                            std::memory_order_release);
                }
                else
                    (void)restore_display_mode();
            }
            else if (display_modal_phase.load(std::memory_order_acquire) ==
                     GraphicsUiPhase::Applied)
                graphics_ui_phase.store(GraphicsUiPhase::ApplyFailed,
                                        std::memory_order_release);
        }
        UiCommand ui_command;
        bool audio_settings_changed{};
        while (channels.ui_commands.TryPop(ui_command))
        {
            switch (ui_command.kind)
            {
                case UiCommandKind::SetBorderless:
                    if (display_modal_phase.load(std::memory_order_acquire) ==
                        GraphicsUiPhase::Applied)
                    {
                        if (auto captured = capture_display_placement(); !captured)
                        {
#ifdef HS_DEVELOPMENT_TOOLS
                            OutputDebugStringA(std::format("Display placement capture failed: {}\n",
                                                          captured.Message()).c_str());
#endif
                            graphics_ui_phase.store(GraphicsUiPhase::ApplyFailed, std::memory_order_release);
                            presentation_settings_changed = true;
                            break;
                        }
                        display_start_deferred = true;
                        display_modal_phase.store(GraphicsUiPhase::Pending,
                                                  std::memory_order_release);
                        settings_commit.EditGraphics(ui_command);
                        graphics_ui_phase.store(GraphicsUiPhase::Requested,
                                                std::memory_order_release);
                        presentation_settings_changed = true;
                    }
                    break;
                case UiCommandKind::SetVsync:
                case UiCommandKind::SetFrameCap:
                case UiCommandKind::SetRenderScale:
                case UiCommandKind::SetShadowResolution:
                case UiCommandKind::SetParticlePercentage:
                case UiCommandKind::SetBloom:
                case UiCommandKind::SetGraphicsSetting:
                case UiCommandKind::SetVfxScreenOverlayIntensityPercent:
                    graphics_ui_phase.store((ui_command.kind != UiCommandKind::SetGraphicsSetting ||
                        GraphicsSettingTokenAvailable(ui_command.graphics_setting,
                            std::string_view(ui_command.graphics_token.data(),
                                std::ranges::find(ui_command.graphics_token, '\0') - ui_command.graphics_token.begin()), &ui_click_model)) &&
                        settings_commit.EditGraphics(ui_command)
                        ? GraphicsUiPhase::Requested : GraphicsUiPhase::ApplyFailed,
                                            std::memory_order_release);
                    presentation_settings_changed = true;
                    break;
                case UiCommandKind::SetMasterVolumePercent:
                case UiCommandKind::SetBgmVolumePercent:
                case UiCommandKind::SetSfxVolumePercent:
                case UiCommandKind::SetUiVolumePercent:
                    if (settings_commit.EditImmediate(ui_command))
                    {
                        audio_settings_changed = true;
                        presentation_settings_changed = true;
                    }
                    break;
                case UiCommandKind::BeginSkillRebind:
                    window.BeginSkillRebind(ui_command.value);
                    channels.pending_rebind_slot.store(
                        static_cast<std::uint8_t>(ui_command.value),
                        std::memory_order_release);
                    break;
                case UiCommandKind::CancelSkillRebind:
                    window.CancelSkillRebind();
                    channels.pending_rebind_slot.store(0xFF, std::memory_order_release);
                    break;
            }
        }
        if (audio_settings_changed)
        {
            audio.ApplySettings(settings);
            if (display_modal_phase.load(std::memory_order_acquire) ==
                GraphicsUiPhase::Applied)
                save_committed_settings();
        }
        std::array<std::uint16_t, 4> rebound_keys;
        if (window.ConsumeReboundSkillKeys(rebound_keys))
        {
            audio.Play(MakeAudioEvent("audio.ui.rebind_success", ++ui_audio_sequence));
            channels.pending_rebind_slot.store(0xFF, std::memory_order_release);
            settings_commit.RebindKeys(rebound_keys);
            presentation_settings_changed = true;
            if (display_modal_phase.load(std::memory_order_acquire) ==
                GraphicsUiPhase::Applied)
                save_committed_settings();
        }
        if (display_modal_phase.load(std::memory_order_acquire) ==
            GraphicsUiPhase::AwaitingDisplayConfirmation)
        {
            const auto expired = std::chrono::steady_clock::now() >=
                                 display_confirmation_deadline;
            if (display_confirm_clicked && !expired)
            {
                display_modal_phase.store(GraphicsUiPhase::Applied,
                                          std::memory_order_release);
                graphics_ui_phase.store(GraphicsUiPhase::Applied,
                                        std::memory_order_release);
                save_committed_settings();
            }
            else if (display_cancel_clicked || expired)
            {
                (void)restore_display_mode();
                presentation_settings_changed = true;
            }
        }
        display_confirm_clicked = false;
        display_cancel_clicked = false;
        if (settings_commit.HasPending() && !settings_commit.TimedOut() &&
            std::chrono::steady_clock::now() >= settings_request_deadline)
        {
            settings_commit.MarkTimedOut();
            graphics_ui_phase.store(GraphicsUiPhase::ApplyFailed, std::memory_order_release);
            presentation_settings_changed = true;
        }
        if (display_start_deferred && !settings_commit.HasPending())
        {
            const auto target = settings_commit.UiInput().borderless;
            display_start_deferred = false;
            if (target == display_previous_borderless)
                display_modal_phase.store(GraphicsUiPhase::Applied,
                                          std::memory_order_release);
            presentation_settings_changed = true;
        }
        if (!settings_commit.HasPending() && settings_commit.HasUnsentEdits())
        {
                const auto &requested = settings_commit.ApplyTargetGraphics();
                const auto target_borderless = settings_commit.ApplyTargetEffective().borderless;
                GraphicsDisplayId native_output;
                const auto resolved_output = ResolveGraphicsDisplayOutput(window.Handle(),
                                                                          requested.display_output,
                                                                          native_output);
                if (!resolved_output)
                {
                    settings_commit.DiscardUnsentEdits();
                    graphics_ui_phase.store(GraphicsUiPhase::ApplyFailed, std::memory_order_release);
                    presentation_settings_changed = true;
                }
                if (requested.display_output != window_display_graphics.display_output ||
                    requested.output_extent != window_display_graphics.output_extent ||
                    target_borderless != window_borderless || (resolved_output && native_output != window_native_output))
                {
                    if (display_modal_phase.load(std::memory_order_acquire) == GraphicsUiPhase::Applied)
                    {
                        if (auto captured = capture_display_placement(); !captured)
                        {
#ifdef HS_DEVELOPMENT_TOOLS
                            OutputDebugStringA(std::format("Display placement capture failed: {}\n",
                                                          captured.Message()).c_str());
#endif
                            settings_commit.DiscardUnsentEdits();
                            graphics_ui_phase.store(GraphicsUiPhase::ApplyFailed, std::memory_order_release);
                            presentation_settings_changed = true;
                        }
                        else
                            display_modal_phase.store(GraphicsUiPhase::Pending, std::memory_order_release);
                    }
                    if (settings_commit.HasUnsentEdits())
                    {
                        auto next_window_graphics = requested;
                        auto next_native_output = native_output;
                        const auto target_extent = requested.output_extent.value_or(windowed_client_extent);
                        auto placed = resolved_output;
                        if (placed) placed = window.ApplyDisplayPlacement(native_output, target_borderless,
                                                                         target_extent.width, target_extent.height);
                        if (placed) placed = set_desired_client_extent();
                        if (!placed)
                        {
#ifdef HS_DEVELOPMENT_TOOLS
                            OutputDebugStringA(std::format("Display placement failed: {}\n", placed.Message()).c_str());
#endif
                            (void)rollback_window_placement();
                            settings_commit.DiscardUnsentEdits();
                            display_modal_phase.store(GraphicsUiPhase::Applied, std::memory_order_release);
                            graphics_ui_phase.store(GraphicsUiPhase::ApplyFailed, std::memory_order_release);
                        }
                        else
                        {
                            window_display_graphics = std::move(next_window_graphics);
                            window_native_output = std::move(next_native_output);
                            windowed_client_extent = target_extent;
                            window_borderless = target_borderless;
                        }
                    }
                    presentation_settings_changed = true;
                }
        }
        if (presentation_settings_changed &&
            !channels.presentation_settings.TryPush(settings_commit.UiInput()))
            record_thread_failure(Result::Failure(
                ErrorCode::InvalidState, "hs_runtime",
                "Presentation settings queue capacity exceeded."));
        const auto next_settings_request = settings_commit.NextRequest();
        if (const auto &request = next_settings_request)
        {
            if (!channels.renderer_settings.TryPush(*request))
            {
                settings_commit.RejectUnqueuedRequest();
                const auto modal = display_modal_phase.load(std::memory_order_acquire);
                if ((modal == GraphicsUiPhase::Pending && !display_start_deferred) ||
                    modal == GraphicsUiPhase::RestoringDisplay)
                    (void)rollback_window_placement();
                record_thread_failure(Result::Failure(
                    ErrorCode::InvalidState, "hs_runtime",
                    "Renderer settings request queue capacity exceeded."));
            }
            else
            {
                settings_request_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                const auto modal = display_modal_phase.load(std::memory_order_acquire);
                if ((modal == GraphicsUiPhase::Pending && !display_start_deferred) ||
                    modal == GraphicsUiPhase::RestoringDisplay)
                    display_generation = request->generation;
                graphics_ui_phase.store(
                    display_restoring ? GraphicsUiPhase::RestoringDisplay
                                      : GraphicsUiPhase::Pending,
                    std::memory_order_release);
            }
        }
        const auto receipt = channels.renderer_graphics_ui.load(std::memory_order_acquire);
        const auto phase = graphics_ui_phase.load(std::memory_order_acquire);
        const auto pending = settings_commit.HasPending();
        const auto save_failure = settings_save_failed.load(std::memory_order_acquire);
        if (presentation_settings_changed || receipt != last_renderer_receipt ||
            phase != last_published_phase || pending != last_published_pending ||
            save_failure != last_published_save_failure)
        {
                auto model = receipt ? std::make_shared<GraphicsSettingsUiModel>(*receipt)
                                     : std::make_shared<GraphicsSettingsUiModel>();
                model->requested = settings_commit.Requested().graphics;
                model->pending = pending || settings_commit.HasUnsentEdits();
                const auto state = settings_commit.TimedOut() ? "적용 시간이 초과되어 장치 작업 완료 후 복원합니다"
                    : settings_commit.IsRecovering() ? "마지막으로 저장한 설정을 복원하는 중입니다"
                    : phase == GraphicsUiPhase::Requested ? "설정 변경을 요청했습니다"
                    : phase == GraphicsUiPhase::Pending ? "설정을 적용하는 중입니다"
                    : phase == GraphicsUiPhase::AwaitingDisplayConfirmation ? "화면 변경을 15초 안에 확인해 주세요"
                    : phase == GraphicsUiPhase::RestoringDisplay ? "이전 화면 설정을 복원하는 중입니다"
                    : phase == GraphicsUiPhase::ApplyFailed ? "적용할 수 없어 이전 설정을 유지합니다"
                    : receipt ? "적용 및 저장 완료 · 값이나 − / + 버튼으로 변경하세요" : "렌더러 상태를 확인하는 중입니다";
                model->transaction_state = std::string(state) + (save_failure ? " · 저장 실패: 적용 상태는 유지됩니다" : "");
                if (receipt && receipt->generation != settings_commit.CommittedGeneration())
                    model->transaction_state += " · 새 적용 결과를 기다리는 중입니다";
                ui_click_document = settings_commit.Requested();
                ui_click_settings = settings_commit.UiInput();
                ui_click_model = *model;
                channels.presentation_graphics_ui.store(std::move(model), std::memory_order_release);
            last_renderer_receipt = receipt;
            last_published_phase = phase;
            last_published_pending = pending;
            last_published_save_failure = save_failure;
        }
        main_audio->Drain(channels.sim_audio_events);
        main_audio->Update();
        if (main_audio->Failure() != runtime_detail::MainAudioFailure::None)
        {
            const auto failure = audio.Status();
            const auto &detail = main_audio->FailureDetails();
            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_audio",
                std::format("Audio delivery failed (boundary={}, cue_id={}, readiness={}, play_result={}, session={}, tick={}, phase={}, stage={}, loaded_files={}, load_failures={}, native_operation={}, HRESULT={}, cleanup_operation={}, cleanup_HRESULT={}).",
                    static_cast<unsigned>(main_audio->Failure()), detail.cue.value, static_cast<unsigned>(detail.readiness),
                    static_cast<unsigned>(detail.play_result), detail.session_id, detail.tick, static_cast<unsigned>(detail.phase), detail.stage,
                    failure.loaded_files, failure.skipped_load_failures, static_cast<unsigned>(failure.native_operation),
                    failure.native_error, static_cast<unsigned>(failure.native_cleanup_operation), failure.native_cleanup_error)));
        }
        DWORD timeout = INFINITE;
        const auto include_deadline = [&](std::chrono::steady_clock::time_point deadline) {
            const auto remaining = deadline - std::chrono::steady_clock::now();
            const auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
            timeout = std::min(timeout, milliseconds <= 0 ? 0u : static_cast<DWORD>(std::min<std::int64_t>(milliseconds, INFINITE - 1ull)));
        };
        if (display_modal_phase.load(std::memory_order_acquire) == GraphicsUiPhase::AwaitingDisplayConfirmation)
            include_deadline(display_confirmation_deadline);
        if (settings_commit.HasPending() && !settings_commit.TimedOut()) include_deadline(settings_request_deadline);
        const auto pending_main_work = [&]() noexcept {
            MSG pending{};
            const auto input_gated = native_input_frame.InputGated();
            const bool messages = runtime_detail::PeekMainMessage(pending, !input_gated, PM_NOREMOVE);
            return messages || channels.stop_requested.load(std::memory_order_acquire) ||
                channels.sim_audio_events.Size() != 0 ||
                channels.renderer_settings_acks.Size() != 0 ||
                channels.ui_commands.Size() != 0 || native_input_frame.MainWorkPending() ||
                channels.renderer_graphics_ui.load(std::memory_order_acquire) != last_renderer_receipt;
        };
        if (main_wake.PrepareWait(pending_main_work, processed_wake_sequence))
        {
            const auto generation = main_wake.Sequence();
            // Recheck immediately before entering the OS wait. A later successful
            // producer push sets the manual event and cannot be lost by this wait.
            if (!pending_main_work() && main_wake.Sequence() == generation)
            {
                const auto handle = main_wake.Handle();
                const auto input_gated = native_input_frame.InputGated();
                const auto wait_result = MsgWaitForMultipleObjectsEx(1, &handle, timeout,
                    runtime_detail::MainMessageMask(input_gated),
                    runtime_detail::MainMessageFlags(input_gated));
                const auto wait_error = wait_result == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
                if (wait_result == WAIT_FAILED)
                    record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                        std::format("Main message/event wait failed: {}.", wait_error)));
            }
        }
        if (const auto error = main_wake.Error())
            record_thread_failure(Result::Failure(ErrorCode::InvalidState, "hs_runtime",
                std::format("Main wake event failed: {}.", error)));
    }
    if (ui_callback_out_of_memory) throw std::bad_alloc{};
    }
    catch (const std::bad_alloc &)
    {
        record_thread_failure(Result::Failure(ErrorCode::TaskFailed, "hs_runtime", "Out of memory"));
    }
    window.StopInput();
    request_stop();
    if (simulation_thread.joinable()) simulation_thread.join();
    else finish_simulation();
    // GraphicsSettingsCommit owns any in-flight request snapshot. Join before
    // that owner can be destroyed, including shutdown with an unconsumed ack.
    render_thread.join();
    audio.Shutdown();

    if (!config.smoke)
    {
        profile.best_level = channels.best_level;
        profile.total_wins += channels.completed_run_wins;
        profile.total_kills += channels.completed_run_kills;
        if (auto saved = save_store.SaveProfile(profile); !saved)
        {
            record_thread_failure(saved);
        }
    }

    {
        std::lock_guard lock(result_mutex);
        result = thread_result;
    }
    const auto final_tick = channels.completed_tick.load(std::memory_order_acquire);
    const auto checksum = channels.gameplay_checksum.load(std::memory_order_acquire);
    const auto rendered_frames = channels.rendered_frames.load(std::memory_order_acquire);
#ifdef HS_DEVELOPMENT_TOOLS
    const auto rendered_particles = channels.rendered_particles;
    auto valid =
        result && final_tick >= (config.smoke ? config.maximum_ticks : 0) && rendered_frames > 0 &&
        rendered_particles <= 10'000u &&
        channels.dropped_input_edges.load() == 0 &&
        channels.dropped_presentation_events.load() == 0;
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    if (config.record_playtest)
    {
        if (auto finished = playtest_recorder.Finish(valid); !finished)
        {
            result = finished;
            valid = false;
        }
    }
#endif

#ifdef HS_DEVELOPMENT_TOOLS
    if (capture_diagnostics)
    {
        WriteText(artifact_directory / "result.json",
                  std::format("{{\"schema_version\":1,\"scenario_id\":\"runtime-smoke\","
                              "\"seed\":{},\"maximum_ticks\":{},"
                              "\"mode\":\"offscreen_render\",\"execution_valid\":{},"
                              "\"assertions_passed\":{},"
                              "\"tick\":{},\"checksum\":{},\"rendered_frames\":{},"
                              "\"rendered_particles\":{},"
                              "\"content_hash\":{},\"generation_id\":\"{}\","
                              "\"worker_count\":{},"
                              "\"dropped_input_edges\":{},\"dropped_presentation_events\":{},"
                              "\"particle_effects_hash\":{}}}\n",
                              config.seed, config.maximum_ticks,
                              valid ? "true" : "false", valid ? "true" : "false", final_tick,
                              checksum, rendered_frames, rendered_particles, content_hash, deployment_id,
                              task_system.WorkerCount(),
                              channels.dropped_input_edges.load(),
                              channels.dropped_presentation_events.load(),
                              vfx_catalog.PayloadHash()));
    }
#endif

#ifdef HS_DEVELOPMENT_TOOLS
    if (!valid && result)
    {
        result = Result::Failure(ErrorCode::InvalidState, "hs_runtime",
            std::format("Runtime execution assertions failed (tick={}, frames={}, particles={}, dropped input={}, dropped events={}).",
                final_tick, rendered_frames, rendered_particles,
                channels.dropped_input_edges.load(), channels.dropped_presentation_events.load()));
    }
#endif
#ifdef HS_DEVELOPMENT_TOOLS
    return {result, final_tick, checksum, rendered_frames, playtest_recorder.Directory()};
#else
    return {result, final_tick, checksum, rendered_frames, {}};
#endif
}

} // namespace hs
