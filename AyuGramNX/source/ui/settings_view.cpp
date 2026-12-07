#include "tg3ds/ui/settings_view.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include <citro2d.h>

#include "tg3ds/mtproto/tl_schema_table.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/version.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

constexpr std::array<const char*, static_cast<std::size_t>(SettingsItem::Count)>
    kLabels = {"Account", "Theme", "Text size", "3D depth", "Notification sound",
               "Notification LED", "Keep history", "Clear cached history",
               "Language", "Pocket mode"};

SettingsItem item_at(std::size_t index) {
    return static_cast<SettingsItem>(std::min(
        index, static_cast<std::size_t>(SettingsItem::Count) - 1));
}

std::string format_bytes(std::int64_t bytes) {
    if (bytes <= 0) return "Empty";
    if (bytes < 1024) return std::to_string(bytes) + " B";
    if (bytes < 1024 * 1024) {
        return std::to_string((bytes + 512) / 1024) + " KB";
    }
    const std::int64_t tenths =
        (bytes * 10 + 512 * 1024) / (1024 * 1024);
    return std::to_string(tenths / 10) + "." +
           std::to_string(tenths % 10) + " MB";
}

std::string mask_phone(const std::string& phone) {
    if (phone.empty()) return {};
    std::string result;
    std::size_t digit_count = 0;
    for (const char character : phone) {
        if (character >= '0' && character <= '9') ++digit_count;
    }
    std::size_t seen = 0;
    for (const char character : phone) {
        if (character < '0' || character > '9') {
            result.push_back(character);
            continue;
        }
        ++seen;
        if (seen <= 2 || seen + 4 > digit_count) {
            result.push_back(character);
        } else {
            result += "•";
        }
    }
    return result;
}

const char* theme_value(const UiPreferences& preferences) {
    return preferences.theme == ThemePreference::Light ? "Light" : "Dark";
}

const char* text_size_value(const UiPreferences& preferences) {
    switch (preferences.text_size) {
        case TextSizePreference::Small: return "Small";
        case TextSizePreference::Large: return "Large";
        case TextSizePreference::Medium: return "Medium";
    }
    return "Medium";
}

const char* retention_value(const UiPreferences& preferences) {
    constexpr std::array<const char*, 4> values = {
        "7 days", "30 days", "90 days", "Forever"};
    return values[std::min<std::size_t>(preferences.history_retention,
                                        values.size() - 1)];
}

std::string account_value(const AppModel& model) {
    const std::string phone = mask_phone(model.account_phone);
    if (!phone.empty()) return phone;
    return model.account_id > 0 ? "Connected" : "Not connected";
}

std::string row_value(SettingsItem item, const AppModel& model,
                      const UiPreferences& preferences) {
    switch (item) {
        case SettingsItem::Account: return account_value(model);
        case SettingsItem::Theme: return theme_value(preferences);
        case SettingsItem::TextSize: return text_size_value(preferences);
        case SettingsItem::Depth3D: return preferences.depth_3d ? "On" : "Off";
        case SettingsItem::NotificationSound: return preferences.notification_sound ? "On" : "Off";
        case SettingsItem::NotificationLed: return preferences.notification_led ? "On" : "Off";
        case SettingsItem::PocketMode: return preferences.pocket_mode ? "On" : "Off";
        case SettingsItem::KeepHistory: return retention_value(preferences);
        case SettingsItem::ClearCachedHistory:
            return format_bytes(model.dialog_cache_bytes +
                                model.media_cache_bytes);
        case SettingsItem::Language: return "English";
        case SettingsItem::Count: break;
    }
    return {};
}

std::string description(SettingsItem item) {
    switch (item) {
        case SettingsItem::Account:
            return "This account is connected separately on this console. Log out only after Telegram confirms it.";
        case SettingsItem::Theme:
            return "Dark is easier on the 3DS panel. Light follows the system-menu contrast.";
        case SettingsItem::TextSize:
            return "Small, medium or large readable type. Message text never shrinks to fit a bubble.";
        case SettingsItem::Depth3D:
            return "Chats gain real depth on the top screen: use the 3D slider to set how much. Off keeps the screen flat.";
        case SettingsItem::NotificationSound:
            return "A short sound for new messages while Telegram is open. Silent and muted chats stay quiet.";
        case SettingsItem::NotificationLed:
            return "A brief notification light for new messages while Telegram is open. Muted chats stay quiet.";
        case SettingsItem::PocketMode:
            return "Keeps Telegram awake with the lid closed. Uses more battery. HOME and sleep pause Telegram.";
        case SettingsItem::KeepHistory:
            return "Older cached messages are removed locally and download again when you scroll up.";
        case SettingsItem::ClearCachedHistory:
            return "Remove downloaded history and media. The account, drafts, pending send and Telegram chats remain.";
        case SettingsItem::Language:
            return "The current interface is English. Chat text is always shown in its original language.";
        case SettingsItem::Count: break;
    }
    return {};
}

void draw_button(float x, float y, float width, const std::string& label,
                 bool danger, bool focused) {
    const u32 fill = danger ? r::color::failed : r::color::panel_high;
    if (focused) {
        r::outlined(x, y, width, 40, 20, r::color::blue, fill, 2);
    } else {
        r::rounded(x, y, width, 40, 20, fill);
    }
    r::centered(x + width / 2, y + 12, r::type::body,
                danger ? r::color::danger : r::color::ink, label, width - 12);
}

// Same band and the same 40 px height as draw_button: the chips are the
// action on their rows, they are tapped, and 30 px was both under the target
// size and out of line with the buttons on the neighbouring rows. The touch
// test in handle_settings_input reads 169..209, which is now exactly what is
// painted rather than eight pixels of dead ground above the chip.
void draw_choice_chips(const std::vector<std::string>& values,
                       std::size_t active) {
    float x = 12;
    for (std::size_t index = 0; index < values.size(); ++index) {
        const float width = std::max(
            54.0f, r::text_width(r::type::body, values[index]) + 24.0f);
        r::rounded(x, 169, width, 40, 20,
                   index == active ? r::color::blue : r::color::panel_high);
        r::centered(x + width / 2, 181, r::type::body,
                    index == active ? r::color::white : r::color::muted,
                    values[index], width - 10);
        x += width + 7;
    }
}

}  // namespace

bool settings_item_cycles(SettingsItem item) {
    return item == SettingsItem::Theme || item == SettingsItem::TextSize ||
           item == SettingsItem::Depth3D || item == SettingsItem::KeepHistory ||
           item == SettingsItem::NotificationSound ||
           item == SettingsItem::NotificationLed || item == SettingsItem::PocketMode;
}

void cycle_setting(UiPreferences& preferences, SettingsItem item,
                   int direction) {
    const auto cycle = [direction](std::uint32_t value,
                                   std::uint32_t count) {
        const int next = static_cast<int>(value) + (direction < 0 ? -1 : 1);
        return static_cast<std::uint32_t>((next + static_cast<int>(count)) %
                                          static_cast<int>(count));
    };
    if (item == SettingsItem::Theme) {
        preferences.theme = static_cast<ThemePreference>(
            cycle(static_cast<std::uint32_t>(preferences.theme), 2));
    } else if (item == SettingsItem::TextSize) {
        preferences.text_size = static_cast<TextSizePreference>(
            cycle(static_cast<std::uint32_t>(preferences.text_size), 3));
    } else if (item == SettingsItem::KeepHistory) {
        // Never wrap: Right from "Forever" must not land on "7 days" and
        // silently delete months of cached history.
        const int next = static_cast<int>(preferences.history_retention) + (direction < 0 ? -1 : 1);
        preferences.history_retention = static_cast<std::uint32_t>(std::clamp(next, 0, 3));
    } else if (item == SettingsItem::Depth3D) {
        preferences.depth_3d = !preferences.depth_3d;
    } else if (item == SettingsItem::NotificationSound) {
        preferences.notification_sound = !preferences.notification_sound;
    } else if (item == SettingsItem::NotificationLed) {
        preferences.notification_led = !preferences.notification_led;
    } else if (item == SettingsItem::PocketMode) {
        preferences.pocket_mode = !preferences.pocket_mode;
    }
}

// Controller outcomes of settings actions that the user must see; anything
// else in model.status is connection chatter and stays off this screen.
bool settings_outcome(const std::string& status) {
    static const char* const outcomes[] = {"Could not log out", "Message still sending",
                                           "Cache cleared", "Could not clear cache",
                                           "Local history updated", "Could not update"};
    for (const char* prefix : outcomes)
        if (status.rfind(prefix, 0) == 0) return true;
    return false;
}

std::vector<std::string> setting_choices(SettingsItem item) {
    switch (item) {
        case SettingsItem::Theme: return {"Dark", "Light"};
        case SettingsItem::TextSize: return {"Small", "Medium", "Large"};
        case SettingsItem::KeepHistory: return {"7d", "30d", "90d", "Forever"};
        case SettingsItem::Depth3D:
        case SettingsItem::NotificationSound:
        case SettingsItem::NotificationLed:
        case SettingsItem::PocketMode: return {"Off", "On"};
        default: return {};
    }
}

std::size_t setting_choice_index(const UiPreferences& preferences, SettingsItem item) {
    switch (item) {
        case SettingsItem::Theme: return static_cast<std::size_t>(preferences.theme);
        case SettingsItem::TextSize: return static_cast<std::size_t>(preferences.text_size);
        case SettingsItem::KeepHistory: return std::min<std::size_t>(preferences.history_retention, 3);
        case SettingsItem::Depth3D: return preferences.depth_3d ? 1 : 0;
        case SettingsItem::NotificationSound: return preferences.notification_sound ? 1 : 0;
        case SettingsItem::NotificationLed: return preferences.notification_led ? 1 : 0;
        case SettingsItem::PocketMode: return preferences.pocket_mode ? 1 : 0;
        default: return 0;
    }
}

std::size_t setting_choice_at(SettingsItem item, float px) {
    const auto values = setting_choices(item);
    float x = 12;
    for (std::size_t index = 0; index < values.size(); ++index) {
        const float width = std::max(54.0f, r::text_width(r::type::body, values[index]) + 24.0f);
        if (px >= x && px < x + width) return index;
        x += width + 7;
    }
    return values.size();
}

std::int32_t history_retention_days(const UiPreferences& preferences) {
    constexpr std::array<std::int32_t, 4> values = {7, 30, 90, 0};
    return values[std::min<std::size_t>(preferences.history_retention,
                                        values.size() - 1)];
}

void draw_settings_top(const AppModel& model,
                       const UiPreferences& preferences,
                       SettingsItem selected) {
    r::begin_top();
    r::line(10, 1, r::type::title, r::color::ink, "Settings", 220);
    r::status_pill((r::surface_width() - 10), 2, model);
    const std::size_t selected_index = static_cast<std::size_t>(selected);
    constexpr std::size_t kVisible = 8;
    const std::size_t total = static_cast<std::size_t>(SettingsItem::Count);
    const std::size_t first = selected_index >= kVisible ? selected_index - (kVisible - 1) : 0;
    // Ten settings on an eight-row screen scrolled with nothing to say so.
    if (total > kVisible) {
        const float track = 26.0f * kVisible;
        const float thumb = std::max(14.0f, track * kVisible / total);
        r::rounded(396, 22, 2, track, 1, r::color::faint);
        r::rounded(396, 22 + (track - thumb) * first / (total - kVisible), 2, thumb, 1,
                   r::color::blue);
    }
    for (std::size_t index = first;
         index < std::min(first + kVisible, total); ++index) {
        const float y = 22.0f + (index - first) * 26.0f;
        const SettingsItem item = item_at(index);
        if (index == selected_index) {
            r::rounded(6, y, (r::surface_width() - 12), 25, 7, r::color::panel_high);
            r::focus_rail(7, y + 3, 19);
        }
        const bool unavailable = item == SettingsItem::Language;
        r::line(14, y + 6, r::type::secondary,
                unavailable ? r::color::dim : r::color::ink,
                kLabels[index], 220);
        r::line(386, y + 6, r::type::meta, r::color::dim,
                row_value(item, model, preferences), 145, C2D_AlignRight);
    }
}

void draw_settings_bottom(const AppModel& model,
                          const UiPreferences& preferences,
                          SettingsItem selected,
                          SettingsConfirmation confirmation,
                          std::size_t confirmation_choice,
                          const SettingsLocalStats& local_stats) {
    r::begin_bottom();
    if (confirmation != SettingsConfirmation::None) {
        const bool logout = confirmation == SettingsConfirmation::Logout;
        r::line(12, 14, r::type::title, r::color::ink,
                logout ? "Log out of Telegram?" : "Clear cached history?",
                296);
        const std::string body = logout
            ? "Telegram must confirm first. Then this console removes the session and cached chats."
            : "Downloaded messages and media are removed. Your chats stay on Telegram; drafts stay here.";
        const auto lines = r::wrap(body, r::type::secondary, 292, 4);
        for (std::size_t index = 0; index < lines.size(); ++index) {
            r::line(12, 43 + index * 15, r::type::secondary, r::color::muted,
                    lines[index], 292);
        }
        if (logout && model.logout_pending) {
            // Telegram can take seconds to confirm, and every key is ignored
            // until it does: the dots are the only proof this is still alive.
            r::centered(r::surface_width() / 2, 126, r::type::secondary, r::color::warning,
                        "Waiting for Telegram", 292);
            r::waiting_dots(160, 150, r::color::warning);
        }
        draw_button(12, 169, 142, "Cancel", false,
                    confirmation_choice == 0);
        draw_button(166, 169, 142, logout ? "Log out" : "Clear", true,
                    confirmation_choice == 1);
        r::footer();
        float x = r::key_hint(8, "A", "Choose");
        r::key_hint(x, "B", "Cancel");
        return;
    }

    const std::size_t index = static_cast<std::size_t>(selected);
    r::line(12, 12, r::type::title, r::color::ink, kLabels[index], 296);
    if (selected == SettingsItem::Account) {
        r::avatar_saved(32, 57, 18);
        r::line(60, 43, r::type::title, r::color::ink,
                model.account_name.empty() ? "Telegram account"
                                           : model.account_name,
                238);
        const std::string account = account_value(model);
        r::line(60, 62, r::type::secondary, r::color::dim, account, 238);
        if (!model.last_sync.empty()) {
            r::line(60, 78, r::type::meta, r::color::dim,
                    "Last sync " + model.last_sync, 238);
        }
    }
    const float description_y = selected == SettingsItem::Account ? 101 : 42;
    // The result of Log out / Clear cache / Keep history replaces the row's
    // explanation, so a rejected or finished action is never silent.
    const bool outcome = settings_outcome(model.status) &&
                         (selected == SettingsItem::Account ||
                          selected == SettingsItem::ClearCachedHistory ||
                          selected == SettingsItem::KeepHistory);
    const bool failure = outcome && model.status.rfind("Could not", 0) == 0;
    const std::string explanation =
        outcome ? model.status + (model.detail.empty() ? "" : ". " + model.detail)
                : description(selected);
    const auto lines = r::wrap(explanation, r::type::secondary, 296, 4);
    for (std::size_t line = 0; line < lines.size(); ++line) {
        r::line(12, description_y + line * 15, r::type::secondary,
                failure ? r::color::danger : outcome ? r::color::ink : r::color::muted,
                lines[line], 296);
    }

    if (selected == SettingsItem::Theme) {
        draw_choice_chips({"Dark", "Light"},
                          static_cast<std::size_t>(preferences.theme));
    } else if (selected == SettingsItem::TextSize) {
        draw_choice_chips({"Small", "Medium", "Large"},
                          static_cast<std::size_t>(preferences.text_size));
    } else if (selected == SettingsItem::KeepHistory) {
        draw_choice_chips({"7d", "30d", "90d", "Forever"},
                          preferences.history_retention);
    } else if (selected == SettingsItem::Account) {
        // A activates this button, so it carries the focus ring the rest of
        // the screen uses for "this is what A does".
        draw_button(12, 169, 296, "Log out", true, true);
    } else if (selected == SettingsItem::ClearCachedHistory) {
        const std::string cache =
            std::to_string(model.cached_message_count) + " messages · " +
            format_bytes(model.dialog_cache_bytes) + " history · " +
            format_bytes(model.media_cache_bytes) + " media";
        r::line(12, 132, r::type::meta, r::color::dim, cache, 296);
        const std::string local =
            std::to_string(local_stats.draft_count) + " drafts " +
            format_bytes(local_stats.draft_bytes) + " · " +
            (model.outbox_recovery_required
                 ? "unsent recovery "
                 : model.pending_outbox
                 ? std::to_string(model.pending_outbox_count) + " pending "
                 : "outbox ") +
            format_bytes(model.outbox_bytes) + " kept";
        r::line(12, 148, r::type::meta, r::color::dim, local, 296);
        draw_button(12, 169, 296, "Clear cache", true, true);
    } else if (selected == SettingsItem::Depth3D ||
               selected == SettingsItem::NotificationSound ||
               selected == SettingsItem::NotificationLed || selected == SettingsItem::PocketMode) {
        const bool enabled = selected == SettingsItem::Depth3D ? preferences.depth_3d :
            selected == SettingsItem::NotificationSound ? preferences.notification_sound :
            selected == SettingsItem::NotificationLed ? preferences.notification_led : preferences.pocket_mode;
        draw_choice_chips({"Off", "On"}, enabled ? 1 : 0);
    } else if (selected == SettingsItem::Language) {
        // Same band as every other row's chips and buttons.
        r::rounded(12, 169, 296, 40, 20, r::color::panel);
        r::centered(r::surface_width() / 2, 182, r::type::secondary, r::color::dim,
                    "Not available in this build", 280);
    }

    r::footer();
    // What A does is named after the button or chips it drives, not "Open";
    // "L R Change" next to "A Change" said one thing twice while Up/Down -
    // the only way to reach another setting - was never named at all.
    // SELECT closes from every row, not just Language, so B Back covers it.
    float x = 8;
    if (settings_item_cycles(selected)) {
        x = r::key_hint(x, "A", "Change");
    } else if (selected == SettingsItem::Account) {
        x = r::key_hint(x, "A", "Log out");
    } else if (selected == SettingsItem::ClearCachedHistory) {
        x = r::key_hint(x, "A", "Clear cache");
    }
    x = r::key_hint(x, "B", "Back");
    if (settings_item_cycles(selected)) x = r::key_hint(x, "L/R", "Value");
    r::key_hint(x, "U/D", "Move");
}

}  // namespace tg3ds::ui
