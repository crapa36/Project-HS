#pragma once

#include <hs/render_data/geometry_package.hpp>
#include <hs/render_data/render_snapshot_values.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

// Meshes of the things that lie on the ground or fly: pickups and the player's arrow. Each fits a unit cube.
namespace hs::item_meshes
{
// Mirrors HsItemPart in project_items.hlsli. Every triangle belongs to one part, carried in the u coordinate.
enum class Part : std::uint8_t
{
    Crystal, Glass, Liquid, Cork, Gold, Emblem, MagnetRed, Steel, Wood, RelicGlow, ArrowShaft, ArrowHead, ArrowVane
};

using render_data::ExpandedVertex;
using Vec = std::array<float, 3>;

inline Vec Normalized(Vec v) noexcept
{
    const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    return length > 1.0e-8f ? Vec{v[0] / length, v[1] / length, v[2] / length} : Vec{0, 1, 0};
}

class Builder
{
  public:
    std::vector<ExpandedVertex> vertices;

    void Facet(Vec a, Vec b, Vec c, Part part)
    {
        const Vec u{b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        const Vec cross{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        if (cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2] < 1.0e-12f) return;
        const auto normal = Normalized(cross);
        Triangle(a, b, c, normal, normal, normal, part);
    }
    void Quad(Vec a, Vec b, Vec c, Vec d, Part part)
    {
        Facet(a, b, c, part);
        Facet(a, c, d, part);
    }
    // Eight corners: bottom ring then top ring, each counted around the vertical axis from (-x, -z) over (+x, -z).
    void Hexahedron(const std::array<Vec, 8> &p, Part part)
    {
        Quad(p[0], p[4], p[5], p[1], part);
        Quad(p[1], p[5], p[6], p[2], part);
        Quad(p[2], p[6], p[7], p[3], part);
        Quad(p[3], p[7], p[4], p[0], part);
        Quad(p[4], p[7], p[6], p[5], part);
        Quad(p[0], p[1], p[2], p[3], part);
    }
    void Box(Vec centre, Vec half, Part part, float top_scale = 1.0f)
    {
        std::array<Vec, 8> p;
        for (int i = 0; i < 8; ++i)
        {
            const float x = i % 4 == 1 || i % 4 == 2 ? 1.0f : -1.0f, z = i % 4 >= 2 ? 1.0f : -1.0f;
            const float grow = i >= 4 ? top_scale : 1.0f;
            p[static_cast<std::size_t>(i)] = {centre[0] + x * half[0] * grow, centre[1] + (i >= 4 ? half[1] : -half[1]),
                                              centre[2] + z * half[2] * grow};
        }
        Hexahedron(p, part);
    }
    struct Ring { float radius, height; };
    // Turns a profile, listed from the bottom up along its outside, around the vertical axis.
    void Lathe(std::span<const Ring> profile, int sides, Part part, bool smooth, bool along_z = false)
    {
        const auto place = [&](float radius, float height, float angle) {
            const Vec p{radius * std::cos(angle), height, radius * std::sin(angle)};
            return along_z ? Vec{p[2], p[0], p[1]} : p;
        };
        // The surface normal at a ring is shared by the bands on both sides of it.
        const auto normal = [&](std::size_t ring, float angle) {
            const auto &before = profile[ring > 0 ? ring - 1 : 0], &after = profile[std::min(ring + 1, profile.size() - 1)];
            return Normalized(place(after.height - before.height, before.radius - after.radius, angle));
        };
        for (std::size_t ring = 0; ring + 1 < profile.size(); ++ring)
        {
            const auto lower = profile[ring], upper = profile[ring + 1];
            for (int side = 0; side < sides; ++side)
            {
                const float turn = 2.0f * std::numbers::pi_v<float> / static_cast<float>(sides);
                const float from = turn * static_cast<float>(side), to = from + turn;
                const auto a = place(lower.radius, lower.height, from), b = place(upper.radius, upper.height, from);
                const auto c = place(upper.radius, upper.height, to), d = place(lower.radius, lower.height, to);
                if (!smooth)
                {
                    Quad(a, b, c, d, part);
                    continue;
                }
                if (upper.radius > 1.0e-5f)
                    Triangle(a, b, c, normal(ring, from), normal(ring + 1, from), normal(ring + 1, to), part);
                if (lower.radius > 1.0e-5f) Triangle(a, c, d, normal(ring, from), normal(ring + 1, to), normal(ring, to), part);
            }
        }
    }

  private:
    void Triangle(Vec a, Vec b, Vec c, Vec na, Vec nb, Vec nc, Part part)
    {
        const std::array corners{a, b, c}, normals{na, nb, nc};
        for (std::size_t i = 0; i < 3; ++i)
        {
            ExpandedVertex vertex{};
            vertex.position = corners[i];
            vertex.normal = normals[i];
            vertex.uv = {static_cast<float>(part) + 0.5f, corners[i][1] + 0.5f};
            vertex.tangent = {1, 0, 0, 1};
            vertices.push_back(vertex);
        }
    }
};

inline void BuildCrystal(Builder &mesh)
{
    constexpr std::array profile{Builder::Ring{0.0f, -0.5f}, Builder::Ring{0.27f, -0.08f}, Builder::Ring{0.29f, 0.12f},
        Builder::Ring{0.17f, 0.34f}, Builder::Ring{0.0f, 0.5f}};
    mesh.Lathe(profile, 6, Part::Crystal, false);
}

inline void BuildFlask(Builder &mesh)
{
    constexpr std::array body{Builder::Ring{0.0f, -0.5f}, Builder::Ring{0.2f, -0.5f}, Builder::Ring{0.33f, -0.41f},
        Builder::Ring{0.39f, -0.26f}, Builder::Ring{0.37f, -0.1f}, Builder::Ring{0.27f, 0.03f}, Builder::Ring{0.14f, 0.11f}};
    mesh.Lathe(body, 24, Part::Liquid, true);
    constexpr std::array collar{Builder::Ring{0.13f, 0.08f}, Builder::Ring{0.19f, 0.1f}, Builder::Ring{0.19f, 0.15f}, Builder::Ring{0.11f, 0.17f}};
    mesh.Lathe(collar, 20, Part::Gold, false);
    constexpr std::array neck{Builder::Ring{0.11f, 0.15f}, Builder::Ring{0.1f, 0.3f}, Builder::Ring{0.16f, 0.31f},
        Builder::Ring{0.16f, 0.36f}, Builder::Ring{0.09f, 0.37f}};
    mesh.Lathe(neck, 20, Part::Glass, true);
    constexpr std::array cork{Builder::Ring{0.09f, 0.35f}, Builder::Ring{0.105f, 0.48f}, Builder::Ring{0.0f, 0.5f}};
    mesh.Lathe(cork, 10, Part::Cork, false);
    for (const float side : {-1.0f, 1.0f})
    {
        mesh.Box({0.0f, -0.22f, side * 0.38f}, {0.17f, 0.055f, 0.035f}, Part::Emblem);
        mesh.Box({0.0f, -0.22f, side * 0.38f}, {0.055f, 0.17f, 0.034f}, Part::Emblem);
    }
}

inline void BuildMagnet(Builder &mesh)
{
    constexpr int kArc = 14;
    constexpr float kMiddle = 0.29f, kHalf = 0.13f, kDepth = 0.13f, kArcHeight = 0.08f, kLeg = -0.24f, kTip = -0.5f;
    const auto section = [&](float angle) {
        const float x = std::cos(angle), y = std::sin(angle);
        const float inner = kMiddle - kHalf, outer = kMiddle + kHalf;
        return std::array<Vec, 4>{Vec{x * inner, kArcHeight + y * inner, -kDepth}, Vec{x * outer, kArcHeight + y * outer, -kDepth},
            Vec{x * outer, kArcHeight + y * outer, kDepth}, Vec{x * inner, kArcHeight + y * inner, kDepth}};
    };
    for (int i = 0; i < kArc; ++i)
    {
        const float step = std::numbers::pi_v<float> / kArc;
        const auto a = section(step * static_cast<float>(i)), b = section(step * static_cast<float>(i + 1));
        for (std::size_t side = 0; side < 4; ++side)
        {
            const auto next = (side + 1) % 4;
            mesh.Quad(a[side], a[next], b[next], b[side], Part::MagnetRed);
        }
    }
    for (const float side : {-1.0f, 1.0f})
    {
        mesh.Box({side * kMiddle, 0.5f * (kArcHeight + kLeg), 0.0f}, {kHalf, 0.5f * (kArcHeight - kLeg), kDepth}, Part::MagnetRed);
        mesh.Box({side * kMiddle, 0.5f * (kLeg + kTip), 0.0f}, {kHalf * 1.02f, 0.5f * (kLeg - kTip), kDepth * 1.02f}, Part::Steel);
    }
}

inline void BuildChest(Builder &mesh)
{
    constexpr float kHalfX = 0.46f, kHalfZ = 0.31f, kRim = -0.06f, kLidBase = -0.01f, kLidRise = 0.31f;
    constexpr int kArc = 10;
    mesh.Box({0.0f, 0.5f * (-0.5f + kRim), 0.0f}, {kHalfX * 0.94f, 0.5f * (kRim + 0.5f), kHalfZ * 0.92f}, Part::Wood, 1.05f);
    mesh.Box({0.0f, 0.5f * (kRim + kLidBase), 0.0f}, {kHalfX * 0.95f, 0.5f * (kLidBase - kRim) + 0.01f, kHalfZ * 0.95f}, Part::RelicGlow);
    const auto arch = [&](float from_x, float to_x, float grow, Part part) {
        const auto point = [&](float x, int i) {
            const float angle = std::numbers::pi_v<float> * static_cast<float>(i) / kArc;
            return Vec{x, kLidBase + std::sin(angle) * kLidRise * grow, -std::cos(angle) * kHalfZ * grow};
        };
        for (int i = 0; i < kArc; ++i)
        {
            mesh.Quad(point(from_x, i), point(from_x, i + 1), point(to_x, i + 1), point(to_x, i), part);
            mesh.Facet({from_x, kLidBase, 0.0f}, point(from_x, i + 1), point(from_x, i), part);
            mesh.Facet({to_x, kLidBase, 0.0f}, point(to_x, i), point(to_x, i + 1), part);
        }
        mesh.Quad({from_x, kLidBase, -kHalfZ * grow}, {to_x, kLidBase, -kHalfZ * grow}, {to_x, kLidBase, kHalfZ * grow},
            {from_x, kLidBase, kHalfZ * grow}, part);
    };
    arch(-kHalfX, kHalfX, 1.0f, Part::Wood);
    for (const float x : {-0.41f, 0.0f, 0.41f})
    {
        const float half = x == 0.0f ? 0.05f : 0.06f;
        arch(x - half, x + half, 1.07f, Part::Gold);
        mesh.Box({x, 0.5f * (-0.5f + kRim), 0.0f}, {half, 0.5f * (kRim + 0.5f) - 0.004f, kHalfZ * 1.04f}, Part::Gold);
    }
    mesh.Box({0.0f, -0.465f, 0.0f}, {kHalfX * 1.03f, 0.035f, kHalfZ * 1.05f}, Part::Gold);
    mesh.Box({0.0f, kRim - 0.03f, 0.0f}, {kHalfX * 1.02f, 0.028f, kHalfZ * 1.03f}, Part::Gold);
    for (const float side : {-1.0f, 1.0f})
    {
        const float z = side * (kHalfZ + 0.035f);
        mesh.Box({0.0f, -0.05f, z}, {0.105f, 0.12f, 0.035f}, Part::Gold, 0.85f);
        const float face = z + side * 0.05f;
        const Vec top{0, 0.035f, z}, bottom{0, -0.135f, z}, left{-0.065f, -0.05f, z}, right{0.065f, -0.05f, z}, front{0, -0.05f, face};
        const auto facet = [&](Vec a, Vec b) { side > 0 ? mesh.Facet(a, b, front, Part::RelicGlow) : mesh.Facet(b, a, front, Part::RelicGlow); };
        facet(top, left);
        facet(left, bottom);
        facet(bottom, right);
        facet(right, top);
    }
}

inline void BuildArrow(Builder &mesh)
{
    constexpr std::array shaft{Builder::Ring{0.0f, -0.5f}, Builder::Ring{0.1f, -0.5f}, Builder::Ring{0.1f, 0.3f}, Builder::Ring{0.0f, 0.3f}};
    mesh.Lathe(shaft, 6, Part::ArrowShaft, true, true);
    const Vec tip{0, 0, 0.5f}, left{-0.4f, 0, 0.2f}, right{0.4f, 0, 0.2f}, up{0, 0.17f, 0.27f}, down{0, -0.17f, 0.27f};
    mesh.Facet(tip, up, left, Part::ArrowHead);
    mesh.Facet(tip, right, up, Part::ArrowHead);
    mesh.Facet(tip, left, down, Part::ArrowHead);
    mesh.Facet(tip, down, right, Part::ArrowHead);
    mesh.Facet(up, right, down, Part::ArrowHead);
    mesh.Facet(up, down, left, Part::ArrowHead);
    for (int vane = 0; vane < 3; ++vane)
    {
        const float angle = std::numbers::pi_v<float> * (0.5f + 2.0f * static_cast<float>(vane) / 3.0f);
        const auto point = [&](float radius, float z) { return Vec{radius * std::cos(angle), radius * std::sin(angle), z}; };
        const auto a = point(0.08f, -0.2f), b = point(0.4f, -0.32f), c = point(0.4f, -0.49f), d = point(0.08f, -0.45f);
        mesh.Quad(a, b, c, d, Part::ArrowVane);
        mesh.Quad(d, c, b, a, Part::ArrowVane);
    }
}

inline std::vector<ExpandedVertex> Build(ItemShape shape)
{
    Builder mesh;
    switch (shape)
    {
    case ItemShape::Crystal: BuildCrystal(mesh); break;
    case ItemShape::Flask: BuildFlask(mesh); break;
    case ItemShape::Magnet: BuildMagnet(mesh); break;
    case ItemShape::Chest: BuildChest(mesh); break;
    default: BuildArrow(mesh); break;
    }
    return std::move(mesh.vertices);
}
}
