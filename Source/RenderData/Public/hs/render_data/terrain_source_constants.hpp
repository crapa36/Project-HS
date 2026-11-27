#pragma once
// Generated from the authored terrain materials and meadow surface.
#include <array>
#include <cstdint>

namespace hs::render_data {
inline constexpr std::array<float, 4> kTerrainSourceMetersPerTile{1.3f, 2.0f, 2.0f, 3.0f};
inline constexpr float kMeadowGroundHeightBound=6.081451f;
inline constexpr float kMeadowLandscapeHalfExtent=76.0f;
inline constexpr std::array<float, 2> kMeadowForkHearth{-6.85f, 3.25f};
inline constexpr std::array<float, 2> kMeadowSouthwestHearth{-23.8f, -20.2f};
inline constexpr std::uint32_t kMeadowSurfaceSeed=41703u;
}
