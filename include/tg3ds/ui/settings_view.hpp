#pragma once

#include <cstddef>
#include <cstdint>

#include "tg3ds/model.hpp"
#include "tg3ds/ui/preferences.hpp"

namespace tg3ds::ui {

enum class SettingsItem : std::size_t {
    Account = 0,
    Theme,
    TextSize,
    Depth3D,
    NotificationSound,
    NotificationLed,
    KeepHistory,
    ClearCachedHistory,
    Language,
    PocketMode,
    Count,
};

enum class SettingsConfirmation {
    None,
    Logout,
    ClearHistory,
};

struct SettingsLocalStats {
    std::size_t draft_count = 0;
    std::int64_t draft_bytes = 0;
};

bool settings_item_cycles(SettingsItem item);
void cycle_setting(UiPreferences& preferences, SettingsItem item, int direction);
// Chip labels drawn for a cycling item and the index currently active.
std::vector<std::string> setting_choices(SettingsItem item);
bool settings_outcome(const std::string& status);
std::size_t setting_choice_index(const UiPreferences& preferences, SettingsItem item);
// Chip x-range as drawn: hit-testing must match draw_choice_chips.
std::size_t setting_choice_at(SettingsItem item, float px);
std::int32_t history_retention_days(const UiPreferences& preferences);

void draw_settings_top(const AppModel& model,
                       const UiPreferences& preferences,
                       SettingsItem selected);
void draw_settings_bottom(const AppModel& model,
                          const UiPreferences& preferences,
                          SettingsItem selected,
                          SettingsConfirmation confirmation,
                          std::size_t confirmation_choice,
                          const SettingsLocalStats& local_stats);

}  // namespace tg3ds::ui
