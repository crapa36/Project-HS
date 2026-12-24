#include "vfx_typed_entity_surface_commands.hpp"

namespace hs::runtime_detail
{
namespace
{
constexpr std::uint64_t kEnemyRenderPrefix = 2ull << 60;

// Adds what the effect draws on its body at this moment between start and until.
void Append(const VfxImage &image, VfxEffectHandle effect, VfxQuality quality, Tick started, Tick until, double now,
            const VfxEntitySurfaceCommand &body, std::vector<VfxEntitySurfaceCommand> &result)
{
    if (now < started || now >= until) return;
    const auto age = static_cast<float>((now - started) / static_cast<double>(until - started));
    for (std::size_t row = 0; row < image.entity_surface_recipes.size(); ++row)
    {
        const auto &recipe = image.entity_surface_recipes[row];
        if (recipe.effect_handle != effect || static_cast<std::uint32_t>(quality) < recipe.min_quality ||
            age < recipe.start || age >= recipe.end) continue;
        auto &command = result.emplace_back(body);
        command.owner_started_tick = started;
        command.owner_until_tick = until;
        command.current_tick = now;
        command.output_index = static_cast<std::uint32_t>(row);
        command.gradient_row = recipe.gradient_row;
        command.shape = recipe.shape;
        command.direction = recipe.direction;
        command.normalized_phase = command.gradient_age = (age - recipe.start) / (recipe.end - recipe.start);
        command.color = {recipe.rgb.x, recipe.rgb.y, recipe.rgb.z, 1};
        command.hdr = recipe.hdr;
        command.alpha = recipe.alpha;
        command.noise_scale = recipe.noise_scale;
        command.edge_width = recipe.edge_width;
    }
}
}

void AppendVfxTypedEntitySurfaceCommands(
    const VfxImage &image, std::span<const VfxEntitySurfaceEventCapture> events,
    std::span<const VfxEntitySurfacePersistentCapture> persistent, VfxQuality quality, double current_tick,
    double death_current_tick, std::vector<VfxEntitySurfaceCommand> &result)
{
    for (const auto &capture : events)
    {
        if (!capture.captured) continue;
        const auto &event = capture.input;
        const auto owner = std::get<VfxContextPayload>(event.payload).owner_id;
        const bool outlives_body = image.FindEntitySurface(event.effect_handle)->outlives_body != 0;
        VfxEntitySurfaceCommand body;
        body.render_instance_id = kEnemyRenderPrefix | owner;
        body.owner_id = owner;
        body.event_sequence = event.sequence;
        body.status_episode_generation = event.status_episode_generation;
        body.stable_seed = event.stable_seed;
        if (outlives_body)
        {
            body.has_retained_instance = true;
            body.retained_instance = capture.instance;
            body.has_retained_animation_pose = capture.has_animation_pose;
            body.retained_animation_pose = capture.animation_pose;
        }
        const auto length = static_cast<Tick>(image.Effect(event.effect_handle)->seconds * 60.0f);
        Append(image, event.effect_handle, quality, event.event_tick, event.event_tick + length,
            outlives_body ? std::max(current_tick, death_current_tick) : current_tick, body, result);
    }
    for (const auto &capture : persistent)
    {
        VfxEntitySurfaceCommand body;
        body.render_instance_id = capture.instance.stable_id;
        body.owner_id = capture.input.stable_id;
        body.status_episode_generation = capture.input.status_episode_generation;
        body.stable_seed = capture.input.stable_seed;
        Append(image, capture.input.effect_handle, quality, capture.owner_started_tick, capture.owner_until_tick, current_tick, body, result);
    }
}
}
