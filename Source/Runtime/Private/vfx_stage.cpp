#include "vfx_cues.hpp"
#include "vfx_stable_id.hpp"
#include <algorithm>
#include <cmath>

namespace hs::runtime_detail
{
using namespace authored;
namespace
{
constexpr float kBowReach = 0.5f;
}

void VfxStage::BeginFrame() noexcept
{
    emitters_.clear();
    lights_.clear();
    camera_kick_ = {};
}

void VfxStage::SortByLayer()
{
    std::ranges::stable_sort(emitters_, {}, [](const VfxEmitterInput &e) { return LayerOf(e.material); });
}

void VfxStage::Light(std::uint64_t id, Float3 position, float radius, Float3 color, float intensity)
{
    if (intensity <= 0.01f) return;
    const VfxLightInput light{.stable_id = std::max<std::uint64_t>(VfxIdMix(id), 1), .position = position, .radius = radius,
        .linear_rgb = color, .intensity = intensity, .importance = 90};
    // The legs of a turning arrow share its identity and therefore one light, the brightest.
    const auto same = std::ranges::find(lights_, light.stable_id, &VfxLightInput::stable_id);
    if (same == lights_.end()) lights_.push_back(light);
    else if (same->intensity < intensity) *same = light;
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

float VfxStage::FlashShare(const Blast &blast) const noexcept
{
    const auto together = std::ranges::count_if(blasts, [&](const Blast &other) {
        return other.draw == blast.draw && std::abs(other.tick - blast.tick) < 6.0;
    });
    return 1.0f / std::sqrt(static_cast<float>(std::max<std::ptrdiff_t>(together, 1)));
}
}
