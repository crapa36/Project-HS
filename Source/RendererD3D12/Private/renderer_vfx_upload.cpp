#include "renderer_vfx_upload.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <string_view>

namespace hs
{
void AppendVfxLights(const VfxLightInputs &inputs, std::vector<VfxLightCandidate> &candidates,
    std::vector<LightView> &owned_lights, std::vector<std::uint64_t> &transient_ids)
{
    const auto &cull = inputs.cull;
    candidates.clear();
    for (const auto &source : inputs.sources)
    {
        if (inputs.limit == 0 || source.intensity == 0) continue;
        const auto world = DirectX::XMVectorSet(source.position.x, source.position.y, source.position.z, 1);
        DirectX::XMFLOAT3 view_position;
        DirectX::XMStoreFloat3(&view_position, DirectX::XMVector3TransformCoord(world, cull.view));
        bool on_screen = view_position.z + source.radius > cull.near_plane && view_position.z - source.radius < cull.far_plane;
        const float distance = std::max(view_position.z, cull.near_plane);
        if (std::abs(view_position.x) - view_position.z * cull.tangent_x > source.radius * cull.plane_x_scale ||
            std::abs(view_position.y) - view_position.z * cull.tangent_y > source.radius * cull.plane_y_scale) on_screen = false;
        candidates.push_back({&source, on_screen ? std::min(1.0f, source.radius * source.radius / (distance * distance)) : 0.0f});
    }
    const auto prefix = candidates.begin() + static_cast<std::ptrdiff_t>(
        std::min<std::size_t>(candidates.size(), inputs.limit));
    std::partial_sort(candidates.begin(), prefix, candidates.end(), [](const auto &a, const auto &b) {
        if (a.source->importance != b.source->importance) return a.source->importance > b.source->importance;
        if (a.area != b.area) return a.area > b.area;
        return a.source->stable_id < b.source->stable_id;
    });
    for (const auto &candidate : candidates)
    {
        const auto &source = *candidate.source;
        if (transient_ids.size() >= inputs.limit) break;
        LightView point;
        constexpr char prefix_text[] = "vfx/light/";
        std::array<char, 30> stable_id_text{};
        std::copy_n(prefix_text, sizeof(prefix_text) - 1, stable_id_text.begin());
        const auto converted = std::to_chars(stable_id_text.data() + sizeof(prefix_text) - 1,
            stable_id_text.data() + stable_id_text.size(), source.stable_id);
        point.stable_id = MakeAssetId(std::string_view(stable_id_text.data(),
            static_cast<std::size_t>(converted.ptr - stable_id_text.data()))).value;
        point.type = LightType::Point;
        point.unit = LightUnit::RadiantIntensity;
        point.position = source.position;
        point.range = source.radius;
        point.color = source.linear_rgb;
        point.quantity = source.intensity;
        point.legacy_attenuation = true;
        point.revision = inputs.revision;
        if (owned_lights.empty())
            owned_lights.assign(inputs.scene_lights.begin(), inputs.scene_lights.end());
        transient_ids.push_back(point.stable_id);
        owned_lights.push_back(point);
    }
}
}
