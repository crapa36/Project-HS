#pragma once

#include <hs/core/process_info.hpp>
#include <hs/core/result.hpp>
#include <hs/core/graphics_settings.hpp>
#include <hs/core/types.hpp>
#include <hs/renderer/translucency_diagnostics.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace hs
{

enum class SurfaceFrontend : std::uint8_t;
enum class GeometryFrontend : std::uint8_t;

// Unset value of the index-valued preview/capture options below.
inline constexpr std::uint32_t kNoConfigIndex = 0xFFFFFFFFu;

struct ApplicationTimelineAction
{
    Sequence sequence{};
    Tick target_tick{};
    std::uint8_t kind{};
    std::uint64_t value{};
    std::uint32_t secondary{};
    Float2 position{};
};

struct PreviewCamera
{
    float yaw{};
    float pitch{};
    float distance{};
    std::optional<Float3> target;
};

// Holds its camera from the previous view's tick until `tick`, then writes <name>.png.
struct CaptureView
{
    std::string name;
    PreviewCamera camera;
    Tick tick{};
    AssetId effect{}; // Test room exhibit to isolate; it starts kTestRoomCaptureLeadTicks after the previous effect's last view.
};
inline constexpr Tick kTestRoomCaptureLeadTicks = 30;

struct ApplicationConfig
{
    bool test_room{};
    std::optional<std::uint32_t> test_room_capture;
    float test_room_time{0.5f};
    bool smoke{};
    bool smoke_render_lockstep{};
    bool capture_smoke_frame{true};
    std::string smoke_capture_name;
    bool warp{};
    bool visible{true};
    bool validation{};
    bool gpu_validation{};
    bool vsync{true};
    bool bloom{true};
    bool resize_test{};
    bool borderless{};
    bool character_preview{};
    bool mute_audio{};
    std::uint32_t monster_preview_asset{kNoConfigIndex};
    std::uint32_t boss_vfx_capture{kNoConfigIndex};
    bool boss_phase2_capture{};
    std::uint32_t slime_family_preview_count{};
    bool environment_preview{};
    std::uint32_t monster_preview_clip{};
    float monster_preview_time{0.5f};
    std::optional<PreviewCamera> preview_camera;
    std::vector<CaptureView> capture_plan; // Ascending ticks; replaces the final smoke capture.
    std::uint32_t skill_vfx_capture{kNoConfigIndex};
    std::uint32_t skill_vfx_upgrade_mask{0xFFu};
    Float2 skill_vfx_aim{0.0f, 9.0f};
    std::optional<Float2> skill_vfx_move; // Run toward this point while the captured skill is used.
    bool capture_diagnostics{}; // Opt in to full performance CSV/NDJSON; ordinary play writes no detailed logs.
    bool capture_gpu_timings{true};
    std::uint32_t diagnostic_enemy_count{}; // Smoke + diagnostics only; zero keeps ordinary spawning.
    bool diagnostic_skill_rotation{}; // Enemy fixture with every relic and upgrade; casts the next active skill each second.
    bool capture_translucency_diagnostics{};
    TranslucencyDiagnosticsMode translucency_diagnostics_mode{TranslucencyDiagnosticsMode::Full};
    std::optional<GraphicsPreset> graphics_preset;
    std::optional<SurfaceFrontend> surface_frontend;
    std::optional<GraphicsOptionalQuality> pom_quality;
    std::optional<GraphicsOptionalQuality> volumetric_quality;
    std::optional<GeometryFrontend> geometry_frontend;
    bool record_playtest{};
    bool replay_compare{};
    std::uint32_t width{1280};
    std::uint32_t height{720};
    std::uint32_t frame_cap{60};
    std::uint32_t render_scale_percent{100};
    std::uint32_t camera_zoom_percent{100};
    std::uint32_t shadow_resolution{1024};
    std::uint32_t particle_percentage{100};
    bool resolution_explicit{};
    bool vsync_explicit{};
    bool frame_cap_explicit{};
    bool borderless_explicit{};
    bool render_scale_explicit{};
    bool shadow_resolution_explicit{};
    bool particle_percentage_explicit{};
    bool bloom_explicit{};
    std::uint64_t seed{1};
    Tick maximum_ticks{180};
    BarrierMode barrier_mode{BarrierMode::Automatic};
    std::filesystem::path artifact_directory;
    std::filesystem::path generation_pointer;
    std::filesystem::path playtest_output_directory;
    std::filesystem::path replay_directory;
    std::vector<ApplicationTimelineAction> timeline_actions;
};

struct ApplicationResult
{
    Result result{Result::Success()};
    Tick final_tick{};
    GameplayChecksum checksum{};
    std::uint64_t rendered_frames{};
    std::filesystem::path playtest_directory;
};

[[nodiscard]] ApplicationResult RunApplication(const ApplicationConfig &config,
    const std::filesystem::path &runtime_directory = CurrentExecutableDirectory());

}
