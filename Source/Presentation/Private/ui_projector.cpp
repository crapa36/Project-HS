#include <hs/presentation/ui_projection.hpp>
#include <hs/presentation/ui_layout.hpp>
#include <hs/render_data/render_snapshot_storage.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace hs { namespace {
constexpr Tick kTicksPerSecond = 60;
constexpr Tick kWaveNoticeLead = 5 * kTicksPerSecond;
constexpr std::size_t kHudRelicCount = 3, kResultRelicCount = 4;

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
static_assert([] {
    for (const auto description : skill_descriptions)
        if (description.empty() || description.size() > 430) return false;
    for (const auto &skill : skill_upgrade_descriptions)
        for (const auto description : skill)
            if (description.empty() || description.size() > 400) return false;
    return true;
}(), "Card descriptions must fit the UTF-8 UI text buffer.");

[[nodiscard]] constexpr bool Contains(std::uint32_t mask, std::size_t index) noexcept
{
    return (mask >> index & 1u) != 0;
}
[[nodiscard]] float Seconds(Tick ticks) noexcept { return static_cast<float>(ticks) / kTicksPerSecond; }
[[nodiscard]] std::string KeyName(std::uint16_t key)
{
    if ((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z'))
        return std::string(1, static_cast<char>(key));
    if (key >= 0x70 && key <= 0x87) return std::format("F{}", key - 0x6F);
    return std::format("VK {}", key);
}

[[nodiscard]] std::optional<UiHudFacts::Wave> CaptureWave(const TickReadView &model)
{
    const auto now = model.session.growth_ticks;
    for (const auto &wave : model.waves)
    {
        if (now < wave.start && wave.start - now <= kWaveNoticeLead)
            return UiHudFacts::Wave{false, (wave.start - now + kTicksPerSecond - 1) / kTicksPerSecond};
        if (now >= wave.start && now < wave.start + wave.duration) return UiHudFacts::Wave{true, 0};
    }
    return {};
}

[[nodiscard]] std::vector<UiHudFacts::Boss> CaptureBosses(const TickReadView &model)
{
    if (!model.session.boss_count) return {};
    struct Living { UiHudFacts::Boss shown; Tick spawned{}; };
    std::vector<Living> living;
    for (const auto &enemy : model.enemies)
        if (enemy.boss && !enemy.dead)
            living.push_back({{*enemy.boss, enemy.health, enemy.max_health}, enemy.spawned_tick});
    std::ranges::stable_sort(living, [](const Living &left, const Living &right) {
        const auto left_final = left.shown.kind == BossKind::Final;
        const auto right_final = right.shown.kind == BossKind::Final;
        return left_final != right_final ? left_final : left.spawned < right.spawned;
    });
    std::vector<UiHudFacts::Boss> bosses;
    for (const auto &boss : living) bosses.push_back(boss.shown);
    return bosses;
}

[[nodiscard]] UiHudFacts CaptureHud(const TickReadView &model, const SettingsData &settings)
{
    const auto &probe = model.session;
    UiHudFacts hud{
        .level = probe.level, .normal_enemy_count = probe.normal_enemy_count,
        .elapsed_seconds = (probe.final_boss_spawned ? probe.boss_fight_ticks : probe.growth_ticks) / kTicksPerSecond,
        .health = probe.health, .max_health = probe.max_health,
        .experience = probe.experience, .experience_to_next = probe.experience_to_next,
        .basic_attack_level = probe.skill_levels[0], .relic_mask = probe.relic_mask,
        .wave = CaptureWave(model), .bosses = CaptureBosses(model)};
    for (std::size_t slot = 0; slot < hud.slots.size(); ++slot)
    {
        auto &shown = hud.slots[slot];
        shown.key = settings.skill_virtual_keys[slot];
        shown.skill = model.player.loadout[slot];
        if (shown.skill == SkillKind::Count) continue;
        const auto skill = static_cast<std::size_t>(shown.skill);
        shown.level = probe.skill_levels[skill];
        shown.cooldown_seconds = std::format("{:.1f}", Seconds(probe.cooldown_ticks[skill - 1]));
    }
    return hud;
}

[[nodiscard]] UiSettingsFacts CaptureSettings(const PresentationUiState &ui, const SettingsData &settings,
                                              std::uint8_t pending_rebind_slot)
{
    UiSettingsFacts facts{ui.settings_group, ui.settings_page, std::nullopt};
    if (ui.settings_group < ui_layout::kSoundAndControlsGroup) return facts;
    auto &sound = facts.sound_and_controls.emplace();
    const std::array values{settings.master_volume, settings.bgm_volume, settings.sfx_volume,
                            settings.ui_volume, settings.screen_overlay_intensity};
    for (std::size_t row = 0; row < values.size(); ++row)
        sound.percentages[row] = {std::lround(values[row] * 100), values[row] > 0, values[row] < 1};
    sound.skill_keys = settings.skill_virtual_keys;
    sound.pending_rebind_slot = pending_rebind_slot;
    return facts;
}

[[nodiscard]] UiSelectionFacts CaptureSelection(const SessionProbe &probe)
{
    const bool relics = probe.phase == SessionPhase::RelicSelection;
    return {relics, {probe.cards.begin(), probe.cards.begin() + probe.card_count},
            relics ? probe.relic_rerolls_remaining : probe.level_rerolls_remaining};
}

[[nodiscard]] UiCharacterOverviewFacts CaptureCharacterOverview(const TickReadView &model)
{
    const auto &probe = model.session;
    UiCharacterOverviewFacts facts{
        .level = probe.level, .health = probe.health, .max_health = probe.max_health,
        .basic_attack_damage = model.skills[0].displayed_damage,
        .attack = std::format("{:.1f}", model.effective_attack),
        .attack_speed = std::format("{:.3f}", model.effective_attack_speed),
        .move_speed = std::format("{:.2f}", model.effective_move_speed),
        .cooldown_reduction_percent = std::format("{:.0f}", probe.effective_cooldown_reduction * 100.0f),
        .magnet_radius = std::format("{:.1f}", model.effective_magnet_radius),
        .stat_points = probe.stat_points, .damage_dealt = probe.damage_dealt,
        .direct_damage = model.summary.direct_damage, .derived_damage = model.summary.derived_damage,
        .damage_over_time = model.summary.damage_over_time, .damage_taken = probe.damage_taken,
        .healing = probe.healing, .kills = probe.kills};
    for (std::size_t skill = 0; skill < kCombatSkillCount; ++skill)
        if (probe.skill_levels[skill] != 0 || probe.damage_by_skill[skill] != 0)
            facts.skill_damage.push_back({skill, probe.damage_by_skill[skill]});
    return facts;
}

[[nodiscard]] UiPager CapturePager(const SessionProbe &probe, const PresentationUiState &ui)
{
    const auto count = CharacterDetailsPageCount(probe, ui);
    return {std::min<std::size_t>(ui.character_details_page, count - 1), count};
}

[[nodiscard]] std::string SkillParameters(const TickReadView &model, std::size_t skill)
{
    const auto &definition = model.skills[skill];
    auto text = skill == 0
        ? std::format("1발 피해 {}  ·  공격속도 {:.3f}회/초  ·  사거리 {:.1f}m",
                      definition.displayed_damage, model.effective_attack_speed, definition.effective_range)
        : std::format("표기 피해 {}  ·  쿨타임 {:.2f}초  ·  사거리 {:.1f}m",
                      definition.displayed_damage, Seconds(definition.effective_cooldown), definition.effective_range);
    if (definition.area_radius > 0.0f) text += std::format("  ·  범위 {:.1f}m", definition.area_radius);
    if (definition.duration > 0) text += std::format("  ·  지속 {:.1f}초", Seconds(definition.duration));
    if (definition.projectile_count > 1) text += std::format("  ·  발사 {}개", definition.projectile_count);
    if (definition.pierce_count > 0) text += std::format("  ·  추가 관통 {}", definition.pierce_count);
    return text;
}

[[nodiscard]] UiCharacterSkillsFacts CaptureCharacterSkills(const TickReadView &model,
    const PresentationUiState &ui, const SettingsData &settings)
{
    const auto &probe = model.session;
    auto selected = std::min<std::size_t>(ui.selected_character_skill, kCombatSkillCount - 1);
    if (probe.skill_levels[selected] == 0) selected = 0;
    UiCharacterSkillsFacts facts{
        .pager = CapturePager(probe, ui), .selected_skill = selected,
        .loadout_source_slot = ui.loadout_source_slot, .skill_levels = probe.skill_levels,
        .skill_keys = settings.skill_virtual_keys, .loadout = probe.skill_loadout,
        .parameters = SkillParameters(model, selected), .damage = probe.damage_by_skill[selected]};
    std::size_t ordinal{};
    for (std::size_t upgrade = 0; upgrade < kUpgradeCount; ++upgrade)
        if (Contains(probe.upgrade_masks[selected], upgrade) &&
            ordinal++ / kCharacterUpgradesPerPage == facts.pager.page)
            facts.page_upgrades.push_back({upgrade, model.summary.upgrade_damage[selected][upgrade]});
    return facts;
}

[[nodiscard]] UiRelicUse CaptureRelicUse(const TickReadView &model, std::size_t relic)
{
    return {relic, model.summary.relic_triggers[relic], model.summary.relic_damage[relic],
            model.summary.relic_kills[relic], {}};
}

[[nodiscard]] std::string RelicUtility(const TickReadView &model, std::size_t relic)
{
    const auto effect = [&](UpgradeEffectMetric metric) {
        return model.summary.relic_effects[relic][static_cast<std::size_t>(metric)];
    };
    const auto cooldown = effect(UpgradeEffectMetric::CooldownTicksSaved);
    const auto prevented = effect(UpgradeEffectMetric::DamagePrevented);
    const auto healing = effect(UpgradeEffectMetric::Healing);
    std::string text;
    if (cooldown > 0) text += std::format(" · 쿨감 {:.1f}초", static_cast<double>(cooldown) / kTicksPerSecond);
    if (prevented > 0) text += std::format(" · 방어 {}", prevented);
    if (healing > 0) text += std::format(" · 회복 {}", healing);
    return text;
}

[[nodiscard]] UiCharacterRelicsFacts CaptureCharacterRelics(const TickReadView &model,
                                                            const PresentationUiState &ui)
{
    UiCharacterRelicsFacts facts{CapturePager(model.session, ui), {}};
    std::size_t ordinal{};
    for (std::size_t relic = 0; relic < kRelicCount; ++relic)
        if (Contains(model.session.relic_mask, relic) &&
            ordinal++ / kCharacterRelicsPerPage == facts.pager.page)
        {
            auto use = CaptureRelicUse(model, relic);
            use.utility = RelicUtility(model, relic);
            facts.page_relics.push_back(std::move(use));
        }
    return facts;
}

[[nodiscard]] UiResultFacts CaptureResult(const TickReadView &model)
{
    const auto &probe = model.session;
    UiResultFacts facts{
        .victory = probe.phase == SessionPhase::Victory, .level = probe.level, .kills = probe.kills,
        .boss_fight_seconds = probe.boss_fight_ticks / kTicksPerSecond,
        .damage_dealt = probe.damage_dealt, .damage_taken = probe.damage_taken, .healing = probe.healing,
        .damage_by_skill = probe.damage_by_skill, .relic_count = std::popcount(probe.relic_mask),
        .stat_points = probe.stat_points, .seed = model.seed};
    const auto add_skill = [&](SkillKind skill) {
        const auto index = static_cast<std::size_t>(skill);
        facts.build.push_back({index, probe.skill_levels[index], std::popcount(probe.upgrade_masks[index])});
    };
    add_skill(SkillKind::BasicAttack);
    for (const auto skill : probe.skill_loadout) if (skill != SkillKind::Count) add_skill(skill);
    for (std::size_t relic = 0; relic < kRelicCount && facts.shown_relics.size() < kResultRelicCount; ++relic)
        if (Contains(probe.relic_mask, relic)) facts.shown_relics.push_back(CaptureRelicUse(model, relic));
    return facts;
}

[[nodiscard]] UiScreenFacts CaptureScreen(const TickReadView &model, const PresentationUiState &ui,
    const SettingsData &settings, std::uint8_t pending_rebind_slot)
{
    const auto &probe = model.session;
    switch (probe.phase)
    {
    case SessionPhase::MainMenu:
        if (ui.page == UiPage::Collection)
            return UiCollectionFacts{std::min<std::size_t>(ui.selected_collection_skill, kCombatSkillCount - 1)};
        if (ui.page == UiPage::MainMenuSettings || ui.page == UiPage::PauseSettings)
            return CaptureSettings(ui, settings, pending_rebind_slot);
        return UiMainMenuFacts{};
    case SessionPhase::Paused:
        switch (ui.page)
        {
        case UiPage::Root: return UiPauseMenuFacts{};
        case UiPage::PauseSettings: return CaptureSettings(ui, settings, pending_rebind_slot);
        case UiPage::CharacterOverview: return CaptureCharacterOverview(model);
        case UiPage::CharacterSkills: return CaptureCharacterSkills(model, ui, settings);
        case UiPage::CharacterStats: return CaptureCharacterRelics(model, ui);
        case UiPage::Collection: case UiPage::MainMenuSettings: return {};
        }
        return {};
    case SessionPhase::CardSelection: case SessionPhase::RelicSelection: return CaptureSelection(probe);
    case SessionPhase::StatAllocation:
        return UiStatAllocationFacts{probe.pending_stat_points, probe.stat_points};
    case SessionPhase::Victory: case SessionPhase::Defeat: return CaptureResult(model);
    case SessionPhase::Playing: case SessionPhase::QuitRequested: return {};
    }
    return {};
}

[[nodiscard]] bool ScreenHidesHud(const UiScreenFacts &screen) noexcept
{
    return std::holds_alternative<UiMainMenuFacts>(screen) || std::holds_alternative<UiCollectionFacts>(screen) ||
        std::holds_alternative<UiSettingsFacts>(screen) ||
        std::holds_alternative<UiCharacterOverviewFacts>(screen) ||
        std::holds_alternative<UiCharacterSkillsFacts>(screen) ||
        std::holds_alternative<UiCharacterRelicsFacts>(screen);
}

class UiPainter
{
  public:
    UiPainter(const PresentationCatalog &catalog, const GraphicsSettingsUiModel *graphics,
              RenderSnapshotStorage &snapshot) : catalog_(catalog), graphics_(graphics), snapshot_(snapshot) {}

    void DrawTitle() { Text({760, 120, 400, 80}, 0xFFFFFFFFu, "PROJECT HS", 54); }
    void Draw(const UiHudFacts &hud);
    void operator()(std::monostate) {}
    void operator()(const UiMainMenuFacts &);
    void operator()(const UiCollectionFacts &collection);
    void operator()(const UiSettingsFacts &settings);
    void operator()(const UiSelectionFacts &selection);
    void operator()(const UiStatAllocationFacts &allocation);
    void operator()(const UiPauseMenuFacts &);
    void operator()(const UiCharacterOverviewFacts &overview);
    void operator()(const UiCharacterSkillsFacts &skills);
    void operator()(const UiCharacterRelicsFacts &relics);
    void operator()(const UiResultFacts &result);

  private:
    void Add(UiModel::Kind kind, const UiRect &rect, std::uint32_t color, std::string_view text,
             std::uint16_t font = 28, float value = 1.0f)
    {
        UiModel model;
        model.kind = kind;
        model.anchor_pixels = rect.Anchor();
        model.size_pixels = rect.Size();
        model.color_argb = color;
        model.value = value;
        model.font_pixels = font;
        auto byte_count = std::min(text.size(), model.utf8_text.size() - 1);
        while (byte_count < text.size() && byte_count > 0 &&
               (static_cast<unsigned char>(text[byte_count]) & 0xC0u) == 0x80u)
            --byte_count;
        std::memcpy(model.utf8_text.data(), text.data(), byte_count);
        snapshot_.AddUi(model);
    }
    void Panel(const UiRect &rect, std::uint32_t color, std::string_view text = {}, std::uint16_t font = 28)
    { Add(UiModel::Kind::Panel, rect, color, text, font); }
    void Text(const UiRect &rect, std::uint32_t color, std::string_view text, std::uint16_t font = 28)
    { Add(UiModel::Kind::Text, rect, color, text, font); }
    void Button(const UiRect &rect, std::uint32_t color, std::string_view text = {}, std::uint16_t font = 28)
    { Add(UiModel::Kind::Button, rect, color, text, font); }
    // A disabled button is drawn as plain text, so it is not a click target.
    void Button(bool enabled, const UiRect &rect, std::uint32_t color, std::string_view text, std::uint16_t font = 28)
    { Add(enabled ? UiModel::Kind::Button : UiModel::Kind::Text, rect, enabled ? color : 0xFF687080u, text, font); }
    template <class T> void Bar(const UiRect &rect, std::uint32_t color, std::string_view text, T value, T maximum)
    { Add(UiModel::Kind::Bar, rect, color, text, 28, static_cast<float>(value) / static_cast<float>(maximum)); }

    void DrawSettingsRow(std::size_t row, std::string_view label, std::string_view value,
                         std::string_view reason, bool decrease, bool increase);
    void DrawGraphicsRows(const UiSettingsFacts &settings);
    void DrawSoundAndControls(const UiSettingsFacts::SoundAndControls &sound);
    void DrawCharacterFrame(std::size_t tab, const UiPager &pager);
    [[nodiscard]] std::string_view RelicName(std::size_t relic) const { return catalog_.relic_names[relic].data(); }
    [[nodiscard]] std::string_view RelicRule(std::size_t relic) const { return catalog_.relic_rules[relic].data(); }

    const PresentationCatalog &catalog_;
    const GraphicsSettingsUiModel *graphics_;
    RenderSnapshotStorage &snapshot_;
};

void UiPainter::Draw(const UiHudFacts &hud)
{
    Panel({20, 20, 444, 148}, 0x98101419u);
    Text({32, 32, 680, 50}, 0xFFFFFFFFu, std::format("LV {}  {:02}:{:02}  적 {}", hud.level,
        hud.elapsed_seconds / 60, hud.elapsed_seconds % 60, hud.normal_enemy_count));
    Bar({32, 92, 420, 30}, 0xFFC23A33u, std::format("HP {}/{}", hud.health, hud.max_health),
        std::max(hud.health, 0), hud.max_health);
    Bar({32, 132, 420, 22}, 0xFFB98A2Eu, std::format("XP {}/{}", hud.experience, hud.experience_to_next),
        hud.experience, hud.experience_to_next);
    Button({530, 948, 180, 92}, 0xD01B222Bu,
           std::format("LMB\n{} Lv{}", skill_names[0], hud.basic_attack_level), 22);
    for (std::size_t slot = 0; slot < hud.slots.size(); ++slot)
    {
        const auto &shown = hud.slots[slot];
        const bool empty = shown.skill == SkillKind::Count;
        Button({730.0f + static_cast<float>(slot) * 190.0f, 948, 180, 92}, empty ? 0xA8101419u : 0xD01B222Bu,
               empty ? std::format("{}\n-", KeyName(shown.key))
                     : std::format("{}\n{} Lv{}  {}s", KeyName(shown.key),
                                   skill_names[static_cast<std::size_t>(shown.skill)], shown.level,
                                   shown.cooldown_seconds), 20);
    }

    const auto relic_count = static_cast<std::size_t>(std::popcount(hud.relic_mask));
    std::string relic_text = std::format("유물 {}", relic_count);
    std::size_t shown_relics{};
    for (std::size_t relic = 0; relic < kRelicCount && shown_relics < kHudRelicCount; ++relic)
        if (Contains(hud.relic_mask, relic))
        {
            relic_text += std::format("\n{}", RelicName(relic));
            ++shown_relics;
        }
    if (relic_count > shown_relics) relic_text += std::format("  외 {}개", relic_count - shown_relics);
    const auto relic_lines = 1 + static_cast<float>(shown_relics);
    Panel({1'510, 24, 380, 18 + 26 * relic_lines}, 0x98101419u);
    Text({1'530, 32, 340, 4 + 26 * relic_lines}, 0xFFF0D890u, relic_text, 18);

    if (hud.wave)
        Text({610, 180, 700, 64}, hud.wave->started ? 0xFFFF4040u : 0xFFFFA030u,
             hud.wave->started ? "대규모 웨이브 발생"
                               : std::format("대규모 웨이브까지 {}초", hud.wave->seconds_until), 36);

    constexpr std::array<std::string_view, 3> boss_names{"5분 보스", "10분 보스", "최종 보스"};
    for (std::size_t index = 0; index < hud.bosses.size(); ++index)
    {
        const auto &boss = hud.bosses[index];
        Bar({560, 32.0f + static_cast<float>(index) * 46.0f, 800, 38}, 0xFFE04070u,
            std::format("{} {}/{}", boss_names[static_cast<std::size_t>(boss.kind)], boss.health, boss.max_health),
            std::max(boss.health, 0), boss.max_health);
    }
}

void UiPainter::operator()(const UiMainMenuFacts &)
{
    constexpr std::array<std::string_view, ui_layout::kMainMenuButtonCount> labels{"시작", "컬렉션", "설정", "종료"};
    for (std::size_t index = 0; index < labels.size(); ++index)
        Button(ui_layout::MainMenuButton(index), 0xFF34495Eu, labels[index], 34);
}

void UiPainter::operator()(const UiCollectionFacts &collection)
{
    const auto selected = collection.selected_skill;
    Panel({160, 70, 1'600, 930}, 0xD0202430u, "스킬 도감");
    Text({210, 95, 360, 42}, 0xFFFFFFFFu, "스킬 도감", 34);
    for (std::size_t skill = 0; skill < kCombatSkillCount; ++skill)
        Button(ui_layout::CollectionSkill(skill), selected == skill ? 0xFF507098u : 0xFF34495Eu,
               skill_names[skill], 22);
    Text({620, 105, 1'090, 46}, 0xFFFFFFFFu, skill_names[selected], 32);
    Text({620, 160, 1'090, 125}, 0xFFE2E8F0u, skill_descriptions[selected], 22);
    Text({620, 285, 1'090, 35}, 0xFFB8C2D0u, "선택 가능한 강화 8종", 20);
    for (std::size_t upgrade = 0; upgrade < kUpgradeCount; ++upgrade)
        Panel({620.0f + static_cast<float>(upgrade % 2) * 545.0f,
               330.0f + static_cast<float>(upgrade / 2) * 145.0f, 520, 125}, 0xFF2D4058u,
              std::format("강화 {} · {}\n{}", upgrade + 1, skill_upgrade_names[selected][upgrade],
                          skill_upgrade_descriptions[selected][upgrade]), 19);
    Button(ui_layout::kCollectionBack, 0xFF3A5068u, "돌아가기");
}

void UiPainter::DrawSettingsRow(std::size_t row, std::string_view label, std::string_view value,
                                std::string_view reason, bool decrease, bool increase)
{
    const auto top = ui_layout::SettingsRowTop(row);
    Text({230, top, 650, 24}, 0xFFFFFFFFu, label, 21);
    Button(increase, ui_layout::SettingsValue(row), 0xFF2D4058u, value, 19);
    if (!reason.empty()) Text({230, top + 27, 650, 20}, 0xFFB8B8C8u, reason, 14);
    Button(decrease, ui_layout::SettingsDecrease(row), 0xFF34495Eu, "−", 23);
    Button(increase, ui_layout::SettingsIncrease(row), 0xFF34495Eu, "+", 23);
}

void UiPainter::DrawGraphicsRows(const UiSettingsFacts &settings)
{
    const GraphicsSettings defaults;
    const auto &requested = graphics_ ? graphics_->requested : defaults;
    const auto rows = GraphicsSettingsVisibleRows(settings.group, settings.page);
    for (std::size_t row = 0; row < rows.size(); ++row)
    {
        const auto id = rows[row]->id;
        const auto token = GraphicsSettingToken(requested, id);
        const auto find_choice = [&](std::string_view raw) -> const GraphicsUiChoice * {
            if (!graphics_) return nullptr;
            const auto choice = std::ranges::find_if(graphics_->choices, [&](const auto &entry) {
                return entry.setting == id && entry.token == raw;
            });
            return choice == graphics_->choices.end() ? nullptr : &*choice;
        };
        const auto display_value = [&](std::string_view raw) {
            const auto *choice = find_choice(raw);
            return choice && choice->label != raw ? choice->label : GraphicsSettingDisplayValue(id, raw);
        };
        std::string value = display_value(token), reason;
        if (graphics_)
        {
            const auto status = std::ranges::find(graphics_->resolved, id, &GraphicsUiStatus::setting);
            if (status != graphics_->resolved.end())
            {
                if (!graphics_->pending && !status->effective.empty() && status->effective != token)
                    value += " (적용: " + display_value(status->effective) + ")";
                reason = status->reason;
            }
        }
        if (const auto *choice = find_choice(token); choice && !choice->reason.empty() && choice->reason != reason)
        {
            if (!reason.empty()) reason += "; ";
            if (choice->available) reason += "지원됨: ";
            reason += choice->reason;
        }
        DrawSettingsRow(row, GraphicsSettingDisplayLabel(*rows[row]), value, reason,
            NextGraphicsSettingToken(requested, id, -1, graphics_).has_value(),
            NextGraphicsSettingToken(requested, id, 1, graphics_).has_value());
    }
}

void UiPainter::DrawSoundAndControls(const UiSettingsFacts::SoundAndControls &sound)
{
    constexpr std::array<std::string_view, 5> labels{
        "전체 음량", "배경음 음량", "효과음 음량", "UI 음량", "화면 효과 강도"};
    for (std::size_t row = 0; row < labels.size(); ++row)
    {
        const auto &shown = sound.percentages[row];
        DrawSettingsRow(row, labels[row], std::format("{}%", shown.percent), {},
                        shown.can_decrease, shown.can_increase);
    }
    constexpr std::array<std::string_view, kPlayerSkillSlotCount> slots{"Q", "W", "E", "R"};
    for (std::size_t slot = 0; slot < slots.size(); ++slot)
    {
        const bool waiting = sound.pending_rebind_slot == slot;
        Button(ui_layout::SettingsSkillKey(slot), waiting ? 0xFF8A5A30u : 0xFF34495Eu,
               waiting ? std::format("{}: 새 키 입력...", slots[slot])
                       : std::format("{}: {}", slots[slot], KeyName(sound.skill_keys[slot])), 21);
    }
}

void UiPainter::operator()(const UiSettingsFacts &settings)
{
    Panel({190, 140, 1540, 850}, 0xD0202430u);
    Text({210, 142, 300, 26}, 0xFFFFFFFFu, "설정", 22);
    constexpr std::array<std::string_view, ui_layout::kSettingsGroupCount> groups{
        "품질", "화면", "업스케일링", "프레임 생성", "모델·텍스처", "조명", "효과", "소리·조작"};
    for (std::size_t group = 0; group < groups.size(); ++group)
        Button(ui_layout::SettingsGroupTab(group), settings.group == group ? 0xFF806030u : 0xFF34495Eu,
               groups[group], 19);
    if (settings.sound_and_controls) DrawSoundAndControls(*settings.sound_and_controls);
    else DrawGraphicsRows(settings);
    if (graphics_)
        for (std::size_t line = 0; line < graphics_->telemetry_status.size(); ++line)
            if (!graphics_->telemetry_status[line].empty())
                Text({230, 808.0f + static_cast<float>(line) * 19.0f, 1380, 18}, 0xFFB8C2D0u,
                     graphics_->telemetry_status[line], 14);
    Text({230, 868, 1380, 24}, 0xFFE0E0E0u,
         graphics_ ? std::string_view(graphics_->transaction_state) : "렌더러 상태를 확인하는 중입니다", 18);
    Button(ui_layout::kSettingsBack, 0xFF3A5068u, "돌아가기", 23);
    const auto page_count = GraphicsSettingsPageCount(settings.group);
    Text({1050, 913, 180, 32}, 0xFFFFFFFFu,
         std::format("{} / {}", std::min<std::size_t>(settings.page + 1, page_count), page_count), 21);
    Button(ui_layout::kSettingsPreviousPage, 0xFF34495Eu, "이전", 21);
    Button(ui_layout::kSettingsNextPage, 0xFF34495Eu, "다음", 21);
}

void UiPainter::operator()(const UiSelectionFacts &selection)
{
    Panel({300, 160, 1'320, 760}, 0xE0181D28u, selection.relics ? "유물 선택" : "레벨업");
    for (std::size_t index = 0; index < selection.cards.size(); ++index)
    {
        const auto &card = selection.cards[index];
        std::string title, detail;
        std::uint32_t accent = 0xFF78B8FFu;
        switch (card.kind)
        {
        case CardKind::LearnSkill:
            title = std::format("새 스킬 · {}", skill_names[card.subject]);
            detail = skill_descriptions[card.subject];
            break;
        case CardKind::Relic:
            title = std::format("유물 · {}", RelicName(card.subject));
            detail = RelicRule(card.subject);
            accent = 0xFFFFD06Au;
            break;
        case CardKind::BonusStatPoint:
            title = "보너스 · 스탯 포인트 +1";
            detail = "원하는 능력치에 투자할 포인트를 하나 더 얻습니다.";
            accent = 0xFF76E0A0u;
            break;
        default:
            title = std::format("{} · 강화 {}", skill_names[card.subject], static_cast<unsigned>(card.upgrade) + 1);
            detail = std::format("{}\n\n{}", skill_upgrade_names[card.subject][card.upgrade],
                                 skill_upgrade_descriptions[card.subject][card.upgrade]);
            break;
        }
        const auto rect = ui_layout::SelectionCard(index);
        Button(rect, 0xF02A394Cu);
        Text({rect.left + 24, 326, 312, 72}, accent, title, 27);
        Text({rect.left + 24, 420, 312, 240}, 0xFFD7E0ECu, detail, 20);
        Text({rect.left + 24, 674, 312, 24}, 0xFF8190A4u, std::format("클릭하여 선택  ·  {}", index + 1), 15);
    }
    Button(selection.rerolls && !selection.cards.empty(), ui_layout::kSelectionReroll, 0xFF5A4050u,
           std::format("재추첨 {}", selection.rerolls));
}

void UiPainter::operator()(const UiStatAllocationFacts &allocation)
{
    constexpr std::array<std::string_view, kStatCount> stat_names{
        "최대 체력", "이동속도", "공격력", "공격속도", "쿨타임 감소", "자석 반경"};
    Panel({300, 160, 1'320, 760}, 0xE0181D28u, std::format("스탯 배분  남은 포인트 {}", allocation.pending_points));
    for (std::size_t stat = 0; stat < stat_names.size(); ++stat)
        Button(ui_layout::StatButton(stat), 0xFF334A64u,
               std::format("{}\n{}/10", stat_names[stat], allocation.stat_points[stat]));
}

void UiPainter::operator()(const UiPauseMenuFacts &)
{
    Panel({660, 300, 600, 480}, 0xE0181D28u, "일시정지", 38);
    Button(ui_layout::PauseButton(0), 0xFF34495Eu, "계속");
    Button(ui_layout::PauseButton(1), 0xFF34495Eu, "설정");
    Button(ui_layout::PauseButton(2), 0xFF5A4050u, "게임 종료");
    Text({760, 710, 400, 32}, 0xFFB8C2D0u, "Esc: 계속", 20);
}

void UiPainter::DrawCharacterFrame(std::size_t tab, const UiPager &pager)
{
    Panel({260, 80, 1'400, 920}, 0xF0181D28u);
    constexpr std::array<std::string_view, ui_layout::kCharacterTabCount> tabs{"능력치·피해", "스킬·강화", "유물"};
    for (std::size_t index = 0; index < tabs.size(); ++index)
        Button(ui_layout::CharacterTab(index), tab == index ? 0xFF507098u : 0xFF34495Eu, tabs[index], 24);
    Button(ui_layout::kCharacterClose, 0xFF5A4050u, "닫기", 22);
    Text({300, 95, 1'300, 38}, 0xFFFFFFFFu, "캐릭터 정보  ·  Tab 또는 Esc로 닫기", 26);
    if (pager.page_count <= 1) return;
    Text({1050, 952, 180, 32}, 0xFFB8C2D0u, std::format("{} / {}", pager.page + 1, pager.page_count), 20);
    Button(pager.page > 0, ui_layout::kCharacterPreviousPage, 0xFF34495Eu, "이전", 20);
    Button(pager.page + 1 < pager.page_count, ui_layout::kCharacterNextPage, 0xFF34495Eu, "다음", 20);
}

void UiPainter::operator()(const UiCharacterOverviewFacts &overview)
{
    DrawCharacterFrame(0, {});
    Text({350, 235, 570, 470}, 0xFFFFFFFFu, std::format(
        "상세 능력치\n\n"
        "레벨                 {}\n"
        "현재 체력             {} / {}\n"
        "공격력                {}\n"
        "기본 공격 피해        {}\n"
        "기본 공격속도         {}회/초\n"
        "이동속도              {}m/초\n"
        "쿨타임 감소           {}%\n"
        "자석 반경             {}m",
        overview.level, overview.health, overview.max_health, overview.attack, overview.basic_attack_damage,
        overview.attack_speed, overview.move_speed, overview.cooldown_reduction_percent, overview.magnet_radius), 23);
    const auto &points = overview.stat_points;
    Text({350, 725, 570, 160}, 0xFFFFFFFFu, std::format(
        "투자 포인트\n체력 {} · 이동 {} · 공격 {}\n공속 {} · 쿨감 {} · 자석 {}",
        points[0], points[1], points[2], points[3], points[4], points[5]), 23);
    Text({990, 235, 570, 330}, 0xFFFFFFFFu, std::format(
        "현재 전투 기록\n\n총 피해              {}\n직접 피해            {}\n"
        "파생 효과 피해        {}\n지속 피해            {}\n받은 피해            {}\n"
        "회복량                {}\n처치 수              {}",
        overview.damage_dealt, overview.direct_damage, overview.derived_damage, overview.damage_over_time,
        overview.damage_taken, overview.healing, overview.kills), 23);
    Text({990, 585, 570, 42}, 0xFFFFFFFFu, "스킬별 누적 피해", 23);
    for (std::size_t row = 0; row < overview.skill_damage.size(); ++row)
        Text({990, 635.0f + static_cast<float>(row) * 30.0f, 570, 28}, 0xFFE2E8F0u,
             std::format("{}  {}", skill_names[overview.skill_damage[row].skill], overview.skill_damage[row].damage), 20);
}

void UiPainter::operator()(const UiCharacterSkillsFacts &skills)
{
    DrawCharacterFrame(1, skills.pager);
    const auto selected = skills.selected_skill;
    for (std::size_t skill = 0; skill < kCombatSkillCount; ++skill)
        if (skills.skill_levels[skill] != 0)
            Button(ui_layout::CharacterSkill(skill), selected == skill ? 0xFF507098u : 0xFF34495Eu,
                   std::format("{}  Lv{}", skill_names[skill], skills.skill_levels[skill]), 21);
    Text({780, 200, 780, 22}, 0xFFB8C2D0u, "두 슬롯을 차례로 선택하면 스킬을 이동하거나 교환합니다.", 16);
    for (std::size_t slot = 0; slot < skills.loadout.size(); ++slot)
    {
        const auto skill = skills.loadout[slot];
        Button(ui_layout::LoadoutSlot(slot), skills.loadout_source_slot == slot ? 0xFFB87828u : 0xFF34495Eu,
               std::format("{}  {}", KeyName(skills.skill_keys[slot]),
                           skill == SkillKind::Count ? "비어 있음" : skill_names[static_cast<std::size_t>(skill)]), 18);
    }
    Text({780, 285, 780, 58}, 0xFFFFFFFFu, std::format("{}  Lv{}  ·  누적 피해 {}", skill_names[selected],
         skills.skill_levels[selected], skills.damage));
    Text({780, 345, 780, 110}, 0xFFFFFFFFu, skill_descriptions[selected], 22);
    Text({780, 460, 780, 60}, 0xFFFFFFFFu, skills.parameters, 20);
    for (std::size_t index = 0; index < skills.page_upgrades.size(); ++index)
    {
        const auto &[upgrade, damage] = skills.page_upgrades[index];
        const auto x = 780.0f + static_cast<float>(index % 2) * 398.0f;
        const auto y = 530.0f + static_cast<float>(index / 2) * 204.0f;
        Button({x, y, 382, 202}, 0xFF2D4058u);
        Text({x + 14, y + 9, 354, 28}, 0xFF78B8FFu,
             std::format("강화 {} · {}", upgrade + 1, skill_upgrade_names[selected][upgrade]), 18);
        Text({x + 14, y + 37, 354, 24}, 0xFF9CC8FFu, std::format("피해 {}", damage), 16);
        Text({x + 14, y + 62, 354, 132}, 0xFFD7E0ECu, skill_upgrade_descriptions[selected][upgrade], 18);
    }
    if (skills.page_upgrades.empty())
        Text({780, 540, 780, 50}, 0xFFB8C2D0u, "현재 선택한 강화가 없습니다.", 21);
}

void UiPainter::operator()(const UiCharacterRelicsFacts &relics)
{
    DrawCharacterFrame(2, relics.pager);
    for (std::size_t index = 0; index < relics.page_relics.size(); ++index)
    {
        const auto &use = relics.page_relics[index];
        const auto x = 300.0f + static_cast<float>(index % 2) * 660.0f;
        const auto y = 235.0f + static_cast<float>(index / 2) * 342.0f;
        Button({x, y, 620, 320}, 0xFF2D4058u);
        Text({x + 16, y + 12, 588, 30}, 0xFFFFD06Au, RelicName(use.relic), 20);
        Text({x + 16, y + 45, 588, 116}, 0xFF9CC8FFu, std::format("발동 {} · 피해 {} · 킬 {}{}",
             use.triggers, use.damage, use.kills, use.utility), 18);
        Text({x + 16, y + 169, 588, 139}, 0xFFB8C2D0u, RelicRule(use.relic), 18);
    }
    if (relics.page_relics.empty())
        Text({350, 250, 1'200, 80}, 0xFFB8C2D0u, "현재 획득한 유물이 없습니다.", 24);
}

void UiPainter::operator()(const UiResultFacts &result)
{
    Panel({500, 100, 920, 880}, 0xE0181D28u);
    Text({550, 130, 820, 70}, result.victory ? 0xFFFFD06Au : 0xFFFF7070u,
         std::format("{}  레벨 {}  처치 {}  보스전 {:02}:{:02}", result.victory ? "승리" : "패배",
                     result.level, result.kills, result.boss_fight_seconds / 60, result.boss_fight_seconds % 60), 32);
    Text({550, 210, 820, 60}, 0xFFFFFFFFu, std::format("피해 {}  피격 {}  회복 {}",
         result.damage_dealt, result.damage_taken, result.healing));

    std::array<std::pair<std::uint64_t, std::size_t>, kCombatSkillCount> ranking{};
    for (std::size_t skill = 0; skill < ranking.size(); ++skill) ranking[skill] = {result.damage_by_skill[skill], skill};
    std::ranges::stable_sort(ranking, std::greater{}, [](const auto &entry) { return entry.first; });
    std::string damage_table = "전투 피해 통계\n";
    for (const auto &[damage, skill] : ranking)
        if (damage != 0) damage_table += std::format("{}  {}\n", skill_names[skill], damage);
    if (ranking.front().first == 0) damage_table += "기록 없음";
    Text({550, 285, 820, 260}, 0xFFFFFFFFu, damage_table, 23);

    std::string build;
    for (const auto &[skill, level, upgrade_count] : result.build)
        build += std::format("{}{} Lv{} · 강화 {}개", build.empty() ? "" : "\n", skill_names[skill], level, upgrade_count);
    Text({550, 555, 820, 32}, 0xFFFFD06Au, "빌드 요약", 24);
    Text({550, 590, 820, 105}, 0xFFD7E0ECu, build, 18);

    std::string relic_text = std::format("유물 {}개", result.relic_count);
    for (const auto &use : result.shown_relics)
        relic_text += std::format("\n{} · 발동 {} · 피해 {} · 킬 {}", RelicName(use.relic),
                                  use.triggers, use.damage, use.kills);
    if (const auto hidden = result.relic_count - static_cast<int>(result.shown_relics.size()); hidden > 0)
        relic_text += std::format("\n외 {}개", hidden);
    Text({550, 700, 820, 135}, 0xFFD7E0ECu, relic_text, 18);
    const auto &points = result.stat_points;
    Text({550, 840, 820, 45}, 0xFF8190A4u, std::format("스탯 {}/{}/{}/{}/{}/{}  시드 {}",
         points[0], points[1], points[2], points[3], points[4], points[5], result.seed), 25);
    Button(ui_layout::kResultMainMenu, 0xFF34495Eu, "메인 메뉴");
}
}

UiProjectionFacts CaptureUiProjectionFacts(const TickReadView &model, const PresentationUiState &ui,
    const SettingsData &settings, std::uint8_t pending_rebind_slot, std::uint8_t modal_phase, bool input_rejected)
{
    const bool settings_page = ui.page == UiPage::MainMenuSettings || ui.page == UiPage::PauseSettings;
    UiProjectionFacts facts{
        .input_rejected = input_rejected,
        .settings_modal_phase = settings_page ? modal_phase : std::uint8_t{},
        .game_title = model.session.phase == SessionPhase::MainMenu,
        .screen = CaptureScreen(model, ui, settings, pending_rebind_slot)};
    if (!ScreenHidesHud(facts.screen)) facts.hud = CaptureHud(model, settings);
    return facts;
}

void ProjectTickUi(const UiProjectionFacts &facts, const PresentationCatalog &presentation,
                   const GraphicsSettingsUiModel *graphics_ui, RenderSnapshotStorage &snapshot)
{
    UiPainter painter(presentation, graphics_ui, snapshot);
    if (facts.game_title) painter.DrawTitle();
    if (facts.hud) painter.Draw(*facts.hud);
    std::visit(painter, facts.screen);
}
}
