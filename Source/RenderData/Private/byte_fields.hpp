#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

namespace hs::render_data::detail
{
// Little-endian fixed-width fields shared by the RenderData package codecs.
// Out-of-range access throws std::runtime_error, which package readers already handle.
inline void RequireByteField(std::size_t size, std::size_t offset, std::size_t width)
{
    if (width > 8 || offset > size || width > size - offset)
        throw std::runtime_error("render data: byte field out of range");
}

inline void PutLe(std::span<std::byte> bytes, std::size_t offset, std::uint64_t value,
                  std::size_t width)
{
    RequireByteField(bytes.size(), offset, width);
    for (std::size_t i = 0; i < width; ++i)
        bytes[offset + i] = std::byte((value >> (8 * i)) & 0xffu);
}

[[nodiscard]] inline std::uint64_t GetLe(std::span<const std::byte> bytes, std::size_t offset,
                                         std::size_t width)
{
    RequireByteField(bytes.size(), offset, width);
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < width; ++i)
        value |= std::uint64_t(std::to_integer<unsigned>(bytes[offset + i])) << (8 * i);
    return value;
}

inline void PutFloat(std::span<std::byte> bytes, std::size_t offset, float value)
{
    static_assert(sizeof(float) == 4);
    PutLe(bytes, offset, std::bit_cast<std::uint32_t>(value), 4);
}

[[nodiscard]] inline float GetFloat(std::span<const std::byte> bytes, std::size_t offset)
{
    return std::bit_cast<float>(static_cast<std::uint32_t>(GetLe(bytes, offset, 4)));
}
} // namespace hs::render_data::detail
