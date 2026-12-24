#include <hs/runtime/vfx_image_io.hpp>
#include <array>
#include <cstring>
#include <type_traits>
#include <utility>

namespace hs
{
namespace
{
struct Header
{
    std::uint32_t magic{0x34565348u}, format{8};
    std::array<std::uint32_t, 3> counts{};
};

// The sections in file order.
template <class Image, class Visit> void EachSection(Image &image, Visit &&visit)
{
    visit(image.effects);
    visit(image.screen_recipes);
    visit(image.entity_surface_recipes);
}
}

std::vector<std::byte> EncodeVfxImage(const VfxImageData &image)
{
    Header header;
    std::size_t section{}, size = sizeof(Header);
    EachSection(image, [&](const auto &rows) {
        header.counts[section++] = static_cast<std::uint32_t>(rows.size());
        size += std::as_bytes(std::span(rows)).size();
    });
    std::vector<std::byte> bytes;
    bytes.reserve(size);
    bytes.append_range(std::as_bytes(std::span(&header, 1)));
    EachSection(image, [&](const auto &rows) { bytes.append_range(std::as_bytes(std::span(rows))); });
    return bytes;
}

Result DecodeVfxImage(std::span<const std::byte> bytes, VfxImageData &output)
{
    const auto invalid = [](const char *message) { return Result::Failure(ErrorCode::InvalidArgument, "hs_vfx", message); };
    Header header;
    const Header expected;
    if (bytes.size() < sizeof(header)) return invalid("VFX image is truncated.");
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.magic != expected.magic || header.format != expected.format) return invalid("VFX image format does not match.");
    bytes = bytes.subspan(sizeof(header));
    VfxImageData loaded;
    std::size_t section{};
    bool complete = true;
    EachSection(loaded, [&](auto &rows) {
        using Record = typename std::remove_reference_t<decltype(rows)>::value_type;
        static_assert(std::is_trivially_copyable_v<Record>);
        const std::size_t count = header.counts[section++], size = count * sizeof(Record);
        complete = complete && size <= bytes.size();
        if (!complete) return;
        rows.resize(count);
        if (size != 0) std::memcpy(rows.data(), bytes.data(), size);
        bytes = bytes.subspan(size);
    });
    if (!complete || !bytes.empty()) return invalid("VFX image sections do not match its size.");
    loaded.effect_lookup_by_id.reserve(loaded.effects.size());
    for (const auto &effect : loaded.effects) loaded.effect_lookup_by_id.push_back({effect.effect_id, effect.handle});
    std::ranges::sort(loaded.effect_lookup_by_id, {}, &VfxEffectLookupRecord::effect_id);
    output = std::move(loaded);
    return Result::Success();
}
}
