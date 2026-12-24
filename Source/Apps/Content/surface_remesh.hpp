#pragma once
#include <hs/core/cooked_format.hpp>
#include <cstdint>
#include <span>
#include <vector>

namespace hs::content
{
struct Surface
{
    std::vector<SkinnedVertex> vertices;
    std::vector<std::uint32_t> indices;
};

struct RemeshLimits
{
    double surface_error{}; // Metres the new surface may leave the source.
    double line_error{};    // Metres a border, seam or crease may move sideways, with its texture.
    double crease_cosine{}; // Normals that differ less are shaded as one smooth surface.
    double largest_edge{};  // Where the surface is flat, in median source edges.
    double metres_per_texture_unit{};
};

// Rebuilds one connected piece with near-equilateral triangles. Their size follows curvature and changes gradually.
// Open borders, material borders, texture seams and hard creases keep their line.
// Appends to `result`.
void RemeshPiece(std::span<const SkinnedVertex> vertices, std::span<const std::uint32_t> indices,
                 const RemeshLimits &limits, Surface &result);
}
