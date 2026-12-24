#include <hs/presentation/projector.hpp>
#include <hs/presentation/ui_projection.hpp>
#include <hs/render_data/render_snapshot_storage.hpp>
#include <hs/render_data/terrain_source_constants.hpp>
#include <hs/core/result.hpp>
#include <hs/presentation/meadow_surface.hpp>
#include <hs/presentation/environment_layout.hpp>
#include <hs/presentation/process_scene.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <ranges>
#include <string_view>
#define HS_STATIC_ASSET_ID(text) ([]() -> const ::hs::AssetId & { \
        static const ::hs::AssetId id = ::hs::MakeAssetId(text); return id; }())

namespace hs { namespace {
constexpr Tick Seconds(float v) noexcept { return static_cast<Tick>(v*60.0f+0.5f); }
constexpr Tick kRecoilClipTicks=41, kAnimationBlendOutTicks=6;
constexpr float kPi=std::numbers::pi_v<float>;
constexpr std::uint64_t kPlayerRenderId=1ull<<60,kEnemyRenderId=2ull<<60,kProjectileRenderId=3ull<<60,kAreaRenderId=4ull<<60,kPickupRenderId=5ull<<60;

struct PickupLook
{
    ItemShape shape{};
    std::uint32_t color{};
    float size{}, height{}, spin{}, bob{}; // Metres, metres above the ground, radians per second, metres.
};
// In the order of PickupKind.
constexpr std::array<PickupLook, kPickupKindCount> kPickupLooks{{
    {ItemShape::Crystal, 0xFFFFD040u, 0.52f, 0.42f, 2.1f, 0.05f},
    {ItemShape::Flask, 0xFF40E060u, 0.72f, 0.52f, 1.2f, 0.06f},
    {ItemShape::Magnet, 0xFFFF3030u, 0.78f, 0.58f, 1.6f, 0.07f},
    {ItemShape::Chest, 0xFFE080FFu, 1.15f, 0.575f, 0.0f, 0.0f},
}};

struct PickupPose
{
    Float3 position{}, scale{};
    float yaw{};
};
// Thrown out of the body it came from, one low bounce, then hovering in place.
PickupPose PosePickup(const PickupView &pickup, const PickupLook &look, Tick tick) noexcept
{
    constexpr float kFlight = 0.42f, kBounce = 0.2f;
    const float seconds = static_cast<float>(tick - std::min(pickup.spawned_tick, tick)) / 60.0f;
    const float flight = std::min(seconds / kFlight, 1.0f), left = (1.0f - flight) * (1.0f - flight);
    const float arc = 4.0f * flight * (1.0f - flight) * 1.25f;
    const float hop = std::clamp((seconds - kFlight) / kBounce, 0.0f, 1.0f), bounce = 4.0f * hop * (1.0f - hop) * 0.16f;
    const float settled = std::clamp((seconds - kFlight - kBounce) * 2.0f, 0.0f, 1.0f);
    const float phase = static_cast<float>(pickup.id.value % 64u) * 0.0981748f;
    const float grown = std::min(1.0f, 0.35f + 2.2f * flight);
    // The landing presses it flat for a moment.
    const float squash = seconds > kFlight ? 0.22f * std::exp(-(seconds - kFlight) * 11.0f) : 0.0f;
    PickupPose pose;
    pose.position = {pickup.position.x + (pickup.dropped_from.x - pickup.position.x) * left,
        look.height + arc + bounce + look.bob * settled * std::sin(seconds * 2.6f + phase),
        pickup.position.y + (pickup.dropped_from.y - pickup.position.y) * left};
    const float size = look.size * grown;
    pose.scale = {size * (1.0f + 0.5f * squash), size * (1.0f - squash), size * (1.0f + 0.5f * squash)};
    pose.yaw = look.spin == 0.0f ? 0.0f
        : std::remainder(phase + look.spin * seconds + 6.0f * left, 2.0f * std::numbers::pi_v<float>);
    return pose;
}
constexpr float kRunCycleMetres = 3.12f;
constexpr std::uint8_t kBossTelemetryBase =
    static_cast<std::uint8_t>(EnemyKind::Suicide) + 1u;
bool HasUpgrade(std::uint8_t m,std::uint8_t o) noexcept{return o&&(m&(1u<<(o-1)));}
Float2 Add(Float2 a,Float2 b) noexcept{return {a.x+b.x,a.y+b.y};} Float2 Subtract(Float2 a,Float2 b) noexcept{return {a.x-b.x,a.y-b.y};} Float2 Multiply(Float2 v,float s) noexcept{return {v.x*s,v.y*s};}
float LengthSquared(Float2 v) noexcept{return v.x*v.x+v.y*v.y;} Float2 Normalize(Float2 v) noexcept{auto l=std::sqrt(LengthSquared(v));return l>.0001f?Multiply(v,1/l):Float2{0,1};} Float2 Rotate(Float2 v,float r) noexcept{auto c=std::cos(r),s=std::sin(r);return {v.x*c-v.y*s,v.x*s+v.y*c};}
std::uint64_t StableVisualId(std::initializer_list<std::uint64_t> parts) noexcept
{
    std::uint64_t identity = 14695981039346656037ull;
    for (const auto value : parts)
        for (unsigned byte = 0; byte < 8; ++byte)
        {
            identity ^= (value >> (byte * 8)) & 255u;
            identity *= 1099511628211ull;
        }
    return identity ? identity : 1;
}
}

void EnemyAnimationState::AdvancePlayerRun(const TickReadView &model, bool next_tick)
{
    const auto &player = model.player;
    const auto travel = Subtract(player.position, player_position_);
    player_position_ = player.position;
    player_step_.reset();
    if (!next_tick) return;
    const float distance = std::sqrt(LengthSquared(travel));
    const float before = player_run_phase_;
    const float after = before + std::min(distance / kRunCycleMetres, 1.0f / 25.0f);
    player_run_phase_ = after - std::floor(after);
    if (!player.locomotion_moving || distance < .001f) return;
    struct Contact { float phase, ahead, right; bool landing; };
    constexpr std::array contacts{Contact{.154f, -.61f, .08f, false}, Contact{.356f, .35f, -.08f, true},
                                  Contact{.673f, -.61f, -.08f, false}, Contact{.856f, .35f, .08f, true}};
    const Float2 heading{travel.x / distance, travel.y / distance};
    for (const auto &contact : contacts)
        if (before < contact.phase && after >= contact.phase)
            player_step_ = PlayerStep{{player.position.x + heading.x * contact.ahead + heading.y * contact.right,
                                       player.position.y + heading.y * contact.ahead - heading.x * contact.right},
                                      contact.landing};
}

namespace
{
constexpr float kEnemyTurnRadiansPerTick = 0.2f;

Float2 TurnToward(Float2 heading, Float2 target) noexcept
{
    if (LengthSquared(target) <= 0.0001f) return heading;
    if (LengthSquared(heading) <= 0.0001f) return target;
    const auto angle = std::atan2(heading.x * target.y - heading.y * target.x,
                                  heading.x * target.x + heading.y * target.y);
    const auto turn = std::clamp(angle, -kEnemyTurnRadiansPerTick, kEnemyTurnRadiansPerTick);
    const auto cosine = std::cos(turn), sine = std::sin(turn);
    return Normalize(Float2{heading.x * cosine - heading.y * sine, heading.x * sine + heading.y * cosine});
}
}

void EnemyAnimationState::Update(const TickReadView &model,
                                 std::span<const DomainSignal> signals)
{
    const bool reset = initialized_ &&
        (model.tick < tick_ || model.seed != seed_ || model.session_id != session_id_ ||
         (model.session.phase == SessionPhase::MainMenu && phase_ != SessionPhase::MainMenu));
    if (reset) { living_.clear(); deaths_.clear(); player_motion_epoch_ = 0; }
    AdvancePlayerRun(model, initialized_ && !reset && model.tick == tick_ + 1);
    initialized_ = true;
    tick_ = model.tick;
    seed_ = model.seed;
    session_id_ = model.session_id;
    phase_ = model.session.phase;
    std::erase_if(deaths_, [&](const DeathPose &pose) {
        return model.tick < pose.started || model.tick - pose.started >= 48;
    });
    for (auto &entry : living_) entry.pose.seen = false;
    const auto old_count = living_.size();
    bool inserted_any = false;
    for (const auto &enemy : model.enemies)
    {
        if (enemy.boss || enemy.dead) continue;
        const auto existing_end = living_.begin() + static_cast<std::ptrdiff_t>(old_count);
        const auto it = std::lower_bound(
            living_.begin(), existing_end, enemy.id.value,
            [](const LivingEntry &entry, std::uint64_t key) { return entry.id < key; });
        LivingPose *pose_ptr = (it != existing_end && it->id == enemy.id.value) ? &it->pose : nullptr;
        if (!pose_ptr)
        {
            living_.push_back({enemy.id.value, LivingPose{enemy.max_health, {}, {}, {}, false}});
            pose_ptr = &living_.back().pose;
            inserted_any = true;
        }
        auto &pose = *pose_ptr;
        pose.seen = true;
        if (pose.attacking && !enemy.attacking)
        {
            if (enemy.kind == EnemyKind::Melee && model.tick >= pose.attack_resolve)
            {
                pose.release = model.tick;
                pose.recoil = model.tick + 1;
                pose.attack_recoil = true;
            }
        }
        if (enemy.attacking)
        {
            pose.attack_resolve = enemy.attack_resolve;
            pose.release_direction = {enemy.locked_aim.x, 0.0f, enemy.locked_aim.y};
        }
        pose.attacking = enemy.attacking;
        if (enemy.health < pose.health && !enemy.attacking)
        {
            pose.recoil = model.tick;
            pose.attack_recoil = false;
        }
        if (enemy.attacking || (pose.recoil && model.tick >= *pose.recoil && model.tick - *pose.recoil >= 18))
        {
            pose.recoil.reset();
            pose.attack_recoil = false;
        }
        pose.health = enemy.health;
        pose.heading = TurnToward(pose.heading, enemy.attacking ? enemy.locked_aim
            : pose.attack_recoil
                ? Float2{pose.release_direction.x, pose.release_direction.z} : enemy.facing);
    }
    std::erase_if(living_, [](const LivingEntry &entry) { return !entry.pose.seen; });
    if (inserted_any)
        std::sort(living_.begin(), living_.end(),
                  [](const LivingEntry &a, const LivingEntry &b) { return a.id < b.id; });
    const auto find_living = [&](std::uint64_t id) -> LivingPose * {
        const auto it = std::lower_bound(
            living_.begin(), living_.end(), id,
            [](const LivingEntry &entry, std::uint64_t key) { return entry.id < key; });
        return it != living_.end() && it->id == id ? &it->pose : nullptr;
    };
    for (const auto &signal : signals)
    {
        if (signal.kind == DomainSignalKind::UpgradeVisual &&
            signal.upgrade_skill == static_cast<std::uint8_t>(SkillKind::RetreatShot) &&
            signal.upgrade_index == 7 && signal.upgrade_stage == UpgradeVisualStage::Spawn &&
            signal.upgrade_owner_id == kPlayerRenderId &&
            signal.geometry.kind == DomainSignalGeometryKind::Line &&
            signal.geometry.source_id == kPlayerRenderId &&
            signal.geometry.start_tick == signal.tick && signal.geometry.end_tick == signal.tick &&
            signal.session_id == model.session_id && signal.tick <= model.tick &&
            signal.sequence > player_motion_epoch_)
            player_motion_epoch_ = signal.sequence;
        if (signal.kind == DomainSignalKind::RangedEnemyReleased && signal.source_entity_id != 0)
        {
            if (auto *pose = find_living(signal.source_entity_id))
            {
                pose->release = signal.tick;
                pose->release_direction = signal.direction;
                pose->recoil = signal.tick + 1;
                pose->attack_recoil = true;
            }
            continue;
        }
        if (signal.kind != DomainSignalKind::EnemyDied || signal.source_entity_id == 0 ||
            signal.context > static_cast<std::uint8_t>(EnemyKind::Suicide) ||
            signal.tick > model.tick || model.tick - signal.tick >= 48) continue;
        if (std::ranges::any_of(deaths_, [&](const DeathPose &pose) {
            return pose.id == signal.source_entity_id;
        })) continue;
        deaths_.push_back({signal.source_entity_id, static_cast<EnemyKind>(signal.context),
                          {signal.position.x, 0.0f, signal.position.z},
                          signal.direction, signal.tick});
        const auto it = std::lower_bound(
            living_.begin(), living_.end(), signal.source_entity_id,
            [](const LivingEntry &entry, std::uint64_t key) { return entry.id < key; });
        if (it != living_.end() && it->id == signal.source_entity_id)
            living_.erase(it);
    }
}

namespace
{
template <typename Entry>
const auto *FindLivingPose(const std::vector<Entry> &living, std::uint64_t id) noexcept
{
    const auto it = std::lower_bound(
        living.begin(), living.end(), id,
        [](const Entry &entry, std::uint64_t key) { return entry.id < key; });
    return it != living.end() && it->id == id ? &it->pose : nullptr;
}
}

EnemyAnimationState::Sample EnemyAnimationState::AnimationSample(std::uint64_t id) const
{
    const auto *pose = FindLivingPose(living_, id);
    if (!pose) return {};
    return {pose->recoil, pose->attack_recoil, pose->release,
            pose->release ? std::optional<Float3>{pose->release_direction} : std::nullopt,
            pose->heading};
}

std::optional<PresentationEvent> ProjectPlayerFootstep(
    const TickReadView &model, const std::optional<PlayerStep> &step, const MeadowGroundQuery &ground) noexcept
{
    if (!step || !step->landing) return std::nullopt;
    PresentationEvent event;
    event.sequence = model.tick;
    event.tick = model.tick;
    event.kind = PresentationKind::Audio;
    event.session_id = model.session_id;
    event.position = {step->position.x, ground.Height(step->position), step->position.y};
    event.asset = MakeAssetId(model.player.locomotion_blend >= 0.5f
                                  ? "audio.player.footstep_run"
                                  : "audio.player.footstep_walk");
    return event;
}

void RippleTimeline::Advance(const TickReadView &model, const std::optional<PlayerStep> &step,
                             const MeadowGroundQuery &ground)
{
    const auto &player = model.player;
    if (model.session_id != session_id_ || model.tick < tick_)
    {
        ripples_.clear();
        last_splash_ = player.position;
    }
    tick_ = model.tick;
    session_id_ = model.session_id;
    std::erase_if(ripples_, [&](const WaterRipple &ripple) {
        return model.tick - ripple.started >= kWaterRippleLifetime;
    });
    const auto leave = [&](Float2 position, float strength) {
        if (ripples_.size() >= kWaterRippleCapacity) ripples_.erase(ripples_.begin());
        ripples_.push_back({position, strength, model.tick});
    };
    if (step && ground.Wet(step->position)) leave(step->position, step->landing ? 1.0f : .6f);
    constexpr float kSplashSpacing = .45f;
    if (model.tick >= player.retreat_until) last_splash_ = player.position;
    else if (LengthSquared(Subtract(player.position, last_splash_)) >= kSplashSpacing * kSplashSpacing)
    {
        last_splash_ = player.position;
        if (ground.Wet(player.position)) leave(player.position, 1.4f);
    }
    for (const auto &enemy : model.enemies)
    {
        if (ripples_.size() + 4 >= kWaterRippleCapacity) break;
        const auto beat = model.tick + enemy.id.value * 17;
        if (enemy.dead || beat % 20 != 0 || LengthSquared(enemy.velocity) <= .0001f) continue;
        constexpr std::array<Float2, 4> rim{Float2{1, 0}, Float2{0, 1}, Float2{-1, 0}, Float2{0, -1}};
        for (std::size_t side = 0; side < rim.size(); ++side)
        {
            const auto way = rim[(beat / 20 + side) % rim.size()];
            const Float2 touch{enemy.position.x + way.x * enemy.footprint_radius,
                               enemy.position.y + way.y * enemy.footprint_radius};
            if (!ground.Wet(touch)) continue;
            leave(touch, std::clamp(enemy.footprint_radius * 2.0f, 1.0f, 2.0f));
            break;
        }
    }
}

namespace
{
struct EnemyProjection { RenderInstance instance; AnimationPoseRef pose; Float2 facing; };
template <typename Actions>
EnemyProjection ProjectEnemy(const EnemyView &enemy, Tick tick,
    const Actions &actions, const EnemyAnimationState *enemy_animations)
{
    const auto mesh = enemy.boss == BossKind::Final ? RenderMesh::BossFinal :
                      enemy.boss == BossKind::TenMinute ? RenderMesh::BossTenMinute :
                      enemy.boss == BossKind::FiveMinute ? RenderMesh::BossFiveMinute :
                      enemy.kind == EnemyKind::Ranged ? RenderMesh::MonsterRanged :
                      enemy.kind == EnemyKind::Suicide ? RenderMesh::MonsterSuicide
                                                       : RenderMesh::MonsterMelee;
    const auto appearance = DefaultCharacterRenderAppearance(mesh);
    std::uint32_t status_visual_mask{};
    if (enemy.status_flags & static_cast<std::uint8_t>(StatusFlag::Bleed))
        status_visual_mask |= static_cast<std::uint32_t>(StatusVisual::Bleed);
    if (enemy.status_flags & static_cast<std::uint8_t>(StatusFlag::Burn))
        status_visual_mask |= static_cast<std::uint32_t>(StatusVisual::Burn);
    if (enemy.status_flags & static_cast<std::uint8_t>(StatusFlag::Slow))
        status_visual_mask |= static_cast<std::uint32_t>(StatusVisual::Slow);
    if (enemy.status_flags & static_cast<std::uint8_t>(StatusFlag::Mark))
        status_visual_mask |= static_cast<std::uint32_t>(StatusVisual::Mark);
    const auto animation = enemy_animations ? enemy_animations->AnimationSample(enemy.id.value)
                                            : EnemyAnimationState::Sample{};
    const auto release_tick = animation.release_tick;
    const auto release_direction = animation.release_direction;
    const auto facing = animation.heading && LengthSquared(*animation.heading) > 0.0001f
                            ? *animation.heading
                        : enemy.attacking && LengthSquared(enemy.locked_aim) > 0.0001f
                            ? enemy.locked_aim
                            : (((release_tick && *release_tick == tick) ||
                                 animation.attack_recoil) && release_direction
                                   ? Float2{release_direction->x, release_direction->z}
                                   : LengthSquared(enemy.facing) > 0.0001f ? enemy.facing : enemy.velocity);
    RenderInstance instance
        {{enemy.position.x, 0.0f, enemy.position.y},
         std::atan2(facing.x, facing.y), appearance.scale, appearance.color_rgba, mesh,
         kEnemyRenderId | enemy.id.value, status_visual_mask};
    AnimationPoseRef enemy_pose;

    const auto boss_action = enemy.boss ? std::ranges::find_if(
        actions, [&](const BossActionView &action) {
            return action.boss_id == enemy.id.value;
        }) : actions.end();
    const auto boss_release_frame = enemy.boss_action_until == tick &&
                                    enemy.boss_action_until > enemy.boss_action_started;
    if (enemy.attacking || boss_action != actions.end() || boss_release_frame ||
        (release_tick && *release_tick == tick))
    {
        const auto active_boss_action = boss_action != actions.end();
        const auto recoil = boss_release_frame
                                ? enemy.boss_action_recoil
                            : active_boss_action
                                ? boss_action->kind == BossActionViewKind::Area ||
                                      boss_action->kind == BossActionViewKind::Shockwave
                                : enemy.boss_action_recoil;
        enemy_pose.clip = recoil ? CharacterAnimationClip::Recoil
                                 : CharacterAnimationClip::Draw;
        const auto start = (release_tick && *release_tick == tick) ? tick : boss_release_frame ? enemy.boss_action_started
                           : active_boss_action ? boss_action->animation_started
                                                : enemy.attack_started;
        const auto until = boss_release_frame ? enemy.boss_action_until
                           : active_boss_action ? boss_action->execute_tick
                                                : enemy.attack_resolve;
        enemy_pose.normalized_time = (release_tick && *release_tick == tick) ? 1.0f : until > start
                                         ? std::clamp(
                                               static_cast<float>(tick - start) /
                                                   static_cast<float>(until - start),
                                               0.0f, 1.0f)
                                         : 0.0f;
    }
    else if (!enemy.boss && animation.recoil_start &&
             tick >= *animation.recoil_start)
    {
        enemy_pose.clip = CharacterAnimationClip::Recoil;
        enemy_pose.normalized_time = std::clamp(
            static_cast<float>(tick - *animation.recoil_start) /
                18.0f, 0.0f, 1.0f);
    }
    else if (LengthSquared(enemy.velocity) > 0.0001f)
    {
        enemy_pose.clip = CharacterAnimationClip::Run;
        enemy_pose.normalized_time =
            static_cast<float>((tick + enemy.id.value * 17) % 45) / 45.0f;
    }
    else
    {
        enemy_pose.clip = CharacterAnimationClip::Idle;
        enemy_pose.normalized_time =
            static_cast<float>((tick + enemy.id.value * 17) % 120) / 120.0f;
    }
    PopulateRenderInstanceIdentity(instance);
    return {instance, enemy_pose, facing};
}
}

Result MeadowGroundQuery::Prepare(std::span<const RenderInstance> instances)
{
    std::vector<Surface> next;
    const double limit = std::numeric_limits<float>::max();
    for (const auto &instance : instances)
    {
        if (instance.mesh != RenderMesh::MeadowSurface || instance.environment_variant != 0) continue;
        const auto &p = instance.position; const auto &s = instance.scale;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
            !std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.z) ||
            !std::isfinite(instance.yaw) || s.x == 0 || s.y == 0 || s.z == 0 ||
            std::abs(double(p.x)) + render_data::kMeadowLandscapeHalfExtent * (std::abs(double(s.x)) + std::abs(double(s.z))) > limit ||
            std::abs(double(p.z)) + render_data::kMeadowLandscapeHalfExtent * (std::abs(double(s.x)) + std::abs(double(s.z))) > limit ||
            std::abs(double(p.y)) + double(render_data::kMeadowGroundHeightBound) * std::abs(double(s.y)) > limit)
            return Result::Failure(ErrorCode::InvalidArgument, "hs_presentation", "Invalid Meadow transform.");
        next.push_back({p, s, std::sin(instance.yaw), std::cos(instance.yaw)});
    }
    surfaces = std::move(next);
    return Result::Success();
}

bool MeadowGroundQuery::Wet(Float2 world) const noexcept
{
    for (const auto &surface : surfaces)
    {
        const float x = world.x - surface.position.x, z = world.y - surface.position.z;
        const Float2 local{(surface.cosine * x - surface.sine * z) / surface.scale.x,
                           (surface.sine * x + surface.cosine * z) / surface.scale.z};
        if (std::max(std::abs(local.x), std::abs(local.y)) > render_data::kMeadowLandscapeHalfExtent) continue;
        return MeadowInLevelPool(local) || (MeadowInWetCutFloor(local) && !MeadowRutDrained(local)) ||
               (MeadowGrassGround(world, local, surface.scale.x).path > .5f &&
                                         MeadowRoadMoisture(local) > -.12f);
    }
    return false;
}

float MeadowGroundQuery::Height(Float2 world) const noexcept
{
    float height = 0; bool found = false;
    for (const auto &surface : surfaces)
    {
        const double x = double(world.x) - surface.position.x, z = double(world.y) - surface.position.z;
        const double local_x = (surface.cosine*x - surface.sine*z)/surface.scale.x;
        const double local_z = (surface.sine*x + surface.cosine*z)/surface.scale.z;
        if (std::max(std::abs(local_x), std::abs(local_z)) > render_data::kMeadowLandscapeHalfExtent) continue;
        const Float2 local{static_cast<float>(local_x), static_cast<float>(local_z)};
        const float candidate = surface.position.y + surface.scale.y * MeadowGroundHeight(local);
        if (!found || candidate > height) height = candidate;
        found = true;
    }
    return height;
}

Result ProjectDynamicTick(const TickReadView &model,
                        RenderSnapshotStorage &snapshot,
                        std::shared_ptr<const StaticRenderScene> environment_scene,
                        const MeadowGroundQuery &ground,
                        const EnemyAnimationState *enemy_animations,
                        std::span<const DomainSignal> retained_visual_links)
{
    if (!environment_scene)
        return Result::Failure(ErrorCode::InvalidState, "hs_presentation",
                               "dynamic snapshot projection requires a static scene");
    snapshot.header.tick = model.tick;
    snapshot.header.simulation_time = std::chrono::nanoseconds(16'666'667) * model.tick;
    snapshot.header.checksum = model.checksum;
    snapshot.header.session_id = model.session_id;
    snapshot.camera.target = {model.player.position.x, 0.0f, model.player.position.y};
    snapshot.camera.target_motion_epoch = enemy_animations ? enemy_animations->PlayerMotionEpoch() : 0;
    snapshot.SetStaticScene(std::move(environment_scene));

    const auto terrain_height = [&](Float2 position) {
        return ground.Height(position);
    };
    const auto body_height = [&](Float2 position, float radius) {
        float height = ground.Height(position);
        for (const auto side : {Float2{.7f, 0}, Float2{-.7f, 0}, Float2{0, .7f}, Float2{0, -.7f}})
            height += ground.Height({position.x + radius * side.x, position.y + radius * side.y});
        return height * .2f;
    };
    const auto grounded = [&](Float3 position) {
        position.y += ground.Height({position.x, position.z});
        return position;
    };
    const auto add_instance = [&](RenderInstance instance, const float *prepared_height = nullptr) {
        if (prepared_height) instance.position.y += *prepared_height;
        else instance.position = grounded(instance.position);
        PopulateRenderInstanceIdentity(instance);
        snapshot.AddInstance(instance);
    };
    const auto add_visual = [&](PersistentVfxVisual visual, const float *prepared_height = nullptr) {
        visual.position.y += prepared_height ? *prepared_height : ground.Height({visual.position.x, visual.position.z});
        if (visual.kind == PersistentVfxKind::BurnTransferLink || visual.kind == PersistentVfxKind::RelicChainLink ||
            visual.kind == PersistentVfxKind::PickupXpMagnetTrail)
            visual.link_target_position = grounded(visual.link_target_position);
        snapshot.AddPersistentVfx(visual);
    };

    if (model.player.revive_invulnerable_until > model.tick)
    {
        PersistentVfxVisual invulnerable{};
        invulnerable.kind = PersistentVfxKind::PlayerInvulnerableLoop;
        invulnerable.stable_id = kPlayerRenderId;
        invulnerable.position = {model.player.position.x, 0.0f, model.player.position.y};
        invulnerable.active_tick = model.player.revive_invulnerable_started;
        invulnerable.expires = model.player.revive_invulnerable_until;
        invulnerable.radius = 1.0f;
        invulnerable.entity_render_id = kPlayerRenderId;
        invulnerable.effect_asset = HS_STATIC_ASSET_ID("particle.player.invulnerable_loop");
        add_visual(invulnerable);
    }
    if (model.player.max_health > 0 &&
        static_cast<float>(std::max(model.player.health, 0)) /
            static_cast<float>(model.player.max_health) <= 0.35f)
    {
        PersistentVfxVisual vignette{};
        vignette.kind = PersistentVfxKind::PlayerLowHealthVignette;
        vignette.stable_id = kPlayerRenderId | 1ull;
        vignette.position = {model.player.position.x, 0.0f, model.player.position.y};
        vignette.entity_health_fraction = std::clamp(
            static_cast<float>(std::max(model.player.health, 0)) /
                static_cast<float>(model.player.max_health), 0.0f, 1.0f);
        vignette.entity_render_id = kPlayerRenderId;
        add_visual(vignette);
    }
    const auto add_player_attachment = [&](PersistentVfxKind kind,
                                           std::string_view asset,
                                           std::uint64_t activation,
                                           std::uint64_t kind_tag,
                                           Tick started, Tick expires,
                                           SkillKind skill,
                                           Tick source_horizon_tick,
                                           float attachment_radius = 1.0f,
                                           float charge_ratio = 0.0f,
                                           std::uint8_t source_upgrade = 0xFF) {
        PersistentVfxVisual visual{};
        visual.kind = kind;
        visual.stable_id = StableVisualId({model.session_id, kind_tag, activation});
        visual.position = {model.player.position.x, 0.0f, model.player.position.y};
        visual.yaw = std::atan2(model.player.facing.x, model.player.facing.y);
        visual.radius = attachment_radius;
        visual.active_tick = started;
        visual.expires = expires;
        visual.source_horizon_tick = source_horizon_tick;
        visual.skill = static_cast<std::uint8_t>(skill);
        visual.source_upgrade = source_upgrade;
        visual.charge_ratio = charge_ratio;
        visual.entity_render_id = kPlayerRenderId;
        visual.effect_asset = MakeAssetId(asset);
        add_visual(visual);
    };
    if (model.player.basic_attack_cast_id != 0 &&
        model.player.basic_attack_animation_start <= model.tick &&
        model.tick < model.player.basic_attack_release_tick)
        add_player_attachment(PersistentVfxKind::PlayerBowDraw,
            "particle.player.bow_draw", model.player.basic_attack_cast_id, 1,
            model.player.basic_attack_animation_start,
            model.player.basic_attack_release_tick, SkillKind::BasicAttack,
            model.player.basic_attack_release_tick);
    if (model.player.charging &&
        model.player.charging_skill == SkillKind::ChargedShot &&
        model.player.charge_start <= model.tick)
    {
        add_player_attachment(PersistentVfxKind::PlayerBowDraw,
            "particle.player.bow_draw", model.player.charge_start, 2,
            model.player.charge_start, 0, SkillKind::ChargedShot,
            model.player.charge_full_ready_tick);
        const auto ready = model.player.charge_full_ready_tick;
        if (ready != 0 && ready <= model.tick &&
            model.tick < ready + Seconds(0.55f))
            add_player_attachment(PersistentVfxKind::ChargedFullReady,
                "particle.upgrade.charged.full_ready", model.player.charge_start,
                3, ready, ready + Seconds(0.55f), SkillKind::ChargedShot, 0,
                1.0f, 0.0f,
                HasUpgrade(model.player.upgrades[static_cast<std::size_t>(
                    SkillKind::ChargedShot)], 5) ? 4 :
                HasUpgrade(model.player.upgrades[static_cast<std::size_t>(
                    SkillKind::ChargedShot)], 1) ? 0 : 0xFF);
        if (HasUpgrade(model.player.upgrades[static_cast<std::size_t>(
                SkillKind::ChargedShot)], 1) &&
            model.charge_normal_ready_tick != 0 &&
            model.charge_normal_ready_tick <= model.tick &&
            model.player.charge_full_ready_tick > model.tick &&
            model.player.charge_full_ready_tick > model.player.charge_start &&
            std::isfinite(model.charge_ratio) && model.charge_ratio >= 0.0f &&
            model.charge_ratio <= 1.0f && std::isfinite(model.charge_radius) &&
            model.charge_radius > 0.0f)
            add_player_attachment(PersistentVfxKind::ChargedOverchargeLoop,
                "particle.upgrade.charged.overcharge_loop",
                model.player.charge_start, 5, model.player.charge_start,
                model.player.charge_full_ready_tick, SkillKind::ChargedShot,
                model.player.charge_full_ready_tick, model.charge_radius,
                model.charge_ratio, 0);
    }
    if (HasUpgrade(model.player.upgrades[static_cast<std::size_t>(
            SkillKind::BasicAttack)], 8) &&
        model.player.active_basic_empower_until != 0 &&
        model.player.active_basic_empower_started <= model.tick &&
        model.tick <= model.player.active_basic_empower_until)
        add_player_attachment(PersistentVfxKind::EmpoweredReady,
            "particle.upgrade.empowered_ready",
            model.player.active_basic_empower_started, 4,
            model.player.active_basic_empower_started,
            model.player.active_basic_empower_until + 1, SkillKind::BasicAttack,
            0);
    const auto player_appearance = DefaultCharacterRenderAppearance(RenderMesh::Archer);
    RenderInstance player_instance{
        {model.player.position.x, 0.0f, model.player.position.y},
         std::atan2(model.player.facing.x, model.player.facing.y),
         player_appearance.scale, player_appearance.color_rgba, RenderMesh::Archer,
         kPlayerRenderId};
    player_instance.motion_epoch = snapshot.camera.target_motion_epoch;
    if (model.session.phase != SessionPhase::Defeat &&
        model.player.forced_move_skill == SkillKind::Trap &&
        model.player.active_animation_start <= model.tick &&
        model.tick < model.player.retreat_until)
    {
        constexpr double kTumbleStart = 14.0 / 60.0, kTumbleEnd = 84.0 / 60.0;
        const auto move_seconds = static_cast<double>(
            model.player.retreat_until - model.player.active_animation_start) / 60.0;
        const double rate = (kTumbleEnd - kTumbleStart) / move_seconds;
        player_instance.animation_clip_id = HS_STATIC_ASSET_ID("character/archer/animation/DiveForward");
        player_instance.animation_playback_rate = static_cast<float>(rate);
        player_instance.animation_time_seconds = kTumbleStart / rate +
            static_cast<double>(model.tick - model.player.active_animation_start) / 60.0;
    }
    else if (model.session.phase != SessionPhase::Defeat &&
        !model.player.locomotion_moving && model.player.movement_stopped_tick != 0 &&
        model.player.movement_stopped_tick <= model.tick && !model.player.charging &&
        model.tick >= model.player.basic_attack_animation_until &&
        model.tick >= model.player.active_animation_until && model.tick >= model.player.retreat_until)
    {
        player_instance.animation_clip_id = HS_STATIC_ASSET_ID("character/archer/animation/RunForwardStop");
        player_instance.animation_time_seconds =
            static_cast<double>(model.tick - model.player.movement_stopped_tick) / 60.0;
    }
    add_instance(player_instance);
    AnimationPoseRef pose;
    pose.instance_index = 0;
    pose.clip = CharacterAnimationClip::Idle;
    pose.normalized_time = static_cast<float>(model.tick % 120) / 120.0f;
    pose.secondary_clip = CharacterAnimationClip::Run;
    pose.secondary_normalized_time = enemy_animations ? enemy_animations->PlayerRunPhase() : 0.0f;
    pose.secondary_weight = model.player.locomotion_blend;
    if (model.session.phase == SessionPhase::Defeat)
    {
        pose.clip = CharacterAnimationClip::Death;
        pose.normalized_time = 1.0f;
        pose.secondary_clip = CharacterAnimationClip::Death;
        pose.secondary_normalized_time = 1.0f;
        pose.secondary_weight = 0.0f;
    }
    else if (model.player.charging)
    {
        pose.upper_body_clip = CharacterAnimationClip::Draw;
        pose.upper_body_normalized_time = std::min(
            1.0f, static_cast<float>(model.tick - model.player.charge_start) /
                      static_cast<float>(HasUpgrade(
                          model.player.upgrades[static_cast<std::size_t>(
                              SkillKind::ChargedShot)], 1)
                                             ? Seconds(1.4f)
                                             : Seconds(1.0f)));
        pose.upper_body_weight = std::clamp(
            static_cast<float>(model.tick - model.player.charge_start + 1) /
                static_cast<float>(Seconds(0.10f)),
            0.0f, 1.0f);
    }
    else if (model.tick < model.player.basic_attack_animation_until)
    {
        const auto clip_until = model.player.basic_attack_animation_until -
                                kAnimationBlendOutTicks;
        const auto playback_ticks = std::max<Tick>(
            1, clip_until - model.player.basic_attack_animation_start);
        pose.upper_body_clip = CharacterAnimationClip::Recoil;
        pose.upper_body_normalized_time =
            static_cast<float>(model.tick - model.player.basic_attack_animation_start) /
            static_cast<float>(kRecoilClipTicks);
        pose.upper_body_playback_rate = static_cast<float>(kRecoilClipTicks) /
                                        static_cast<float>(playback_ticks);
        const auto fade_in = static_cast<float>(
            model.tick - model.player.basic_attack_animation_start + 1) /
            static_cast<float>(Seconds(0.10f));
        const auto fade_out = model.tick <= clip_until
                                  ? 1.0f
                                  : static_cast<float>(
                                        model.player.basic_attack_animation_until -
                                        model.tick) /
                                        static_cast<float>(kAnimationBlendOutTicks);
        pose.upper_body_weight = std::clamp(std::min(fade_in, fade_out), 0.0f, 1.0f);
    }
    else if (model.tick < model.player.active_animation_until ||
             model.tick < model.player.retreat_until)
    {
        const auto clip_until = model.player.active_cast_tick;
        const auto playback_ticks = std::max<Tick>(
            1, clip_until - model.player.active_animation_start);
        pose.upper_body_clip = CharacterAnimationClip::Recoil;
        pose.upper_body_normalized_time =
            static_cast<float>(model.tick - model.player.active_animation_start) /
            static_cast<float>(kRecoilClipTicks);
        pose.upper_body_playback_rate = static_cast<float>(kRecoilClipTicks) /
                                        static_cast<float>(playback_ticks);
        const auto fade_in = static_cast<float>(
            model.tick - model.player.active_animation_start + 1) /
            static_cast<float>(Seconds(0.10f));
        const auto fade_out = model.tick <= clip_until
                                  ? 1.0f
                                  : static_cast<float>(
                                        model.player.active_animation_until - model.tick) /
                                        static_cast<float>(kAnimationBlendOutTicks);
        pose.upper_body_weight = std::clamp(std::min(fade_in, fade_out), 0.0f, 1.0f);
    }
    snapshot.AddPose(pose);

    if (model.player.charging &&
        model.player.charging_skill == SkillKind::ChargedShot)
    {
        const auto range = model.charge_range;
        const auto guide_length = range;
        const auto center = Add(model.player.position,
                                Multiply(model.player.aim, guide_length * 0.5f));
        add_visual(
            {{center.x, 0.025f, center.y},
             std::atan2(model.player.aim.x, model.player.aim.y),
             model.charge_radius, guide_length,
             PersistentVfxKind::ChargeGuide,
             kPlayerRenderId | static_cast<std::uint64_t>(SkillKind::ChargedShot),
             model.player.charge_start});
    }

    struct BossProjectionFacts { std::uint64_t id{}; Float2 position{}; };
    std::vector<BossProjectionFacts> boss_facts;
    if (!model.boss_actions.empty()) boss_facts.reserve(model.boss_actions.size());
    for (const auto &enemy : model.enemies)
    {
        if (enemy.dead) continue;
        const auto projected = ProjectEnemy(enemy, model.tick, model.boss_actions, enemy_animations);
        if (enemy.boss && !model.boss_actions.empty())
            boss_facts.push_back({enemy.id.value, enemy.position});
        const auto facing = projected.facing;
        const auto instance_index = snapshot.InstanceCount();
        const float enemy_ground = terrain_height(enemy.position);
        const float body_ground = enemy.boss ? enemy_ground
            : body_height(enemy.position, .5f * projected.instance.scale.x);
        add_instance(projected.instance, &body_ground);
        constexpr std::array status_kinds{PersistentVfxKind::EnemyBleedStatus, PersistentVfxKind::EnemyBurnStatus,
            PersistentVfxKind::EnemySlowStatus, PersistentVfxKind::EnemyMarkStatus};
        static const std::array status_assets{MakeAssetId("persistent.status.bleed"), MakeAssetId("persistent.status.burn"),
            MakeAssetId("persistent.status.slow"), MakeAssetId("persistent.status.mark")};
        for(std::size_t i=0;i<enemy.status_episodes.size();++i) {
            const auto &episode=enemy.status_episodes[i];
            if(episode.generation==0||episode.started>model.tick||episode.expires<=model.tick||episode.expires<=episode.started||enemy.footprint_radius<=0) continue;
            PersistentVfxVisual status;
            status.position={enemy.position.x,0,enemy.position.y};status.yaw=std::atan2(facing.x,facing.y);
            status.radius=enemy.footprint_radius;status.kind=status_kinds[i];status.stable_id=StableVisualId({model.session_id,enemy.id.value,static_cast<std::uint64_t>(i),episode.generation});
            status.status_episode_generation=episode.generation;
            status.active_tick=episode.started;status.expires=episode.expires;status.effect_asset=status_assets[i];
            status.entity_health_fraction=enemy.max_health>0?std::clamp(static_cast<float>(enemy.health)/enemy.max_health,0.0f,1.0f):0.0f;
            status.entity_render_id=kEnemyRenderId | enemy.id.value;
            add_visual(status, &enemy_ground);
        }
        if (enemy.boss && enemy.footprint_radius > 0.0f)
        {
            const auto identity = [&](std::uint64_t kind, Tick started) {
                return StableVisualId({model.session_id, enemy.id.value, kind,
                                       static_cast<std::uint64_t>(started)});
            };
            if (enemy.dash_started <= model.tick && model.tick < enemy.dash_until)
            {
                const Float2 delta{enemy.position.x - enemy.dash_origin.x,
                                   enemy.position.y - enemy.dash_origin.y};
                const float length = std::hypot(delta.x, delta.y);
                if (length > 0.0001f)
                {
                    PersistentVfxVisual wake;
                    wake.kind = PersistentVfxKind::BossDashWake;
                    wake.position = {(enemy.dash_origin.x + enemy.position.x) * 0.5f,
                                     0.025f,
                                     (enemy.dash_origin.y + enemy.position.y) * 0.5f};
                    wake.yaw = std::atan2(delta.x, delta.y);
                    wake.radius = enemy.footprint_radius;
                    wake.length = length;
                    wake.active_tick = enemy.dash_started;
                    wake.expires = enemy.dash_until;
                    wake.stable_id = identity(0xD451u, enemy.dash_started);
                    wake.effect_asset = HS_STATIC_ASSET_ID("persistent.boss.dash_wake");
                    add_visual(wake);
                }
            }
            if (enemy.boss == BossKind::Final && enemy.final_phase == 2 &&
                enemy.phase2_started <= model.tick)
            {
                PersistentVfxVisual aura;
                aura.kind = PersistentVfxKind::BossPhase2Aura;
                aura.position = {enemy.position.x, 0.025f, enemy.position.y};
                aura.yaw = std::atan2(facing.x, facing.y);
                aura.radius = enemy.footprint_radius;
                aura.active_tick = enemy.phase2_started;
                aura.status_episode_generation = enemy.phase2_started;
                aura.stable_id = identity(0xA2u, enemy.phase2_started);
                aura.effect_asset = HS_STATIC_ASSET_ID("persistent.boss.phase2_aura");
                aura.entity_health_fraction = enemy.max_health > 0
                    ? std::clamp(static_cast<float>(enemy.health) / enemy.max_health,
                                 0.0f, 1.0f) : 0.0f;
                aura.entity_render_id = kEnemyRenderId | enemy.id.value;
                add_visual(aura);
                if (model.tick < enemy.invulnerable_until)
                {
                    auto transition = aura;
                    transition.kind = PersistentVfxKind::BossPhaseTransition;
                    transition.expires = enemy.invulnerable_until;
                    transition.stable_id = identity(0xA3u, enemy.phase2_started);
                    transition.effect_asset = HS_STATIC_ASSET_ID("persistent.boss.phase_transition_invulnerable");
                    add_visual(transition);
                }
            }
        }
        auto enemy_pose = projected.pose;
        enemy_pose.instance_index = static_cast<std::uint32_t>(instance_index);
        snapshot.AddPose(enemy_pose);
        if (!enemy.boss && enemy.kind == EnemyKind::Ranged && enemy.attacking &&
            model.tick < enemy.attack_resolve)
        {
            const auto range = enemy.warning_extent;
            const auto center = Add(enemy.position,
                                    Multiply(enemy.locked_aim, range * 0.5f));
            if (enemy.warning_sequence != 0)
            {
                PersistentVfxVisual warning{};
                warning.position = {center.x, 0.025f, center.y};
                warning.yaw = std::atan2(enemy.locked_aim.x, enemy.locked_aim.y);
                warning.radius = enemy.warning_half_width;
                warning.length = range;
                warning.kind = PersistentVfxKind::RangedEnemyWarning;
                warning.stable_id = enemy.warning_sequence;
                warning.active_tick = enemy.attack_started;
                warning.expires = enemy.attack_resolve;
                add_visual(warning);
            }
        }
        if (!enemy.boss && enemy.kind == EnemyKind::Suicide && enemy.attacking)
        {
            const auto radius = enemy.warning_extent;
            if (enemy.warning_sequence != 0 && model.tick < enemy.attack_resolve)
            {
                PersistentVfxVisual warning{};
                warning.kind = PersistentVfxKind::SuicideEnemyWarning;
                warning.position = {enemy.position.x, 0.025f, enemy.position.y};
                warning.radius = radius;
                warning.stable_id = enemy.warning_sequence;
                warning.active_tick = enemy.attack_started;
                warning.expires = enemy.attack_resolve;
                add_visual(warning);
                PersistentVfxVisual countdown{};
                countdown.kind = PersistentVfxKind::SuicideCountdownLoop;
                countdown.effect_asset = HS_STATIC_ASSET_ID("particle.enemy.suicide.countdown_loop");
                countdown.stable_id = StableVisualId({model.session_id, enemy.id.value,
                    enemy.warning_sequence, countdown.effect_asset.value});
                countdown.position = {enemy.position.x, 0.0f, enemy.position.y};
                countdown.radius = enemy.footprint_radius;
                countdown.active_tick = enemy.attack_started;
                countdown.expires = enemy.attack_resolve;
                countdown.entity_render_id = kEnemyRenderId | enemy.id.value;
                add_visual(countdown);
            }
        }
    }
    for (const auto &death : model.boss_death_visuals)
    {
        if (!death.enemy.boss || death.sequence == 0 || death.tick > model.tick) continue;
        const auto actions = death.has_action ? std::span(&death.action, 1) : std::span<const BossActionView>{};
        auto projected = ProjectEnemy(death.enemy, death.tick, actions, nullptr);
        projected.instance.position = grounded(projected.instance.position);
        snapshot.AddCapturedInstance({model.session_id, death.enemy.id.value,
            death.sequence, death.tick, projected.instance, projected.pose});
    }
    if (enemy_animations)
    {
        for (const auto &death : enemy_animations->DeathPoses())
        {
            const auto elapsed = model.tick - death.started;
            if (elapsed >= 48) continue;
            const auto mesh = death.kind == EnemyKind::Ranged ? RenderMesh::MonsterRanged :
                              death.kind == EnemyKind::Suicide ? RenderMesh::MonsterSuicide :
                                                                 RenderMesh::MonsterMelee;
            const auto appearance = DefaultCharacterRenderAppearance(mesh);
            const auto index = snapshot.InstanceCount();
            const float body_ground = body_height({death.position.x, death.position.z}, .5f * appearance.scale.x);
            add_instance(
                {{death.position.x, 0.0f, death.position.z}, std::atan2(death.direction.x, death.direction.z),
                 appearance.scale, appearance.color_rgba, mesh,
                 kEnemyRenderId | death.id}, &body_ground);
            AnimationPoseRef pose;
            pose.instance_index = static_cast<std::uint32_t>(index);
            pose.clip = CharacterAnimationClip::Death;
            pose.normalized_time = std::clamp(static_cast<float>(elapsed) / 48.0f, 0.0f, 1.0f);
            snapshot.AddPose(pose);
        }
    }
    for (const auto &delivery : model.scheduled_area_deliveries)
    {
        if (delivery.skill != SkillKind::ArrowRain || delivery.source_upgrade != 0 ||
            delivery.owner_id == 0 || delivery.cast_id == 0 ||
            delivery.scheduled_tick > model.tick || model.tick >= delivery.resolve_tick ||
            delivery.resolve_tick <= delivery.scheduled_tick ||
            !std::isfinite(delivery.position.x) || !std::isfinite(delivery.position.y) ||
            !std::isfinite(delivery.landing_radius) || delivery.landing_radius <= 0)
            continue;
        PersistentVfxVisual visual{};
        visual.kind = PersistentVfxKind::ScheduledAreaDelivery;
        visual.stable_id = StableVisualId({model.session_id, delivery.owner_id});
        visual.position = {delivery.position.x, 0.016f, delivery.position.y};
        visual.radius = delivery.landing_radius;
        visual.active_tick = delivery.scheduled_tick;
        visual.expires = delivery.resolve_tick;
        visual.cast_id = delivery.cast_id;
        visual.skill = static_cast<std::uint8_t>(delivery.skill);
        visual.source_upgrade = delivery.source_upgrade;
        visual.effect_asset = HS_STATIC_ASSET_ID("particle.upgrade.arrow_rain.incoming_arrow");
        add_visual(visual);
    }
    for (const auto &projectile : model.projectiles)
    {
        if (projectile.dead) continue;
        const auto owner_id = projectile.id.value;
        const auto render_height = projectile.player_owned ? 1.05f : 0.45f;
        static const AssetId boss_volley = MakeAssetId("persistent.boss.volley_projectile_visual");
        static const AssetId enemy_projectile = MakeAssetId("persistent.enemy.projectile_visual");
        static const AssetId charged_shot = MakeAssetId("particle.skill.charged_shot");
        static const AssetId explosive_arrow = MakeAssetId("particle.skill.explosive_arrow");
        static const AssetId piercing_shot = MakeAssetId("particle.skill.piercing_shot");
        static const AssetId ricochet_arrow = MakeAssetId("particle.skill.ricochet_arrow");
        static const AssetId basic_attack = MakeAssetId("particle.basic_attack");
        const auto effect_asset = [&]() noexcept {
            if (!projectile.player_owned)
                return projectile.source_enemy != 0xFF &&
                       projectile.source_enemy >= kBossTelemetryBase
                           ? boss_volley : enemy_projectile;
            switch (projectile.skill)
            {
            case SkillKind::ChargedShot: return charged_shot;
            case SkillKind::ExplosiveArrow: return explosive_arrow;
            case SkillKind::PiercingShot: return piercing_shot;
            case SkillKind::RicochetArrow: return ricochet_arrow;
            default: return basic_attack;
            }
        }();
        const float hit_low = projectile.player_owned ? 0.45f : 0.2f;
        const float hit_high = projectile.player_owned ? 1.35f : 1.3f;
        const auto launch_ground = terrain_height(projectile.launch_position);
        const auto flight_ground = [&](Float2 position) {
            const auto local = terrain_height(position);
            return std::clamp(launch_ground, local + hit_low - render_height,
                              local + hit_high - render_height);
        };
        const float projectile_ground = flight_ground(projectile.position);
        const auto render_position = projectile.position;
        // Player arrows are pure energy: their effect draws the whole arrow.
        if (!projectile.player_owned)
            add_instance(
                {{render_position.x, render_height, render_position.y},
                 std::atan2(projectile.velocity.x, projectile.velocity.y), Float3{0.24f, 0.24f, 0.8f}, 0xFF4040FFu,
                 RenderMesh::EnemyProjectile, kProjectileRenderId | projectile.id.value},
                &projectile_ground);
        PersistentVfxVisual head;
        head.position = {projectile.position.x, render_height, projectile.position.y};
        head.yaw = std::atan2(projectile.velocity.x, projectile.velocity.y);
        head.radius = projectile.radius;
        head.kind = PersistentVfxKind::ProjectileHead;
        head.stable_id = kProjectileRenderId | owner_id;
        head.active_tick = projectile.spawned_tick;
        head.effect_asset = effect_asset;
        head.cast_id = projectile.cast_id;
        head.skill = static_cast<std::uint8_t>(projectile.skill);
        head.source_upgrade = projectile.skill == SkillKind::ChargedShot &&
            HasUpgrade(projectile.upgrade_mask, 3) ? 2 : projectile.source_upgrade;
        head.velocity = {projectile.velocity.x, 0.0f, projectile.velocity.y};
        add_visual(head, &projectile_ground);
    }
    for (const auto &area : model.areas)
    {
        if (area.dead) continue;
        if (area.expires != 0 && model.tick >= area.expires) continue;
        const auto add_area_visual = [&](Float3 position, float yaw, float radius,
                                         float length, PersistentVfxKind kind) {
            PersistentVfxVisual visual{position, yaw, radius, length, kind,
                                       kAreaRenderId | area.id.value};
            const Tick pending_until = area.pending_until_tick ? area.pending_until_tick : area.active_tick;
            visual.active_tick = kind == PersistentVfxKind::TrapPending ? area.pending_start_tick :
                kind == PersistentVfxKind::TrapArmed ? pending_until : area.active_tick;
            visual.expires = kind == PersistentVfxKind::TrapPending ? pending_until : area.expires;
            visual.cast_id = area.cast_id;
            visual.skill = static_cast<std::uint8_t>(area.skill);
            visual.source_upgrade = area.source_upgrade;
            visual.ring_inner_radius = area.ring_inner_radius;
            visual.ring_outer_radius = area.ring_outer_radius;
            visual.gap_count = area.safe_gap_count;
            visual.gap_half_angle_degrees = area.safe_gap_degrees * 0.5f;
            visual.gap_offset_degrees = static_cast<float>(area.cast_id % 360);
            return add_visual(visual);
        };
        if (area.kind == AreaViewKind::Trap)
        {
            const auto pending_kind = model.tick < (area.pending_until_tick ? area.pending_until_tick : area.active_tick)
                                        ? PersistentVfxKind::TrapPending
                                        : PersistentVfxKind::TrapArmed;
            add_area_visual({area.position.x, 0.025f, area.position.y},
                                        0.0f, area.radius, 0.0f, pending_kind);
        }
        const auto fire_area = area.applies_burn ||
            (area.skill == SkillKind::ExplosiveArrow && area.source_upgrade == 3) ||
            (area.skill == SkillKind::Trap && area.source_upgrade == 4) ||
            (area.skill == SkillKind::ArrowRain && area.source_upgrade == 3);
        if (fire_area && model.tick >= area.active_tick)
        {
            add_area_visual({area.position.x, 0.02f, area.position.y},
                                        0.0f, area.radius, 0.0f,
                                        PersistentVfxKind::FireArea);
        }
        if ((area.kind == AreaViewKind::Slow || area.applies_slow) &&
            area.half_length <= 0.0f &&
            model.tick >= area.active_tick)
        {
            const bool upgrade_slow =
                (area.skill == SkillKind::ArrowRain &&
                 ((area.upgrade_mask & (1u << 5)) != 0 || area.source_upgrade == 7)) ||
                (area.skill == SkillKind::Trap && area.source_upgrade == 1);
            add_area_visual({area.position.x, 0.018f, area.position.y},
                                        0.0f, area.radius, 0.0f,
                                        upgrade_slow ? PersistentVfxKind::UpgradeSlowArea
                                                     : PersistentVfxKind::SlowArea);
        }
        if (area.skill == SkillKind::ArrowRain)
        {
            add_area_visual({area.position.x, 0.016f, area.position.y},
                                        0.0f, area.radius, 0.0f,
                                        PersistentVfxKind::ArrowRainArea);
        }
        if (area.kind == AreaViewKind::Slow && area.half_length > 0.0f &&
            model.tick >= area.active_tick)
        {
            add_area_visual(
                {area.position.x, 0.014f, area.position.y},
                std::atan2(area.direction.x, area.direction.y), area.radius,
                area.half_length * 2.0f, PersistentVfxKind::DamageTrail);
        }
        if (model.tick < area.active_tick) continue;
        if (area.kind == AreaViewKind::EnemyDamage &&
            area.ring_outer_radius <= 0.0f && area.safe_gap_count == 0)
        {
            add_area_visual({area.position.x, 0.025f, area.position.y},
                                        0.0f, area.radius, 0.0f,
                                        PersistentVfxKind::BossAreaActive);
        }
        if (area.half_length > 0.0f && area.kind == AreaViewKind::Damage)
        {
            add_area_visual(
                {area.position.x, 0.014f, area.position.y},
                std::atan2(area.direction.x, area.direction.y), area.radius,
                area.half_length * 2.0f, PersistentVfxKind::DamageTrail);
        }
        if (area.kind == AreaViewKind::EnemyDamage && area.ring_outer_radius > 0.0f)
        {
            const auto duration = std::max<Tick>(area.expires - area.active_tick, 1);
            const auto progress = std::clamp(
                static_cast<float>(model.tick - area.active_tick) /
                    static_cast<float>(duration),
                0.0f, 1.0f);
            const auto radius = std::lerp(area.ring_inner_radius,
                                          area.ring_outer_radius, progress);
            PersistentVfxVisual wavefront{};
            wavefront.position = {area.position.x, 0.03f, area.position.y};
            wavefront.ring_inner_radius = std::max(0.0f, radius - area.ring_half_width);
            wavefront.ring_outer_radius = radius + area.ring_half_width;
            wavefront.radius = wavefront.ring_outer_radius;
            wavefront.kind = PersistentVfxKind::BossShockwaveWavefront;
            wavefront.stable_id = kAreaRenderId | area.id.value;
            wavefront.active_tick = area.active_tick;
            wavefront.expires = area.expires;
            wavefront.cast_id = area.cast_id;
            wavefront.gap_count = area.safe_gap_count;
            wavefront.gap_half_angle_degrees = area.safe_gap_degrees * 0.5f;
            wavefront.gap_offset_degrees = static_cast<float>(area.cast_id % 360);
            add_visual(wavefront);
        }
    }
    for (const auto &spawn : model.spawn_warnings)
    {
        if (spawn.owner_id == 0 || model.tick < spawn.started || model.tick >= spawn.expires) continue;
        PersistentVfxVisual warning{};
        warning.kind = spawn.boss ? PersistentVfxKind::BossSpawnWarning : PersistentVfxKind::EnemySpawnWarning;
        warning.position = {spawn.position.x, 0.025f, spawn.position.y};
        warning.radius = spawn.radius;
        warning.stable_id = spawn.owner_id;
        warning.active_tick = spawn.started;
        warning.expires = spawn.expires;
        add_visual(warning);
    }
    for (const auto &bomb : model.mini_bombs)
    {
        if (bomb.started > model.tick || bomb.expires <= model.tick) continue;
        PersistentVfxVisual warning{};
        warning.kind = PersistentVfxKind::MiniBombWarning;
        warning.stable_id = bomb.owner_id; warning.cast_id = bomb.cast_id;
        warning.position = {bomb.position.x, .025f, bomb.position.y};
        warning.radius = bomb.radius; warning.active_tick = bomb.started; warning.expires = bomb.expires;
        warning.skill = static_cast<std::uint8_t>(SkillKind::ExplosiveArrow); warning.source_upgrade = 1;
        add_visual(warning);
    }
    for (const auto &link : retained_visual_links)
    {
        PersistentVfxVisual visual{};
        Tick duration{};
        switch (link.kind)
        {
        case DomainSignalKind::BurnTransferred:
            visual.kind = PersistentVfxKind::BurnTransferLink; duration = 11; break;
        case DomainSignalKind::RelicChainLinked:
            visual.kind = PersistentVfxKind::RelicChainLink; duration = 9; break;
        default: continue;
        }
        visual.stable_id = link.sequence;
        visual.position = link.position;
        visual.link_target_position = link.target;
        visual.active_tick = link.tick;
        visual.expires = link.tick + duration;
        visual.cast_id = link.upgrade_cast_id;
        visual.skill = link.upgrade_skill;
        visual.source_upgrade = link.upgrade_index;
        if (visual.expires <= model.tick) continue;
        add_visual(visual);
    }
    for (const auto &action : model.boss_actions)
    {
        const auto boss = std::ranges::find_if(
            boss_facts, [&](const BossProjectionFacts &facts) {
                return facts.id == action.boss_id;
            });
        if (boss == boss_facts.end())
            continue;

        if (action.warning_sequence != 0 && model.tick < action.execute_tick &&
            (action.kind == BossActionViewKind::Dash || action.kind == BossActionViewKind::Volley))
        {
            auto direction = LengthSquared(action.direction) > 0.0001f
                ? Normalize(action.direction) : Normalize(Subtract(model.player.position,boss->position));
            const bool volley = action.kind == BossActionViewKind::Volley;
            if (volley) direction = Rotate(direction, -action.angle_offset * kPi / 180.0f);
            PersistentVfxVisual warning;
            warning.position = {boss->position.x,0.025f,boss->position.y};
            warning.yaw = std::atan2(direction.x,direction.y);
            warning.radius = volley ? action.volley_range : action.warning_half_width;
            warning.length = volley ? 0.0f : action.distance;
            if (!volley)
            {
                warning.position.x += direction.x * action.distance * 0.5f;
                warning.position.z += direction.y * action.distance * 0.5f;
            }
            warning.kind = volley ? PersistentVfxKind::BossVolleyWarning : PersistentVfxKind::BossDashWarning;
            warning.stable_id = action.warning_sequence;
            warning.active_tick = action.warning_started;
            warning.expires = action.execute_tick;
            warning.cone_half_angle_degrees = action.arc_degrees * 0.5f;
            add_visual(warning);
        }
        if (action.kind == BossActionViewKind::Area && action.warning_sequence != 0 &&
            model.tick < action.execute_tick)
        {
            PersistentVfxVisual warning{};
            warning.position = {action.position.x, 0.025f, action.position.y};
            warning.kind = PersistentVfxKind::BossAreaWarning;
            warning.radius = action.radius;
            warning.stable_id = action.warning_sequence;
            warning.active_tick = action.warning_started;
            warning.expires = action.execute_tick;
            add_visual(warning);
        }
        if (action.kind == BossActionViewKind::Shockwave && action.warning_sequence != 0 &&
            model.tick < action.execute_tick)
        {
            PersistentVfxVisual warning{};
            warning.position = {action.position.x, 0.025f, action.position.y};
            warning.kind = PersistentVfxKind::BossShockwaveWarning;
            warning.stable_id = action.warning_sequence;
            warning.active_tick = action.warning_started;
            warning.expires = action.execute_tick;
            warning.ring_inner_radius = action.distance;
            warning.ring_outer_radius = action.radius;
            warning.radius = action.radius;
            warning.gap_count = action.safe_gap_count;
            warning.gap_half_angle_degrees = action.safe_gap_degrees * 0.5f;
            warning.gap_offset_degrees = static_cast<float>(action.cast_id % 360);
            add_visual(warning);
        }
    }
    for (const auto &pickup : model.pickups)
    {
        if (pickup.dead) continue;
        const auto &look = kPickupLooks[static_cast<std::size_t>(pickup.kind)];
        const auto pose = PosePickup(pickup, look, model.tick);
        RenderInstance instance{pose.position, pose.yaw, pose.scale, look.color, RenderMesh::Pickup,
            kPickupRenderId | pickup.id.value};
        instance.environment_variant = static_cast<std::uint32_t>(look.shape);
        const float pickup_ground = terrain_height(pickup.position);
        add_instance(instance, &pickup_ground);
        constexpr std::array idle_kinds{
            PersistentVfxKind::PickupXpIdle, PersistentVfxKind::PickupHealIdle,
            PersistentVfxKind::PickupMagnetIdle, PersistentVfxKind::PickupRelicIdle};
        static const std::array idle_assets{
            MakeAssetId("particle.pickup.xp.idle"), MakeAssetId("particle.pickup.heal.idle"), MakeAssetId("particle.pickup.magnet.idle"), MakeAssetId("particle.pickup.relic_chest.idle")};
        const auto kind_index = static_cast<std::size_t>(pickup.kind);
        PersistentVfxVisual idle{};
        idle.kind = idle_kinds[kind_index];
        idle.stable_id = StableVisualId({model.session_id, instance.stable_id,
                                         static_cast<std::uint64_t>(pickup.spawned_tick)});
        idle.position = instance.position;
        idle.yaw = instance.yaw;
        idle.radius = look.size;
        idle.active_tick = pickup.spawned_tick;
        idle.expires = 0;
        idle.effect_asset = idle_assets[kind_index];
        idle.entity_render_id = instance.stable_id;
        add_visual(idle, &pickup_ground);
        if (pickup.kind == PickupKind::Experience && pickup.moving_to_player &&
            pickup.motion_started <= model.tick)
        {
            PersistentVfxVisual trail{};
            trail.kind = PersistentVfxKind::PickupXpMagnetTrail;
            trail.stable_id = idle.stable_id ^ 0x58504d41474e4554ull ^ pickup.motion_started;
            if (trail.stable_id == 0) trail.stable_id = 1;
            trail.position = instance.position;
            trail.link_target_position = {model.player.position.x, 0.55f,
                                          model.player.position.y};
            trail.radius = pickup.motion_initial_distance;
            trail.length = std::hypot(model.player.position.x - pickup.position.x,
                                      model.player.position.y - pickup.position.y);
            trail.active_tick = pickup.motion_started;
            trail.expires = model.tick + 1;
            trail.effect_asset = HS_STATIC_ASSET_ID("particle.pickup.xp.magnet_trail");
            add_visual(trail);
        }
    }
    if (model.session.phase == SessionPhase::Playing && !model.session.final_boss_spawned)
        for (const auto &wave : model.waves)
        {
            if (wave.start <= model.session.growth_ticks) continue;
            PersistentVfxVisual timer{};
            timer.kind = PersistentVfxKind::WaveTimer;
            timer.stable_id = model.session_id ^ 0x5741564554494d45ull ^ wave.start;
            if (timer.stable_id == 0) timer.stable_id = 1;
            timer.position = {0, 0.025f, 0};
            timer.radius = model.arena_half_extent;
            timer.source_horizon_tick = model.tick + wave.start - model.session.growth_ticks;
            timer.effect_asset = HS_STATIC_ASSET_ID("particle.session.wave_warning");
            add_visual(timer);
        }
    snapshot.AddLight(EnvironmentSun());
    return Result::Success();
}

Result ProjectTick(const TickReadView &model,
                 const PresentationCatalog &presentation,
                 const PresentationUiState &ui,
                 const SettingsData &settings,
                 RenderSnapshotStorage &snapshot,
                 std::shared_ptr<const StaticRenderScene> environment_scene,
                 std::uint8_t pending_rebind_slot,
                 const EnemyAnimationState *enemy_animations,
                 const GraphicsSettingsUiModel *graphics_ui,
                 std::span<const DomainSignal> retained_visual_links)
{
    MeadowGroundQuery ground;
    if (environment_scene) if (auto prepared = ground.Prepare(environment_scene->instances); !prepared) return prepared;
    auto result = ProjectDynamicTick(model, snapshot, std::move(environment_scene), ground, enemy_animations,
                                     retained_visual_links);
    if (!result) return result;
    ProjectTickUi(CaptureUiProjectionFacts(model, ui, settings, pending_rebind_slot), presentation, graphics_ui, snapshot);
    return Result::Success();
}

}
