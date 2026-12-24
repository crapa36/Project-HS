#include "vfx_typed_screen_commands.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace hs::runtime_detail
{
void VfxLowHealthPulseState::Advance(std::uint64_t stable,std::uint64_t owner,Tick tick,float ratio) noexcept
{
    if(stable_id!=stable||owner_id!=owner||tick<last_tick)
    {
        Clear();stable_id=stable;owner_id=owner;last_tick=entered_tick=previous_tick=tick;
    }
    if(tick>last_tick)
    {
        previous_tick=last_tick;previous_phase=phase;previous_frequency=frequency;
    }
    phase=std::fmod(phase+double(tick-last_tick)*double(frequency)/60.0,1.0);
    last_tick=tick;frequency=2.0f-ratio/0.35f;
}
double VfxLowHealthPulseState::PhaseAt(double display_tick) const noexcept
{
    if(display_tick>=last_tick)return phase;
    const double elapsed=std::max(0.0,display_tick-static_cast<double>(previous_tick));
    return std::fmod(previous_phase+elapsed*previous_frequency/60.0,1.0);
}
float VfxLowHealthPulseState::EntryFade(double display_tick) const noexcept
{
    return static_cast<float>(std::clamp((display_tick-static_cast<double>(entered_tick))/9.0,0.0,1.0));
}

void BuildVfxTypedScreenCommands(const VfxImage &image, std::span<const VfxEventInput> events,
    std::span<const VfxPersistentInput> persistent, Tick observation_tick, double display_tick,
    VfxLowHealthPulseState &pulse, std::vector<VfxScreenInput> &output)
{
    output.clear();
    // Calls visit with every overlay of the effect.
    const auto each_overlay = [&](VfxEffectHandle handle, auto &&visit) {
        for (std::size_t row = 0; row < image.screen_recipes.size(); ++row)
        {
            const auto &recipe = image.screen_recipes[row];
            if (recipe.effect_handle != handle) continue;
            VfxScreenInput command;
            command.output_index = static_cast<std::uint32_t>(row);
            command.gradient_row = recipe.gradient_row;
            command.shape = recipe.shape;
            command.color = {recipe.rgb.x, recipe.rgb.y, recipe.rgb.z, 1};
            command.alpha = recipe.alpha;
            command.hdr = recipe.hdr;
            command.center_clear = recipe.center_clear;
            command.edge_power = recipe.edge_power;
            if (visit(recipe, command)) output.push_back(command);
        }
    };
    // Several bites in a row are one warning, told by the latest; stacking them would drown the view.
    const VfxEventInput *latest{};
    for (const auto &event : events)
        if (image.IsScreenEffect(event.effect_handle) && display_tick >= event.event_tick &&
            (!latest || std::pair(event.event_tick, event.sequence) > std::pair(latest->event_tick, latest->sequence)))
            latest = &event;
    if (latest)
    {
        const auto &direction = std::get<VfxContextPayload>(latest->payload).direction;
        const float age = static_cast<float>(display_tick - latest->event_tick) / 60.0f / image.Effect(latest->effect_handle)->seconds;
        each_overlay(latest->effect_handle, [&](const VfxScreenRecipe &recipe, VfxScreenInput &command) {
            command.event_sequence = latest->sequence;
            command.source_direction = {-direction.x, -direction.y, -direction.z};
            command.gradient_age = std::clamp((age - recipe.start) / (recipe.end - recipe.start), 0.0f, 1.0f);
            return age >= recipe.start && age < recipe.end;
        });
    }
    const auto low_health = std::ranges::find(persistent, PersistentVfxKind::PlayerLowHealthVignette, &VfxPersistentInput::source_visual_kind);
    if (low_health == persistent.end())
    {
        pulse.Clear();
        return;
    }
    const auto &context = std::get<VfxContextPayload>(low_health->payload);
    pulse.Advance(low_health->stable_id, context.owner_id, observation_tick, context.ratio01);
    each_overlay(low_health->effect_handle, [&](const VfxScreenRecipe &, VfxScreenInput &command) {
        command.owner_id = low_health->stable_id;
        command.gradient_age = static_cast<float>(pulse.PhaseAt(display_tick));
        command.envelope = pulse.EntryFade(display_tick) *
            (0.75f + 0.25f * std::cos(2.0f * std::numbers::pi_v<float> * command.gradient_age));
        return true;
    });
}
}
