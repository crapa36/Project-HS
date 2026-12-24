#include <hs/game_rules/simulation_rules.hpp>

#include <cmath>
#include <limits>

namespace hs
{
bool SimulationRulesHaveSafeProgression(const SimulationRules &rules) noexcept
{
    const auto &p = rules.progression;
    const auto &u = rules.upgrades;
    return p.card_candidate_count >= 1 && p.card_candidate_count <= 3 &&
        p.active_slot_count <= kPlayerSkillSlotCount &&
        static_cast<unsigned>(rules.character_initial.starting_unspent_stat_points) +
            static_cast<unsigned>(p.base_stat_points_per_level) +
            (p.fallback_stat_point_cards ? static_cast<unsigned>(p.fallback_extra_stat_points) : 0u) <=
                std::numeric_limits<std::uint8_t>::max() &&
        rules.relic_drop.maximum_choices_per_box <= 3 &&
        std::isfinite(p.required_xp_base) && p.required_xp_base >= 1.0f &&
        std::isfinite(p.required_xp_linear) && p.required_xp_linear >= 0.0f &&
        std::isfinite(p.required_xp_quadratic) && p.required_xp_quadratic >= 0.0f &&
        u.basic_attack.first_hit_split.projectile_count <= u.basic_attack.first_hit_split.angles_degrees.size() &&
        u.basic_attack.post_active_three_arrow.projectile_count <= u.basic_attack.post_active_three_arrow.angles_degrees.size() &&
        u.piercing_shot.range_end_split.projectile_count <= u.piercing_shot.range_end_split.angles_degrees.size() &&
        u.multishot.original_arrow_first_hit_split.projectile_count_per_original <= u.multishot.original_arrow_first_hit_split.angles_degrees.size() &&
        u.multishot.two_additional_outer_arrows.additional_projectiles <= u.multishot.two_additional_outer_arrows.outer_angles_degrees.size() &&
        u.charged_shot.boss_or_fifth_pierce_split.projectile_count <= u.charged_shot.boss_or_fifth_pierce_split.angles_degrees.size() &&
        u.retreat_shot.replace_with_three_arrows.projectile_count <= u.retreat_shot.replace_with_three_arrows.angles_degrees.size();
}
namespace
{

template <typename... Tags>
constexpr SkillTagMask TagMask(Tags... tags) noexcept
{
    return static_cast<SkillTagMask>((0u | ... | static_cast<unsigned>(tags)));
}

using enum SkillTag;

constexpr std::array<SkillTagMask, kCombatSkillCount> kSkillTags{
    0, 0, 0, 0, 0, 0, 0, TagMask(Slow), 0};

constexpr std::array<std::array<SkillTagMask, kUpgradeCount>, kCombatSkillCount>
    kUpgradeTags{{
        {{0, 0, 0, TagMask(Bleed), TagMask(Burn), TagMask(Slow), 0, 0}},
        {{0, 0, TagMask(Bleed), TagMask(Slow), 0, 0, TagMask(Burn), 0}},
        {{0, 0, 0, 0, TagMask(Bleed), TagMask(Burn), 0, 0}},
        {{0, 0, 0, 0, TagMask(Bleed), 0, TagMask(Burn), 0}},
        {{0, 0, 0, TagMask(Burn), TagMask(Bleed), 0, 0, 0}},
        {{0, 0, TagMask(Bleed), TagMask(Burn), 0, 0, 0, 0}},
        {{0, 0, TagMask(Bleed), TagMask(Burn), 0, TagMask(Slow), 0,
          TagMask(Slow)}},
        {{0, TagMask(Slow), 0, TagMask(Bleed), TagMask(Burn), TagMask(Slow), 0,
          0}},
        {{0, 0, TagMask(Slow), TagMask(Bleed), 0, 0, 0, 0}}
    }};

constexpr std::array<SkillTagMask, kRelicCount> kRelicPrerequisites{
    TagMask(Bleed), TagMask(Burn), 0, TagMask(Bleed, Burn),
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, TagMask(Slow), 0, 0, 0, 0, 0, 0};

}

SkillTagMask SkillTags(SkillKind skill) noexcept
{
    const auto index = static_cast<std::size_t>(skill);
    return index < kSkillTags.size() ? kSkillTags[index] : 0;
}

SkillTagMask UpgradeTags(SkillKind skill, std::uint8_t zero_based_upgrade) noexcept
{
    const auto skill_index = static_cast<std::size_t>(skill);
    return skill_index < kUpgradeTags.size() &&
                   zero_based_upgrade < kUpgradeTags[skill_index].size()
               ? kUpgradeTags[skill_index][zero_based_upgrade]
               : 0;
}

SkillTagMask RelicPrerequisiteTags(RelicKind relic) noexcept
{
    const auto index = static_cast<std::size_t>(relic);
    return index < kRelicPrerequisites.size() ? kRelicPrerequisites[index] : 0;
}

}
