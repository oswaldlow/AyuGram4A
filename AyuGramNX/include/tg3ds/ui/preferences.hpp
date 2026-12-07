#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tg3ds::ui {

enum class ThemePreference : std::uint32_t {
    Dark = 0,
    Light = 1,
};

enum class TextSizePreference : std::uint32_t {
    Small = 0,
    Medium = 1,
    Large = 2,
};

struct UiPreferences {
    ThemePreference theme = ThemePreference::Dark;
    TextSizePreference text_size = TextSizePreference::Medium;
    bool notification_sound = false;
    bool notification_led = false;
    // 0/1/2/3 = 7/30/90 days/forever. Keep everything by default: cache is a
    // product feature on a handheld, not a temporary transport scratchpad.
    std::uint32_t history_retention = 3;
    // 0/1/2/3 = English/Russian/Turkish/German. Only English is exposed until
    // the complete interface translation exists.
    std::uint32_t language = 0;
    // Remain awake in the foreground with the lid closed; not true sleep.
    bool pocket_mode = false;
    // Stereoscopic depth on the top screen. The 3D slider still decides how
    // strong it is; this only says whether the second eye is drawn at all.
    bool depth_3d = true;
};

std::vector<std::uint8_t> serialize_preferences(
    const UiPreferences& preferences);
bool parse_preferences(const std::vector<std::uint8_t>& data,
                       UiPreferences& preferences);
bool load_preferences(const std::string& path, UiPreferences& preferences);
bool save_preferences(const std::string& path,
                      const UiPreferences& preferences);

}  // namespace tg3ds::ui
