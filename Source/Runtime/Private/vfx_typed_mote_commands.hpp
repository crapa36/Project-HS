#pragma once
#include "vfx_event_view.hpp"
#include <hs/render_data/vfx_frame_input.hpp>
#include <hs/renderer/vfx_program.hpp>
#include <hs/runtime/vfx_image.hpp>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
namespace hs::runtime_detail
{
struct VfxMoteRowQuota
{
    std::size_t remaining_rows{};
    bool budget_limited{};
};

enum class VfxPreparedMoteSampler : std::uint8_t { Common, Residual, StatusTick };
struct VfxPreparedMoteBurst
{
    VfxFlashSpawnInput base;
    std::size_t count{}, admitted_count{};
    std::uint32_t seed_base{}, importance{};
    float scale{1.0f}, radius{}, speed{}, residual_reach{};
    VfxPreparedMoteSampler sampler{VfxPreparedMoteSampler::Common};
    bool cosmetic{};
    Sequence event_sequence{};
};
void PrepareVfxTypedMoteBursts(const VfxImage &image, VfxEventView inputs,
    std::span<const Sequence> consumed_event_sequences,
    std::vector<VfxPreparedMoteBurst> &prepared);
void AppendVfxPreparedMoteBursts(std::span<const VfxPreparedMoteBurst> prepared,
    std::vector<VfxFlashSpawnInput> &result);

void AppendVfxOwnedMoteCommands(const VfxImage &image, VfxEventView inputs,
    double current_tick, std::vector<VfxFlashSpawnInput> &result,
    VfxMoteRowQuota *quota = nullptr);

void PrepareVfxOwnedStatusTickOutputs(const VfxImage &image, VfxEventView events,
    std::span<const VfxPersistentInput> owners,
    std::vector<VfxFlashSpawnInput> &flashes,
    std::vector<Sequence> &emitted_flash_sequences,
    std::vector<VfxPreparedMoteBurst> &prepared,
    std::vector<std::size_t> &owner_indices);

void AppendVfxPersistentMoteCommands(const VfxImage &image,
    std::span<const VfxPersistentInput> owners, std::vector<VfxFlashSpawnInput> &result,
    VfxMoteRowQuota *quota = nullptr);

class VfxPersistentSparkState
{
  public:
    void Append(const VfxImage &image, std::span<const VfxPersistentInput> owners,
        Tick current_tick, float interpolation, std::vector<VfxFlashSpawnInput> &result,
        VfxMoteRowQuota *quota = nullptr);
    void Clear() noexcept { cursors_.clear(); cursor_slots_.clear(); }

  private:
    struct Cursor
    {
        std::uint64_t owner_id{};
        VfxEffectHandle effect_handle{};
        std::uint32_t source_index{};
        std::uint32_t next_ordinal{};
        Tick expires_tick{};
    };
    std::vector<Cursor> cursors_;
    std::vector<std::size_t> cursor_slots_;
};
}
