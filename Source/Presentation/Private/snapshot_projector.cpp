#include <hs/presentation/projector.hpp>
#include <hs/presentation/ui_layout.hpp>
#include <hs/render_data/render_snapshot_storage.hpp>
#include <hs/render_data/terrain_source_constants.hpp>
#include <hs/core/result.hpp>
#include <hs/presentation/meadow_surface.hpp>
#include <hs/presentation/environment_layout.hpp>
#include <hs/presentation/process_scene.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#define HS_STATIC_ASSET_ID(text) ([]() -> const ::hs::AssetId & { \
        static const ::hs::AssetId id = ::hs::MakeAssetId(text); return id; }())

namespace hs { namespace {
constexpr Tick Seconds(float v) noexcept { return static_cast<Tick>(v*60.0f+0.5f); }
constexpr Tick kRecoilClipTicks=41, kAnimationBlendOutTicks=6;
constexpr float kPi=std::numbers::pi_v<float>;
constexpr std::uint64_t kPlayerRenderId=1ull<<60,kEnemyRenderId=2ull<<60,kProjectileRenderId=3ull<<60,kAreaRenderId=4ull<<60,kPickupRenderId=5ull<<60;
// Ground covered by one cycle of the run clip while its feet stay planted.
constexpr float kRunCycleMetres = 3.12f;
constexpr std::uint8_t kBossTelemetryBase =
    static_cast<std::uint8_t>(EnemyKind::Suicide) + 1u;
bool HasUpgrade(std::uint8_t m,std::uint8_t o) noexcept{return o&&(m&(1u<<(o-1)));}
bool HasRelic(RelicMask m,RelicKind r) noexcept{return m&(RelicMask{1}<<static_cast<unsigned>(r));}
Float2 Add(Float2 a,Float2 b) noexcept{return {a.x+b.x,a.y+b.y};} Float2 Subtract(Float2 a,Float2 b) noexcept{return {a.x-b.x,a.y-b.y};} Float2 Multiply(Float2 v,float s) noexcept{return {v.x*s,v.y*s};}
float LengthSquared(Float2 v) noexcept{return v.x*v.x+v.y*v.y;} Float2 Normalize(Float2 v) noexcept{auto l=std::sqrt(LengthSquared(v));return l>.0001f?Multiply(v,1/l):Float2{0,1};} Float2 Rotate(Float2 v,float r) noexcept{auto c=std::cos(r),s=std::sin(r);return {v.x*c-v.y*s,v.x*s+v.y*c};}
// Nonzero FNV-1a over little-endian parts; renderer state slots key on these ids.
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
} // namespace

void EnemyAnimationState::AdvancePlayerRun(const TickReadView &model, bool next_tick)
{
    const auto &player = model.player;
    const auto travel = Subtract(player.position, player_position_);
    player_position_ = player.position;
    player_step_.reset();
    if (!next_tick) return;
    const float distance = std::sqrt(LengthSquared(travel));
    const float before = player_run_phase_;
    // A dash outruns the legs, so the cycle stops speeding up at 25 ticks.
    const float after = before + std::min(distance / kRunCycleMetres, 1.0f / 25.0f);
    player_run_phase_ = after - std::floor(after);
    if (!player.locomotion_moving || distance < .001f) return;
    // Toe landings and lift-offs of the run clip: its phase, then metres ahead of the hips and to the right.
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
            if (enemy.kind == EnemyKind::Suicide)
            {
                pose.cancel_started = model.tick;
                pose.cancel_progress = pose.attack_resolve > pose.attack_started
                    ? std::clamp(static_cast<float>(model.tick - pose.attack_started) /
                                 static_cast<float>(pose.attack_resolve - pose.attack_started), 0.0f, 1.0f)
                    : 0.0f;
            }
            else if (enemy.kind == EnemyKind::Melee && model.tick >= pose.attack_resolve)
            {
                pose.release = model.tick;
                pose.recoil = model.tick + 1;
                pose.attack_recoil = true;
            }
        }
        if (enemy.attacking)
        {
            pose.cancel_started.reset();
            pose.attack_started = enemy.attack_started;
            pose.attack_resolve = enemy.attack_resolve;
            pose.release_direction = {enemy.locked_aim.x, 0.0f, enemy.locked_aim.y};
        }
        if (pose.cancel_started && model.tick - *pose.cancel_started >= 36)
            pose.cancel_started.reset();
        pose.attacking = enemy.attacking;
        if (enemy.health < pose.health && !enemy.attacking)
        {
            pose.recoil = model.tick;
            pose.attack_recoil = false;
        }
        // An attack supersedes a hit reaction; it must not resume afterwards.
        if (enemy.attacking || (pose.recoil && model.tick >= *pose.recoil && model.tick - *pose.recoil >= 18))
        {
            pose.recoil.reset();
            pose.attack_recoil = false;
        }
        pose.health = enemy.health;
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
} // namespace

EnemyAnimationState::Sample EnemyAnimationState::AnimationSample(std::uint64_t id) const
{
    const auto *pose = FindLivingPose(living_, id);
    if (!pose) return {};
    Sample sample{pose->recoil, pose->attack_recoil, pose->release,
                  (pose->release || pose->cancel_started)
                      ? std::optional<Float3>{pose->release_direction} : std::nullopt,
                  std::nullopt};
    if (pose->cancel_started && tick_ >= *pose->cancel_started)
        sample.cancel_progress = pose->cancel_progress * std::clamp(
            1.0f - static_cast<float>(tick_ - *pose->cancel_started) / 36.0f, 0.0f, 1.0f);
    return sample;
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
    // A roll or dash drags the whole body through the water instead of stepping.
    constexpr float kSplashSpacing = .45f;
    if (model.tick >= player.retreat_until) last_splash_ = player.position;
    else if (LengthSquared(Subtract(player.position, last_splash_)) >= kSplashSpacing * kSplashSpacing)
    {
        last_splash_ = player.position;
        if (ground.Wet(player.position)) leave(player.position, 1.4f);
    }
    for (const auto &enemy : model.enemies)
    {
        // A crowd leaves room for the player and lets running rings finish.
        if (ripples_.size() + 4 >= kWaterRippleCapacity) break;
        const auto beat = model.tick + enemy.id.value * 17;
        if (enemy.dead || beat % 20 != 0 || LengthSquared(enemy.velocity) <= .0001f) continue;
        // A wide body touches water at its rim, so the rings start where the rim is wet.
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
    const auto cancel_progress = animation.cancel_progress;
    const auto facing = enemy.attacking && LengthSquared(enemy.locked_aim) > 0.0001f
                            ? enemy.locked_aim
                            : ((cancel_progress || (release_tick && *release_tick == tick) ||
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
    else if (cancel_progress)
    {
        enemy_pose.clip = CharacterAnimationClip::Draw;
        enemy_pose.normalized_time = *cancel_progress;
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
} // namespace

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
        return MeadowHasWater(local) || (MeadowGrassGround(world, local, surface.scale.x).path > .5f &&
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
    // A rigid slime rests on the mean ground under its body.
    const auto body_height = [&](Float2 position, float radius) {
        float height = ground.Height(position);
        for (const auto side : {Float2{.7f, 0}, Float2{-.7f, 0}, Float2{0, .7f}, Float2{0, -.7f}})
            height += ground.Height({position.x + radius * side.x, position.y + radius * side.y});
        return height * .2f;
    };
    struct ProjectileGroundHeights { float current{}, previous{}; };
    const auto grounded = [&](Float3 position) {
        position.y += ground.Height({position.x, position.z});
        return position;
    };
    // Project simulation-relative heights exactly once, including independent trail endpoints.
    const auto add_instance = [&](RenderInstance instance, const float *prepared_height = nullptr) {
        if (prepared_height) instance.position.y += *prepared_height;
        else instance.position = grounded(instance.position);
        PopulateRenderInstanceIdentity(instance);
        snapshot.AddInstance(instance);
    };
    const auto add_visual = [&](PersistentVfxVisual visual,
                                const ProjectileGroundHeights *projectile_ground = nullptr) {
        // Projectile-owned visuals, trail segments behind the body included,
        // share the projectile's flight heights instead of sampling terrain.
        visual.position.y += projectile_ground
            ? projectile_ground->current : ground.Height({visual.position.x, visual.position.z});
        if (projectile_ground && visual.projectile_hitbox_radius > 0.0f) {
                visual.projectile_current_position.y += projectile_ground->current;
                visual.projectile_previous_position.y += projectile_ground->previous;
        }
        switch (visual.kind) {
        case PersistentVfxKind::RicochetLink:
        case PersistentVfxKind::RicochetReturnLink:
        case PersistentVfxKind::BurnTransferLink:
        case PersistentVfxKind::RelicChainLink:
        case PersistentVfxKind::PickupXpMagnetTrail:
            visual.link_target_position = grounded(visual.link_target_position);
            break;
        default: break;
        }
        if (visual.kind == PersistentVfxKind::BasicArrowReturn ||
            visual.kind == PersistentVfxKind::RicochetReturnLink)
            visual.return_start_position = grounded(visual.return_start_position);
        snapshot.AddPersistentVfx(visual);
    };
    // Runtime's camera configuration owns the grounded target height.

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
        vignette.active_tick = model.tick;
        vignette.expires = model.tick + 1;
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
        // Live charge presence ends this draw; there is no scheduled release tick.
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
        // The tumble of the clip, from the crouch to standing up again, fills the forced move.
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
        // The authenticated non-looping clip clamps at its authored final pose;
        // there is no guessed duration or render-clock state transition here.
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
        const ProjectileGroundHeights enemy_ground_pair{enemy_ground, enemy_ground};
        add_instance(projected.instance, &body_ground);
        constexpr std::array status_kinds{PersistentVfxKind::EnemyBleedStatus, PersistentVfxKind::EnemyBurnStatus,
            PersistentVfxKind::EnemySlowStatus, PersistentVfxKind::EnemyMarkStatus};
        static const std::array status_assets{MakeAssetId("persistent.status.bleed"), MakeAssetId("persistent.status.burn"),
            MakeAssetId("persistent.status.slow"), MakeAssetId("persistent.status.mark")};
        for(std::size_t i=0;i<enemy.status_episodes.size();++i) {
            const auto &episode=enemy.status_episodes[i];
            if(episode.generation==0||episode.started>model.tick||episode.expires<=model.tick||episode.expires<=episode.started||enemy.footprint_radius<=0) continue;
            // Session, entity and activation distinguish repeated status episodes.
            PersistentVfxVisual status;
            status.position={enemy.position.x,0,enemy.position.y};status.yaw=std::atan2(facing.x,facing.y);
            status.radius=enemy.footprint_radius;status.kind=status_kinds[i];status.stable_id=StableVisualId({model.session_id,enemy.id.value,static_cast<std::uint64_t>(i),episode.generation});
            status.status_episode_generation=episode.generation;
            status.active_tick=episode.started;status.expires=episode.expires;status.effect_asset=status_assets[i];
            status.entity_health_fraction=enemy.max_health>0?std::clamp(static_cast<float>(enemy.health)/enemy.max_health,0.0f,1.0f):0.0f;
            status.entity_state_flags=1u<<i;
            status.entity_render_id=kEnemyRenderId | enemy.id.value;
            add_visual(status, &enemy_ground_pair);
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
                aura.entity_state_flags = 2;
                aura.entity_render_id = kEnemyRenderId | enemy.id.value;
                add_visual(aura);
                if (model.tick < enemy.invulnerable_until)
                {
                    auto transition = aura;
                    transition.kind = PersistentVfxKind::BossPhaseTransition;
                    transition.expires = enemy.invulnerable_until;
                    transition.stable_id = identity(0xA3u, enemy.phase2_started);
                    transition.effect_asset = HS_STATIC_ASSET_ID("persistent.boss.phase_transition_invulnerable");
                    transition.entity_state_flags = 3;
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
            add_instance(
                {{center.x, 0.025f, center.y},
                 std::atan2(enemy.locked_aim.x, enemy.locked_aim.y),
                 {enemy.warning_half_width * 2.0f, 0.03f, range}, 0xA03030FFu,
                 RenderMesh::Area, 0, 0, 0, 0, enemy.warning_sequence});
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
            add_instance(
                {{enemy.position.x, 0.025f, enemy.position.y}, 0.0f,
                 {radius, 0.03f, radius}, 0x803030FFu, RenderMesh::Area, 0, 0, 0, 0, enemy.warning_sequence});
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
                    static_cast<std::uint64_t>(enemy.attack_started), countdown.effect_asset.value});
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
        // Same mesh, transform and pose path even without a prior live snapshot.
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
        // This is the real landing circle and schedule. Runtime derives the
        // authored final approach window from the selected cooked recipe.
        visual.position = {delivery.position.x, 0.016f, delivery.position.y};
        visual.radius = delivery.landing_radius;
        visual.active_tick = delivery.scheduled_tick;
        visual.expires = delivery.resolve_tick;
        visual.cast_id = delivery.cast_id;
        visual.skill = static_cast<std::uint8_t>(delivery.skill);
        visual.source_upgrade = delivery.source_upgrade;
        visual.projectile_owner_id = delivery.owner_id;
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
        auto scale = projectile.player_owned ? Float3{0.24f, 0.24f, 0.825f}
                                             : Float3{0.24f, 0.24f, 0.8f};
        auto color = projectile.player_owned ? 0xFF40E8FFu : 0xFF4040FFu;
        if (projectile.player_owned)
        {
            switch (projectile.skill)
            {
            case SkillKind::PiercingShot: scale = {0.28f, 0.28f, 1.25f}; color = 0xFFFFE8A0u; break;
            case SkillKind::MultiShot: scale = {0.18f, 0.18f, 0.7f}; color = 0xFFFFD878u; break;
            case SkillKind::ChargedShot:
                scale = {std::lerp(0.228f, 0.42f, projectile.charge_ratio),
                         std::lerp(0.228f, 0.42f, projectile.charge_ratio),
                         std::lerp(0.81f, 1.26f, projectile.charge_ratio)};
                color = 0xFFFFF0C0u;
                break;
            case SkillKind::ExplosiveArrow: scale = {0.34f, 0.34f, 1.0f}; color = 0xFF188CFFu; break;
            case SkillKind::RicochetArrow: scale = {0.25f, 0.25f, 0.85f}; color = 0xFFFFA840u; break;
            default: break;
            }
        }
        const float hit_low = projectile.player_owned ? 0.45f : 0.2f;
        const float hit_high = projectile.player_owned ? 1.35f : 1.3f;
        const auto launch_ground = terrain_height(projectile.launch_position);
        const auto flight_ground = [&](Float2 position) {
            const auto local = terrain_height(position);
            return std::clamp(launch_ground, local + hit_low - render_height,
                              local + hit_high - render_height);
        };
        const ProjectileGroundHeights projectile_ground{
            flight_ground(projectile.position), flight_ground(projectile.previous_position)};
        const auto render_position = projectile.position;
        add_instance(
            {{render_position.x,
              render_height,
              render_position.y},
             std::atan2(projectile.velocity.x, projectile.velocity.y),
             scale, color,
             projectile.player_owned ? RenderMesh::PlayerProjectile
                                      : RenderMesh::EnemyProjectile,
              kProjectileRenderId | projectile.id.value}, &projectile_ground.current);
        // The head is a persistent snapshot visual whose presence is exactly
        // the actor's presence. Its owner POD is copied from gameplay so the
        // runtime does not infer a future expiry or integrate cosmetic trail
        // positions.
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
        head.projectile_current_position = head.position;
        head.projectile_previous_position = {projectile.previous_position.x, render_height,
                                             projectile.previous_position.y};
        head.projectile_velocity = {projectile.velocity.x, 0.0f, projectile.velocity.y};
        head.projectile_hitbox_radius = projectile.radius;
        head.projectile_spawned_tick = projectile.spawned_tick;
        head.projectile_owner_id = owner_id;
        head.projectile_state_flags = (projectile.returning ? 1u : 0u) |
                                      (projectile.homing ? 2u : 0u);
        add_visual(head, &projectile_ground);
        const auto projectile_effect_id = [&](std::uint64_t effect_tag,
                                              std::uint64_t episode) {
            return StableVisualId({model.session_id, owner_id, effect_tag, episode});
        };
        if (projectile.skill == SkillKind::MultiShot &&
            projectile.origin == EffectOrigin::Derived &&
            projectile.source_upgrade == 7 && projectile.homing &&
            projectile.spawned_tick <= model.tick &&
            model.tick - projectile.spawned_tick < 18)
        {
            // The derived child exists only after a real target was acquired
            // and FireProjectile succeeded. Its birth is the retarget clock.
            PersistentVfxVisual retarget = head;
            retarget.kind = PersistentVfxKind::MultishotRetarget;
            retarget.stable_id = projectile_effect_id(1, projectile.spawned_tick);
            retarget.active_tick = projectile.spawned_tick;
            retarget.expires = projectile.spawned_tick + 18;
            retarget.skill = static_cast<std::uint8_t>(SkillKind::MultiShot);
            retarget.source_upgrade = 7;
            retarget.effect_asset = HS_STATIC_ASSET_ID("particle.upgrade.retarget");
            add_visual(retarget, &projectile_ground);
        }
        if (projectile.skill == SkillKind::BasicAttack && projectile.returning &&
            projectile.source_upgrade == 6 &&
            projectile.return_started_tick <= model.tick &&
            model.tick - projectile.return_started_tick < 30)
        {
            PersistentVfxVisual returning = head;
            returning.kind = PersistentVfxKind::BasicArrowReturn;
            returning.stable_id = projectile_effect_id(3, projectile.return_started_tick);
            returning.active_tick = projectile.return_started_tick;
            returning.expires = projectile.return_started_tick + 30;
            returning.skill = static_cast<std::uint8_t>(SkillKind::BasicAttack);
            returning.source_upgrade = 6;
            returning.effect_asset = HS_STATIC_ASSET_ID("particle.upgrade.arrow.return");
            returning.return_start_position =
                {projectile.return_start_position.x, render_height,
                 projectile.return_start_position.y};
            add_visual(returning, &projectile_ground);
        }
        if (projectile.skill == SkillKind::RicochetArrow)
        {
            for (std::size_t episode = 0; episode < projectile.bleed_extend_ticks.size(); ++episode)
            {
                const auto started = projectile.bleed_extend_ticks[episode];
                if (started > model.tick || model.tick - started >= 21) continue;
                PersistentVfxVisual extend{};
                extend.kind = PersistentVfxKind::RicochetBleedExtend;
                extend.stable_id = projectile_effect_id(2, episode + 1);
                extend.position = head.position;
                extend.yaw = head.yaw;
                extend.radius = projectile.radius;
                extend.active_tick = started;
                extend.expires = started + 21;
                extend.skill = static_cast<std::uint8_t>(SkillKind::RicochetArrow);
                extend.source_upgrade = 2;
                extend.cast_id = projectile.cast_id;
                extend.effect_asset = HS_STATIC_ASSET_ID("particle.upgrade.ricochet.bleed_extend");
                extend.projectile_current_position = head.projectile_current_position;
                extend.projectile_previous_position = head.projectile_previous_position;
                extend.projectile_velocity = head.projectile_velocity;
                extend.projectile_hitbox_radius = projectile.radius;
                extend.projectile_spawned_tick = projectile.spawned_tick;
                extend.projectile_owner_id = owner_id;
                extend.projectile_state_flags = head.projectile_state_flags;
                extend.entity_render_id = kProjectileRenderId | owner_id;
                add_visual(extend, &projectile_ground);
            }
        }
        if (projectile.player_owned)
        {
            const auto speed = std::sqrt(LengthSquared(projectile.velocity));
            const auto short_trail = projectile.skill == SkillKind::BasicAttack ||
                                     projectile.skill == SkillKind::MultiShot;
            const auto trail_length = std::clamp(speed * (short_trail ? 0.025f : 0.05f),
                                                 0.2f, short_trail ? 0.45f : 1.0f);
            const auto trail_direction = Normalize(projectile.velocity);
            const auto body_half_length = scale.z * 0.5f;
            const auto trail_position = Subtract(
                projectile.position,
                Multiply(trail_direction, body_half_length + trail_length * 0.5f));
            const auto body_center_height =
                1.05f +
                scale.y * 0.5f;
            const auto trail_radius = projectile.skill == SkillKind::ChargedShot
                                          ? 0.035f
                                          : short_trail
                                                ? 0.05f
                                                : std::min(0.06f,
                                                           projectile.radius * 0.35f);
            PersistentVfxVisual trail{
                {trail_position.x, body_center_height, trail_position.y},
                std::atan2(projectile.velocity.x, projectile.velocity.y), trail_radius,
                trail_length,
                projectile.skill == SkillKind::RicochetArrow
                    ? PersistentVfxKind::RicochetProjectileTrail
                    : PersistentVfxKind::ProjectileTrail,
                kProjectileRenderId | owner_id};
            trail.active_tick = projectile.spawned_tick;
            trail.projectile_current_position = {projectile.position.x, render_height,
                                                 projectile.position.y};
            trail.projectile_previous_position = {projectile.previous_position.x,
                                                  render_height,
                                                  projectile.previous_position.y};
            trail.projectile_velocity = {projectile.velocity.x, 0.0f, projectile.velocity.y};
            trail.projectile_hitbox_radius = projectile.radius;
            trail.projectile_spawned_tick = projectile.spawned_tick;
            trail.projectile_owner_id = owner_id;
            trail.projectile_state_flags = (projectile.returning ? 1u : 0u) |
                                            (projectile.homing ? 2u : 0u);
            add_visual(trail, &projectile_ground);
            if (projectile.skill == SkillKind::RicochetArrow && projectile.returning &&
                (projectile.upgrade_mask & std::uint8_t{1}) != 0)
            {
                PersistentVfxVisual returning_link{
                    {projectile.position.x, render_height, projectile.position.y},
                    std::atan2(model.player.position.x - projectile.position.x,
                               model.player.position.y - projectile.position.y),
                    std::max(0.01f, projectile.radius), 0.0f,
                    PersistentVfxKind::RicochetReturnLink,
                    (kProjectileRenderId | owner_id) ^ (1ull << 58)};
                returning_link.active_tick = projectile.return_started_tick;
                returning_link.expires = model.tick + 1;
                returning_link.cast_id = projectile.cast_id;
                returning_link.skill = static_cast<std::uint8_t>(SkillKind::RicochetArrow);
                returning_link.source_upgrade = 0;
                returning_link.projectile_owner_id = owner_id;
                returning_link.projectile_current_position =
                    {projectile.position.x, render_height, projectile.position.y};
                returning_link.projectile_previous_position =
                    {projectile.previous_position.x, render_height, projectile.previous_position.y};
                returning_link.projectile_hitbox_radius = projectile.radius;
                returning_link.link_target_position =
                    {model.player.position.x, render_height, model.player.position.y};
                returning_link.return_start_position =
                    {projectile.return_start_position.x, render_height,
                     projectile.return_start_position.y};
                returning_link.link_width = std::max(0.01f, projectile.radius);
                add_visual(returning_link, &projectile_ground);
            }
            if (projectile.skill == SkillKind::ChargedShot)
            {
                PersistentVfxVisual outer{
                    {trail_position.x, body_center_height, trail_position.y},
                    std::atan2(projectile.velocity.x, projectile.velocity.y), 0.075f,
                    trail_length, PersistentVfxKind::ProjectileTrailOuter,
                    (kProjectileRenderId | owner_id) ^ (1ull << 59)};
                outer.active_tick = projectile.spawned_tick;
                outer.projectile_current_position = trail.projectile_current_position;
                outer.projectile_previous_position = trail.projectile_previous_position;
                outer.projectile_velocity = trail.projectile_velocity;
                outer.projectile_hitbox_radius = projectile.radius;
                outer.projectile_spawned_tick = projectile.spawned_tick;
                outer.projectile_owner_id = owner_id;
                outer.projectile_state_flags = trail.projectile_state_flags;
                add_visual(outer, &projectile_ground);
            }
        }
    }
    for (const auto &area : model.areas)
    {
        if (area.dead) continue;
        // AreaActor lifetime is authoritative for every persistent visual.  The
        // read model can briefly retain an actor on its expiry tick, so do not
        // let a stale AreaView render past its explicit end tick.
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
        // Trap and Arrow Rain keep one persistent visual across activation.
        // Other AreaActor visuals begin at active_tick.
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
        const auto particle_visual = area.kind == AreaViewKind::Slow ||
            area.kind == AreaViewKind::Trap ||
            area.kind == AreaViewKind::Damage;
        if (particle_visual) continue;
        if (area.ring_outer_radius > 0.0f)
        {
            const auto duration = std::max<Tick>(area.expires - area.active_tick, 1);
            const auto progress = std::clamp(
                static_cast<float>(model.tick - area.active_tick) /
                    static_cast<float>(duration),
                0.0f, 1.0f);
            const auto radius = std::lerp(area.ring_inner_radius,
                                          area.ring_outer_radius, progress);
            if (area.kind == AreaViewKind::EnemyDamage)
            {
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
            constexpr std::uint32_t kSegments = 64;
            for (std::uint32_t index = 0; index < kSegments; ++index)
            {
                const auto degrees = 360.0f * static_cast<float>(index) / kSegments;
                if (area.safe_gap_count > 0)
                {
                    const auto spacing = 360.0f /
                                         static_cast<float>(area.safe_gap_count);
                    const auto offset = static_cast<float>(area.cast_id % 360);
                    const auto nearest_gap =
                        std::fmod(degrees - offset + spacing * 0.5f + 360.0f,
                                  spacing) - spacing * 0.5f;
                    if (std::abs(nearest_gap) <= area.safe_gap_degrees * 0.5f)
                        continue;
                }
                const auto direction = Rotate({1.0f, 0.0f}, degrees * kPi / 180.0f);
                const auto position = Add(area.position, Multiply(direction, radius));
                add_instance(
                    {{position.x, 0.03f, position.y}, -degrees * kPi / 180.0f,
                     {0.24f, 0.04f, std::max(0.35f, radius * 0.05f)},
                     0xB04040FFu, RenderMesh::Area, 0, 0, 0, 0,
                     kAreaRenderId | area.id.value});
            }
        }
        else
        {
            const auto trail = area.half_length > 0.0f;
            add_instance(
                {{area.position.x, 0.01f, area.position.y},
                 trail ? std::atan2(area.direction.x, area.direction.y) : 0.0f,
                 trail ? Float3{area.radius * 2.0f, 0.04f,
                                area.half_length * 2.0f}
                       : Float3{area.radius, 0.04f, area.radius},
                 area.kind == AreaViewKind::EnemyDamage ? 0x604040FFu :
                 area.kind == AreaViewKind::Slow ? 0x6040A0FFu : 0x6080D040u,
                 RenderMesh::Area, kAreaRenderId | area.id.value});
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
    // Runtime admits only current-session, targeted, already-reached line signals.
    for (const auto &link : retained_visual_links)
    {
        PersistentVfxVisual visual{};
        Tick duration{};
        switch (link.kind)
        {
        case DomainSignalKind::RicochetLinked:
            visual.kind = PersistentVfxKind::RicochetLink; visual.link_width = .09f; duration = 8; break;
        case DomainSignalKind::BurnTransferred:
            visual.kind = PersistentVfxKind::BurnTransferLink; visual.link_width = .12f; duration = 11; break;
        case DomainSignalKind::RelicChainLinked:
            visual.kind = PersistentVfxKind::RelicChainLink; visual.link_width = .10f; duration = 9; break;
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
        const auto warning_color = 0xA03030FFu;
        if (action.kind == BossActionViewKind::Dash)
        {
            auto direction = action.direction;
            if (LengthSquared(direction) <= 0.0001f)
                direction = Normalize(Subtract(model.player.position, boss->position));
            constexpr std::uint32_t kMarkers = 20;
            for (std::uint32_t index = 1; index <= kMarkers; ++index)
            {
                const auto position = Add(
                    boss->position,
                    Multiply(direction, action.distance * static_cast<float>(index) /
                                            static_cast<float>(kMarkers)));
                add_instance(
                    {{position.x, 0.025f, position.y}, 0.0f,
                     {0.28f, 0.03f, 0.28f}, warning_color, RenderMesh::Area, 0, 0, 0, 0, action.warning_sequence});
            }
        }
        else if (action.kind == BossActionViewKind::Volley)
        {
            const auto direction = LengthSquared(action.direction) > 0.0001f
                                       ? action.direction
                                       : Normalize(Subtract(model.player.position,
                                                            boss->position));
            const std::array angles{-action.arc_degrees * 0.5f + action.angle_offset,
                                    action.arc_degrees * 0.5f + action.angle_offset};
            for (const auto angle : angles)
            {
                const auto edge = Rotate(direction, -angle * kPi / 180.0f);
                const auto range = std::max(action.volley_range, 0.0f);
                for (std::uint32_t index = 1; index <= 12; ++index)
                {
                    const auto position = Add(boss->position,
                        Multiply(edge, range * static_cast<float>(index) / 12.0f));
                    add_instance(
                        {{position.x, 0.025f, position.y}, 0.0f,
                         {0.22f, 0.03f, 0.22f}, warning_color, RenderMesh::Area, 0, 0, 0, 0, action.warning_sequence});
                }
            }
        }
        else
        {
            const auto center = action.position;
            const auto radius = action.radius;
            constexpr std::uint32_t kSegments = 48;
            for (std::uint32_t index = 0; index < kSegments; ++index)
            {
                const auto degrees = 360.0f * static_cast<float>(index) / kSegments;
                if (action.kind == BossActionViewKind::Shockwave)
                {
                    const auto offset = static_cast<float>(action.cast_id % 360);
                    if (action.safe_gap_count != 0)
                    {
                        const auto spacing = 360.0f /
                                             static_cast<float>(action.safe_gap_count);
                        const auto nearest_gap =
                            std::fmod(degrees - offset + spacing * 0.5f + 360.0f,
                                      spacing) - spacing * 0.5f;
                        if (std::abs(nearest_gap) <= action.safe_gap_degrees * 0.5f)
                            continue;
                    }
                }
                const auto direction = Rotate({1.0f, 0.0f}, degrees * kPi / 180.0f);
                const auto position = Add(center, Multiply(direction, radius));
                add_instance(
                    {{position.x, 0.025f, position.y}, 0.0f,
                     {0.24f, 0.03f, 0.24f}, warning_color, RenderMesh::Area, 0, 0, 0, 0,
                     action.warning_sequence});
            }
        }
    }
    for (const auto &pickup : model.pickups)
    {
        if (pickup.dead) continue;
        const RenderInstance instance{
            {pickup.position.x, 0.32f, pickup.position.y},
             pickup.kind == PickupKind::Experience ? 0.785398f : 0.0f,
             pickup.kind == PickupKind::Experience ? Float3{0.34f, 0.34f, 0.34f} :
             pickup.kind == PickupKind::Heal ? Float3{0.26f, 0.55f, 0.26f} :
             pickup.kind == PickupKind::Magnet ? Float3{0.48f, 0.48f, 0.48f} :
                                                 Float3{0.40f, 0.40f, 0.40f},
             pickup.kind == PickupKind::Experience ? 0xFFFFD040u :
             pickup.kind == PickupKind::Heal ? 0xFF40E060u :
             pickup.kind == PickupKind::Magnet ? 0xFFFF3030u : 0xFFE080FFu,
             RenderMesh::Pickup, kPickupRenderId | pickup.id.value};
        const float pickup_ground = terrain_height(pickup.position);
        const ProjectileGroundHeights pickup_ground_pair{pickup_ground, pickup_ground};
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
        idle.radius = std::max(instance.scale.x, instance.scale.z);
        idle.active_tick = pickup.spawned_tick;
        idle.expires = 0;
        idle.effect_asset = idle_assets[kind_index];
        idle.entity_render_id = instance.stable_id;
        add_visual(idle, &pickup_ground_pair);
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
            // Cosmetic XP render footprint, separate from collection/attraction radii.
            trail.link_width = instance.scale.x * 0.04f;
            trail.radius = pickup.motion_initial_distance;
            trail.length = std::hypot(model.player.position.x - pickup.position.x,
                                      model.player.position.y - pickup.position.y);
            trail.active_tick = pickup.motion_started;
            trail.expires = model.tick + 1; // Only actually moving owners survive.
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
            timer.active_tick = model.tick;
            timer.source_horizon_tick = model.tick + wave.start - model.session.growth_ticks;
            timer.effect_asset = HS_STATIC_ASSET_ID("particle.session.wave_warning");
            add_visual(timer);
        }
    snapshot.AddLight(EnvironmentSun());
    return Result::Success();
}

void ProjectTickUi(const TickReadView &model,
                   const PresentationCatalog &presentation,
                   const PresentationUiState &ui,
                   const SettingsData &settings,
                   RenderSnapshotStorage &snapshot,
                   std::uint8_t pending_rebind_slot,
                   const GraphicsSettingsUiModel *graphics_ui)
{
    const auto &probe = model.session;
    const auto add_ui = [&](UiModel::Kind kind, Float2 anchor, Float2 size,
                            std::uint32_t color, std::string_view text,
                            float value = 1.0f, std::uint16_t font = 28) {
        UiModel model;
        model.kind = kind;
        model.anchor_pixels = anchor;
        model.size_pixels = size;
        model.color_argb = color;
        model.value = value;
        model.font_pixels = font;
        auto byte_count = std::min(text.size(), model.utf8_text.size() - 1);
        while (byte_count < text.size() && byte_count > 0 &&
               (static_cast<unsigned char>(text[byte_count]) & 0xC0u) == 0x80u)
            --byte_count;
        std::memcpy(model.utf8_text.data(), text.data(), byte_count);
        snapshot.AddUi(model);
    };
    constexpr std::array<std::string_view, kCombatSkillCount> skill_names{
        "기본 공격", "관통 사격", "다중 사격", "충전 사격", "폭발 화살",
        "도탄 화살", "화살비", "덫", "후퇴 사격"};
    constexpr std::array<std::string_view, kCombatSkillCount> skill_descriptions{
        "기본 공격을 유지하면 이동을 멈추고 조준 방향으로 화살을 반복 발사합니다. 화살은 처음 맞은 적에게 피해를 줍니다.",
        "조준 방향으로 즉시 관통 화살을 발사합니다. 많은 일반 적을 뚫지만 관통할수록 피해가 감소해 무리 정리에 적합합니다.",
        "조준 방향의 넓은 부채꼴에 화살 9발을 동시에 발사합니다. 가까이 모인 적이나 넓게 퍼진 무리를 상대하기 좋습니다.",
        "이동하며 최대 1초 충전하고 떼면 고화력 화살을 발사합니다. 오래 충전할수록 피해·사거리·크기가 증가하며 최대 12명을 추가 관통합니다.",
        "조준 방향으로 폭발 화살을 발사합니다. 처음 맞은 적 또는 최대 사거리에서 폭발해 주변의 모든 적을 공격합니다.",
        "사거리 안의 적을 자동 추적하는 화살을 발사합니다. 적중 후 아직 맞지 않은 가까운 적에게 연속으로 도탄합니다.",
        "커서 위치에 일정 시간 화살비를 내립니다. 범위 안의 적을 반복 공격하므로 오래 머무는 적에게 효과적입니다.",
        "조준 방향으로 전방 구르기하며 출발 지점에 덫을 설치합니다. 덫은 적이 접근하면 폭발해 주변을 공격하고 둔화시킵니다.",
        "조준 반대 방향으로 빠르게 물러나며 조준 방향으로 화살을 발사합니다. 이동 중에도 피해를 받을 수 있습니다."};
    constexpr std::array<std::array<std::string_view, 8>, kCombatSkillCount>
        skill_upgrade_names{{
            {{"연속 추가 화살", "추가 관통", "적중 분열", "출혈 화살",
              "화상 화살", "둔화 쿨타임 회수", "귀환 화살", "액티브 연계 사격"}},
            {{"후속 화살", "사거리 끝 분열", "관통 출혈", "피해 궤적",
              "관통 연쇄 사격", "적 밀어 정렬", "화상 전달", "빠른 재사용"}},
            {{"2차 부채", "적중 분열", "추가 관통", "후방 사격",
              "출혈 부채", "화상 전달", "화살 추가", "빗나감 재추적"}},
            {{"과충전 폭발", "빠른 충전", "즉시 사격 강화", "추가 관통",
              "완전 충전 출혈", "관통 분열", "화상 폭발", "다중 처치 쿨타임 회수"}},
            {{"재폭발", "소형 폭탄", "파편 폭발", "화상 지대",
              "출혈 연쇄 폭발", "폭발 흡인", "액티브 연계 표식", "빠른 재사용"}},
            {{"귀환 도탄", "분기 도탄", "출혈 도탄 연장", "화상 전달",
              "처치 소형 화살", "처치 연쇄 갱신", "도탄 쿨타임 회수", "빠른 재사용"}},
            {{"2차 화살비", "첫 타격 흡인", "반복 적중 출혈", "화상 지대",
              "추적 화살", "둔화 지대", "처치 추적 화살", "추가 타격과 둔화"}},
            {{"연속 덫", "착지 둔화", "덫 재활성", "출혈 덫",
              "화상 덫", "흡인 덫", "액티브 연계 표식", "처치 덫"}},
            {{"세 갈래 사격", "출발점 덫", "둔화 궤적", "출혈 추적 화살",
              "착지 충격", "다음 스킬 쿨타임 회수", "다중 적중 회복", "추가 후퇴"}}
        }};
    constexpr std::array<std::array<std::string_view, 8>, kCombatSkillCount>
        skill_upgrade_descriptions{{
            {{"기본 공격 3회마다 잠시 후 70% 위력의 기본 공격을 한 번 더 발사합니다. 추가 공격도 공격 횟수와 다른 기본 공격 강화를 적용합니다.",
              "기본 화살이 첫 적에게 멈추지 않고 뒤의 적 한 명까지 추가로 관통합니다.",
              "기본 화살이 처음 적중하면 그 지점에서 좌우로 약한 화살 2발이 갈라져 나갑니다.",
              "세 번째 기본 화살마다 적중한 대상에게 출혈을 부여합니다.",
              "네 번째 기본 화살마다 적중한 대상에게 화상을 부여합니다. 출혈 화살과 함께 발동할 수 있습니다.",
              "기본 화살의 첫 대상이 잠시 둔화됩니다. 동시에 남은 쿨타임이 가장 긴 액티브 스킬이 조금 회복됩니다.",
              "아무 적도 맞히지 못한 기본 화살이 한 번 되돌아오며 돌아오는 경로의 적을 공격합니다.",
              "액티브 스킬 사용 후 3초 안에 기본 공격하면 다음 공격이 세 갈래 화살로 바뀝니다."}},
            {{"관통 사격을 발사한 직후 새 대상을 추적하는 강한 후속 화살을 한 발 더 발사합니다.",
              "관통 화살이 최대 사거리에 도달하면 주변 적을 추적하는 화살 2발이 갈라져 나갑니다.",
              "관통 사격에 맞은 모든 적에게 출혈을 2중첩 부여합니다.",
              "관통 화살이 지나간 경로에 잠시 피해와 둔화를 주는 궤적이 남습니다.",
              "일반 적 3명을 관통할 때마다 진행 지점에서 좌우로 추가 화살을 발사합니다.",
              "관통 사격에 맞은 일반 적을 화살 진행 방향으로 밀어 뒤의 적과 한 줄로 모읍니다.",
              "첫 대상에게 화상을 부여하고, 화살이 다음 대상을 관통할 때 남은 화상을 전달합니다.",
              "관통 사격의 기본 쿨타임이 감소해 더 자주 사용할 수 있습니다."}},
            {{"다중 사격 후 잠시 뒤 같은 방향으로 약한 두 번째 부채 사격을 발사합니다.",
              "각 화살이 처음 적중한 지점에서 좌우로 약한 화살이 갈라져 나갑니다.",
              "다중 사격의 각 화살이 첫 적을 뚫고 뒤의 적 한 명까지 추가로 관통합니다.",
              "다중 사격과 동시에 등 뒤 방향으로도 화살 3발을 발사합니다.",
              "한 번의 다중 사격이 각 대상에게 처음 적중할 때 출혈을 1중첩 부여합니다.",
              "원래 화살이 맞힌 적을 태우고, 근처의 화상 없는 적에게 추적 화살과 화상을 최대 3회 전달합니다.",
              "부채꼴 바깥쪽에 기본 위력의 화살 2발을 더해 한 번에 11발을 발사합니다.",
              "원본과 강화로 생성된 화살이 빗나가면 약한 화살로 근처의 적을 한 번 추적합니다."}},
            {{"최대 충전 시간이 1.4초로 늘어나지만 완전 충전 피해가 크게 강해지고 화살 끝에서 폭발합니다.",
              "충전 속도가 빨라져 같은 위력의 화살을 더 짧게 눌러 발사할 수 있습니다.",
              "충전하지 않고 바로 발사해도 더 강한 피해를 줍니다. 오래 충전할수록 피해는 계속 증가합니다.",
              "추가 관통 수가 4 늘어나 최대 16명의 적을 추가 관통합니다.",
              "충전 화살이 출혈을 3중첩 부여합니다. 완전 충전으로 출혈이 가득한 적을 맞히면 추가 피해를 줍니다.",
              "보스를 처음 맞히거나 일반 적 3명을 관통하면 적중 지점에서 여덟 방향으로 강한 화살이 갈라집니다.",
              "첫 적중 대상을 태우고 그 주변을 폭발시켜 모여 있는 적을 함께 공격합니다.",
              "완전 충전 한 발로 일반 적 3명 이상을 처치하면 충전 사격의 남은 쿨타임 일부를 돌려받습니다."}},
            {{"주 폭발이 끝난 뒤 같은 위치에서 더 약한 폭발이 한 번 추가로 일어납니다.",
              "주 폭발 주변에 소형 폭탄 3개가 생겨 흩어진 적을 추가로 공격합니다.",
              "주 폭발 지점에서 여덟 방향으로 파편 화살을 발사해 바깥의 적까지 공격합니다.",
              "주 폭발 위치에 잠시 불장판이 남아 안의 적을 반복 공격하고 화상을 부여합니다.",
              "주 폭발에 맞은 적마다 출혈을 부여하고 작은 혈폭을 일으킵니다. 한 번의 시전당 최대 8회 발생합니다.",
              "폭발 직전에 주변 일반 적을 중심으로 끌어당겨 폭발 범위 안에 모읍니다.",
              "직접 맞히면 즉시 추가 폭발을 일으키고 표식을 남깁니다. 살아남은 적을 다른 공격으로 맞히면 다시 폭발합니다.",
              "폭발 화살의 기본 쿨타임이 감소해 더 자주 사용할 수 있습니다."}},
            {{"마지막 도탄 뒤 화살이 플레이어에게 돌아오며, 오는 길에 이전 대상들을 한 번 더 공격합니다.",
              "첫 번째 도탄 지점에서 화살이 세 갈래 연쇄로 나뉘어 서로 다른 적을 추적합니다.",
              "맞은 적에게 출혈을 부여합니다. 출혈 적을 맞힐수록 이번 화살의 남은 도탄 횟수가 최대 3회 늘어납니다.",
              "맞은 적을 태우고, 다음 도탄 대상에게 현재 남은 화상을 그대로 복제합니다.",
              "도탄 화살로 적을 처치하면 소형 화살 3발이 생깁니다. 한 번의 시전당 최대 9발 생성됩니다.",
              "원본 도탄 화살로 적을 처치하면 새 화살이 생겨 주변의 적 3명에게 다시 도탄합니다.",
              "원본 화살이 도탄할 때마다 다른 액티브 중 남은 쿨타임이 가장 긴 스킬을 조금씩 회복합니다.",
              "도탄 화살의 기본 쿨타임이 감소해 더 자주 사용할 수 있습니다."}},
            {{"첫 화살비가 시작된 뒤 시전 방향 앞쪽에 더 작고 짧은 두 번째 화살비가 생깁니다.",
              "첫 피해가 발생할 때 범위 안의 일반 적을 중심으로 끌어당깁니다.",
              "같은 화살비가 한 적을 두 번 맞힐 때마다 출혈 3중첩을 부여합니다.",
              "맞은 적을 태우고 그 자리에 작은 불장판을 만듭니다. 한 번의 시전당 최대 4개 생성됩니다.",
              "화살비가 피해를 줄 때마다 범위 근처의 가장 가까운 적에게 추적 화살을 발사합니다.",
              "화살비 안에 머무는 적에게 강한 둔화를 피해 주기마다 새로 부여합니다.",
              "화살비 안에서 적이 죽으면 범위 밖의 가까운 적에게 추적 화살을 발사합니다. 최대 6회 발동합니다.",
              "화살비가 두 번 더 공격하고, 종료된 자리에 강한 둔화 지대를 남깁니다."}},
            {{"구르는 경로를 따라 덫 3개를 설치합니다. 각 덫은 기본 덫보다 약하지만 따로 발동합니다.",
              "구르기가 끝난 위치에 강한 둔화 지대를 만들어 추격해 오는 적을 크게 늦춥니다.",
              "한 번 폭발한 덫이 사라지지 않고 잠시 뒤 다시 활성화되어 한 번 더 발동할 수 있습니다.",
              "덫이 폭발할 때 맞은 모든 적에게 출혈을 3중첩 부여합니다.",
              "덫이 폭발할 때 화상을 부여하고 작은 불장판을 남깁니다.",
              "덫이 폭발하기 직전 주변 적을 끌어당기고, 폭발에 맞은 적을 강하게 둔화시킵니다.",
              "덫을 발동시킨 적에게 즉시 추가 피해를 주고 표식을 남깁니다. 살아남은 적을 다른 공격으로 맞히면 폭발합니다.",
              "덫으로 적을 처치하면 가까운 적 옆에 소형 덫을 만듭니다. 한 번의 시전당 최대 3개 생성됩니다."}},
            {{"후퇴 사격의 한 발이 세 갈래 화살로 바뀌어 더 넓은 범위를 공격합니다.",
              "후퇴를 시작한 위치에 소형 덫을 남겨 따라오는 적을 공격합니다.",
              "후퇴한 경로에 강한 둔화 지대를 남겨 쫓아오는 적의 이동을 크게 늦춥니다.",
              "맞은 적에게 출혈을 부여하고 주변 적에게 추적 화살을 발사합니다. 최대 3회 발동합니다.",
              "후퇴가 끝난 지점에서 충격파를 일으켜 주변 적을 공격하고 일반 적을 밀어냅니다.",
              "후퇴 사격 후 3초 안에 다른 액티브를 사용하면 그 스킬의 남은 쿨타임 일부를 돌려받습니다.",
              "보스를 맞히거나 일반 적 3명 이상을 맞히면 최대 체력의 일부를 회복합니다.",
              "첫 후퇴 직후 한 번 더 물러나며 조준 방향으로 약한 추가 화살을 발사합니다."}}
        }};
    static_assert([&] {
        for (const auto description : skill_descriptions)
            if (description.empty() || description.size() > 430) return false;
        for (const auto &skill : skill_upgrade_descriptions)
            for (const auto description : skill)
                if (description.empty() || description.size() > 400) return false;
        return true;
    }(), "Card descriptions must fit the UTF-8 UI text buffer.");
    constexpr std::array<std::string_view, kStatCount> stat_names{
        "최대 체력", "이동속도", "공격력", "공격속도", "쿨타임 감소", "자석 반경"};
    const auto key_name = [](std::uint16_t key) {
        if ((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z'))
            return std::string(1, static_cast<char>(key));
        if (key >= 0x70 && key <= 0x87)
            return std::format("F{}", key - 0x6F);
        return std::format("VK {}", key);
    };

    if (probe.phase == SessionPhase::MainMenu ||
        (probe.phase == SessionPhase::Paused && ui.page == UiPage::PauseSettings))
    {
        if (probe.phase == SessionPhase::MainMenu)
            add_ui(UiModel::Kind::Text, {760, 120}, {400, 80}, 0xFFFFFFFFu,
                   "PROJECT HS", 1.0f, 54);
        if (ui.page == UiPage::Collection)
        {
            const auto selected = std::min<std::size_t>(ui.selected_collection_skill,
                                                         kCombatSkillCount - 1);
            add_ui(UiModel::Kind::Panel, {160, 70}, {1'600, 930}, 0xD0202430u,
                   "스킬 도감");
            add_ui(UiModel::Kind::Text, {210, 95}, {360, 42}, 0xFFFFFFFFu,
                   "스킬 도감", 1.0f, 34);
            for (std::size_t skill = 0; skill < kCombatSkillCount; ++skill)
            {
                add_ui(UiModel::Kind::Button,
                       {210, 150.0f + static_cast<float>(skill) * 70.0f},
                       {360, 56}, selected == skill ? 0xFF507098u : 0xFF34495Eu,
                       skill_names[skill], 1.0f, 22);
            }

            add_ui(UiModel::Kind::Text, {620, 105}, {1'090, 46}, 0xFFFFFFFFu,
                   skill_names[selected], 1.0f, 32);
            add_ui(UiModel::Kind::Text, {620, 160}, {1'090, 125}, 0xFFE2E8F0u,
                   skill_descriptions[selected], 1.0f, 22);
            add_ui(UiModel::Kind::Text, {620, 285}, {1'090, 35}, 0xFFB8C2D0u,
                   "선택 가능한 강화 8종", 1.0f, 20);
            for (std::size_t upgrade = 0; upgrade < kUpgradeCount; ++upgrade)
            {
                const auto column = static_cast<float>(upgrade % 2);
                const auto row = static_cast<float>(upgrade / 2);
                add_ui(UiModel::Kind::Panel,
                       {620.0f + column * 545.0f, 330.0f + row * 145.0f},
                       {520, 125}, 0xFF2D4058u,
                       std::format("강화 {} · {}\n{}", upgrade + 1,
                                   skill_upgrade_names[selected][upgrade],
                                   skill_upgrade_descriptions[selected][upgrade]),
                       1.0f, 19);
            }
            add_ui(UiModel::Kind::Button, {210, 900}, {360, 56}, 0xFF3A5068u,
                   "돌아가기");
        }
        else if (ui.page == UiPage::MainMenuSettings ||
                 ui.page == UiPage::PauseSettings)
        {
            add_ui(UiModel::Kind::Panel, {190, 140}, {1540, 850}, 0xD0202430u, "");
            add_ui(UiModel::Kind::Text, {210, 142}, {300, 26}, 0xFFFFFFFFu, "설정", 1, 22);
            constexpr std::array<std::string_view, 8> groups{
                "품질", "화면", "업스케일링", "프레임 생성", "모델·텍스처", "조명", "효과", "소리·조작"};
            for (std::size_t group = 0; group < groups.size(); ++group)
                add_ui(UiModel::Kind::Button, {210.0f + group * 190.0f, 175}, {180, 48},
                       ui.settings_group == group ? 0xFF806030u : 0xFF34495Eu, groups[group], 1, 19);
            const auto draw_row = [&](std::size_t row, std::string_view label, std::string_view value,
                                      std::string_view reason = {}, bool decrease = true, bool increase = true) {
                const auto y = kGraphicsUiRowY + row * kGraphicsUiRowStride;
                add_ui(UiModel::Kind::Text, {230, y}, {650, 24}, 0xFFFFFFFFu, label, 1, 21);
                add_ui(increase ? UiModel::Kind::Button : UiModel::Kind::Text, {900, y}, {530, 48},
                    increase ? 0xFF2D4058u : 0xFF687080u, value, 1, 19);
                if (!reason.empty()) add_ui(UiModel::Kind::Text, {230, y + 27}, {650, 20}, 0xFFB8B8C8u, reason, 1, 14);
                add_ui(decrease ? UiModel::Kind::Button : UiModel::Kind::Text, {1450, y}, {64, 48},
                    decrease ? 0xFF34495Eu : 0xFF687080u, "−", 1, 23);
                add_ui(increase ? UiModel::Kind::Button : UiModel::Kind::Text, {1550, y}, {64, 48},
                    increase ? 0xFF34495Eu : 0xFF687080u, "+", 1, 23);
            };
            if (ui.settings_group < 7)
            {
                const GraphicsSettings defaults;
                const auto &requested = graphics_ui ? graphics_ui->requested : defaults;
                const auto rows = GraphicsSettingsVisibleRows(ui);
                for (std::size_t row = 0; row < rows.size(); ++row)
                {
                    const auto token = GraphicsSettingToken(requested, rows[row]->id);
                    const auto display_value = [&](std::string_view raw) {
                        if (graphics_ui)
                        {
                            const auto choice = std::ranges::find_if(graphics_ui->choices, [&](const auto &entry) {
                                return entry.setting == rows[row]->id && entry.token == raw;
                            });
                            if (choice != graphics_ui->choices.end() && choice->label != raw) return choice->label;
                        }
                        return GraphicsSettingDisplayValue(rows[row]->id, raw);
                    };
                    std::string value = display_value(token), reason;
                    if (graphics_ui)
                    {
                        const auto status = std::ranges::find(graphics_ui->resolved, rows[row]->id, &GraphicsUiStatus::setting);
                        if (status != graphics_ui->resolved.end())
                        {
                            if (!graphics_ui->pending && !status->effective.empty() && status->effective != token)
                                value += " (적용: " + display_value(status->effective) + ")";
                            reason = status->reason;
                        }
                        const auto choice = std::ranges::find_if(graphics_ui->choices, [&](const auto &c) {
                            return c.setting == rows[row]->id && c.token == token;
                        });
                        if (choice != graphics_ui->choices.end() && !choice->reason.empty() && choice->reason != reason)
                        {
                            if (!reason.empty()) reason += "; ";
                            if (choice->available) reason += "지원됨: ";
                            reason += choice->reason;
                        }
                    }
                    draw_row(row, GraphicsSettingDisplayLabel(*rows[row]), value, reason,
                        NextGraphicsSettingToken(requested, rows[row]->id, -1, graphics_ui).has_value(),
                        NextGraphicsSettingToken(requested, rows[row]->id, 1, graphics_ui).has_value());
                }
            }
            else
            {
                const std::array labels{"전체 음량", "배경음 음량", "효과음 음량", "UI 음량", "화면 효과 강도"};
                const std::array values{settings.master_volume, settings.bgm_volume, settings.sfx_volume, settings.ui_volume, settings.screen_overlay_intensity};
                for (std::size_t row = 0; row < values.size(); ++row)
                    draw_row(row, labels[row], std::format("{}%", std::lround(values[row] * 100)),
                             {}, values[row] > 0, values[row] < 1);
                constexpr std::array<std::string_view, 4> slots{"Q", "W", "E", "R"};
                for (std::size_t slot = 0; slot < slots.size(); ++slot)
                    add_ui(UiModel::Kind::Button, {950, kGraphicsUiRowY + (slot + 5) * kGraphicsUiRowStride}, {664, 48},
                        pending_rebind_slot == slot ? 0xFF8A5A30u : 0xFF34495Eu,
                        pending_rebind_slot == slot ? std::format("{}: 새 키 입력...", slots[slot])
                            : std::format("{}: {}", slots[slot], key_name(settings.skill_virtual_keys[slot])), 1, 21);
            }
            const auto page_count = GraphicsSettingsPageCount(ui.settings_group);
            if (graphics_ui)
                for (std::size_t line = 0; line < graphics_ui->telemetry_status.size(); ++line)
                    if (!graphics_ui->telemetry_status[line].empty())
                        add_ui(UiModel::Kind::Text, {230, 808.0f + line * 19.0f}, {1380, 18},
                               0xFFB8C2D0u, graphics_ui->telemetry_status[line], 1, 14);
            add_ui(UiModel::Kind::Text, {230, 868}, {1380, 24}, 0xFFE0E0E0u,
                graphics_ui ? graphics_ui->transaction_state : "렌더러 상태를 확인하는 중입니다", 1, 18);
            add_ui(UiModel::Kind::Button, {210, 900}, {300, 56}, 0xFF3A5068u, "돌아가기", 1, 23);
            add_ui(UiModel::Kind::Text, {1050, 913}, {180, 32}, 0xFFFFFFFFu,
                std::format("{} / {}", std::min<std::size_t>(ui.settings_page + 1, page_count), page_count), 1, 21);
            add_ui(UiModel::Kind::Button, {1250, 900}, {160, 56}, 0xFF34495Eu, "이전", 1, 21);
            add_ui(UiModel::Kind::Button, {1450, 900}, {160, 56}, 0xFF34495Eu, "다음", 1, 21);
        }
        else
        {
            constexpr std::array<std::string_view, ui_layout::kMainMenuButtonCount> labels{
                "시작", "컬렉션", "설정", "종료"};
            for (std::size_t index = 0; index < labels.size(); ++index)
            {
                const auto rect = ui_layout::MainMenuButton(index);
                add_ui(UiModel::Kind::Button, rect.Anchor(), rect.Size(),
                       0xFF34495Eu, labels[index], 1.0f, 34);
            }
        }
    }
    else if (!(probe.phase == SessionPhase::Paused &&
               (ui.page == UiPage::CharacterOverview ||
                ui.page == UiPage::CharacterSkills ||
                ui.page == UiPage::CharacterStats)))
    {
        const auto time = probe.final_boss_spawned ? probe.boss_fight_ticks
                                                   : probe.growth_ticks;
        add_ui(UiModel::Kind::Panel, {20, 20}, {444, 148}, 0x98101419u, "");
        add_ui(UiModel::Kind::Text, {32, 32}, {680, 50}, 0xFFFFFFFFu,
               std::format("LV {}  {:02}:{:02}  적 {}", probe.level,
                           (time / 60) / 60, (time / 60) % 60,
                           probe.normal_enemy_count));
        add_ui(UiModel::Kind::Bar, {32, 92}, {420, 30}, 0xFFC23A33u,
               std::format("HP {}/{}", probe.health, probe.max_health),
               static_cast<float>(std::max(probe.health, 0)) /
                   static_cast<float>(probe.max_health));
        add_ui(UiModel::Kind::Bar, {32, 132}, {420, 22}, 0xFFB98A2Eu,
               std::format("XP {}/{}", probe.experience, probe.experience_to_next),
               static_cast<float>(probe.experience) /
                   static_cast<float>(probe.experience_to_next));
        add_ui(UiModel::Kind::Button, {530, 948}, {180, 92}, 0xD01B222Bu,
               std::format("LMB\n{} Lv{}", skill_names[0], probe.skill_levels[0]),
               1.0f, 22);
        std::array<std::string, 4> keys;
        for (std::size_t slot = 0; slot < keys.size(); ++slot)
            keys[slot] = key_name(settings.skill_virtual_keys[slot]);
        for (std::size_t slot = 0; slot < keys.size(); ++slot)
        {
            const auto skill = model.player.loadout[slot];
            const auto text = skill == SkillKind::Count
                ? std::format("{}\n-", keys[slot])
                : std::format("{}\n{} Lv{}  {:.1f}s", keys[slot],
                              skill_names[static_cast<std::size_t>(skill)],
                              probe.skill_levels[static_cast<std::size_t>(skill)],
                              static_cast<float>(probe.cooldown_ticks[
                                  static_cast<std::size_t>(skill) - 1]) / 60.0f);
            add_ui(UiModel::Kind::Button,
                   {730.0f + static_cast<float>(slot) * 190.0f, 948},
                   {180, 92}, skill == SkillKind::Count ? 0xA8101419u : 0xD01B222Bu, text, 1.0f, 20);
        }
        std::string relic_hud = std::format("유물 {}", std::popcount(probe.relic_mask));
        std::size_t shown_relics{};
        for (std::size_t relic = 0; relic < kRelicCount && shown_relics < 3; ++relic)
        {
            if (!HasRelic(probe.relic_mask, static_cast<RelicKind>(relic))) continue;
            relic_hud += std::format("\n{}", presentation.relic_names[relic].data());
            ++shown_relics;
        }
        const auto hidden_relics = std::popcount(probe.relic_mask) - shown_relics;
        if (hidden_relics > 0) relic_hud += std::format("  외 {}개", hidden_relics);
        const auto relic_lines = 1 + static_cast<float>(shown_relics);
        add_ui(UiModel::Kind::Panel, {1'510, 24}, {380, 18 + 26 * relic_lines}, 0x98101419u, "");
        add_ui(UiModel::Kind::Text, {1'530, 32}, {340, 4 + 26 * relic_lines}, 0xFFF0D890u,
               relic_hud, 1.0f, 18);

        for (const auto &wave : model.waves)
        {
            const auto start = wave.start;
            if (probe.growth_ticks < start &&
                start - probe.growth_ticks <= Seconds(5.0f))
            {
                const auto seconds = (start - probe.growth_ticks + 59) / 60;
                add_ui(UiModel::Kind::Text, {610, 180}, {700, 64}, 0xFFFFA030u,
                       std::format("대규모 웨이브까지 {}초", seconds), 1.0f, 36);
                break;
            }
            if (probe.growth_ticks >= start &&
                probe.growth_ticks < start + wave.duration)
            {
                add_ui(UiModel::Kind::Text, {610, 180}, {700, 64}, 0xFFFF4040u,
                       "대규모 웨이브 발생", 1.0f, 36);
                break;
            }
        }

        std::vector<EnemyView> bosses;
        for (const auto &enemy : model.enemies)
        {
            if (enemy.boss && !enemy.dead) bosses.push_back(enemy);
        }
        std::ranges::sort(bosses,
                          [](const EnemyView &left, const EnemyView &right) {
            const auto left_final = left.boss == BossKind::Final;
            const auto right_final = right.boss == BossKind::Final;
            return left_final != right_final ? left_final :
                   left.spawned_tick < right.spawned_tick;
        });
        constexpr std::array<std::string_view, 3> boss_names{
            "5분 보스", "10분 보스", "최종 보스"};
        for (std::size_t index = 0; index < bosses.size(); ++index)
        {
            const auto &boss = bosses[index];
            add_ui(UiModel::Kind::Bar,
                   {560, 32.0f + static_cast<float>(index) * 46.0f}, {800, 38},
                   0xFFE04070u,
                   std::format("{} {}/{}",
                               boss_names[static_cast<std::size_t>(*boss.boss)],
                               boss.health, boss.max_health),
                   static_cast<float>(std::max(boss.health, 0)) /
                       static_cast<float>(boss.max_health));
        }
    }

    if (probe.phase == SessionPhase::CardSelection ||
        probe.phase == SessionPhase::RelicSelection)
    {
        add_ui(UiModel::Kind::Panel, {300, 160}, {1'320, 760}, 0xE0181D28u,
               probe.phase == SessionPhase::RelicSelection ? "유물 선택" : "레벨업");
        for (std::size_t index = 0; index < probe.card_count; ++index)
        {
            const auto card = probe.cards[index];
            std::string title;
            std::string detail;
            if (card.kind == CardKind::LearnSkill)
            {
                title = std::format("새 스킬 · {}", skill_names[card.subject]);
                detail = std::string(skill_descriptions[card.subject]);
            }
            else if (card.kind == CardKind::Relic)
            {
                title = std::format("유물 · {}",
                                    presentation.relic_names[card.subject].data());
                detail = presentation.relic_rules[card.subject].data();
            }
            else if (card.kind == CardKind::BonusStatPoint)
            {
                title = "보너스 · 스탯 포인트 +1";
                detail = "원하는 능력치에 투자할 포인트를 하나 더 얻습니다.";
            }
            else
            {
                title = std::format("{} · 강화 {}", skill_names[card.subject],
                                    static_cast<unsigned>(card.upgrade) + 1);
                detail = std::format("{}\n\n{}",
                    skill_upgrade_names[card.subject][card.upgrade],
                    skill_upgrade_descriptions[card.subject][card.upgrade]);
            }
            const auto x = 360.0f + static_cast<float>(index) * 420.0f;
            const auto accent = card.kind == CardKind::Relic ? 0xFFFFD06Au :
                                card.kind == CardKind::BonusStatPoint ? 0xFF76E0A0u :
                                                                      0xFF78B8FFu;
            add_ui(UiModel::Kind::Button,
                   {x, 300}, {360, 420}, 0xF02A394Cu, "");
            add_ui(UiModel::Kind::Text, {x + 24, 326}, {312, 72}, accent,
                   title, 1.0f, 27);
            add_ui(UiModel::Kind::Text, {x + 24, 420}, {312, 240}, 0xFFD7E0ECu,
                   detail, 1.0f, 20);
            add_ui(UiModel::Kind::Text, {x + 24, 674}, {312, 24}, 0xFF8190A4u,
                   std::format("클릭하여 선택  ·  {}", index + 1), 1.0f, 15);
        }
        const auto rerolls = probe.phase == SessionPhase::RelicSelection
            ? probe.relic_rerolls_remaining : probe.level_rerolls_remaining;
        const bool can_reroll = rerolls && probe.card_count;
        add_ui(can_reroll ? UiModel::Kind::Button : UiModel::Kind::Text,
               ui_layout::kSelectionReroll.Anchor(), ui_layout::kSelectionReroll.Size(),
               can_reroll ? 0xFF5A4050u : 0xFF687080u,
               std::format("재추첨 {}", rerolls));
    }
    else if (probe.phase == SessionPhase::StatAllocation)
    {
        add_ui(UiModel::Kind::Panel, {300, 160}, {1'320, 760}, 0xE0181D28u,
               std::format("스탯 배분  남은 포인트 {}", probe.pending_stat_points));
        for (std::size_t index = 0; index < stat_names.size(); ++index)
        {
            add_ui(UiModel::Kind::Button,
                   {390.0f + static_cast<float>(index % 3) * 400.0f,
                    310.0f + static_cast<float>(index / 3) * 260.0f},
                   {340, 180}, 0xFF334A64u,
                   std::format("{}\n{}/10", stat_names[index], probe.stat_points[index]));
        }
    }
    else if (probe.phase == SessionPhase::Paused)
    {
        if (ui.page == UiPage::Root)
        {
            add_ui(UiModel::Kind::Panel, {660, 300}, {600, 480}, 0xE0181D28u,
                   "일시정지", 1.0f, 38);
            add_ui(UiModel::Kind::Button, ui_layout::PauseButton(0).Anchor(),
                   ui_layout::PauseButton(0).Size(), 0xFF34495Eu, "계속", 1.0f, 28);
            add_ui(UiModel::Kind::Button, ui_layout::PauseButton(1).Anchor(),
                   ui_layout::PauseButton(1).Size(), 0xFF34495Eu, "설정", 1.0f, 28);
            add_ui(UiModel::Kind::Button, ui_layout::PauseButton(2).Anchor(),
                   ui_layout::PauseButton(2).Size(), 0xFF5A4050u, "게임 종료", 1.0f, 28);
            add_ui(UiModel::Kind::Text, {760, 710}, {400, 32}, 0xFFB8C2D0u,
                   "Esc: 계속", 1.0f, 20);
        }
        else if (ui.page == UiPage::CharacterOverview ||
                 ui.page == UiPage::CharacterSkills ||
                 ui.page == UiPage::CharacterStats)
        {
            add_ui(UiModel::Kind::Panel, {260, 80}, {1'400, 920}, 0xF0181D28u,
                   "");
            constexpr std::array<std::string_view, 3> tabs{
                "능력치·피해", "스킬·강화", "유물"};
            constexpr std::array tab_pages{
                UiPage::CharacterOverview, UiPage::CharacterSkills,
                UiPage::CharacterStats};
            for (std::size_t index = 0; index < tabs.size(); ++index)
            {
                add_ui(UiModel::Kind::Button,
                       {350.0f + static_cast<float>(index) * 300.0f, 140},
                        {280, 58}, ui.page == tab_pages[index]
                                      ? 0xFF507098u
                                                               : 0xFF34495Eu,
                       tabs[index], 1.0f, 24);
            }
            add_ui(UiModel::Kind::Button, {1'520, 140}, {120, 58}, 0xFF5A4050u,
                   "닫기", 1.0f, 22);
            add_ui(UiModel::Kind::Text, {300, 95}, {1'300, 38}, 0xFFFFFFFFu,
                   "캐릭터 정보  ·  Tab 또는 Esc로 닫기", 1.0f, 26);
            const auto details_pages = CharacterDetailsPageCount(probe, ui);
            const auto details_page = std::min<std::size_t>(ui.character_details_page, details_pages - 1);
            if (details_pages > 1)
            {
                add_ui(UiModel::Kind::Text, {1050, 952}, {180, 32}, 0xFFB8C2D0u,
                       std::format("{} / {}", details_page + 1, details_pages), 1, 20);
                add_ui(details_page ? UiModel::Kind::Button : UiModel::Kind::Text,
                       {1250, 950}, {160, 36}, details_page ? 0xFF34495Eu : 0xFF687080u, "이전", 1, 20);
                add_ui(details_page + 1 < details_pages ? UiModel::Kind::Button : UiModel::Kind::Text,
                       {1450, 950}, {160, 36}, details_page + 1 < details_pages ? 0xFF34495Eu : 0xFF687080u,
                       "다음", 1, 20);
            }

            if (ui.page == UiPage::CharacterOverview)
            {
                const auto attack = model.effective_attack;
                const auto attack_speed = model.effective_attack_speed;
                const auto move_speed = model.effective_move_speed;
                const auto magnet_radius = model.effective_magnet_radius;
                const auto cooldown_reduction = probe.effective_cooldown_reduction;
                add_ui(UiModel::Kind::Text, {350, 235}, {570, 470}, 0xFFFFFFFFu,
                       std::format(
                           "상세 능력치\n\n"
                           "레벨                 {}\n"
                           "현재 체력             {} / {}\n"
                           "공격력                {:.1f}\n"
                           "기본 공격 피해        {}\n"
                           "기본 공격속도         {:.3f}회/초\n"
                           "이동속도              {:.2f}m/초\n"
                           "쿨타임 감소           {:.0f}%\n"
                           "자석 반경             {:.1f}m",
                           probe.level, probe.health, probe.max_health, attack,
                           model.skills[0].displayed_damage,
                           attack_speed, move_speed, cooldown_reduction * 100.0f,
                           magnet_radius),
                       1.0f, 23);
                add_ui(UiModel::Kind::Text, {350, 725}, {570, 160}, 0xFFFFFFFFu,
                       std::format(
                           "투자 포인트\n"
                           "체력 {} · 이동 {} · 공격 {}\n"
                           "공속 {} · 쿨감 {} · 자석 {}",
                           probe.stat_points[0], probe.stat_points[1],
                           probe.stat_points[2], probe.stat_points[3],
                           probe.stat_points[4], probe.stat_points[5]),
                       1.0f, 23);

                add_ui(UiModel::Kind::Text, {990, 235}, {570, 330}, 0xFFFFFFFFu,
                       std::format(
                    "현재 전투 기록\n\n총 피해              {}\n직접 피해            {}\n"
                    "파생 효과 피해        {}\n지속 피해            {}\n받은 피해            {}\n"
                    "회복량                {}\n처치 수              {}",
                    probe.damage_dealt, model.summary.direct_damage,
                    model.summary.derived_damage,
                    model.summary.damage_over_time,
                    probe.damage_taken, probe.healing, probe.kills),
                       1.0f, 23);
                add_ui(UiModel::Kind::Text, {990, 585}, {570, 42}, 0xFFFFFFFFu,
                       "스킬별 누적 피해", 1.0f, 23);
                std::size_t damage_row{};
                for (std::size_t skill = 0; skill < kCombatSkillCount; ++skill)
                {
                    if (probe.skill_levels[skill] == 0 && probe.damage_by_skill[skill] == 0)
                        continue;
                    add_ui(UiModel::Kind::Text,
                           {990, 635.0f + static_cast<float>(damage_row) * 30.0f},
                           {570, 28}, 0xFFE2E8F0u,
                           std::format("{}  {}", skill_names[skill],
                                       probe.damage_by_skill[skill]),
                           1.0f, 20);
                    ++damage_row;
                }
            }
            else if (ui.page == UiPage::CharacterSkills)
            {
                auto selected = std::min<std::size_t>(ui.selected_character_skill,
                                                       kCombatSkillCount - 1);
                if (probe.skill_levels[selected] == 0) selected = 0;
                for (std::size_t skill = 0; skill < kCombatSkillCount; ++skill)
                {
                    if (probe.skill_levels[skill] == 0) continue;
                    add_ui(UiModel::Kind::Button,
                           {350, 240.0f + static_cast<float>(skill) * 78.0f},
                           {360, 64}, selected == skill ? 0xFF507098u : 0xFF34495Eu,
                           std::format("{}  Lv{}", skill_names[skill],
                                       probe.skill_levels[skill]),
                           1.0f, 21);
                }

                add_ui(UiModel::Kind::Text, {780, 200}, {780, 22}, 0xFFB8C2D0u,
                       "두 슬롯을 차례로 선택하면 스킬을 이동하거나 교환합니다.",
                       1.0f, 16);

                for (std::size_t slot = 0; slot < probe.skill_loadout.size(); ++slot)
                {
                    const auto skill = probe.skill_loadout[slot];
                    const auto label = skill < SkillKind::Count
                        ? std::format("{}  {}", key_name(settings.skill_virtual_keys[slot]),
                                      skill_names[static_cast<std::size_t>(skill)])
                        : std::format("{}  비어 있음", key_name(settings.skill_virtual_keys[slot]));
                    add_ui(UiModel::Kind::Button,
                           {780.0f + static_cast<float>(slot) * 195.0f, 225.0f},
                           {180, 54}, ui.loadout_source_slot == slot
                                          ? 0xFFB87828u
                                          : 0xFF34495Eu,
                           label, 1.0f, 18);
                }

                const auto &definition = model.skills[selected];
                const auto damage = definition.displayed_damage;
                std::string parameters = selected == 0
                    ? std::format("1발 피해 {}  ·  공격속도 {:.3f}회/초  ·  사거리 {:.1f}m",
                                  damage, model.effective_attack_speed,
                                  definition.effective_range)
                    : std::format("표기 피해 {}  ·  쿨타임 {:.2f}초  ·  사거리 {:.1f}m",
                                  damage,
                                  static_cast<float>(definition.effective_cooldown) / 60.0f,
                                  definition.effective_range);
                if (definition.area_radius > 0.0f)
                    parameters += std::format("  ·  범위 {:.1f}m", definition.area_radius);
                if (definition.duration > 0)
                    parameters += std::format("  ·  지속 {:.1f}초",
                                              definition.duration / 60.0f);
                if (definition.projectile_count > 1)
                    parameters += std::format("  ·  발사 {}개", definition.projectile_count);
                if (definition.pierce_count > 0)
                    parameters += std::format("  ·  추가 관통 {}", definition.pierce_count);

                add_ui(UiModel::Kind::Text, {780, 285}, {780, 58}, 0xFFFFFFFFu,
                       std::format("{}  Lv{}  ·  누적 피해 {}", skill_names[selected],
                                   probe.skill_levels[selected],
                                   probe.damage_by_skill[selected]),
                       1.0f, 28);
                add_ui(UiModel::Kind::Text, {780, 345}, {780, 110}, 0xFFFFFFFFu,
                       skill_descriptions[selected], 1.0f, 22);
                add_ui(UiModel::Kind::Text, {780, 460}, {780, 60}, 0xFFFFFFFFu,
                       parameters, 1.0f, 20);

                std::size_t upgrade_row{};
                for (std::uint8_t upgrade = 0; upgrade < kUpgradeCount; ++upgrade)
                {
                    if (!HasUpgrade(probe.upgrade_masks[selected], upgrade + 1)) continue;
                    const auto ordinal = upgrade_row++;
                    if (ordinal / kCharacterUpgradesPerPage != details_page) continue;
                    const auto column = ordinal % kCharacterUpgradesPerPage % 2;
                    const auto row = ordinal % kCharacterUpgradesPerPage / 2;
                    const auto x = 780.0f + static_cast<float>(column) * 398.0f;
                    const auto y = 530.0f + static_cast<float>(row) * 204.0f;
                    add_ui(UiModel::Kind::Button,
                           {x, y}, {382, 202}, 0xFF2D4058u, "");
                    add_ui(UiModel::Kind::Text, {x + 14, y + 9}, {354, 28},
                           0xFF78B8FFu,
                           std::format("강화 {} · {}",
                                       static_cast<unsigned>(upgrade) + 1,
                                       skill_upgrade_names[selected][upgrade]), 1.0f, 18);
                    add_ui(UiModel::Kind::Text, {x + 14, y + 37}, {354, 24}, 0xFF9CC8FFu,
                           std::format("피해 {}", model.summary.upgrade_damage[selected][upgrade]), 1.0f, 16);
                    add_ui(UiModel::Kind::Text, {x + 14, y + 62}, {354, 132},
                           0xFFD7E0ECu,
                           skill_upgrade_descriptions[selected][upgrade], 1.0f, 18);
                }
                if (upgrade_row == 0)
                    add_ui(UiModel::Kind::Text, {780, 540}, {780, 50}, 0xFFB8C2D0u,
                           "현재 선택한 강화가 없습니다.", 1.0f, 21);
            }
            else
            {
                std::size_t relic_count{};
                for (std::size_t relic = 0; relic < kRelicCount; ++relic)
                {
                    if (!HasRelic(probe.relic_mask, static_cast<RelicKind>(relic))) continue;
                    const auto ordinal = relic_count++;
                    if (ordinal / kCharacterRelicsPerPage != details_page) continue;
                    const auto column = ordinal % kCharacterRelicsPerPage % 2;
                    const auto row = ordinal % kCharacterRelicsPerPage / 2;
                    const auto &effects = model.summary.relic_effects[relic];
                    const auto cooldown = effects[static_cast<std::size_t>(
                        UpgradeEffectMetric::CooldownTicksSaved)];
                    const auto prevented = effects[static_cast<std::size_t>(
                        UpgradeEffectMetric::DamagePrevented)];
                    const auto healing = effects[static_cast<std::size_t>(
                        UpgradeEffectMetric::Healing)];
                    std::string utility;
                    if (cooldown > 0)
                        utility += std::format(" · 쿨감 {:.1f}초",
                                               static_cast<double>(cooldown) / 60.0);
                    if (prevented > 0) utility += std::format(" · 방어 {}", prevented);
                    if (healing > 0) utility += std::format(" · 회복 {}", healing);
                    const auto x = 300.0f + static_cast<float>(column) * 660.0f;
                    const auto y = 235.0f + static_cast<float>(row) * 342.0f;
                    add_ui(UiModel::Kind::Button,
                           {x, y}, {620, 320}, 0xFF2D4058u, "");
                    add_ui(UiModel::Kind::Text, {x + 16, y + 12}, {588, 30},
                           0xFFFFD06Au, presentation.relic_names[relic].data(),
                           1.0f, 20);
                    add_ui(UiModel::Kind::Text, {x + 16, y + 45}, {588, 116},
                           0xFF9CC8FFu,
                           std::format("발동 {} · 피해 {} · 킬 {}{}",
                                       model.summary.relic_triggers[relic],
                                       model.summary.relic_damage[relic],
                                       model.summary.relic_kills[relic], utility),
                           1.0f, 18);
                    add_ui(UiModel::Kind::Text, {x + 16, y + 169}, {588, 139},
                           0xFFB8C2D0u, presentation.relic_rules[relic].data(),
                           1.0f, 18);
                }
                if (relic_count == 0)
                    add_ui(UiModel::Kind::Text, {350, 250}, {1'200, 80}, 0xFFB8C2D0u,
                           "현재 획득한 유물이 없습니다.", 1.0f, 24);
            }
        }
    }
    else if (probe.phase == SessionPhase::Victory || probe.phase == SessionPhase::Defeat)
    {
        add_ui(UiModel::Kind::Panel, {500, 100}, {920, 880}, 0xE0181D28u,
               "");
        add_ui(UiModel::Kind::Text, {550, 130}, {820, 70},
               probe.phase == SessionPhase::Victory ? 0xFFFFD06Au : 0xFFFF7070u,
               std::format("{}  레벨 {}  처치 {}  보스전 {:02}:{:02}",
                           probe.phase == SessionPhase::Victory ? "승리" : "패배",
                           probe.level, probe.kills,
                           (probe.boss_fight_ticks / 60) / 60,
                           (probe.boss_fight_ticks / 60) % 60), 1.0f, 32);
        add_ui(UiModel::Kind::Text, {550, 210}, {820, 60}, 0xFFFFFFFFu,
               std::format("피해 {}  피격 {}  회복 {}",
                           probe.damage_dealt, probe.damage_taken, probe.healing), 1.0f, 28);
        std::array<std::pair<std::uint64_t, std::size_t>, kCombatSkillCount> ranking{};
        for (std::size_t index = 0; index < ranking.size(); ++index)
            ranking[index] = {probe.damage_by_skill[index], index};
        std::ranges::sort(ranking, std::greater{},
                          [](const auto &entry) { return entry.first; });
        std::string damage_table = "전투 피해 통계\n";
        for (const auto [damage, index] : ranking)
        {
            if (damage == 0) continue;
            damage_table += std::format("{}  {}\n", skill_names[index], damage);
        }
        if (damage_table == "전투 피해 통계\n") damage_table += "기록 없음";
        add_ui(UiModel::Kind::Text, {550, 285}, {820, 260}, 0xFFFFFFFFu,
               damage_table, 1.0f, 23);
        std::string skill_build = std::format(
            "{} Lv{} · 강화 {}개", skill_names[0], probe.skill_levels[0],
            std::popcount(probe.upgrade_masks[0]));
        for (const auto skill : probe.skill_loadout)
        {
            if (skill == SkillKind::Count) continue;
            const auto index = static_cast<std::size_t>(skill);
            skill_build += std::format("\n{} Lv{} · 강화 {}개", skill_names[index],
                                       probe.skill_levels[index],
                                       std::popcount(probe.upgrade_masks[index]));
        }
        add_ui(UiModel::Kind::Text, {550, 555}, {820, 32}, 0xFFFFD06Au,
               "빌드 요약", 1.0f, 24);
        add_ui(UiModel::Kind::Text, {550, 590}, {820, 105}, 0xFFD7E0ECu,
               skill_build, 1.0f, 18);
        std::string result_relics = std::format("유물 {}개", std::popcount(probe.relic_mask));
        std::size_t result_relic_count{};
        for (std::size_t relic = 0; relic < kRelicCount; ++relic)
        {
            if (!HasRelic(probe.relic_mask, static_cast<RelicKind>(relic))) continue;
            if (result_relic_count == 4) break;
            result_relics += std::format("\n{} · 발동 {} · 피해 {} · 킬 {}",
                                         presentation.relic_names[relic].data(),
                                         model.summary.relic_triggers[relic],
                                         model.summary.relic_damage[relic],
                                         model.summary.relic_kills[relic]);
            ++result_relic_count;
        }
        const auto hidden_result_relics =
            std::popcount(probe.relic_mask) - result_relic_count;
        if (hidden_result_relics > 0)
            result_relics += std::format("\n외 {}개", hidden_result_relics);
        add_ui(UiModel::Kind::Text, {550, 700}, {820, 135}, 0xFFD7E0ECu,
               result_relics, 1.0f, 18);
        add_ui(UiModel::Kind::Text, {550, 840}, {820, 45}, 0xFF8190A4u,
               std::format("스탯 {}/{}/{}/{}/{}/{}  시드 {}",
                           probe.stat_points[0], probe.stat_points[1],
                           probe.stat_points[2], probe.stat_points[3],
                           probe.stat_points[4], probe.stat_points[5], model.seed),
               1.0f, 25);
        add_ui(UiModel::Kind::Button, ui_layout::kResultMainMenu.Anchor(),
               ui_layout::kResultMainMenu.Size(), 0xFF34495Eu, "메인 메뉴", 1.0f, 28);
    }
    return;
}

void CaptureUiProjectionFacts(const TickReadView &model,
    const PresentationCatalog &presentation, const PresentationUiState &ui,
    const SettingsData &settings, std::uint8_t modal_phase,
    std::uint8_t pending_rebind_slot, bool input_rejected,
    std::vector<std::uint64_t> &facts)
{
    facts.clear();
    facts.reserve(std::max<std::size_t>(facts.capacity(), 256));
    const auto word = [&](auto value) {
        using T = decltype(value);
        if constexpr (std::is_enum_v<T>) facts.push_back(static_cast<std::uint64_t>(value));
        else if constexpr (std::is_floating_point_v<T>)
            facts.push_back(std::bit_cast<std::uint32_t>(static_cast<float>(value)));
        else facts.push_back(static_cast<std::uint64_t>(value));
    };
    const auto text = [&](std::string_view value) {
        word(value.size());
        for (std::size_t offset = 0; offset < value.size(); offset += sizeof(std::uint64_t))
        {
            std::uint64_t packed{};
            const auto count = std::min(sizeof(packed), value.size() - offset);
            std::memcpy(&packed, value.data() + offset, count);
            facts.push_back(packed);
        }
    };
    const auto &probe = model.session;
    word(input_rejected);
    if (ui.page == UiPage::MainMenuSettings || ui.page == UiPage::PauseSettings)
        word(modal_phase);
    if (probe.phase == SessionPhase::MainMenu ||
        (probe.phase == SessionPhase::Paused &&
         ui.page == UiPage::PauseSettings))
    {
        word(probe.phase);
        word(ui.page);
        if (ui.page == UiPage::Collection)
        {
            word(std::min<std::size_t>(ui.selected_collection_skill,
                                       kCombatSkillCount - 1));
        }
        else if (ui.page == UiPage::MainMenuSettings ||
                 ui.page == UiPage::PauseSettings)
        {
            word(ui.settings_group); word(ui.settings_page);
            if (ui.settings_group >= 7)
            {
                const auto volume = [&](float value) {
                    word(std::lround(value * 100.0f));
                    word(value > 0.0f); word(value < 1.0f);
                };
                volume(settings.master_volume); volume(settings.bgm_volume);
                volume(settings.sfx_volume); volume(settings.ui_volume);
                volume(settings.screen_overlay_intensity);
                for (const auto key : settings.skill_virtual_keys) word(key);
                word(pending_rebind_slot);
            }
            // Graphics rows, status text and telemetry are keyed by the
            // immutable GraphicsSettingsUiModel owner in SameUiDrawInputs.
        }
        return;
    }
    // The HUD remains visible beneath gameplay selection/results overlays and
    // the pause root. Keep its facts aligned with the labels and bars emitted
    // by ProjectTickUi; page-specific facts follow after this shared block.
    if (probe.phase == SessionPhase::Playing ||
        probe.phase == SessionPhase::CardSelection ||
        probe.phase == SessionPhase::RelicSelection ||
        probe.phase == SessionPhase::StatAllocation ||
        probe.phase == SessionPhase::Victory || probe.phase == SessionPhase::Defeat ||
        probe.phase == SessionPhase::QuitRequested ||
        (probe.phase == SessionPhase::Paused && ui.page != UiPage::PauseSettings &&
         ui.page != UiPage::CharacterOverview && ui.page != UiPage::CharacterSkills &&
         ui.page != UiPage::CharacterStats))
    {
        word(probe.phase);
        const auto displayed_time = probe.final_boss_spawned
            ? probe.boss_fight_ticks : probe.growth_ticks;
        word(displayed_time / 60);
        word(probe.level); word(probe.normal_enemy_count);
        word(probe.health); word(probe.max_health);
        word(probe.experience); word(probe.experience_to_next);
        word(probe.skill_levels[0]);
        for (const auto key : settings.skill_virtual_keys) word(key);
        for (const auto skill : model.player.loadout)
        {
            word(skill);
            if (skill == SkillKind::Count) continue;
            const auto index = static_cast<std::size_t>(skill);
            word(probe.skill_levels[index]);
            // ProjectTickUi displays this value with {:.1f}s. Key the emitted
            // label, not the underlying tick counter, so hidden sub-tenth
            // changes do not invalidate an unchanged button.
            std::array<char, 16> cooldown_text{};
            const auto cooldown_end = std::format_to(
                cooldown_text.begin(), "{:.1f}",
                static_cast<float>(probe.cooldown_ticks[index - 1]) / 60.0f);
            text({cooldown_text.data(), static_cast<std::size_t>(
                cooldown_end - cooldown_text.begin())});
        }
        word(probe.relic_mask);
        std::size_t shown_relics{};
        for (std::size_t relic = 0; relic < kRelicCount && shown_relics < 3; ++relic)
        {
            if (!HasRelic(probe.relic_mask, static_cast<RelicKind>(relic))) continue;
            text(presentation.relic_names[relic].data());
            ++shown_relics;
        }

        // Match the first visible wave branch and its displayed countdown.
        bool wave_visible{};
        for (const auto &wave : model.waves)
        {
            if (probe.growth_ticks < wave.start &&
                wave.start - probe.growth_ticks <= Seconds(5.0f))
            {
                word(1);
                word((wave.start - probe.growth_ticks + 59) / 60);
                wave_visible = true;
                break;
            }
            if (probe.growth_ticks >= wave.start &&
                probe.growth_ticks < wave.start + wave.duration)
            {
                word(2);
                wave_visible = true;
                break;
            }
        }
        if (!wave_visible) word(0);

        // The HUD sorts boss bars before drawing. Store only those emitted rows
        // and use the same ordering; SessionProbe::boss_count avoids querying
        // enemy rows at all for the common no-boss case.
        if (probe.boss_count)
        {
            const auto count_index = facts.size();
            word(0);
            const auto rows_begin = facts.size();
            std::size_t boss_count{};
            for (const auto &enemy : model.enemies)
                if (enemy.boss && !enemy.dead)
            {
                word(*enemy.boss); word(enemy.spawned_tick);
                word(enemy.health); word(enemy.max_health);
                ++boss_count;
            }
            // Sort the packed rows in place to match ProjectTickUi's final-boss
            // then spawn-time order without a second per-frame boss allocation.
            for (std::size_t row = 1; row < boss_count; ++row)
            {
                const auto offset = rows_begin + row * 4;
                const std::array<std::uint64_t, 4> current{
                    facts[offset], facts[offset + 1], facts[offset + 2], facts[offset + 3]};
                std::size_t insertion = row;
                while (insertion)
                {
                    const auto previous = rows_begin + (insertion - 1) * 4;
                    const bool current_final = current[0] ==
                        static_cast<std::uint64_t>(BossKind::Final);
                    const bool previous_final = facts[previous] ==
                        static_cast<std::uint64_t>(BossKind::Final);
                    const bool precedes = current_final != previous_final
                        ? current_final : current[1] < facts[previous + 1];
                    if (!precedes) break;
                    for (std::size_t field = 0; field < 4; ++field)
                        facts[previous + 4 + field] = facts[previous + field];
                    --insertion;
                }
                const auto destination = rows_begin + insertion * 4;
                for (std::size_t field = 0; field < 4; ++field)
                    facts[destination + field] = current[field];
            }
            facts[count_index] = boss_count;
        }
        else word(0);
        if (probe.phase == SessionPhase::Playing) return;
    }
    if (probe.phase == SessionPhase::CardSelection ||
        probe.phase == SessionPhase::RelicSelection)
    {
        word(probe.card_count);
        for (std::size_t index = 0; index < probe.card_count; ++index)
        {
            const auto &card = probe.cards[index];
            word(card.kind); word(card.subject); word(card.upgrade);
            if (card.kind == CardKind::Relic && card.subject < kRelicCount)
            {
                text(presentation.relic_names[card.subject].data());
                text(presentation.relic_rules[card.subject].data());
            }
        }
        const auto rerolls = probe.phase == SessionPhase::RelicSelection
            ? probe.relic_rerolls_remaining : probe.level_rerolls_remaining;
        word(rerolls);
        word(rerolls != 0 && probe.card_count != 0);
        return;
    }
    if (probe.phase == SessionPhase::StatAllocation)
    {
        word(probe.pending_stat_points);
        for (const auto points : probe.stat_points) word(points);
        return;
    }
    if (probe.phase == SessionPhase::Victory || probe.phase == SessionPhase::Defeat)
    {
        word(probe.level); word(probe.kills); word(probe.boss_fight_ticks / 60);
        word(probe.damage_dealt); word(probe.damage_taken); word(probe.healing);
        for (const auto damage : probe.damage_by_skill) word(damage);
        word(probe.skill_levels[0]); word(std::popcount(probe.upgrade_masks[0]));
        for (const auto skill : probe.skill_loadout)
        {
            word(skill);
            if (skill != SkillKind::Count)
            {
                const auto index = static_cast<std::size_t>(skill);
                word(probe.skill_levels[index]);
                word(std::popcount(probe.upgrade_masks[index]));
            }
        }
        word(probe.relic_mask);
        std::size_t shown{};
        for (std::size_t relic = 0; relic < kRelicCount && shown < 4; ++relic)
        {
            if (!HasRelic(probe.relic_mask, static_cast<RelicKind>(relic))) continue;
            text(presentation.relic_names[relic].data());
            word(model.summary.relic_triggers[relic]);
            word(model.summary.relic_damage[relic]);
            word(model.summary.relic_kills[relic]);
            ++shown;
        }
        word(std::popcount(probe.relic_mask) - shown);
        for (const auto points : probe.stat_points) word(points);
        word(model.seed);
        return;
    }
    const bool paused_character_details = probe.phase == SessionPhase::Paused &&
        (ui.page == UiPage::CharacterOverview || ui.page == UiPage::CharacterSkills ||
         ui.page == UiPage::CharacterStats);
    if (paused_character_details)
    {
        word(probe.phase); word(ui.page);
        const auto details_pages = CharacterDetailsPageCount(probe, ui);
        const auto details_page = std::min<std::size_t>(ui.character_details_page,
                                                        details_pages - 1);
        word(details_pages); word(details_page);
        if (ui.page == UiPage::CharacterOverview)
        {
            word(probe.level); word(probe.health); word(probe.max_health);
            text(std::format("{:.1f}", model.effective_attack));
            word(model.skills[0].displayed_damage);
            text(std::format("{:.3f}", model.effective_attack_speed));
            text(std::format("{:.2f}", model.effective_move_speed));
            text(std::format("{:.0f}", probe.effective_cooldown_reduction * 100.0f));
            text(std::format("{:.1f}", model.effective_magnet_radius));
            for (const auto points : probe.stat_points) word(points);
            word(probe.damage_dealt); word(model.summary.direct_damage);
            word(model.summary.derived_damage); word(model.summary.damage_over_time);
            word(probe.damage_taken); word(probe.healing); word(probe.kills);
            std::size_t visible_damage_rows{};
            for (std::size_t skill = 0; skill < kCombatSkillCount; ++skill)
                if (probe.skill_levels[skill] != 0 || probe.damage_by_skill[skill] != 0)
                    ++visible_damage_rows;
            word(visible_damage_rows);
            for (std::size_t skill = 0; skill < kCombatSkillCount; ++skill)
                if (probe.skill_levels[skill] != 0 || probe.damage_by_skill[skill] != 0)
                {
                    word(skill); word(probe.damage_by_skill[skill]);
                }
            return;
        }
        if (ui.page == UiPage::CharacterSkills)
        {
            auto selected = std::min<std::size_t>(ui.selected_character_skill,
                                                   kCombatSkillCount - 1);
            if (probe.skill_levels[selected] == 0) selected = 0;
            word(selected); word(ui.loadout_source_slot);
            std::size_t visible_skills{};
            for (const auto level : probe.skill_levels) if (level != 0) ++visible_skills;
            word(visible_skills);
            for (std::size_t skill = 0; skill < kCombatSkillCount; ++skill)
                if (probe.skill_levels[skill] != 0)
                {
                    word(skill); word(probe.skill_levels[skill]);
                }
            for (std::size_t slot = 0; slot < probe.skill_loadout.size(); ++slot)
            {
                word(settings.skill_virtual_keys[slot]);
                word(probe.skill_loadout[slot]);
            }
            const auto &definition = model.skills[selected];
            word(definition.displayed_damage);
            if (selected == 0)
            {
                text(std::format("{:.3f}", model.effective_attack_speed));
                text(std::format("{:.1f}", definition.effective_range));
            }
            else
            {
                text(std::format("{:.2f}",
                    static_cast<float>(definition.effective_cooldown) / 60.0f));
                text(std::format("{:.1f}", definition.effective_range));
            }
            word(definition.area_radius > 0.0f);
            if (definition.area_radius > 0.0f)
                text(std::format("{:.1f}", definition.area_radius));
            word(definition.duration > 0);
            if (definition.duration > 0)
                text(std::format("{:.1f}", definition.duration / 60.0f));
            word(definition.projectile_count > 1);
            if (definition.projectile_count > 1) word(definition.projectile_count);
            word(definition.pierce_count > 0);
            if (definition.pierce_count > 0) word(definition.pierce_count);
            word(probe.skill_levels[selected]); word(probe.damage_by_skill[selected]);
            const auto upgrade_mask = probe.upgrade_masks[selected];
            std::size_t visible_upgrades{};
            std::size_t upgrade_ordinal{};
            for (std::uint8_t upgrade = 0; upgrade < kUpgradeCount; ++upgrade)
            {
                if (!HasUpgrade(upgrade_mask, upgrade + 1)) continue;
                if (upgrade_ordinal++ / kCharacterUpgradesPerPage == details_page)
                    ++visible_upgrades;
            }
            word(visible_upgrades);
            upgrade_ordinal = 0;
            for (std::uint8_t upgrade = 0; upgrade < kUpgradeCount; ++upgrade)
            {
                if (!HasUpgrade(upgrade_mask, upgrade + 1)) continue;
                if (upgrade_ordinal++ / kCharacterUpgradesPerPage == details_page)
                {
                    word(upgrade); word(model.summary.upgrade_damage[selected][upgrade]);
                }
            }
            return;
        }
        std::size_t relic_count{};
        for (std::size_t relic = 0; relic < kRelicCount; ++relic)
            if (HasRelic(probe.relic_mask, static_cast<RelicKind>(relic))) ++relic_count;
        word(relic_count);
        std::size_t ordinal{};
        for (std::size_t relic = 0; relic < kRelicCount; ++relic)
        {
            if (!HasRelic(probe.relic_mask, static_cast<RelicKind>(relic))) continue;
            const auto current = ordinal++;
            if (current / kCharacterRelicsPerPage != details_page) continue;
            word(relic); text(presentation.relic_names[relic].data());
            text(presentation.relic_rules[relic].data());
            const auto cooldown = model.summary.relic_effects[relic][static_cast<std::size_t>(
                UpgradeEffectMetric::CooldownTicksSaved)];
            const auto prevented = model.summary.relic_effects[relic][static_cast<std::size_t>(
                UpgradeEffectMetric::DamagePrevented)];
            const auto healing = model.summary.relic_effects[relic][static_cast<std::size_t>(
                UpgradeEffectMetric::Healing)];
            word(cooldown > 0);
            if (cooldown > 0)
                text(std::format("{:.1f}", static_cast<double>(cooldown) / 60.0));
            word(prevented > 0);
            if (prevented > 0) word(prevented);
            word(healing > 0);
            if (healing > 0) word(healing);
            word(model.summary.relic_triggers[relic]);
            word(model.summary.relic_damage[relic]);
            word(model.summary.relic_kills[relic]);
        }
        return;
    }
    if (probe.phase == SessionPhase::Paused)
    {
        // Root pause draws the same HUD above its panel; nonstandard paused
        // pages also retain that HUD even when they add no known overlay.
        word(ui.page);
    }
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
    ProjectTickUi(model, presentation, ui, settings, snapshot, pending_rebind_slot, graphics_ui);
    return Result::Success();
}

} // namespace hs
