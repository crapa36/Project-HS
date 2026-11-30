#pragma once

#include <hs/game_domain/arena_boundary.hpp>
#include <hs/game_domain/arena_obstacle.hpp>

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace hs::gameplay_detail
{
inline constexpr int kNavigationGridDimension = 121;
inline constexpr int kNavigationGridCells = kNavigationGridDimension * kNavigationGridDimension;
inline constexpr int kUnreachableNavigationDistance = std::numeric_limits<int>::max();

inline float NavigationDistanceSquared(Float2 a, Float2 b) noexcept
{
    const auto x = a.x - b.x, y = a.y - b.y;
    return x * x + y * y;
}

struct NavigationGrid
{
    std::array<std::uint8_t, kNavigationGridCells> blocked{};
    std::array<int, kNavigationGridCells> distance{};
    // Derived from blocked in Rebuild: bit k set when neighbour k (dy-major, dx-minor
    // over -1..1, centre skipped) is in bounds, clear, and not a cut corner.
    std::array<std::uint8_t, kNavigationGridCells> passable{};
    Float2 origin{-60.5f, -60.5f};
    float cell_size{1.0f};
    int width{kNavigationGridDimension};
    int height{kNavigationGridDimension};
    // Edge costs are 10/14; fifteen buckets preserve Dijkstra's cost order.
    std::array<std::vector<std::pair<int, int>>, 15> flow_pending;
    Float2 requested_target{};
    bool flow_dirty{};

    NavigationGrid() noexcept { RebuildPassable(); }
    int Index(int x, int y) const noexcept { return y * width + x; }
    bool In(int x, int y) const noexcept { return x >= 0 && y >= 0 && x < width && y < height; }
    Float2 Center(int x, int y) const noexcept
    {
        return {origin.x + (static_cast<float>(x) + 0.5f) * cell_size,
                origin.y + (static_cast<float>(y) + 0.5f) * cell_size};
    }
    std::pair<int, int> Cell(Float2 p) const noexcept
    {
        return {static_cast<int>(std::floor((p.x - origin.x) / cell_size)),
                static_cast<int>(std::floor((p.y - origin.y) / cell_size))};
    }
    void Rebuild(const ArenaBoundary &boundary, std::span<const ArenaObstacle2D> obstacles,
                 float clearance = 0.0f) noexcept
    {
        flow_dirty = false;
        distance.fill(kUnreachableNavigationDistance);
        const auto cell_padding = cell_size * 0.70710678f;
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x)
        {
            const auto point = Center(x, y);
            auto clear = ContainsArenaPoint(boundary, point, clearance + cell_padding);
            for (const auto &obstacle : obstacles)
            {
                const auto radius = clearance + cell_padding + obstacle.radius;
                if (NavigationDistanceSquared(point, obstacle.center) < radius * radius) clear = false;
            }
            blocked[Index(x, y)] = clear ? 0 : 1;
        }
        RebuildPassable();
    }
    void RebuildPassable() noexcept
    {
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x)
        {
            std::uint8_t mask{};
            int bit = 0;
            for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx)
            {
                if (dx == 0 && dy == 0) continue;
                const auto nx = x + dx, ny = y + dy;
                if (In(nx, ny) && !blocked[Index(nx, ny)] && !(dx != 0 && dy != 0 &&
                    (blocked[Index(x + dx, y)] || blocked[Index(x, y + dy)])))
                    mask = static_cast<std::uint8_t>(mask | (1u << bit));
                ++bit;
            }
            passable[Index(x, y)] = mask;
        }
    }
    static constexpr std::array<std::array<int, 2>, 8> kNeighbourOffsets{{
        {-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}}};
    int NearestClearCell(Float2 point) const noexcept
    {
        const auto [x, y] = Cell(point);
        if (In(x, y) && !blocked[Index(x, y)]) return Index(x, y);
        auto best = -1;
        auto best_distance = std::numeric_limits<float>::max();
        for (int index = 0; index < width * height; ++index)
        {
            if (blocked[index]) continue;
            const auto candidate = NavigationDistanceSquared(Center(index % width, index / width), point);
            if (candidate < best_distance || (candidate == best_distance && index < best))
            {
                best = index;
                best_distance = candidate;
            }
        }
        return best;
    }
    void RequestFlow(Float2 target) noexcept
    {
        requested_target = target;
        flow_dirty = true;
    }
    void RebuildFlow(Float2 target)
    {
        requested_target = target;
        flow_dirty = true;
        for (auto &bucket : flow_pending) bucket.clear();
        distance.fill(kUnreachableNavigationDistance);
        const auto target_index = NearestClearCell(target);
        if (target_index < 0) { flow_dirty = false; return; }
        distance[target_index] = 0;
        flow_pending[0].emplace_back(0, target_index);
        std::size_t pending_count = 1;
        int cost = 0;
        while (pending_count != 0)
        {
            auto &bucket = flow_pending[static_cast<std::size_t>(cost) % flow_pending.size()];
            if (bucket.empty()) { ++cost; continue; }
            const auto [queued_cost, current] = bucket.back();
            bucket.pop_back();
            --pending_count;
            if (queued_cost != distance[current]) continue;
            const auto mask = passable[current];
            for (int bit = 0; bit < 8; ++bit)
            {
                if (!(mask & (1u << bit))) continue;
                const auto dx = kNeighbourOffsets[bit][0], dy = kNeighbourOffsets[bit][1];
                const auto next = current + dy * width + dx;
                const auto next_cost = cost + (dx != 0 && dy != 0 ? 14 : 10);
                if (next_cost >= distance[next]) continue;
                distance[next] = next_cost;
                flow_pending[static_cast<std::size_t>(next_cost) % flow_pending.size()].emplace_back(next_cost, next);
                ++pending_count;
            }
        }
        flow_dirty = false;
    }
    Float2 NextWaypoint(Float2 from, Float2 fallback)
    {
        // Use the cell-gate position, even if the player moved before this first query.
        if (flow_dirty) RebuildFlow(requested_target);
        const auto [x, y] = Cell(from);
        if (!In(x, y)) return fallback;
        auto best = Index(x, y);
        if (distance[best] == kUnreachableNavigationDistance) return fallback;
        const auto origin_index = best;
        const auto mask = passable[origin_index];
        for (int bit = 0; bit < 8; ++bit)
        {
            if (!(mask & (1u << bit))) continue;
            const auto next = origin_index + kNeighbourOffsets[bit][1] * width + kNeighbourOffsets[bit][0];
            if (distance[next] < distance[best] || (distance[next] == distance[best] && next < best)) best = next;
        }
        return best == Index(x, y) ? fallback : Center(best % width, best / width);
    }
};

// Earliest normalized sweep contact; 2 means no contact on this segment.
inline float SegmentDiscHitTime(Float2 from, Float2 to, Float2 center, float radius) noexcept
{
    const float dx = to.x - from.x, dy = to.y - from.y;
    const float ox = from.x - center.x, oy = from.y - center.y;
    const float c = ox * ox + oy * oy - radius * radius;
    if (c <= 0.0f) return 0.0f;
    const float a = dx * dx + dy * dy;
    if (a <= 0.0f) return 2.0f;
    const float b = ox * dx + oy * dy;
    const float discriminant = b * b - a * c;
    if (b >= 0.0f || discriminant < 0.0f) return 2.0f;
    const float t = (-b - std::sqrt(discriminant)) / a;
    return t >= 0.0f && t <= 1.0f ? t : 2.0f;
}

// Derived within one tick. Projection/separation correct endpoints, not a swept route.
struct DiscMotion2D
{
    struct Segment { Float2 from, to; float begin{}, end{}; };
    std::array<Segment, 4> segments{}; // Three solver contacts plus a stationary remainder.
    std::uint8_t count{};
    Float2 final_position{};

    void Reset(Float2 position) noexcept { count = 0; final_position = position; }
    void Record(Float2 from, Float2 to, float begin, float end) noexcept
    {
        if (end <= begin) return;
        assert(count < segments.size());
        segments[count++] = {from, to, begin, end};
    }
};

// Returns time local to the projectile's remaining [begin, 1] tick interval.
inline float MovingDiscHitTime(Float2 from, Float2 to, const DiscMotion2D &motion,
                               float radius, float begin = 0.0f) noexcept
{
    const auto same = [](Float2 a, Float2 b) { return a.x == b.x && a.y == b.y; };
    if (motion.count == 0 || (motion.count == 1 &&
        same(motion.segments[0].from, motion.segments[0].to) &&
        same(motion.segments[0].to, motion.final_position)))
        return SegmentDiscHitTime(from, to, motion.final_position, radius);
    const auto interpolate = [](Float2 a, Float2 b, float t) {
        return Float2{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
    };
    auto first = 2.0f;
    for (std::uint8_t index = 0; index < motion.count; ++index)
    {
        const auto &segment = motion.segments[index];
        const auto start = std::max(begin, segment.begin);
        const auto end = std::min(1.0f, segment.end);
        if (end <= start || begin >= 1.0f) continue;
        const auto p0 = interpolate(from, to, (start - begin) / (1.0f - begin));
        const auto p1 = interpolate(from, to, (end - begin) / (1.0f - begin));
        const auto t0 = interpolate(segment.from, segment.to, (start - segment.begin) / (segment.end - segment.begin));
        const auto t1 = interpolate(segment.from, segment.to, (end - segment.begin) / (segment.end - segment.begin));
        const auto hit = SegmentDiscHitTime({p0.x - t0.x, p0.y - t0.y},
                                            {p1.x - t1.x, p1.y - t1.y}, {}, radius);
        if (hit <= 1.0f)
            first = std::min(first, ((start - begin) + (end - start) * hit) / (1.0f - begin));
    }
    if (SegmentDiscHitTime(to, to, motion.final_position, radius) == 0.0f)
        first = std::min(first, 1.0f);
    return first;
}

// Conservative reject for MovingDiscHitTime: true only when every relative position the
// sweep can evaluate stays separated on one axis by radius plus a margin that dwarfs the
// float error of SegmentDiscHitTime (including its near-tangent sqrt cancellation), so
// MovingDiscHitTime must return 2. NaN/infinite inputs never reject.
inline bool MovingDiscCannotHit(Float2 from, Float2 to, const DiscMotion2D &motion,
                                float radius) noexcept
{
    float min_x = motion.final_position.x, max_x = min_x;
    float min_y = motion.final_position.y, max_y = min_y;
    for (std::uint8_t index = 0; index < motion.count; ++index)
    {
        const auto &segment = motion.segments[index];
        min_x = std::min({min_x, segment.from.x, segment.to.x});
        max_x = std::max({max_x, segment.from.x, segment.to.x});
        min_y = std::min({min_y, segment.from.y, segment.to.y});
        max_y = std::max({max_y, segment.from.y, segment.to.y});
    }
    const float p_min_x = std::min(from.x, to.x), p_max_x = std::max(from.x, to.x);
    const float p_min_y = std::min(from.y, to.y), p_max_y = std::max(from.y, to.y);
    const float extent = (p_max_x - p_min_x) + (p_max_y - p_min_y) +
                         (max_x - min_x) + (max_y - min_y);
    const float scale = std::max({std::fabs(p_min_x), std::fabs(p_max_x), std::fabs(p_min_y),
                                  std::fabs(p_max_y), std::fabs(min_x), std::fabs(max_x),
                                  std::fabs(min_y), std::fabs(max_y)});
    const float limit = radius + 1.0e-2f * (1.0f + std::fabs(radius) + extent) + 1.0e-4f * scale;
    return p_min_x - max_x > limit || min_x - p_max_x > limit ||
           p_min_y - max_y > limit || min_y - p_max_y > limit;
}

// Static arena geometry derived once per Initialize; never authoritative.
// Edge lengths reproduce ContainsArenaPoint's per-call sqrt values exactly, and the
// coarse occupancy grid only proves that no obstacle can touch a query region.
struct ArenaCollisionCache
{
    static constexpr int kDimension = 128;
    // Far above float rounding and the solvers' 1e-4 surface tolerance.
    static constexpr float kMargin = 0.5f;
    ArenaBoundary boundary{};
    std::array<float, kArenaBoundaryMaxPoints> edge_length{};
    std::array<std::uint8_t, kDimension * kDimension> occupied{};
    Float2 origin{};
    float cell_size{1.0f};
    std::size_t obstacle_count{};

    void Rebuild(const ArenaBoundary &arena, std::span<const ArenaObstacle2D> obstacles) noexcept
    {
        boundary = arena;
        edge_length.fill(0.0f);
        for (std::size_t i = 0; i < boundary.count && i < kArenaBoundaryMaxPoints; ++i)
        {
            const Float2 a = boundary.points[i];
            const Float2 b = boundary.points[(i + 1) % boundary.count];
            edge_length[i] = std::sqrt((b.x - a.x) * (b.x - a.x) +
                                       (b.y - a.y) * (b.y - a.y));
        }
        obstacle_count = obstacles.size();
        occupied.fill(0);
        origin = {};
        cell_size = 1.0f;
        if (obstacles.empty()) return;
        Float2 minimum{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
        Float2 maximum{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
        for (const auto &obstacle : obstacles)
        {
            const auto grow = std::max(obstacle.radius, 0.0f) + kMargin;
            if (!(std::isfinite(obstacle.center.x) && std::isfinite(obstacle.center.y) && std::isfinite(grow)))
            {
                occupied.fill(1);
                return;
            }
            minimum = {std::min(minimum.x, obstacle.center.x - grow), std::min(minimum.y, obstacle.center.y - grow)};
            maximum = {std::max(maximum.x, obstacle.center.x + grow), std::max(maximum.y, obstacle.center.y + grow)};
        }
        origin = minimum;
        cell_size = std::max(2.0f, std::max(maximum.x - minimum.x, maximum.y - minimum.y) /
                                       static_cast<float>(kDimension));
        for (const auto &obstacle : obstacles)
        {
            const auto grow = std::max(obstacle.radius, 0.0f) + kMargin;
            const auto x0 = Coordinate(obstacle.center.x - grow, origin.x);
            const auto x1 = Coordinate(obstacle.center.x + grow, origin.x);
            const auto y0 = Coordinate(obstacle.center.y - grow, origin.y);
            const auto y1 = Coordinate(obstacle.center.y + grow, origin.y);
            for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x)
                occupied[static_cast<std::size_t>(y * kDimension + x)] = 1;
        }
    }
    // Monotonic in value, so overlapping intervals always share a clamped cell.
    int Coordinate(float value, float origin_value) const noexcept
    {
        const auto scaled = (value - origin_value) / cell_size;
        if (!(scaled > 0.0f)) return 0;
        if (scaled >= static_cast<float>(kDimension - 1)) return kDimension - 1;
        return static_cast<int>(scaled);
    }
    // Same values and early-out order as ContainsArenaPoint(boundary, point, inset).
    bool Contains(Float2 point, float inset = 0.0f) const noexcept
    {
        if (boundary.count < 3) return false;
        for (std::size_t i = 0; i < boundary.count; ++i)
        {
            const Float2 a = boundary.points[i];
            const Float2 b = boundary.points[(i + 1) % boundary.count];
            const float cross = (b.x - a.x) * (point.y - a.y) -
                                (b.y - a.y) * (point.x - a.x);
            const float edge = std::max(0.0f, inset) * edge_length[i];
            if (cross > -edge) return false;
        }
        return true;
    }
    Float2 Clamp(Float2 point, float inset = 0.0f) const noexcept
    {
        if (boundary.count < 3) return point;
        if (Contains(point, inset)) return point;
        return ClampToArena(boundary, point, inset);
    }
    // Full span when any obstacle may lie within radius of [minimum, maximum], else empty.
    // Only obstacles that cannot change a full-span result are ever dropped.
    std::span<const ArenaObstacle2D> Near(Float2 minimum, Float2 maximum, float radius,
                                          std::span<const ArenaObstacle2D> obstacles) const noexcept
    {
        if (obstacles.empty()) return {};
        if (obstacles.size() != obstacle_count) return obstacles;
        const auto grow = std::max(radius, 0.0f) + kMargin;
        const Float2 low{minimum.x - grow, minimum.y - grow};
        const Float2 high{maximum.x + grow, maximum.y + grow};
        if (!(std::isfinite(low.x) && std::isfinite(low.y) &&
              std::isfinite(high.x) && std::isfinite(high.y))) return obstacles;
        const auto x0 = Coordinate(low.x, origin.x), x1 = Coordinate(high.x, origin.x);
        const auto y0 = Coordinate(low.y, origin.y), y1 = Coordinate(high.y, origin.y);
        // Long queries cost more to prove empty than to test every obstacle.
        if ((x1 - x0 + 1) * (y1 - y0 + 1) > 64) return obstacles;
        for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x)
            if (occupied[static_cast<std::size_t>(y * kDimension + x)]) return obstacles;
        return {};
    }
};

inline bool SegmentClear2D(Float2 from, Float2 to, float radius,
                           const ArenaCollisionCache &arena,
                           std::span<const ArenaObstacle2D> obstacles) noexcept
{
    if (!arena.Contains(from, radius) || !arena.Contains(to, radius)) return false;
    obstacles = arena.Near({std::min(from.x, to.x), std::min(from.y, to.y)},
                           {std::max(from.x, to.x), std::max(from.y, to.y)}, radius, obstacles);
    const Float2 segment{to.x - from.x, to.y - from.y};
    const auto length_squared = segment.x * segment.x + segment.y * segment.y;
    for (const auto &obstacle : obstacles)
    {
        const Float2 offset{obstacle.center.x - from.x, obstacle.center.y - from.y};
        const auto t = length_squared > 0.0f ? std::clamp((offset.x * segment.x + offset.y * segment.y) / length_squared, 0.0f, 1.0f) : 0.0f;
        const Float2 nearest{from.x + segment.x * t, from.y + segment.y * t};
        const auto combined = radius + obstacle.radius;
        if (NavigationDistanceSquared(nearest, obstacle.center) < combined * combined) return false;
    }
    return true;
}

inline Float2 ProjectOutsideObstacles(Float2 point, float radius,
                                      std::span<const ArenaObstacle2D> obstacles) noexcept
{
    for (int pass = 0; pass < 3; ++pass)
    {
        auto moved = false;
        for (const auto &obstacle : obstacles)
        {
            auto x = point.x - obstacle.center.x, y = point.y - obstacle.center.y;
            const auto combined = radius + obstacle.radius;
            const auto squared = x * x + y * y;
            if (squared >= combined * combined) continue;
            auto distance = std::sqrt(squared);
            if (distance < 1.0e-5f) { x = 1.0f; y = 0.0f; distance = 1.0f; }
            point = {obstacle.center.x + x / distance * combined,
                     obstacle.center.y + y / distance * combined};
            moved = true;
        }
        if (!moved) break;
    }
    return point;
}

inline Float2 ProjectOutsideObstacles(Float2 point, float radius, const ArenaCollisionCache &arena,
                                      std::span<const ArenaObstacle2D> obstacles) noexcept
{
    return ProjectOutsideObstacles(point, radius, arena.Near(point, point, radius, obstacles));
}

inline Float2 MoveDisc2D(Float2 from, Float2 delta, float radius,
                         const ArenaCollisionCache &arena,
                         std::span<const ArenaObstacle2D> obstacles,
                         DiscMotion2D *motion = nullptr) noexcept
{
    auto position = arena.Clamp(ProjectOutsideObstacles(from, radius, arena, obstacles), radius);
    if (motion) motion->Reset(position);
    auto elapsed = 0.0f;
    auto remaining = delta;
    // A first sweep that reaches no obstacle ends the loop with or without the span.
    const Float2 sweep_end{position.x + delta.x, position.y + delta.y};
    const auto sweep_obstacles = arena.Near(
        {std::min(position.x, sweep_end.x), std::min(position.y, sweep_end.y)},
        {std::max(position.x, sweep_end.x), std::max(position.y, sweep_end.y)}, radius, obstacles);
    for (int iteration = 0; iteration < 3; ++iteration)
    {
        auto hit_time = 1.0f;
        const ArenaObstacle2D *hit = nullptr;
        const auto a = remaining.x * remaining.x + remaining.y * remaining.y;
        if (!(a <= 1.0e-8f)) for (const auto &obstacle : sweep_obstacles)
        {
            const Float2 offset{position.x - obstacle.center.x, position.y - obstacle.center.y};
            const auto combined = radius + obstacle.radius;
            const auto b = 2.0f * (offset.x * remaining.x + offset.y * remaining.y);
            const auto c = offset.x * offset.x + offset.y * offset.y - combined * combined;
            const auto discriminant = b * b - 4.0f * a * c;
            if (discriminant < 0.0f) continue;
            const auto candidate = (-b - std::sqrt(discriminant)) / (2.0f * a);
            const auto starts_on_surface_moving_inward =
                c <= 1.0e-4f && offset.x * remaining.x + offset.y * remaining.y < 0.0f;
            if (((candidate > 1.0e-5f) || starts_on_surface_moving_inward) &&
                candidate < hit_time)
            {
                hit_time = std::max(0.0f, candidate);
                hit = &obstacle;
            }
        }
        if (!hit)
        {
            const Float2 next{position.x + remaining.x, position.y + remaining.y};
            if (motion) motion->Record(position, next, elapsed, 1.0f);
            position = next;
            elapsed = 1.0f;
            break;
        }
        const auto safe_time = std::max(0.0f, hit_time - 1.0e-4f);
        const Float2 next{position.x + remaining.x * safe_time, position.y + remaining.y * safe_time};
        const auto contact_time = elapsed + (1.0f - elapsed) * hit_time;
        if (motion) motion->Record(position, next, elapsed, contact_time);
        position = next;
        elapsed = contact_time;
        remaining = {remaining.x * (1.0f - hit_time), remaining.y * (1.0f - hit_time)};
        const auto normal_length = std::sqrt(NavigationDistanceSquared(position, hit->center));
        if (normal_length <= 1.0e-6f) break;
        const Float2 normal{(position.x - hit->center.x) / normal_length,
                            (position.y - hit->center.y) / normal_length};
        const auto into_surface = remaining.x * normal.x + remaining.y * normal.y;
        if (into_surface < 0.0f) { remaining.x -= normal.x * into_surface; remaining.y -= normal.y * into_surface; }
    }
    const auto result = ProjectOutsideObstacles(arena.Clamp(position, radius), radius, arena, obstacles);
    if (motion)
    {
        motion->Record(position, position, elapsed, 1.0f);
        motion->final_position = result;
    }
    return result;
}
} // namespace hs::gameplay_detail
