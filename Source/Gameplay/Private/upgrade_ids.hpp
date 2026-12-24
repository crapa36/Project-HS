#pragma once

#include <hs/game_domain/game_types.hpp>

#include <cstdint>

namespace hs::gameplay_detail
{

inline constexpr std::uint8_t kNoSource = 0xFF;

enum class BasicAttackUpgrade : std::uint8_t
{
    ThirdAttackDelayed,
    AdditionalPierce,
    FirstHitSplit,
    DirectArrowBleed,
    DirectArrowBurn,
    FirstHitSlowAndCooldown,
    MissedArrowReacquire,
    PostActiveThreeArrow,
};

enum class PiercingShotUpgrade : std::uint8_t
{
    DelayedFollowup,
    RangeEndSplit,
    ApplyBleed,
    DamagingSlowTrail,
    PerThreePiercesPerpendicular,
    AlignHitNormalEnemy,
    ApplyAndTransferBurn,
    CooldownMultiplier,
};

enum class MultiShotUpgrade : std::uint8_t
{
    DelayedSecondFan,
    OriginalArrowFirstHitSplit,
    AdditionalPiercePerArrow,
    RearFan,
    FirstCastHitBleed,
    ApplyBurnAndTransferArrow,
    TwoAdditionalOuterArrows,
    MissedArrowRetarget,
};

enum class ChargedShotUpgrade : std::uint8_t
{
    ExtendedFullChargeExplosion,
    FasterCharge,
    IncreaseMinimumChargeDamage,
    AdditionalPierce,
    ChargeBleedFullChargeRupture,
    BossOrFifthPierceSplit,
    FirstHitBurnExplosion,
    FullChargeMultiKillCooldownRefund,
};

enum class ExplosiveArrowUpgrade : std::uint8_t
{
    DelayedReexplosion,
    ThreeDelayedSatelliteBombs,
    EightDirectionFragments,
    ExplosionLeavesBurningArea,
    ApplyBleedAndBloodExplosions,
    PreExplosionPull,
    DirectHitMarkOtherActiveExplosion,
    CooldownMultiplier,
};

enum class RicochetArrowUpgrade : std::uint8_t
{
    ReturnToPlayerRehit,
    FirstRicochetBranchChain,
    ApplyBleedAndExtendRicochets,
    ApplyAndCopyBurnToNextTarget,
    KillSmallArrows,
    OriginalRicochetKillNewChain,
    RicochetCooldownReduction,
    CooldownMultiplier,
};

enum class ArrowRainUpgrade : std::uint8_t
{
    DelayedForwardSecondaryArea,
    FirstDamageTickPull,
    ThirdAreaHitBleed,
    ApplyBurnAndCreateFireAreas,
    TrackingArrowEachDamageTick,
    AreaSlow,
    AreaKillArrowOutside,
    ExtendAreaAndLeaveSlow,
};

enum class TrapUpgrade : std::uint8_t
{
    RollPathTraps,
    LandingSlowArea,
    SingleReactivation,
    TriggerBleed,
    TriggerBurnAndFireArea,
    PreExplosionPullAndSlow,
    TriggerMarkOtherActiveDamage,
    TrapKillSmallTrap,
};

enum class RetreatShotUpgrade : std::uint8_t
{
    ReplaceWithThreeArrows,
    SmallTrapAtStart,
    SlowTrail,
    ApplyBleedAndTrackingArrow,
    LandingDamageAndPush,
    NextOtherActiveCooldownRefund,
    BossOrThreeNormalHitsHeal,
    DelayedSecondRetreatAndArrow,
};

struct UpgradeRef
{
    SkillKind skill{SkillKind::Count};
    std::uint8_t index{kNoSource};

    constexpr UpgradeRef(SkillKind skill, std::uint8_t index) noexcept : skill(skill), index(index) {}
    constexpr UpgradeRef(BasicAttackUpgrade upgrade) noexcept
        : UpgradeRef(SkillKind::BasicAttack, static_cast<std::uint8_t>(upgrade)) {}
    constexpr UpgradeRef(PiercingShotUpgrade upgrade) noexcept
        : UpgradeRef(SkillKind::PiercingShot, static_cast<std::uint8_t>(upgrade)) {}
    constexpr UpgradeRef(MultiShotUpgrade upgrade) noexcept
        : UpgradeRef(SkillKind::MultiShot, static_cast<std::uint8_t>(upgrade)) {}
    constexpr UpgradeRef(ChargedShotUpgrade upgrade) noexcept
        : UpgradeRef(SkillKind::ChargedShot, static_cast<std::uint8_t>(upgrade)) {}
    constexpr UpgradeRef(ExplosiveArrowUpgrade upgrade) noexcept
        : UpgradeRef(SkillKind::ExplosiveArrow, static_cast<std::uint8_t>(upgrade)) {}
    constexpr UpgradeRef(RicochetArrowUpgrade upgrade) noexcept
        : UpgradeRef(SkillKind::RicochetArrow, static_cast<std::uint8_t>(upgrade)) {}
    constexpr UpgradeRef(ArrowRainUpgrade upgrade) noexcept
        : UpgradeRef(SkillKind::ArrowRain, static_cast<std::uint8_t>(upgrade)) {}
    constexpr UpgradeRef(TrapUpgrade upgrade) noexcept
        : UpgradeRef(SkillKind::Trap, static_cast<std::uint8_t>(upgrade)) {}
    constexpr UpgradeRef(RetreatShotUpgrade upgrade) noexcept
        : UpgradeRef(SkillKind::RetreatShot, static_cast<std::uint8_t>(upgrade)) {}

    [[nodiscard]] constexpr bool Valid() const noexcept
    {
        return skill < SkillKind::Count && index < kUpgradeCount;
    }
    [[nodiscard]] constexpr std::uint8_t Bit() const noexcept
    {
        return static_cast<std::uint8_t>(1u << index);
    }
    [[nodiscard]] constexpr bool operator==(const UpgradeRef &) const noexcept = default;
};

[[nodiscard]] constexpr bool HasUpgrade(std::uint8_t mask, UpgradeRef upgrade) noexcept
{
    return (mask & upgrade.Bit()) != 0;
}

[[nodiscard]] constexpr std::uint8_t ResplitUpgrades(SkillKind skill) noexcept
{
    const auto bits = [](auto... upgrades) {
        return static_cast<std::uint8_t>((UpgradeRef(upgrades).Bit() | ...));
    };
    switch (skill)
    {
    case SkillKind::BasicAttack:
        return bits(BasicAttackUpgrade::FirstHitSplit, BasicAttackUpgrade::AdditionalPierce);
    case SkillKind::PiercingShot:
        return bits(PiercingShotUpgrade::PerThreePiercesPerpendicular, PiercingShotUpgrade::RangeEndSplit,
                    PiercingShotUpgrade::ApplyBleed);
    case SkillKind::MultiShot:
        return bits(MultiShotUpgrade::OriginalArrowFirstHitSplit, MultiShotUpgrade::AdditionalPiercePerArrow,
                    MultiShotUpgrade::ApplyBurnAndTransferArrow, MultiShotUpgrade::MissedArrowRetarget);
    case SkillKind::ExplosiveArrow:
        return bits(ExplosiveArrowUpgrade::EightDirectionFragments);
    case SkillKind::RicochetArrow:
        return bits(RicochetArrowUpgrade::FirstRicochetBranchChain,
                    RicochetArrowUpgrade::ApplyBleedAndExtendRicochets,
                    RicochetArrowUpgrade::ApplyAndCopyBurnToNextTarget);
    case SkillKind::RetreatShot:
        return bits(RetreatShotUpgrade::ApplyBleedAndTrackingArrow);
    default:
        return 0;
    }
}

}
