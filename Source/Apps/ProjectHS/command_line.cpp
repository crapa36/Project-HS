#include "command_line.hpp"

#if defined(HS_DEVELOPMENT_TOOLS)
#include <hs/core/cooked_format.hpp>
#include <hs/game_domain/game_types.hpp>

#include <nlohmann/json.hpp>
#endif

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace hs
{
namespace
{

template <class T>
bool ParseExact(std::string_view text, T &destination)
{
    auto candidate = destination;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, candidate);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return false;
    destination = candidate;
    return true;
}

std::optional<std::string_view> OptionValue(std::string_view argument, std::string_view prefix)
{
    if (!argument.starts_with(prefix)) return std::nullopt;
    return argument.substr(prefix.size());
}

void WarnIgnored(std::string_view argument, std::string_view reason)
{
    std::cerr << "ProjectHS: ignoring " << reason << " argument '" << argument << "'\n";
}

#if defined(HS_DEVELOPMENT_TOOLS)
std::optional<Float3> ParseTriplet(std::string_view text)
{
    const auto first = text.find(',');
    if (first == std::string_view::npos) return std::nullopt;
    const auto second = text.find(',', first + 1);
    if (second == std::string_view::npos) return std::nullopt;
    Float3 value{};
    if (!ParseExact(text.substr(0, first), value.x) ||
        !ParseExact(text.substr(first + 1, second - first - 1), value.y) ||
        !ParseExact(text.substr(second + 1), value.z) ||
        !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z))
        return std::nullopt;
    return value;
}

std::optional<PreviewCamera> ParsePreviewCamera(std::string_view text)
{
    const auto split = text.find('@');
    const auto orbit = ParseTriplet(text.substr(0, split));
    std::optional<Float3> target;
    if (split != std::string_view::npos) target = ParseTriplet(text.substr(split + 1));
    if (!orbit || orbit->x < -360.0f || orbit->x > 720.0f ||
        orbit->y < -80.0f || orbit->y > 80.0f ||
        orbit->z < 1.0f || orbit->z > 100.0f ||
        (split != std::string_view::npos &&
         (!target || std::max({std::abs(target->x), std::abs(target->y), std::abs(target->z)}) > 1000.0f)))
        return std::nullopt;
    return PreviewCamera{.yaw = orbit->x, .pitch = orbit->y, .distance = orbit->z, .target = target};
}

std::expected<std::vector<CaptureView>, std::string> LoadCapturePlan(const std::filesystem::path &path)
{
    using Json = nlohmann::json;
    std::ifstream file(path, std::ios::binary);
    const auto plan = Json::parse(file, nullptr, false);
    if (plan.is_discarded() || !plan.is_object() || !plan.contains("views") || !plan["views"].is_array() ||
        plan["views"].empty())
        return std::unexpected("expected a JSON object with a nonempty 'views' array");
    const auto hold = [](const Json &object, std::uint64_t fallback) -> std::optional<std::uint64_t> {
        if (!object.contains("ticks")) return fallback;
        const auto &ticks = object["ticks"];
        if (!ticks.is_number_unsigned() || ticks.get<std::uint64_t>() == 0 || ticks.get<std::uint64_t>() > 36'000)
            return std::nullopt;
        return ticks.get<std::uint64_t>();
    };
    const auto plan_hold = hold(plan, 90);
    if (!plan_hold) return std::unexpected("'ticks' must be 1..36000");
    std::vector<CaptureView> views;
    Tick tick{};
    for (const auto &entry : plan["views"])
    {
        if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string() ||
            !entry.contains("camera") || !entry["camera"].is_string())
            return std::unexpected("each view needs string 'name' and 'camera'");
        auto name = entry["name"].get<std::string>();
        if (name.empty() || !std::ranges::all_of(name, [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
            }) || std::ranges::contains(views, name, &CaptureView::name))
            return std::unexpected(std::format("view name '{}' must be unique [A-Za-z0-9_-]+", name));
        const auto camera = ParsePreviewCamera(entry["camera"].get<std::string>());
        const auto view_hold = hold(entry, *plan_hold);
        if (!camera || !view_hold) return std::unexpected(std::format("view '{}' has an invalid camera or ticks", name));
        tick += *view_hold;
        AssetId effect{};
        if (entry.contains("effect"))
        {
            if (!entry["effect"].is_string()) return std::unexpected(std::format("view '{}' has a non-string effect", name));
            effect = MakeAssetId(entry["effect"].get<std::string>());
        }
        if (!views.empty() && (views.back().effect.value == 0) != (effect.value == 0))
            return std::unexpected("either every view or no view names an effect");
        views.push_back({.name = std::move(name), .camera = *camera, .tick = tick, .effect = effect});
    }
    return views;
}

void EnableOffscreenSmoke(ApplicationConfig &config)
{
    config.smoke = true;
    config.visible = false;
    config.vsync = false;
    config.frame_cap = 0;
}
#endif

}

ApplicationConfig ParseProjectHsArguments(
    std::span<const std::string_view> args)
{
    ApplicationConfig config;
    for (const std::string_view argument : args)
    {
        const auto invalid = [&] { WarnIgnored(argument, "invalid"); };
#if defined(HS_DEVELOPMENT_TOOLS)
        if (argument == "--test-room") { config.test_room = true; continue; }
        if (const auto value = OptionValue(argument, "--test-room-capture="))
        {
            std::uint32_t station{};
            if (ParseExact(*value, station) && station > 0) config.test_room_capture = station;
            else invalid();
            continue;
        }
        if (const auto value = OptionValue(argument, "--test-room-time="))
        {
            float seconds{};
            if (ParseExact(*value, seconds) && std::isfinite(seconds) && seconds >= 0.0f && seconds <= 30.0f)
                config.test_room_time = seconds;
            else invalid();
            continue;
        }
        if (argument == "--smoke") { EnableOffscreenSmoke(config); continue; }
        if (argument == "--smoke-render-lockstep") { config.smoke_render_lockstep = true; continue; }
        if (const auto value = OptionValue(argument, "--graphics-preset="))
        {
            if (const auto preset = ParseGraphicsEnumToken<GraphicsPreset>(*value)) config.graphics_preset = *preset;
            else invalid();
            continue;
        }
        if (argument == "--warp") { config.warp = true; continue; }
        if (argument == "--validation") { config.validation = true; continue; }
        if (argument == "--gpu-validation")
        {
            config.validation = true;
            config.gpu_validation = true;
            continue;
        }
#endif
        if (argument == "--no-vsync" || argument == "--vsync")
        {
            config.vsync_explicit = true;
            config.vsync = argument == "--vsync";
            continue;
        }
        if (argument == "--borderless")
        {
            config.borderless_explicit = true;
            config.borderless = true;
            continue;
        }
        if (argument == "--mute") { config.mute_audio = true; continue; }
#if defined(HS_DEVELOPMENT_TOOLS)
        if (argument == "--environment-preview") { config.environment_preview = true; continue; }
        if (argument == "--character-preview") { config.character_preview = true; continue; }
        if (const auto value = OptionValue(argument, "--monster-preview="))
        {
            const auto first = value->find(',');
            const auto second = first == std::string_view::npos ? first : value->find(',', first + 1);
            std::uint32_t asset{}, clip{};
            float time{};
            if (second != std::string_view::npos &&
                ParseExact(value->substr(0, first), asset) &&
                ParseExact(value->substr(first + 1, second - first - 1), clip) &&
                ParseExact(value->substr(second + 1), time) &&
                asset < kEnemyArchetypeCount && clip < 5 && time >= 0.0f && time <= 1.0f)
            {
                config.monster_preview_asset = asset;
                config.monster_preview_clip = clip;
                config.monster_preview_time = time;
                config.character_preview = true;
                config.mute_audio = true;
                EnableOffscreenSmoke(config);
            }
            else invalid();
            continue;
        }
        if (const auto value = OptionValue(argument, "--boss-vfx-capture="))
        {
            std::uint32_t boss{};
            if (ParseExact(*value, boss) && boss < kBossKindCount)
            {
                config.boss_vfx_capture = boss;
                EnableOffscreenSmoke(config);
            }
            else invalid();
            continue;
        }
        if (argument == "--boss-phase2-capture")
        {
            config.boss_phase2_capture = true;
            EnableOffscreenSmoke(config);
            continue;
        }
        if (const auto value = OptionValue(argument, "--slime-family-preview="))
        {
            std::uint32_t count{};
            if (ParseExact(*value, count) && count >= 1 && count <= 300)
            {
                config.slime_family_preview_count = count;
                EnableOffscreenSmoke(config);
            }
            else invalid();
            continue;
        }
        if (const auto value = OptionValue(argument, "--preview-camera="))
        {
            if (const auto camera = ParsePreviewCamera(*value)) config.preview_camera = camera;
            else invalid();
            continue;
        }
        if (const auto value = OptionValue(argument, "--capture-plan="))
        {
            auto plan = LoadCapturePlan(std::filesystem::path(*value));
            if (!plan)
            {
                std::cerr << "ProjectHS: ignoring '" << argument << "': " << plan.error() << '\n';
                continue;
            }
            config.capture_plan = std::move(*plan);
            continue;
        }
        if (const auto value = OptionValue(argument, "--skill-vfx-capture="))
        {
            std::uint32_t skill{};
            if (ParseExact(*value, skill) && skill < kCombatSkillCount)
            {
                config.skill_vfx_capture = skill;
                EnableOffscreenSmoke(config);
            }
            else invalid();
            continue;
        }
        if (const auto value = OptionValue(argument, "--skill-vfx-upgrade-mask="))
        {
            std::uint32_t mask{};
            if (ParseExact(*value, mask)) config.skill_vfx_upgrade_mask = mask & 0xFFu;
            else invalid();
            continue;
        }
        const auto ground_point = [&](std::string_view value, auto &target) {
            const auto comma = value.find(',');
            Float2 point{};
            if (comma != std::string_view::npos &&
                ParseExact(value.substr(0, comma), point.x) && ParseExact(value.substr(comma + 1), point.y) &&
                std::isfinite(point.x) && std::isfinite(point.y))
                target = point;
            else invalid();
        };
        if (const auto value = OptionValue(argument, "--skill-vfx-aim="))
        {
            ground_point(*value, config.skill_vfx_aim);
            continue;
        }
        if (const auto value = OptionValue(argument, "--skill-vfx-move="))
        {
            ground_point(*value, config.skill_vfx_move);
            continue;
        }
        if (argument == "--record-playtest") { config.record_playtest = true; continue; }
        if (argument == "--no-playtest-recording") { config.record_playtest = false; continue; }
        if (const auto value = OptionValue(argument, "--playtest-output="))
        {
            config.playtest_output_directory = *value;
            config.record_playtest = true;
            continue;
        }
        if (const auto value = OptionValue(argument, "--replay="))
        {
            config.replay_directory = *value;
            continue;
        }
        if (const auto value = OptionValue(argument, "--replay-compare="))
        {
            config.replay_directory = *value;
            config.replay_compare = true;
            config.record_playtest = true;
            continue;
        }
#endif
        if (argument == "--no-bloom")
        {
            config.bloom_explicit = true;
            config.bloom = false;
            continue;
        }
        if (const auto value = OptionValue(argument, "--generation="))
        {
            config.generation_pointer = std::filesystem::path(*value);
            continue;
        }
#if defined(HS_DEVELOPMENT_TOOLS)
        if (argument == "--resize-test") { config.resize_test = true; continue; }
        if (argument == "--barriers=legacy") { config.barrier_mode = BarrierMode::Legacy; continue; }
        if (argument == "--barriers=enhanced") { config.barrier_mode = BarrierMode::Enhanced; continue; }
#endif
        if (const auto value = OptionValue(argument, "--camera-zoom="))
        {
            std::uint32_t zoom{};
            if (ParseExact(*value, zoom) && zoom >= 15 && zoom <= 120) config.camera_zoom_percent = zoom;
            else invalid();
            continue;
        }
#if defined(HS_DEVELOPMENT_TOOLS)
        if (const auto value = OptionValue(argument, "--ticks="))
        {
            if (!ParseExact(*value, config.maximum_ticks)) invalid();
            continue;
        }
        if (const auto value = OptionValue(argument, "--seed="))
        {
            if (!ParseExact(*value, config.seed)) invalid();
            continue;
        }
#endif
        if (const auto value = OptionValue(argument, "--frame-cap="))
        {
            std::uint32_t frame_cap{};
            if (ParseExact(*value, frame_cap) && frame_cap <= 1000)
            {
                config.frame_cap = frame_cap;
                config.frame_cap_explicit = true;
            }
            else invalid();
            continue;
        }
        if (const auto value = OptionValue(argument, "--render-scale="))
        {
            std::uint32_t percent{};
            if (ParseExact(*value, percent))
            {
                config.render_scale_percent = percent <= 75 ? 75u : 100u;
                config.render_scale_explicit = true;
            }
            else invalid();
            continue;
        }
        if (const auto value = OptionValue(argument, "--shadow="))
        {
            std::uint32_t resolution{};
            if (ParseExact(*value, resolution))
            {
                config.shadow_resolution = resolution <= 1024 ? 1024u : 2048u;
                config.shadow_resolution_explicit = true;
            }
            else invalid();
            continue;
        }
        if (const auto value = OptionValue(argument, "--particles="))
        {
            std::uint32_t percent{};
            if (ParseExact(*value, percent))
            {
                config.particle_percentage = percent <= 50 ? 50u : 100u;
                config.particle_percentage_explicit = true;
            }
            else invalid();
            continue;
        }
#if defined(HS_DEVELOPMENT_TOOLS)
        if (argument == "--capture-diagnostics") { config.capture_diagnostics = true; continue; }
        if (const auto value = OptionValue(argument, "--artifacts="))
        {
            config.artifact_directory = *value;
            continue;
        }
#endif
        if (const auto value = OptionValue(argument, "--resolution="))
        {
            const auto separator = value->find('x');
            std::uint32_t width{}, height{};
            if (separator != std::string_view::npos &&
                ParseExact(value->substr(0, separator), width) &&
                ParseExact(value->substr(separator + 1), height))
            {
                config.width = std::max(width, 640u);
                config.height = std::max(height, 360u);
                config.resolution_explicit = true;
            }
            else invalid();
            continue;
        }
        WarnIgnored(argument, "unrecognized");
    }
#if defined(HS_DEVELOPMENT_TOOLS)
    if (!config.capture_plan.empty() && config.capture_plan.front().effect.value && !config.test_room_capture)
        config.test_room_capture = 1;
    if (config.test_room_capture)
    {
        config.test_room = true;
        EnableOffscreenSmoke(config);
        config.smoke_render_lockstep = true;
        config.mute_audio = true;
        config.maximum_ticks = 30 + static_cast<Tick>(std::ceil(config.test_room_time * 60.0f));
    }
    if (!config.capture_plan.empty())
    {
        EnableOffscreenSmoke(config);
        config.smoke_render_lockstep = true;
        config.mute_audio = true;
        config.capture_smoke_frame = false;
        config.maximum_ticks = config.capture_plan.back().tick;
    }
#endif
    return config;
}

}
