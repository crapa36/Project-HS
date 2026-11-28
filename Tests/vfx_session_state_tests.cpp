#include "vfx_session_state.hpp"
#include "vfx_birth_admission.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace
{
void Check(bool value, const char *message)
{
    if (!value) throw std::runtime_error(message);
}

void CheckVfxBirthRowSelection()
{
    using hs::runtime_detail::vfx_retained_size::BirthRequest;
    using hs::runtime_detail::vfx_retained_size::SelectBirthRows;
    const std::array<std::size_t, 3> row_bytes{4, 12, 8};
    std::size_t particle{}, line{}, flash{};
    std::array<BirthRequest, 3> all_fit_requests{{
        {2, &particle, 1, 0}, {2, &line, 3, 1}, {2, &flash, 2, 2}}};
    std::vector<std::size_t> order{77};
    Check(SelectBirthRows(all_fit_requests, row_bytes, 100, 148, order) == 48 &&
          particle == 2 && line == 2 && flash == 2 && order == std::vector<std::size_t>{77},
        "all-fit birth selection miscounted logical rows or touched sort scratch");

    const std::array<std::size_t, 2> partial_row_bytes{4, 8};
    std::array<std::size_t, 3> partial_admitted{};
    std::array<BirthRequest, 3> partial_requests{{
        {3, &partial_admitted[0], 5, 0},
        {2, &partial_admitted[1], 5, 1},
        {2, &partial_admitted[2], 9, 0}}};
    order.clear(); order.reserve(partial_requests.size());
    Check(SelectBirthRows(partial_requests, partial_row_bytes, 10, 30, order) == 20 &&
          partial_admitted == std::array<std::size_t, 3>{3, 0, 2} &&
          order == std::vector<std::size_t>{2, 0, 1},
        "partial birth selection lost importance ordering or original-index ties");
}

auto Retained(hs::runtime_detail::DecodedVfxState &state)
{
    return std::tie(state.particle_spawns, state.effect_lines, state.flashes,
        state.entity_surface_captures);
}

void Resize(hs::runtime_detail::DecodedVfxState &state, std::size_t count)
{
    std::apply([&](auto &...retained) { (retained.resize(count), ...); }, Retained(state));
}

void CheckSize(hs::runtime_detail::DecodedVfxState &state, std::size_t count)
{
    Check(std::apply([&](const auto &...retained) {
        return ((retained.size() == count) && ...);
    }, Retained(state)), "every decoded retention category must transfer/reset");
}

void CheckSurfaceFrameCaptureAdmission()
{
    using State = hs::runtime_detail::VfxSessionState;
    using Store = hs::runtime_detail::ActiveEffectStore;
    using Profile = Store::Profile;
    const auto bit = [](Profile profile) {
        return static_cast<std::uint16_t>(1u << static_cast<unsigned>(profile));
    };
    hs::VfxEventInput input{};
    input.sequence = 689; input.effect_handle = 1;
    Store::FrameRows rows{};
    rows[static_cast<std::size_t>(Profile::EntitySurface)] = 2;
    rows[static_cast<std::size_t>(Profile::Light)] = 1;
    const std::array requests{
        Store::AppendRequest{&input, bit(Profile::EntitySurface), false, 0, 0, &rows},
        Store::AppendRequest{&input, bit(Profile::EntitySurface), false, 0, 0, &rows},
        Store::AppendRequest{&input, bit(Profile::Light), false, bit(Profile::Light), 1, &rows}
    };
    constexpr std::size_t mib = 1024 * 1024;
    for (const bool warm : {false, true})
    {
        State state;
        state.Synchronize(1);
        Store::PreparedAppendBatch prepared;
        std::vector<std::size_t> order;
        order.reserve(warm ? 128 : requests.size());
        const auto held = state.active_effects.LogicalBytes();
        Store::ProfileAdmission admission{held, 0, order};
        admission.frame_storage[static_cast<std::size_t>(Profile::Light)] = {mib / 4, 0};
        admission.surface_capture_storage = {mib, 2};
        admission.surface_capture_input_storage = {mib, 2};
        const auto required_bytes = sizeof(hs::VfxEventInput) + sizeof(std::uint16_t) +
            sizeof(std::uint32_t) + sizeof(Store::Row) + 2 * mib;
        admission.budget_bytes = held + admission.FrameBaseBytes() + required_bytes +
            sizeof(Store::Row) + mib / 4 - 1;
        hs::runtime_detail::DecodedVfxState births;
        Check(state.active_effects.PrepareAppendBatch(requests, prepared, &admission) &&
              admission.reserved_surface_captures == 3 &&
              prepared.AdditionalProfileRows(Profile::EntitySurface) == 1 &&
              admission.admitted_bytes == required_bytes &&
              admission.admitted_cosmetic_memberships == 0 &&
              state.CommitPreparedActivation(births, prepared, true) &&
              state.active_effects.ProfileEvents(Profile::EntitySurface).size() == 1 &&
              state.active_effects.ProfileEvents(Profile::Light).empty(),
              "required surface captures precede optional Light regardless of scratch capacity");
    }
}

void CheckPersistentBurstRetirement()
{
    using State = hs::runtime_detail::VfxSessionState;
    constexpr auto kind = static_cast<std::uint8_t>(hs::PersistentVfxKind::ChargedFullReady);
    State state;
    state.Synchronize(5);
    std::array<hs::VfxPersistentInput, 4> owners{};
    for (auto &owner : owners) owner.source_visual_kind = kind;
    owners[0].stable_id = owners[2].stable_id = 503;
    owners[1].stable_id = 501;
    std::vector<std::size_t> selected;
    state.PreparePersistentBursts(owners, selected);
    Check(selected == std::vector<std::size_t>{0, 1}, "first owner of each episode wins in source order");
    hs::ParticleSpawnCommand shard;
    shard.seed = 77;
    const std::vector commands{shard};
    state.CommitPersistentBursts(commands, state.decoded.particle_spawns);
    state.PreparePersistentBursts(owners, selected);
    Check(selected.empty(), "repeated owners cannot emit a second burst");
    state.RetireUnownedPersistentBursts(100, true, [](auto key) { return key.stable_id == 501; });
    state.PreparePersistentBursts(owners, selected);
    Check(selected == std::vector<std::size_t>{0}, "only the retired episode can reactivate");
    state.CommitPersistentBursts({}, state.decoded.particle_spawns);
    state.PreparePersistentBursts(owners, selected);
    Check(selected.empty(), "an empty burst still consumes the episode");

    auto *batch = state.PrepareNativeBatch(100, true);
    Check(batch && batch->particle_spawns.size() == 1, "exactly one shard enters the native batch");
    const auto identity = batch->identity;
    state.RetireUnownedPersistentBursts(90, false, [](auto) { return true; });
    state.PreparePersistentBursts(owners, selected);
    Check(selected == std::vector<std::size_t>{0, 1} && state.native_batch_active &&
          state.native_batch.particle_spawns[0].seed == 77 && state.AcknowledgeNativeBatch(identity, true),
          "rewind releases both episode keys and preserves an outstanding native receipt");
    state.Synchronize(6);
    state.CommitPersistentBursts({}, state.decoded.particle_spawns);
    state.PreparePersistentBursts(owners, selected);
    Check(selected.size() == 2, "a new session discards unpublished episodes");
}
}

void CheckPreparedActivationCommit()
{
    using State = hs::runtime_detail::VfxSessionState;
    using Store = hs::runtime_detail::ActiveEffectStore;

    State state;
    state.Synchronize(7);
    hs::ParticleSpawnCommand native_command;
    native_command.sequence = 70;
    native_command.tick = 1;
    state.decoded.particle_spawns.push_back(native_command);
    auto *native = state.PrepareNativeBatch(1, false);
    Check(native && native->particle_spawns.size() == 1,
        "native work must be independently frozen before CPU activation");
    const auto native_identity = native->identity;
    state.decoded.particle_spawns.push_back({.sequence = 80, .tick = 2});

    hs::PresentationEvent event;
    event.session_id = 7;
    event.tick = 1;
    event.sequence = 1;
    Check(state.raw_events.Enqueue(event) && state.raw_events.Prepare(1, 7).events.size() == 1,
        "raw activation must be ready before prepared commit");
    hs::VfxEventInput profile_input;
    profile_input.sequence = 90;
    const std::array invalid_requests{Store::AppendRequest{&profile_input,
        static_cast<std::uint16_t>(1u << static_cast<unsigned>(Store::Profile::Count))}};
    Store::PreparedAppendBatch profiles;
    Check(!state.active_effects.PrepareAppendBatch(invalid_requests, profiles) &&
          state.active_effects.Find(profile_input) == std::numeric_limits<Store::Row>::max(),
        "out-of-range profile masks reject before changing the store");
    const std::array requests{Store::AppendRequest{&profile_input,
        static_cast<std::uint16_t>(1u << static_cast<unsigned>(Store::Profile::Ground))}};
    Check(state.active_effects.PrepareAppendBatch(requests, profiles),
        "profile batch must prepare before activation commit");
    hs::runtime_detail::DecodedVfxState births;
    births.particle_spawns.push_back({.sequence = 100, .tick = 3});

    Check(state.CommitPreparedActivation(births, profiles, true) &&
          state.decoded.particle_spawns.size() == 2 &&
          state.decoded.particle_spawns[0].sequence == 80 &&
          state.decoded.particle_spawns[1].sequence == 100 &&
          state.active_effects.ProfileEvents(Store::Profile::Ground).size() == 1 &&
          state.raw_events.Prepare(1, 7).events.empty(),
        "successful activation publishes births and profiles before acknowledging raw input");
    Check(state.native_batch_active && state.native_batch.particle_spawns.size() == 1 &&
          state.native_batch.particle_spawns[0].sequence == 70 &&
          !state.AcknowledgeNativeBatch(native_identity, false) && state.native_batch_active,
        "CPU activation acknowledgement must leave unsubmitted native work pending");

    State stale;
    stale.Synchronize(8);
    profile_input.sequence = 91;
    const std::array stale_requests{Store::AppendRequest{&profile_input,
        static_cast<std::uint16_t>(1u << static_cast<unsigned>(Store::Profile::Ground))}};
    Store::PreparedAppendBatch stale_profiles;
    Check(stale.active_effects.PrepareAppendBatch(stale_requests, stale_profiles),
        "stale fixture profiles must prepare");
    hs::VfxEventInput concurrent;
    concurrent.sequence = 92;
    const std::array concurrent_requests{Store::AppendRequest{&concurrent,
        static_cast<std::uint16_t>(1u << static_cast<unsigned>(Store::Profile::Screen))}};
    Store::PreparedAppendBatch concurrent_profiles;
    hs::runtime_detail::DecodedVfxState empty_births;
    Check(stale.active_effects.PrepareAppendBatch(concurrent_requests, concurrent_profiles) &&
          stale.CommitPreparedActivation(empty_births, concurrent_profiles, true),
        "concurrent profile publication succeeds before stale activation");
    event.session_id = 8;
    Check(stale.raw_events.Enqueue(event) && stale.raw_events.Prepare(1, 8).events.size() == 1,
        "stale fixture raw activation must be ready");
    hs::runtime_detail::DecodedVfxState stale_births;
    stale_births.flashes.push_back({{.stable_seed = 93}});
    Check(!stale.CommitPreparedActivation(stale_births, stale_profiles, true) &&
          stale.active_effects.ProfileEvents(Store::Profile::Ground).empty() &&
          stale.active_effects.ProfileEvents(Store::Profile::Screen).size() == 1 &&
          stale.decoded.flashes.empty() && stale_births.flashes.size() == 1 &&
          stale.raw_events.Prepare(1, 8).events.size() == 1,
        "stale profiles must reject activation before births or raw acknowledgement");

    State original_owner, other_owner;
    original_owner.Synchronize(11);
    other_owner.Synchronize(12);
    Store::PreparedAppendBatch cross_owner_profiles;
    hs::runtime_detail::DecodedVfxState cross_owner_births;
    Check(original_owner.active_effects.PrepareAppendBatch(stale_requests, cross_owner_profiles) &&
          !other_owner.CommitPreparedActivation(cross_owner_births, cross_owner_profiles, true) &&
          other_owner.active_effects.ProfileEvents(Store::Profile::Ground).empty() &&
          original_owner.CommitPreparedActivation(cross_owner_births, cross_owner_profiles, true) &&
          original_owner.active_effects.ProfileEvents(Store::Profile::Ground).size() == 1,
        "prepared profiles may publish only to their original store");

    State cancelled;
    cancelled.Synchronize(9);
    event.session_id = 9;
    Check(cancelled.raw_events.Enqueue(event) && cancelled.raw_events.Prepare(1, 9).events.size() == 1,
        "cancel fixture raw activation must be ready");
    Store::PreparedAppendBatch cancelled_profiles;
    hs::runtime_detail::DecodedVfxState cancelled_births;
    cancelled_births.flashes.push_back({{.stable_seed = 94}});
    Check(!cancelled.CommitPreparedActivation(cancelled_births, cancelled_profiles, true) &&
          cancelled.decoded.flashes.empty() && cancelled_births.flashes.size() == 1 &&
          cancelled.raw_events.Prepare(1, 9).events.size() == 1,
        "unprepared profiles must reject activation before births or raw acknowledgement");

    State alias;
    alias.Synchronize(10);
    event.session_id = 10;
    Check(alias.raw_events.Enqueue(event) && alias.raw_events.Prepare(1, 10).events.size() == 1,
        "alias fixture raw activation must be ready");
    Check(!alias.CommitPreparedActivation(alias.decoded, cancelled_profiles, false) &&
          alias.raw_events.Prepare(1, 10).events.size() == 1,
        "aliased birth source must reject activation before raw acknowledgement");
}

void CheckFrozenNativeBatches()
{
    hs::runtime_detail::VfxSessionState state;
    state.Synchronize(7);
    const auto particle = [&](hs::Tick due, hs::Sequence sequence, hs::Tick birth) {
        hs::ParticleSpawnCommand command;
        command.tick = due; command.sequence = sequence; command.authored_birth_tick = birth;
        state.decoded.particle_spawns.push_back(command);
    };
    particle(120, 1, 100); // A: activated at 100, authored delay 20.
    particle(101, 2, 101); // B: activated at 101, immediate.
    hs::VfxLineSpawnCommand line;
    line.tick = 101; line.sequence = 4;
    state.decoded.effect_lines.push_back(line);
    state.decoded.SortNewParticleSpawns(0);
    Check(state.decoded.particle_spawns[0].sequence == 2 &&
          state.decoded.particle_spawns[1].sequence == 1,
          "delayed source A must remain due after immediate source B");

    auto *batch = state.PrepareNativeBatch(101, true);
    Check(batch && batch->identity.session == 7 && batch->identity.stateful_target == 101 &&
          batch->particle_spawns.size() == 1 && batch->particle_spawns[0].sequence == 2 &&
          batch->particle_spawns[0].authored_birth_tick == 101 && batch->effect_lines.size() == 1 &&
          batch->effect_lines[0].sequence == 4,
          "batch freezes only the due prefix and preserves absolute birth");
    const auto identity = batch->identity;
    particle(102, 3, 102);
    // Mirror the app's retained-prefix sort before freezing newly delivered rows.
    state.decoded.SortNewParticleSpawns(1);
    auto *retry = state.PrepareNativeBatch(102, true);
    Check(retry == batch && retry->identity.sequence == identity.sequence &&
          retry->identity.stateful_target == 101 && retry->particle_spawns.size() == 1 &&
          state.decoded.particle_spawns.size() == 2,
          "retry holds the batch while newer emissions remain pending");
    auto wrong = identity;
    ++wrong.sequence;
    auto wrong_target = identity;
    ++wrong_target.stateful_target;
    auto wrong_session = identity;
    ++wrong_session.session;
    Check(!state.AcknowledgeNativeBatch(wrong, true) &&
          !state.AcknowledgeNativeBatch(wrong_target, true) &&
          !state.AcknowledgeNativeBatch(wrong_session, true) &&
          !state.AcknowledgeNativeBatch(identity, false) && state.native_batch_active,
          "only a submitted exact identity acknowledges the batch");
    Check(state.AcknowledgeNativeBatch(identity, true) &&
          state.last_committed_stateful_target == 101 && !state.native_batch_active,
          "matching submission advances the committed target and retires the batch");
    batch = state.PrepareNativeBatch(102, true);
    Check(batch && batch->particle_spawns.size() == 1 && batch->particle_spawns[0].sequence == 3,
          "next batch consumes the newly due pending emission");
    const auto second_identity = batch->identity;
    Check(state.AcknowledgeNativeBatch(second_identity, true), "second batch submitted");

    const auto no_batch_sequence = state.next_native_batch_sequence;
    Check(state.PrepareNativeBatch(102, false) == nullptr &&
          state.next_native_batch_sequence == no_batch_sequence,
          "no emission and no world step creates no batch or consumes its identity");
    batch = state.PrepareNativeBatch(103, true);
    Check(batch && batch->particle_spawns.empty() && batch->effect_lines.empty(),
          "world step can be submitted with empty emission channels");
    const auto step_identity = batch->identity;
    Check(state.AcknowledgeNativeBatch(step_identity, true), "empty world-step batch submission");

    batch = state.PrepareNativeBatch(104, true);
    const auto before_epoch_change = batch->identity;
    state.UpdateTerminalClock(104, hs::SessionPhase::Victory, hs::FixedStepClock::Clock::time_point{});
    Check(state.PrepareNativeBatch(104, true)->identity.sequence == before_epoch_change.sequence,
          "display clock changes do not cancel a frozen batch");
    batch = state.PrepareNativeBatch(90, true);
    Check(batch && batch->identity.stateful_target == 90 && batch->identity.reset_particle_state &&
          state.native_batch_active,
          "same-session rewind cancels old batch and requests particle reset");
    const auto rewind_identity = batch->identity;
    batch = state.PrepareNativeBatch(90, true);
    Check(batch->identity.sequence == rewind_identity.sequence &&
          batch->identity.stateful_target == rewind_identity.stateful_target,
          "rewind retry preserves identity");
    batch = state.PrepareNativeBatch(91, true);
    Check(batch->identity.sequence == rewind_identity.sequence &&
          batch->identity.stateful_target == rewind_identity.stateful_target,
          "newer target cannot replace an unsubmitted rewind retry");
    Check(state.AcknowledgeNativeBatch(rewind_identity, true) && !state.particle_reset_pending,
          "submitted rewind reset clears its pending reset request");

    batch = state.PrepareNativeBatch(91, true);
    const auto discarded_identity = batch->identity;
    state.DiscardNativeBatch();
    Check(!state.native_batch_active && state.last_committed_stateful_target == 90 &&
          !state.AcknowledgeNativeBatch(discarded_identity, true),
          "discarded catalog output must not advance the committed target or accept a late receipt");
    state.PrepareNativeBatch(91, true);
    Check(state.Synchronize(8) && !state.native_batch_active && !state.has_committed_stateful_target &&
          !state.particle_reset_pending,
          "session synchronization discards batch and target state");

    for (const auto [due_count, future_count] :
         std::array<std::pair<std::size_t, std::size_t>, 4>{{{0, 2}, {2, 0}, {1, 3}, {3, 1}}})
    {
        hs::runtime_detail::VfxSessionState with_snapshot;
        with_snapshot.Synchronize(10);
        for (std::size_t index = 0; index < due_count + future_count; ++index)
        {
            hs::ParticleSpawnCommand row;
            row.tick = index < due_count ? 10 : 20;
            row.sequence = index + 1;
            with_snapshot.decoded.particle_spawns.push_back(row);
        }
        hs::ParticleSpawnCommand snapshot_birth;
        snapshot_birth.sequence = 777;
        const std::array suffix{snapshot_birth};
        auto *first = with_snapshot.PrepareNativeBatch(10, true, nullptr, suffix);
        Check(first && first->decoded_particle_count == due_count &&
              first->particle_spawns.size() == due_count + 1 &&
              first->particle_spawns.back().sequence == 777 &&
              with_snapshot.decoded.particle_spawns.size() == future_count,
              "snapshot births follow the frozen decoded prefix in every freeze partition");
        for (std::size_t index = 0; index < due_count; ++index)
            Check(first->particle_spawns[index].sequence == index + 1, "decoded birth order is retained");
        const auto receipt = first->identity;
        const auto *retry_batch = with_snapshot.PrepareNativeBatch(11, true, nullptr, suffix);
        Check(retry_batch == first && retry_batch->identity.sequence == receipt.sequence &&
              retry_batch->particle_spawns.size() == due_count + 1 &&
              retry_batch->particle_spawns.back().sequence == 777,
              "snapshot suffix is frozen once across retry");
        Check(with_snapshot.AcknowledgeNativeBatch(receipt, true) &&
              with_snapshot.last_committed_stateful_target == 10 && !with_snapshot.native_batch_active,
              "snapshot batch acknowledges its original target");
    }
}

void CheckRawIngressDrain()
{
    using Scheduler = hs::runtime_detail::VfxSessionState::RawEventScheduler;
    using Queue = hs::BoundedSpscQueue<hs::PresentationEvent, 1024>;
    auto ingress = std::make_unique<Queue>();
    Scheduler scheduler;
    for (std::uint64_t sequence = 1; sequence <= 600; ++sequence)
        Check(ingress->TryPush({.sequence = sequence, .tick = 1,
            .kind = hs::PresentationKind::Vfx, .session_id = 1}), "burst ingress enqueue");
    std::uint64_t observed{};
    const auto observe = [&](const hs::PresentationEvent &event) {
        Check(event.sequence == ++observed, "ingress drain changed source order");
    };
    scheduler.DrainIngress(*ingress, observe);
    Check(observed == 600 && ingress->Size() == 0 && scheduler.PendingCount() == 600,
        "a published burst was throttled to an arbitrary frame quota");
    const auto &ready = scheduler.Prepare(1, 1);
    Check(ready.events.size() == 600, "ingress burst lost activation rows");
    for (std::size_t row = 0; row < ready.events.size(); ++row)
        Check(ready.events[row].sequence == row + 1, "ingress burst reordered activation");
    scheduler.AcknowledgeActivation();

    for (std::uint64_t sequence = 1; sequence <= Scheduler::kCapacity; ++sequence)
        Check(scheduler.Enqueue({.sequence = sequence, .tick = 1, .session_id = 1}), "fill raw ingress");
    Check(scheduler.Prepare(1, 1).events.size() == Scheduler::kCapacity && !scheduler.HasCapacity(),
        "in-flight raw rows must continue to occupy ingress capacity");
    for (const auto kind : {hs::PresentationKind::Ui, hs::PresentationKind::Audio,
             hs::PresentationKind::Vfx, hs::PresentationKind::Ui})
        Check(ingress->TryPush({.sequence = 601 + ingress->Size(), .tick = 1,
            .kind = kind, .session_id = 1}), "mixed ingress enqueue");
    scheduler.DrainIngress(*ingress, observe);
    Check(observed == 602 && ingress->Size() == 2 && !scheduler.HasCapacity(),
        "full raw ingress must drain a non-VFX prefix and retain the first blocked VFX");
    scheduler.DrainIngress(*ingress, observe);
    Check(observed == 602 && ingress->Size() == 2,
        "a blocked VFX must not be dropped, duplicated or bypassed");
    scheduler.AcknowledgeActivation();
    scheduler.DrainIngress(*ingress, observe);
    Check(observed == 604 && ingress->Size() == 0 && scheduler.PendingCount() == 1 &&
        scheduler.PendingFront()->event.sequence == 603,
        "acknowledged capacity must resume the original FIFO prefix");

    Scheduler growing;
    Check(ingress->TryPush({.sequence = 605, .tick = 2,
        .kind = hs::PresentationKind::Vfx, .session_id = 1}), "retry ingress enqueue");
    growing.DrainIngress(*ingress, observe);
    Check(observed == 605 && ingress->Size() == 0 && growing.PendingCount() == 1,
        "raw drain lost or duplicated an event");

    Check(ingress->TryPush({.sequence = 606, .kind = hs::PresentationKind::Ui}),
        "bounded drain fixture enqueue");
    growing.DrainIngress(*ingress, [&](const hs::PresentationEvent &event) {
        observe(event);
        Check(ingress->TryPush({.sequence = 607, .kind = hs::PresentationKind::Ui}),
            "concurrent publication fixture enqueue");
    });
    Check(observed == 606 && ingress->Size() == 1,
        "a drain must finish its initial prefix despite newer publications");
    growing.DrainIngress(*ingress, observe);
    Check(observed == 607 && ingress->Size() == 0, "later publication did not survive the bounded drain");
}

void CheckRawSchedulerRing()
{
    using Scheduler = hs::runtime_detail::VfxSessionState::RawEventScheduler;
    Scheduler scheduler;
    Check(scheduler.PendingCount() == 0 && !scheduler.PendingFront(), "new raw FIFO must be empty");
    std::uint64_t next_sequence = 1;
    std::uint64_t session = 1;
    const auto enqueue = [&](hs::Tick tick, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i)
        {
            hs::PresentationEvent event;
            event.session_id = session; event.tick = tick; event.sequence = next_sequence++;
            Check(scheduler.Enqueue(event), "raw ring rejected an available slot");
        }
    };
    constexpr auto half = Scheduler::kCapacity / 2;
    enqueue(1, half);
    enqueue(2, half);
    Check(!scheduler.HasCapacity(), "raw ring must count all pending slots");
    const auto &first = scheduler.Prepare(1, 1);
    Check(first.events.size() == half && first.events.front().sequence == 1 &&
        first.events.back().sequence == half && scheduler.PendingCount() == half,
        "raw ring first ready prefix must preserve event order");
    Check(!scheduler.HasCapacity(), "in-flight ownership must retain its ingress slots");
    Check(scheduler.Prepare(99, 1).events.size() == half && scheduler.PendingCount() == half,
        "unacknowledged batch must not drain newer raw events");
    scheduler.AcknowledgeActivation();
    for (hs::Tick tick = 2; tick <= 7; ++tick)
    {
        enqueue(tick + 1, half);
        const auto &batch = scheduler.Prepare(tick, 1);
        Check(batch.events.size() == half && batch.events.front().sequence ==
            (tick - 1) * half + 1 && batch.events.back().sequence == tick * half,
            "raw ring wraparound changed FIFO order");
        Check(scheduler.PendingCount() == half, "raw FIFO must retain the pending suffix");
        scheduler.AcknowledgeActivation();
    }
    scheduler.DiscardBeforeSession(2);
    Check(!scheduler.PendingFront() && scheduler.PendingCount() == 0,
        "session discard must clear the pending FIFO");
    session = 2;
    enqueue(9, 1);
    Check(scheduler.Prepare(9, 2).events.front().sequence == next_sequence - 1,
        "discarded wrapped FIFO must accept the next event without stale slots");
}

int main()
{
    try
    {
        CheckVfxBirthRowSelection();
        CheckSurfaceFrameCaptureAdmission();
        CheckPersistentBurstRetirement();
        CheckPreparedActivationCommit();
        CheckFrozenNativeBatches();
        CheckRawIngressDrain();
        CheckRawSchedulerRing();
        using hs::SessionPhase;
        using Clock = hs::FixedStepClock;
        hs::runtime_detail::VfxSessionState state;
        Check(state.Synchronize(10), "initial session");
        const auto start = Clock::Clock::time_point{};
        Check(state.UpdateTerminalClock(120, SessionPhase::Victory, start) == 120,
              "terminal episode starts on snapshot tick");
        state.low_health_pulse.stable_id = 77;
        Resize(state.decoded, 1);
        Check(state.UpdateTerminalClock(120, SessionPhase::Victory,
                  start + Clock::kFixedStep * 5) == 125,
              "terminal presentation clock advances from the held snapshot tick");
        state.ClearDecoded();
        CheckSize(state.decoded, 0);
        Check(state.terminal_clock.has_value(),
              "decoded clear must preserve terminal clock");
        Resize(state.decoded, 1);
        Check(state.Synchronize(11), "new session");
        CheckSize(state.decoded, 0);
        Check(!state.terminal_clock && state.low_health_pulse.stable_id == 0,
              "session restart clears episode state");
        Check(state.UpdateTerminalClock(240, SessionPhase::Defeat, start) == 240 &&
                  state.UpdateTerminalClock(240, SessionPhase::Defeat,
                      start - Clock::kFixedStep) == 240,
              "backwards wall time cannot advance terminal time");
        Check(state.UpdateTerminalClock(240, SessionPhase::Victory,
                  start + Clock::kFixedStep * 8) == 240,
              "terminal phase change starts a new clock");
        Check(state.UpdateTerminalClock(241, SessionPhase::Victory,
                  start + Clock::kFixedStep * 9) == 241,
              "new authoritative terminal tick restarts presentation clock");
        Check(state.UpdateTerminalClock(241, SessionPhase::Paused, start) == 241 &&
                  !state.terminal_clock, "nonterminal phases stay on authoritative time");
        const auto maximum = std::numeric_limits<hs::Tick>::max();
        state.UpdateTerminalClock(maximum - 1, SessionPhase::Victory, start);
        Check(state.UpdateTerminalClock(maximum - 1, SessionPhase::Victory,
                  start + Clock::kFixedStep * 4) == maximum,
              "terminal clock saturates without overflow");
        hs::runtime_detail::VfxSessionState::RawEventScheduler scheduler;
        for (std::uint64_t i = 1; i <= scheduler.kCapacity; ++i)
        {
            hs::PresentationEvent ordered;
            ordered.session_id = 1;
            ordered.tick = i <= scheduler.kCapacity / 2 ? 4 : 5;
            ordered.sequence = (i + 1) / 2;
            ordered.asset = hs::AssetId{i};
            Check(scheduler.Enqueue(ordered), "bounded scheduler rejected in-capacity event");
        }
        hs::PresentationEvent overflow;
        overflow.session_id = 1;
        Check(!scheduler.Enqueue(overflow), "bounded scheduler exceeded capacity");
        const auto &ordered = scheduler.Prepare(5, 1);
        Check(ordered.events.size() == scheduler.kCapacity, "raw FIFO missed ready entries");
        for (std::size_t i = 0; i < ordered.events.size(); ++i)
            Check(ordered.events[i].asset.value == i + 1,
                  "raw FIFO reordered same-tick projector fanout");
        scheduler.AcknowledgeActivation();
        hs::PresentationEvent future;
        future.session_id = 3; future.tick = 0; future.sequence = 3;
        hs::PresentationEvent current = future;
        current.session_id = 2; current.tick = 120; current.sequence = 2;
        Check(scheduler.Enqueue(current) && scheduler.Enqueue(future), "cross-session enqueue");
        const auto &current_batch = scheduler.Prepare(120, 2);
        Check(current_batch.events.size() == 1 && current_batch.events[0].sequence == 2 &&
              scheduler.PendingCount() == 1 && scheduler.PendingFront()->event.session_id == 3,
              "future session must neither block nor activate in the current session");
        scheduler.AcknowledgeActivation();
        Check(scheduler.Prepare(200, 2).events.empty() && scheduler.PendingCount() == 1,
              "future session must retain ownership while the current session advances");
        scheduler.DiscardBeforeSession(3);
        Check(scheduler.Prepare(0, 3).events.size() == 1,
              "retained future event must activate when its session begins");
        scheduler.AcknowledgeActivation();
        std::puts("VFX session state tests passed.");
        return 0;
    }
    catch (const std::exception &error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
