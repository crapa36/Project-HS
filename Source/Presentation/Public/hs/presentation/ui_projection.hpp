#pragma once

#include <hs/game_domain/tick_read_view.hpp>
#include <hs/presentation/presentation_catalog.hpp>
#include <hs/presentation/projector.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace hs
{
class RenderSnapshotStorage;

// Everything the UI shows for one tick, already rounded to what is displayed.
// Two equal values draw the same screen, so a prepared screen is reused by comparing them.
// Relic texts come from PresentationCatalog, which is fixed for the whole process.
struct UiHudFacts
{
    struct SkillSlot
    {
        std::uint16_t key{};
        SkillKind skill{SkillKind::Count};
        std::uint8_t level{};
        std::string cooldown_seconds;
        bool operator==(const SkillSlot &) const = default;
    };
    struct Wave
    {
        bool started{};
        Tick seconds_until{};
        bool operator==(const Wave &) const = default;
    };
    struct Boss
    {
        BossKind kind{};
        std::int32_t health{}, max_health{};
        bool operator==(const Boss &) const = default;
    };
    std::uint32_t level{}, normal_enemy_count{};
    Tick elapsed_seconds{};
    std::int32_t health{}, max_health{};
    std::uint32_t experience{}, experience_to_next{};
    std::uint8_t basic_attack_level{};
    std::array<SkillSlot, kPlayerSkillSlotCount> slots{};
    RelicMask relic_mask{};
    std::optional<Wave> wave;
    std::vector<Boss> bosses;
    bool operator==(const UiHudFacts &) const = default;
};

struct UiMainMenuFacts
{
    bool operator==(const UiMainMenuFacts &) const = default;
};

struct UiCollectionFacts
{
    std::size_t selected_skill{};
    bool operator==(const UiCollectionFacts &) const = default;
};

// Graphics rows are drawn from GraphicsSettingsUiModel, which is compared by identity.
struct UiSettingsFacts
{
    struct Percentage
    {
        long percent{};
        bool can_decrease{}, can_increase{};
        bool operator==(const Percentage &) const = default;
    };
    struct SoundAndControls
    {
        std::array<Percentage, 5> percentages{};
        std::array<std::uint16_t, kPlayerSkillSlotCount> skill_keys{};
        std::uint8_t pending_rebind_slot{0xFF};
        bool operator==(const SoundAndControls &) const = default;
    };
    std::uint8_t group{}, page{};
    std::optional<SoundAndControls> sound_and_controls;
    bool operator==(const UiSettingsFacts &) const = default;
};

struct UiSelectionFacts
{
    bool relics{};
    std::vector<CardView> cards;
    std::uint8_t rerolls{};
    bool operator==(const UiSelectionFacts &) const = default;
};

struct UiStatAllocationFacts
{
    std::uint8_t pending_points{};
    std::array<std::uint8_t, kStatCount> stat_points{};
    bool operator==(const UiStatAllocationFacts &) const = default;
};

struct UiPauseMenuFacts
{
    bool operator==(const UiPauseMenuFacts &) const = default;
};

struct UiRelicUse
{
    std::size_t relic{};
    std::uint64_t triggers{}, damage{}, kills{};
    std::string utility;
    bool operator==(const UiRelicUse &) const = default;
};

struct UiPager
{
    std::size_t page{}, page_count{1};
    bool operator==(const UiPager &) const = default;
};

struct UiCharacterOverviewFacts
{
    struct SkillDamage
    {
        std::size_t skill{};
        std::uint64_t damage{};
        bool operator==(const SkillDamage &) const = default;
    };
    std::uint32_t level{};
    std::int32_t health{}, max_health{}, basic_attack_damage{};
    std::string attack, attack_speed, move_speed, cooldown_reduction_percent, magnet_radius;
    std::array<std::uint8_t, kStatCount> stat_points{};
    std::uint64_t damage_dealt{}, direct_damage{}, derived_damage{}, damage_over_time{};
    std::uint64_t damage_taken{}, healing{};
    std::uint32_t kills{};
    std::vector<SkillDamage> skill_damage;
    bool operator==(const UiCharacterOverviewFacts &) const = default;
};

struct UiCharacterSkillsFacts
{
    struct Upgrade
    {
        std::size_t upgrade{};
        std::uint64_t damage{};
        bool operator==(const Upgrade &) const = default;
    };
    UiPager pager;
    std::size_t selected_skill{};
    std::uint8_t loadout_source_slot{0xFF};
    std::array<std::uint8_t, kCombatSkillCount> skill_levels{};
    std::array<std::uint16_t, kPlayerSkillSlotCount> skill_keys{};
    std::array<SkillKind, kPlayerSkillSlotCount> loadout{};
    std::string parameters;
    std::uint64_t damage{};
    std::vector<Upgrade> page_upgrades;
    bool operator==(const UiCharacterSkillsFacts &) const = default;
};

struct UiCharacterRelicsFacts
{
    UiPager pager;
    std::vector<UiRelicUse> page_relics;
    bool operator==(const UiCharacterRelicsFacts &) const = default;
};

struct UiResultFacts
{
    struct SkillBuild
    {
        std::size_t skill{};
        std::uint8_t level{};
        int upgrade_count{};
        bool operator==(const SkillBuild &) const = default;
    };
    bool victory{};
    std::uint32_t level{}, kills{};
    Tick boss_fight_seconds{};
    std::uint64_t damage_dealt{}, damage_taken{}, healing{};
    std::array<std::uint64_t, kCombatSkillCount> damage_by_skill{};
    std::vector<SkillBuild> build;
    int relic_count{};
    std::vector<UiRelicUse> shown_relics;
    std::array<std::uint8_t, kStatCount> stat_points{};
    std::uint64_t seed{};
    bool operator==(const UiResultFacts &) const = default;
};

using UiScreenFacts = std::variant<std::monostate, UiMainMenuFacts, UiCollectionFacts, UiSettingsFacts,
    UiSelectionFacts, UiStatAllocationFacts, UiPauseMenuFacts, UiCharacterOverviewFacts,
    UiCharacterSkillsFacts, UiCharacterRelicsFacts, UiResultFacts>;

struct UiProjectionFacts
{
    bool input_rejected{};
    std::uint8_t settings_modal_phase{};
    bool game_title{};
    std::optional<UiHudFacts> hud;
    UiScreenFacts screen;
    bool operator==(const UiProjectionFacts &) const = default;
};

[[nodiscard]] UiProjectionFacts CaptureUiProjectionFacts(const TickReadView &model,
    const PresentationUiState &ui, const SettingsData &settings,
    std::uint8_t pending_rebind_slot = 0xFF, std::uint8_t modal_phase = 0, bool input_rejected = false);
void ProjectTickUi(const UiProjectionFacts &facts, const PresentationCatalog &presentation,
    const GraphicsSettingsUiModel *graphics_ui, RenderSnapshotStorage &snapshot);

}
