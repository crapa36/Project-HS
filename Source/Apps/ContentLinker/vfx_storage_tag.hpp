#pragma once

#include <hs/core/canonical_bytes.hpp>
#include <hs/core/sha256.hpp>
#include <hs/runtime/shipping_content.hpp>

#include <algorithm>
#include <array>

namespace hs::shipping
{
inline std::array<std::byte, 8> VfxStorageTag(const ShippingRange &range)
{
    CanonicalBytes bytes("project-hs-shipping-vfx-storage", 2);
    bytes.Fields(range.offset, range.size);
    bytes.Blob(range.digest);
    const auto digest = Sha256(bytes.View());
    std::array<std::byte, 8> tag{};
    std::copy_n(digest.begin(), tag.size(), tag.begin());
    return tag;
}
}
