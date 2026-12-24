#include "vfx_cues.hpp"
#include "vfx_stable_id.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace hs::runtime_detail
{
using namespace authored;
namespace
{
constexpr float kBowReach = 0.5f;

// The age at which the vertex shader hides the last element of an emitter.
float EndAge(const VfxEmitterInput &e)
{
    constexpr float never = std::numeric_limits<float>::infinity();
    switch (e.behavior)
    {
    case VfxEmitterMotion::Gather:
    case VfxEmitterMotion::Rise: return never;
    case VfxEmitterMotion::Fall: return e.motion[0] > 0 ? never : e.lifetime + e.motion[1];
    case VfxEmitterMotion::PathScatter:
    case VfxEmitterMotion::PathRibbon: return e.lifetime + Length(e.end - e.origin) / e.motion[0];
    default: return e.lifetime;
    }
}
}

void VfxStage::Add(const Blast &blast)
{
    blasts.insert(std::ranges::upper_bound(blasts, blast.tick, {}, &Blast::tick), blast);
}

std::span<Blast> VfxStage::BlastsNear(double tick, double ticks) noexcept
{
    const auto first = std::ranges::lower_bound(blasts, tick - ticks, {}, &Blast::tick);
    return {first, std::ranges::upper_bound(first, blasts.end(), tick + ticks, {}, &Blast::tick)};
}

void VfxStage::BeginFrame() noexcept
{
    for (auto &layer : layers_) layer.clear();
    emitters_.clear();
    lights_.clear();
    light_slots_.clear();
    shared_flash_ = {};
    camera_kick_ = {};
}

void VfxStage::Emit(const VfxEmitterInput &emitter)
{
    if (emitter.age < EndAge(emitter)) layers_[std::to_underlying(LayerOf(emitter.material))].push_back(emitter);
}

void VfxStage::EndFrame()
{
    for (const auto &layer : layers_) emitters_.insert(emitters_.end(), layer.begin(), layer.end());
}

void VfxStage::Light(std::uint64_t id, Float3 position, float radius, Float3 color, float intensity)
{
    if (intensity <= 0.01f) return;
    const VfxLightInput light{.stable_id = std::max<std::uint64_t>(VfxIdMix(id), 1), .position = position, .radius = radius,
        .linear_rgb = color, .intensity = intensity, .importance = 90};
    // The legs of a turning arrow share its identity and therefore one light, the brightest.
    const auto [slot, unseen] = light_slots_.try_emplace(light.stable_id, lights_.size());
    if (unseen) lights_.push_back(light);
    else if (lights_[slot->second].intensity < intensity) lights_[slot->second] = light;
}

void VfxStage::Kick(Float3 direction, float metres, float age)
{
    if (age < 0 || age > 0.4f) return;
    camera_kick_ = camera_kick_ + direction * (metres * std::exp(-age * 13.0f) * std::cos(age * 46.0f));
}

BowPose VfxStage::BowAt(Float3 ground, Float3 direction) const noexcept
{
    return bow.value_or(BowPose{ground + kUp * kBowHeight + direction * kBowReach, direction});
}

float VfxStage::FlashShare(const Blast &blast) noexcept
{
    if (shared_flash_.draw != blast.draw || shared_flash_.tick != blast.tick)
    {
        const auto together = std::ranges::count(BlastsNear(blast.tick, 5.0), blast.draw, &Blast::draw);
        shared_flash_ = {blast.tick, blast.draw, 1.0f / std::sqrt(static_cast<float>(std::max<std::ptrdiff_t>(together, 1)))};
    }
    return shared_flash_.share;
}
}
