#pragma once

#include <hs/game_domain/game_types.hpp>
#include "spatial_grid.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace hs::gameplay_detail
{

struct PickupActor
{
    EntityId id{};
    PickupKind kind{PickupKind::Experience};
    Float2 position{};
    Float2 dropped_from{};
    std::uint32_t value{};
    Tick spawned_tick{};
    bool attracted_by_magnet_stat{};
    bool globally_attracted{};
    bool dead{};
    Tick visual_motion_started{}, visual_motion_updated{};
    float visual_motion_initial_distance{};
};

// Room a pickup takes on the ground, so that every drop stays readable.
[[nodiscard]] constexpr float PickupFootprint(PickupKind kind) noexcept
{
    switch (kind)
    {
    case PickupKind::Experience: return 0.24f;
    case PickupKind::Heal: return 0.42f;
    case PickupKind::Magnet: return 0.48f;
    default: return 0.75f;
    }
}

// The free spot nearest to the origin on a sunflower spiral. When none is free, the roomiest one tried.
template <typename Settle>
[[nodiscard]] Float2 FindPickupSpot(std::span<const PickupActor> pickups, PickupKind kind, Float2 origin,
    std::uint64_t seed, Settle &&settle)
{
    constexpr float kSearchRadius = 3.0f;
    constexpr int kCandidates = 96;
    constexpr float kGoldenAngle = 2.3999632f;
    constexpr std::size_t kNeighbours = 160;
    struct Neighbour { Float2 position; float footprint; };
    std::array<Neighbour, kNeighbours> neighbours;
    std::size_t count{};
    const auto footprint = PickupFootprint(kind);
    // Newest first: they are the ones crowding this spot.
    for (auto pickup = pickups.rbegin(); pickup != pickups.rend() && count < kNeighbours; ++pickup)
    {
        const auto x = pickup->position.x - origin.x, y = pickup->position.y - origin.y;
        constexpr auto reach = kSearchRadius + 1.5f;
        if (!pickup->dead && x * x + y * y < reach * reach)
            neighbours[count++] = {pickup->position, PickupFootprint(pickup->kind)};
    }
    const auto turn = static_cast<float>(seed % 97u) * 0.0647f;
    auto best = settle(origin);
    auto best_room = -std::numeric_limits<float>::max();
    for (int index = 0; index < kCandidates; ++index)
    {
        const auto distance = kSearchRadius * std::sqrt(static_cast<float>(index) / static_cast<float>(kCandidates));
        const auto angle = turn + kGoldenAngle * static_cast<float>(index);
        const auto spot = settle(Float2{origin.x + distance * std::cos(angle), origin.y + distance * std::sin(angle)});
        auto room = std::numeric_limits<float>::max();
        for (std::size_t other = 0; other < count; ++other)
            room = std::min(room, std::hypot(spot.x - neighbours[other].position.x, spot.y - neighbours[other].position.y) -
                                      footprint - neighbours[other].footprint);
        if (room >= 0.0f) return spot;
        if (room > best_room) { best_room = room; best = spot; }
    }
    return best;
}

class PickupWorkOwner
{
  public:
    using Id = std::uint64_t;

    void Reserve(std::size_t count)
    {
        locations_.reserve(count);
        queued_ids_.reserve(count);
    }

    void Reset() noexcept
    {
        ClearIndices();
        queued_ids_.clear();
        next_ = 0;
        indexed_ = true;
        needs_compaction_ = false;
    }
    void SetArenaExtent(float extent) noexcept
    {
        if (extent_ != extent && !locations_.empty()) indexed_ = false;
        extent_ = extent;
    }
    [[nodiscard]] bool NeedsCompaction() const noexcept { return needs_compaction_; }
    void AfterCompaction() noexcept { needs_compaction_ = false; }

    void OnSpawn(const PickupActor &pickup)
    {
        if (!indexed_) return;
        indexed_ = false;
        Index(pickup, false);
        indexed_ = true;
    }

    void OnCollected(Id id) noexcept
    {
        needs_compaction_ = true;
        if (!indexed_) return;
        Remove(id);
    }

    void Update(const PickupActor &pickup, bool moving)
    {
        if (!indexed_) return;
        if (pickup.dead)
        {
            OnCollected(pickup.id.value);
            return;
        }
        indexed_ = false;
        if (pickup.kind == PickupKind::Experience)
        {
            if (pickup.globally_attracted || moving)
            {
                Upsert(pickup.id.value, kActiveBucket);
            }
            else
            {
                Upsert(pickup.id.value, StationaryBucket(pickup.position));
            }
        }
        indexed_ = true;
    }

    void Begin(std::span<const PickupActor> pickups, Float2 player,
               float attraction_radius, float collection_radius,
               bool auto_collect)
    {
        if (!indexed_) Rebuild(pickups);
        queued_ids_.clear();
        next_ = 0;
        Append(buckets_[kActiveBucket]);
        Append(buckets_[kUtilityBucket]);
        const auto radius = std::max(std::abs(attraction_radius), std::abs(collection_radius));
        int low_x{}, low_y{}, high_x = kGridDimension - 1, high_y = kGridDimension - 1;
        if (std::isfinite(player.x) && std::isfinite(player.y) && std::isfinite(radius))
        {
            low_x = std::max(0, Coordinate(player.x - radius) - 1);
            low_y = std::max(0, Coordinate(player.y - radius) - 1);
            high_x = std::min(kGridDimension - 1, Coordinate(player.x + radius) + 1);
            high_y = std::min(kGridDimension - 1, Coordinate(player.y + radius) + 1);
        }
        for (auto y = low_y; y <= high_y; ++y)
            for (auto x = low_x; x <= high_x; ++x)
                Append(buckets_[static_cast<std::size_t>(y * kGridDimension + x)]);
        if (auto_collect)
            for (const auto &pickup : pickups)
                if (!pickup.dead && (pickup.kind == PickupKind::Experience ||
                                     pickup.kind == PickupKind::RelicChest))
                    queued_ids_.push_back(pickup.id.value);
        Canonicalize();
    }

    [[nodiscard]] std::optional<Id> Next() noexcept
    {
        if (next_ == queued_ids_.size()) return std::nullopt;
        return queued_ids_[next_++];
    }
    void ApplyMagnet(std::span<PickupActor> pickups, Id cursor)
    {
        const auto previous_size = queued_ids_.size();
        indexed_ = false;
        for (auto &pickup : pickups)
        {
            if (pickup.dead || pickup.kind != PickupKind::Experience || pickup.globally_attracted) continue;
            pickup.globally_attracted = true;
            Upsert(pickup.id.value, kActiveBucket);
            if (pickup.id.value > cursor) queued_ids_.push_back(pickup.id.value);
        }
        indexed_ = true;
        if (queued_ids_.size() != previous_size) Canonicalize();
    }
    [[nodiscard]] std::span<const Id> Queued() const noexcept { return queued_ids_; }

  private:
    static constexpr std::size_t kActiveBucket = kGridCellCount;
    static constexpr std::size_t kUtilityBucket = kGridCellCount + 1;
    std::array<std::vector<Id>, kGridCellCount + 2> buckets_;
    struct Location { std::size_t bucket{}, offset{}; };
    std::unordered_map<Id, Location> locations_;
    std::vector<Id> queued_ids_;
    std::size_t next_{};
    float extent_{};
    bool indexed_{true}, needs_compaction_{};

    int Coordinate(float value) const noexcept
    {
        const auto low = -extent_;
        if (!(value > low)) return 0;
        if (value >= low + kGridDimension * kGridCellSize) return kGridDimension - 1;
        return std::clamp(static_cast<int>(std::floor((value + extent_) / kGridCellSize)),
                          0, kGridDimension - 1);
    }
    void RemoveFromBucket(Id id, Location location) noexcept
    {
        auto &bucket = buckets_[location.bucket];
        const auto moved = bucket.back();
        bucket[location.offset] = moved;
        if (moved != id) locations_.find(moved)->second.offset = location.offset;
        bucket.pop_back();
    }
    void Remove(Id id) noexcept
    {
        const auto found = locations_.find(id);
        if (found == locations_.end()) return;
        RemoveFromBucket(id, found->second);
        locations_.erase(found);
    }
    void Upsert(Id id, std::size_t bucket_index)
    {
        const auto found = locations_.find(id);
        if (found != locations_.end() && found->second.bucket == bucket_index) return;
        if (found != locations_.end()) RemoveFromBucket(id, found->second);
        auto &bucket = buckets_[bucket_index];
        const auto offset = bucket.size();
        bucket.push_back(id);
        if (found != locations_.end()) found->second = {bucket_index, offset};
        else locations_.emplace(id, Location{bucket_index, offset});
    }
    [[nodiscard]] std::size_t StationaryBucket(Float2 position) const noexcept
    {
        return static_cast<std::size_t>(Coordinate(position.y) * kGridDimension + Coordinate(position.x));
    }
    void Index(const PickupActor &pickup, bool moving)
    {
        if (pickup.dead) { needs_compaction_ = true; return; }
        if (pickup.kind != PickupKind::Experience) Upsert(pickup.id.value, kUtilityBucket);
        else if (pickup.globally_attracted || moving) Upsert(pickup.id.value, kActiveBucket);
        else Upsert(pickup.id.value, StationaryBucket(pickup.position));
    }
    void ClearIndices() noexcept
    {
        for (auto &bucket : buckets_) bucket.clear();
        locations_.clear();
    }
    void Rebuild(std::span<const PickupActor> pickups)
    {
        indexed_ = false;
        ClearIndices();
        for (const auto &pickup : pickups) Index(pickup, false);
        indexed_ = true;
    }
    void Append(const std::vector<Id> &ids) { queued_ids_.insert(queued_ids_.end(), ids.begin(), ids.end()); }
    void Canonicalize()
    {
        std::ranges::sort(queued_ids_);
        queued_ids_.erase(std::unique(queued_ids_.begin(), queued_ids_.end()), queued_ids_.end());
    }
};

}
