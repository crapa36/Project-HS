#pragma once

#include <hs/core/result.hpp>
#include <hs/core/types.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace hs
{

inline constexpr std::uint16_t kCookedFormatVersion = 1;
inline constexpr std::uint16_t kLittleEndianMarker = 0x4C45;
inline constexpr std::uint32_t kMaxCharacterBones = 128;
inline constexpr std::uint32_t kMaxCharacterMaterials = 8;

enum class CharacterAnimationClip : std::uint8_t
{
    Idle,
    Run,
    Draw,
    Recoil,
    Death,
    Count,
};

struct SkinnedVertex
{
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
    std::array<std::uint16_t, 4> bone_indices{};
    std::array<float, 4> bone_weights{};
    std::array<float, 2> uv{};
    std::array<float, 4> tangent{};
    std::uint16_t material_index{};
    std::uint16_t reserved{};
};

static_assert(sizeof(SkinnedVertex) == 76);

struct CharacterClipHeader
{
    CharacterAnimationClip clip{};
    std::uint8_t looping{};
    std::uint16_t reserved{};
    std::uint32_t first_transform{};
    std::uint32_t frame_count{};
    float duration_seconds{};
};

static_assert(sizeof(CharacterClipHeader) == 16);

struct CharacterLocalTransform
{
    std::array<float, 3> translation{};
    float translation_padding{};
    std::array<float, 4> rotation{0.0f, 0.0f, 0.0f, 1.0f};
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
    float scale_padding{};
};

static_assert(sizeof(CharacterLocalTransform) == 48);

struct CookedHeader
{
    std::array<char, 4> magic{'H', 'S', 'B', 'N'};
    std::uint16_t format_version{kCookedFormatVersion};
    std::uint16_t endian_marker{kLittleEndianMarker};
    std::uint64_t schema_hash{};
    std::uint64_t source_hash{};
    std::uint32_t table_offset{sizeof(CookedHeader)};
    std::uint32_t table_count{};
    std::uint32_t payload_size{};
    std::uint32_t payload_crc32{};
};

static_assert(sizeof(CookedHeader) == 40);

inline constexpr std::uint64_t kFnv1a64Offset = 14695981039346656037ull;
inline constexpr std::uint64_t kFnv1a64Prime = 1099511628211ull;

[[nodiscard]] constexpr std::uint64_t Fnv1a64Append(std::uint64_t hash, std::string_view text) noexcept
{
    for (const auto character : text)
    {
        hash ^= static_cast<std::uint8_t>(character);
        hash *= kFnv1a64Prime;
    }
    return hash;
}

[[nodiscard]] std::uint64_t Fnv1a64(std::span<const std::byte> bytes) noexcept;
[[nodiscard]] constexpr std::uint64_t Fnv1a64(std::string_view text) noexcept
{
    return Fnv1a64Append(kFnv1a64Offset, text);
}
[[nodiscard]] std::uint32_t Crc32(std::span<const std::byte> bytes) noexcept;
[[nodiscard]] AssetId MakeAssetId(std::string_view normalized) noexcept;
[[nodiscard]] Result ReadCookedHeader(const std::filesystem::path &path,
                                      CookedHeader &header,
                                      std::uint64_t expected_schema_hash = 0);
[[nodiscard]] Result ReadCookedPayload(const std::filesystem::path &path,
                                       std::uint64_t expected_schema_hash,
                                       CookedHeader &header,
                                       std::vector<std::byte> &payload);

} // namespace hs
