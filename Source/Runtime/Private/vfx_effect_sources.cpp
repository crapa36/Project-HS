#include "vfx_effect_sources.hpp"
#include <hs/core/cooked_format.hpp>
#include <hs/game_domain/domain_signal.hpp>
#include <hs/game_domain/game_types.hpp>
#include <algorithm>
#include <array>
#include <string_view>

namespace hs::runtime_detail
{
namespace
{
struct OwnerEffect
{
    PersistentVfxKind kind;
    std::uint64_t effect;

    constexpr OwnerEffect(PersistentVfxKind owner, std::string_view name) noexcept : kind(owner), effect(Fnv1a64(name)) {}
};
constexpr std::array kOwnerEffects{
    OwnerEffect{PersistentVfxKind::EnemyBleedStatus, "persistent.status.bleed"},
    OwnerEffect{PersistentVfxKind::EnemyBurnStatus, "persistent.status.burn"},
    OwnerEffect{PersistentVfxKind::EnemySlowStatus, "persistent.status.slow"},
    OwnerEffect{PersistentVfxKind::EnemyMarkStatus, "persistent.status.mark"},
    OwnerEffect{PersistentVfxKind::BurnTransferLink, "particle.line.burn_transfer"},
    OwnerEffect{PersistentVfxKind::RelicChainLink, "particle.line.relic_chain"},
    OwnerEffect{PersistentVfxKind::TrapPending, "persistent.trap.pending"},
    OwnerEffect{PersistentVfxKind::TrapArmed, "persistent.trap.armed"},
    OwnerEffect{PersistentVfxKind::FireArea, "persistent.area.fire"},
    OwnerEffect{PersistentVfxKind::SlowArea, "particle.status.slow_area"},
    OwnerEffect{PersistentVfxKind::UpgradeSlowArea, "persistent.area.slow"},
    OwnerEffect{PersistentVfxKind::ArrowRainArea, "persistent.area.arrow_rain"},
    OwnerEffect{PersistentVfxKind::ScheduledAreaDelivery, "particle.upgrade.arrow_rain.incoming_arrow"},
    OwnerEffect{PersistentVfxKind::DamageTrail, "persistent.trail.damage"},
    OwnerEffect{PersistentVfxKind::ChargeGuide, "persistent.charge_guide"},
    OwnerEffect{PersistentVfxKind::BossAreaActive, "particle.boss.area.active_loop"},
    OwnerEffect{PersistentVfxKind::BossShockwaveWavefront, "particle.boss.shockwave.wavefront"},
    OwnerEffect{PersistentVfxKind::BossDashWake, "persistent.boss.dash_wake"},
    OwnerEffect{PersistentVfxKind::BossPhase2Aura, "persistent.boss.phase2_aura"},
    OwnerEffect{PersistentVfxKind::BossPhaseTransition, "persistent.boss.phase_transition_invulnerable"},
    OwnerEffect{PersistentVfxKind::PlayerInvulnerableLoop, "particle.player.invulnerable_loop"},
    OwnerEffect{PersistentVfxKind::PlayerLowHealthVignette, "post.player.low_health_vignette"},
    OwnerEffect{PersistentVfxKind::PlayerBowDraw, "particle.player.bow_draw"},
    OwnerEffect{PersistentVfxKind::ChargedFullReady, "particle.upgrade.charged.full_ready"},
    OwnerEffect{PersistentVfxKind::ChargedOverchargeLoop, "particle.upgrade.charged.overcharge_loop"},
    OwnerEffect{PersistentVfxKind::EmpoweredReady, "particle.upgrade.empowered_ready"},
    OwnerEffect{PersistentVfxKind::SuicideCountdownLoop, "particle.enemy.suicide.countdown_loop"},
    OwnerEffect{PersistentVfxKind::PickupXpIdle, "particle.pickup.xp.idle"},
    OwnerEffect{PersistentVfxKind::PickupHealIdle, "particle.pickup.heal.idle"},
    OwnerEffect{PersistentVfxKind::PickupMagnetIdle, "particle.pickup.magnet.idle"},
    OwnerEffect{PersistentVfxKind::PickupRelicIdle, "particle.pickup.relic_chest.idle"},
    OwnerEffect{PersistentVfxKind::PickupXpMagnetTrail, "particle.pickup.xp.magnet_trail"},
    OwnerEffect{PersistentVfxKind::WaveTimer, "particle.session.wave_warning"},
};
constexpr std::uint64_t kSlowTrail = Fnv1a64("particle.upgrade.retreat.slow_trail");
constexpr std::uint8_t kSlowTrailUpgrade = 2;

constexpr std::array kWarnings{
    OwnerEffect{PersistentVfxKind::EnemySpawnWarning, "particle.enemy.spawn_warning"},
    OwnerEffect{PersistentVfxKind::BossSpawnWarning, "particle.boss.spawn_warning"},
    OwnerEffect{PersistentVfxKind::BossAreaWarning, "particle.boss.area.telegraph"},
    OwnerEffect{PersistentVfxKind::SuicideEnemyWarning, "particle.enemy.suicide.telegraph_radius"},
    OwnerEffect{PersistentVfxKind::MiniBombWarning, "particle.upgrade.explosive.mini_bomb.telegraph"},
    OwnerEffect{PersistentVfxKind::BossShockwaveWarning, "particle.boss.shockwave.telegraph"},
    OwnerEffect{PersistentVfxKind::BossShockwaveWarning, "particle.boss.shockwave.safe_gap_marker"},
    OwnerEffect{PersistentVfxKind::BossDashWarning, "particle.boss.dash.telegraph"},
    OwnerEffect{PersistentVfxKind::BossVolleyWarning, "particle.boss.volley.telegraph"},
    OwnerEffect{PersistentVfxKind::RangedEnemyWarning, "particle.enemy.ranged.telegraph_line"},
};

struct UpgradeEffect
{
    SkillKind skill;
    std::uint8_t index;
    UpgradeVisualStage stage;
    std::uint64_t effect;

    constexpr UpgradeEffect(SkillKind owner, std::uint8_t upgrade, UpgradeVisualStage moment, std::string_view name) noexcept
        : skill(owner), index(upgrade), stage(moment), effect(Fnv1a64(name)) {}
};
using enum UpgradeVisualStage;
constexpr std::array kUpgradeEffects{
    UpgradeEffect{SkillKind::BasicAttack, 5, Spawn, "particle.upgrade.cooldown_proc"},
    UpgradeEffect{SkillKind::PiercingShot, 5, Resolve, "particle.upgrade.piercing.push_alignment"},
    UpgradeEffect{SkillKind::MultiShot, 0, Spawn, "particle.upgrade.multishot.secondary_fan"},
    UpgradeEffect{SkillKind::MultiShot, 3, Spawn, "particle.upgrade.multishot.rear_fan"},
    UpgradeEffect{SkillKind::MultiShot, 6, Spawn, "particle.skill.multishot"},
    UpgradeEffect{SkillKind::ChargedShot, 0, Resolve, "particle.upgrade.charged.end_explosion"},
    UpgradeEffect{SkillKind::ChargedShot, 5, Spawn, "particle.upgrade.charged.radial_split"},
    UpgradeEffect{SkillKind::ChargedShot, 6, Resolve, "particle.upgrade.charged.burn_explosion"},
    UpgradeEffect{SkillKind::ChargedShot, 7, Resolve, "particle.upgrade.cooldown_proc"},
    UpgradeEffect{SkillKind::ExplosiveArrow, 0, Resolve, "particle.upgrade.explosive.reexplosion"},
    UpgradeEffect{SkillKind::ExplosiveArrow, 1, Spawn, "particle.upgrade.explosive.mini_bomb.spawn"},
    UpgradeEffect{SkillKind::ExplosiveArrow, 1, Telegraph, "particle.upgrade.explosive.mini_bomb.telegraph"},
    UpgradeEffect{SkillKind::ExplosiveArrow, 1, Resolve, "particle.upgrade.explosive.mini_bomb.explosion"},
    UpgradeEffect{SkillKind::ExplosiveArrow, 2, Spawn, "particle.upgrade.explosive.shard_radial"},
    UpgradeEffect{SkillKind::ExplosiveArrow, 3, Resolve, "particle.skill.fire_area.pulse"},
    UpgradeEffect{SkillKind::ExplosiveArrow, 4, Resolve, "particle.upgrade.explosive.blood_burst"},
    UpgradeEffect{SkillKind::ExplosiveArrow, 5, Resolve, "particle.upgrade.explosive.pre_pull"},
    UpgradeEffect{SkillKind::ExplosiveArrow, 6, Resolve, "particle.upgrade.explosive.mark_detonation"},
    UpgradeEffect{SkillKind::RicochetArrow, 6, Resolve, "particle.upgrade.cooldown_proc"},
    UpgradeEffect{SkillKind::ArrowRain, 1, Resolve, "particle.upgrade.arrow_rain.pull"},
    UpgradeEffect{SkillKind::Trap, 0, Spawn, "particle.skill.trap"},
    UpgradeEffect{SkillKind::Trap, 2, Resolve, "particle.upgrade.trap.rearm"},
    UpgradeEffect{SkillKind::Trap, 3, Resolve, "particle.upgrade.trap.bleed_variant"},
    UpgradeEffect{SkillKind::Trap, 5, Resolve, "particle.upgrade.trap.pull_in"},
    UpgradeEffect{SkillKind::Trap, 6, Resolve, "particle.upgrade.trap.mark_burst"},
    UpgradeEffect{SkillKind::Trap, 7, Spawn, "particle.upgrade.trap.mini_spawn"},
    UpgradeEffect{SkillKind::RetreatShot, 4, Resolve, "particle.upgrade.retreat.land_shockwave"},
    UpgradeEffect{SkillKind::RetreatShot, 5, Resolve, "particle.upgrade.cooldown_proc"},
    UpgradeEffect{SkillKind::RetreatShot, 6, Resolve, "particle.upgrade.heal_proc"},
    UpgradeEffect{SkillKind::RetreatShot, 7, Spawn, "particle.upgrade.retreat.second_dash"},
};
}

std::uint64_t EffectOf(const PersistentVfxVisual &visual) noexcept
{
    if (visual.kind == PersistentVfxKind::ProjectileHead) return visual.effect_asset.value;
    if (visual.kind == PersistentVfxKind::DamageTrail && visual.source_upgrade == kSlowTrailUpgrade &&
        visual.skill == static_cast<std::uint8_t>(SkillKind::RetreatShot)) return kSlowTrail;
    const auto found = std::ranges::find(kOwnerEffects, visual.kind, &OwnerEffect::kind);
    return found == kOwnerEffects.end() ? 0 : found->effect;
}

std::uint64_t EffectOf(const PresentationEvent &event) noexcept
{
    // A status that an upgrade applied looks like any other.
    if (event.upgrade_stage == 0 || event.status_episode_generation != 0) return event.asset.value;
    const auto found = std::ranges::find_if(kUpgradeEffects, [&](const UpgradeEffect &row) {
        return static_cast<std::uint8_t>(row.skill) == event.upgrade_skill && row.index == event.upgrade_index &&
            static_cast<std::uint8_t>(row.stage) == event.upgrade_stage; });
    return found == kUpgradeEffects.end() ? event.asset.value : found->effect;
}

std::optional<PersistentVfxKind> WarningOwnerKind(std::uint64_t effect_id) noexcept
{
    const auto found = std::ranges::find(kWarnings, effect_id, &OwnerEffect::effect);
    return found == kWarnings.end() ? std::nullopt : std::optional{found->kind};
}

#if defined(HS_DEVELOPMENT_TOOLS)
std::optional<PersistentVfxKind> OwnerKindOf(const VfxEffectRecord &effect) noexcept
{
    if (const auto found = std::ranges::find(kOwnerEffects, effect.effect_id, &OwnerEffect::effect); found != kOwnerEffects.end())
        return found->kind;
    if (const auto warning = WarningOwnerKind(effect.effect_id)) return warning;
    if (effect.effect_id == Fnv1a64("particle.status.bleed_tick")) return PersistentVfxKind::EnemyBleedStatus;
    if (effect.effect_id == Fnv1a64("particle.status.burn_tick")) return PersistentVfxKind::EnemyBurnStatus;
    if (effect.effect_id == kSlowTrail) return PersistentVfxKind::DamageTrail;
    if (effect.input_mode == VfxInputMode::Persistent && effect.payload_kind == VfxPayloadKind::Projectile)
        return PersistentVfxKind::ProjectileHead;
    return std::nullopt;
}
#endif
}
