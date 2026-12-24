#include "vfx_cooker.hpp"
#include <hs/core/cooked_format.hpp>
#include <DirectXPackedVector.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace hs::content
{
namespace
{
using Json = nlohmann::json;

void Require(bool condition, const std::string &message)
{
    if (!condition) throw std::runtime_error("VFX " + message);
}
void Keys(const Json &object, std::initializer_list<std::string_view> required, std::initializer_list<std::string_view> optional,
    const std::string &where)
{
    Require(object.is_object(), where + ": expected an object");
    for (const auto key : required) Require(object.contains(key), where + ": missing " + std::string(key));
    for (const auto &[key, value] : object.items())
        Require(std::ranges::contains(required, key) || std::ranges::contains(optional, key), where + ": unknown field " + key);
}
float Number(const Json &value, float low, float high, const std::string &where)
{
    Require(value.is_number(), where + ": expected a number");
    const auto number = value.get<float>();
    Require(std::isfinite(number) && number >= low && number <= high, where + ": number out of range");
    return number;
}
template <class Enum>
Enum Name(const Json &value, std::initializer_list<std::string_view> names, const std::string &where)
{
    const auto text = value.get<std::string>();
    const auto found = std::ranges::find(names, text);
    Require(found != names.end(), where + ": unknown name " + text);
    return static_cast<Enum>(found - names.begin());
}
constexpr float kAny = 1.0e6f;

// Fields that every authored overlay shares.
template <class Recipe>
void ReadLook(const Json &row, const Json &source, Recipe &recipe, const std::string &where)
{
    const auto &gradients = source.at("gradients");
    const auto gradient = gradients.find(row.at("gradient").get<std::string>());
    Require(gradient != gradients.end(), where + ": unknown gradient");
    recipe.gradient_row = static_cast<std::uint32_t>(std::distance(gradients.begin(), gradient));
    const auto &span = row.at("span"), &color = row.at("color");
    Require(span.size() == 2 && color.size() == 3, where + ": expected a span of two and a colour of three");
    recipe.start = Number(span[0], 0, 1, where);
    recipe.end = Number(span[1], 0, 1, where);
    Require(recipe.start < recipe.end, where + ": empty span");
    recipe.rgb = {Number(color[0], 0, kAny, where), Number(color[1], 0, kAny, where), Number(color[2], 0, kAny, where)};
    recipe.alpha = Number(row.at("alpha"), 0, 1, where);
    recipe.hdr = Number(row.at("hdr"), 0, kAny, where);
}
}

VfxImageData CookVfxImage(const Json &source)
{
    Keys(source, {"effects", "screen_overlays", "entity_surfaces", "gradients"}, {}, "source");
    VfxImageData image;
    std::vector<std::pair<std::string, const Json *>> named;
    for (const auto &row : source.at("effects")) named.emplace_back(row.at("id").get<std::string>(), &row);
    std::ranges::sort(named, {}, &std::pair<std::string, const Json *>::first);
    std::set<std::uint64_t> ids;
    for (const auto &[name, row] : named)
    {
        Keys(*row, {"id", "input", "payload"}, {"seconds"}, name);
        VfxEffectRecord effect{.effect_id = MakeAssetId(name).value, .handle = static_cast<VfxEffectHandle>(image.effects.size() + 1)};
        Require(ids.insert(effect.effect_id).second, name + ": duplicate effect");
        effect.input_mode = Name<VfxInputMode>(row->at("input"), {"event", "persistent"}, name);
        effect.payload_kind = Name<VfxPayloadKind>(row->at("payload"), {"point", "context", "projectile", "circle", "cone", "line", "ring_gaps", "safe_sector", "entity", "link"}, name);
        if (row->contains("seconds"))
        {
            effect.seconds = Number(row->at("seconds"), 0, 60, name);
            Require(effect.Timed(), name + ": a fixed length must be positive");
        }
        image.effects.push_back(effect);
    }
    const auto effect_of = [&](const Json &value, const std::string &where) -> const VfxEffectRecord & {
        const auto name = value.get<std::string>();
        const auto found = std::ranges::find(named, name, &std::pair<std::string, const Json *>::first);
        Require(found != named.end(), where + ": unknown effect " + name);
        return image.effects[static_cast<std::size_t>(found - named.begin())];
    };

    for (const auto &row : source.at("screen_overlays"))
    {
        Keys(row, {"effect", "shape", "span", "gradient", "color", "alpha", "hdr", "center_clear", "edge_power"}, {}, "screen overlay");
        const auto &effect = effect_of(row.at("effect"), "screen overlay");
        const auto where = "screen overlay of " + row.at("effect").get<std::string>();
        Require(effect.payload_kind == VfxPayloadKind::Context && effect.Timed() == (effect.input_mode == VfxInputMode::Event),
            where + ": expected a timed event or a live state with a context payload");
        VfxScreenRecipe recipe{.effect_handle = effect.handle};
        recipe.shape = Name<VfxScreenShape>(row.at("shape"), {"vignette", "directional_arc"}, where);
        ReadLook(row, source, recipe, where);
        recipe.center_clear = Number(row.at("center_clear"), 0, 0.99f, where);
        recipe.edge_power = Number(row.at("edge_power"), 0.01f, kAny, where);
        image.screen_recipes.push_back(recipe);
    }

    for (const auto &row : source.at("entity_surfaces"))
    {
        Keys(row, {"effect", "shape", "span", "gradient", "color", "alpha", "hdr", "direction", "noise_scale", "edge_width",
            "min_quality"}, {"outlives_body"}, "entity surface");
        const auto &effect = effect_of(row.at("effect"), "entity surface");
        const auto where = "entity surface of " + row.at("effect").get<std::string>();
        const bool event = effect.input_mode == VfxInputMode::Event;
        Require(effect.Timed() == event && effect.payload_kind == (event ? VfxPayloadKind::Context : VfxPayloadKind::Entity),
            where + ": expected a timed context event or a live entity state");
        VfxEntitySurfaceRecipe recipe{.effect_handle = effect.handle};
        recipe.shape = Name<VfxEntitySurfaceShape>(row.at("shape"), {"transition", "dissolve_edge"}, where);
        recipe.direction = Name<VfxEntitySurfaceDirection>(row.at("direction"), {"up", "up_and_out"}, where);
        recipe.min_quality = static_cast<std::uint32_t>(Name<VfxQuality>(row.at("min_quality"), {"low", "medium", "high"}, where));
        recipe.outlives_body = row.value("outlives_body", false) ? 1u : 0u;
        ReadLook(row, source, recipe, where);
        recipe.noise_scale = Number(row.at("noise_scale"), 0.01f, kAny, where);
        recipe.edge_width = Number(row.at("edge_width"), 0.001f, 1, where);
        image.entity_surface_recipes.push_back(recipe);
    }
    return image;
}

std::vector<std::byte> CookVfxGradientLut(const Json &source)
{
    using Texel = std::array<float, 4>;
    constexpr std::uint32_t width = 256, texel_bytes = 8;
    const auto stop_texel = [](const Json &stop, const std::string &name) {
        const auto hex = stop.at(1).get<std::string>();
        Require(stop.size() == 3 && hex.size() == 7 && hex.front() == '#', "gradient " + name + ": expected [time, #rrggbb, alpha]");
        Texel texel{};
        for (std::size_t channel = 0; channel < 3; ++channel)
        {
            const float encoded = static_cast<float>(std::stoul(hex.substr(1 + channel * 2, 2), nullptr, 16)) / 255.0f;
            texel[channel] = encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
        }
        texel[3] = Number(stop.at(2), 0, 1, name);
        return texel;
    };

    const auto &gradients = source.at("gradients");
    const auto height = static_cast<std::uint32_t>(gradients.size());
    // DDS_HEADER and its DX10 extension: 2D RGBA16F, one array slice and one mip.
    std::array<std::uint32_t, 37> header{0x20534444u, 124, 0x100fu, height, width, width * texel_bytes, 0, 1};
    header[19] = 32;
    header[20] = 4; // The format is named by a four-character code.
    header[21] = 0x30315844u;
    header[27] = 0x1000u;
    header[32] = 10; // DXGI_FORMAT_R16G16B16A16_FLOAT
    header[33] = 3;
    header[35] = 1;
    std::vector<std::byte> bytes;
    bytes.append_range(std::as_bytes(std::span(header)));
    for (const auto &[name, stops] : gradients.items())
    {
        Require(stops.size() >= 2 && stops.front().at(0) == 0.0 && stops.back().at(0) == 1.0, "gradient " + name + ": must run from 0 to 1");
        for (std::size_t i = 1; i < stops.size(); ++i)
            Require(stops[i - 1].at(0) < stops[i].at(0), "gradient " + name + ": stops must be ordered");
        for (std::uint32_t x = 0; x < width; ++x)
        {
            const float time = static_cast<float>(x) / static_cast<float>(width - 1);
            std::size_t end = 1;
            while (end + 1 < stops.size() && stops[end][0].get<float>() < time) ++end;
            const float from = stops[end - 1][0].get<float>(), to = stops[end][0].get<float>();
            const auto first = stop_texel(stops[end - 1], name), last = stop_texel(stops[end], name);
            const float fraction = std::clamp((time - from) / (to - from), 0.0f, 1.0f);
            std::array<DirectX::PackedVector::HALF, 4> packed{};
            for (std::size_t channel = 0; channel < packed.size(); ++channel)
                packed[channel] = DirectX::PackedVector::XMConvertFloatToHalf(std::lerp(first[channel], last[channel], fraction));
            bytes.append_range(std::as_bytes(std::span(packed)));
        }
    }
    return bytes;
}
}
