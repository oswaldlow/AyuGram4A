#include "tg3ds/app_identity.hpp"
#include "tg3ds/client_config.hpp"
#include "tg3ds/ui/inbox_view.hpp"

#include <citro2d.h>

#include <algorithm>
#include <string>
#include <vector>

#include "tg3ds/ui/render.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

struct Chip {
    std::string label;
    u32 fill;
    u32 ink;
};

std::string empty_dialog_label(const AppModel& model) {
    if (model.connected && model.phase == AppPhase::SyncingDialogs)
        return "Loading chats...";
    if (!model.contact_filter.empty())
        return model.contact_search_loading ? "Searching Telegram..."
                                            : "No matches in this section";
    switch (model.dialog_section) {
        case DialogSection::Private: return "No private chats here";
        case DialogSection::Groups: return "No groups here";
        case DialogSection::Channels: return "No channels here";
        case DialogSection::All:
            return model.archive_open ? "Archive is empty" : "No chats yet";
    }
    return "No chats yet";
}

const char* dialog_type_label(const Dialog& dialog) {
    switch (dialog.kind) {
        case DialogKind::Saved: return "Saved Messages: your notes";
        case DialogKind::Folder: return "Telegram folder";
        case DialogKind::Group:
            return dialog.writable ? "Group chat" : "Group chat · read-only";
        case DialogKind::Channel:
            return dialog.writable ? "Channel" : "Channel · read-only";
        case DialogKind::Direct: return "Direct chat";
    }
    return "Chat";
}

void draw_chip_row(float cy, const std::vector<Chip>& chips) {
    constexpr float gap = 6.0f;
    float total = 0.0f;
    std::vector<float> widths;
    for (const Chip& chip : chips) {
        widths.push_back(r::text_width(r::type::meta, chip.label) + 16.0f);
        total += widths.back();
    }
    total += gap * (chips.size() - 1);
    float x = 160.0f - total / 2.0f;
    for (std::size_t i = 0; i < chips.size(); ++i) {
        r::rounded(x, cy, widths[i], 18, 9, chips[i].fill);
        r::centered(x + widths[i] / 2.0f, cy + 3.0f, r::type::meta,
                    chips[i].ink, chips[i].label, widths[i] - 8.0f);
        x += widths[i] + gap;
    }
}

void draw_action_button(float x, float y, float w, u32 fill, u32 ink,
                        const char* button, const std::string& label) {
    r::rounded(x, y, w, 40, 20, fill);
    const float label_w = r::text_width(r::type::body, label);
    const float group_w = 16.0f + 6.0f + label_w;
    const float start = x + (w - group_w) / 2.0f;
    r::rounded(start, y + 12, 16, 16, 8, C2D_Color32(255, 255, 255, 46));
    r::centered(start + 8, y + 14, r::type::meta, ink, button, 14);
    r::line(start + 22, y + 13, r::type::body, ink, label, label_w + 4);
}

}  // namespace

// A step the user is actively working through, as opposed to the screens that
// merely introduce the app. On a step the step itself has to lead, so the
// identity shrinks to a corner mark and the legal notice steps aside.
bool is_sign_in_step(AppPhase phase) {
    return phase == AppPhase::AuthPhone ||
           phase == AppPhase::AuthSendingCode ||
           phase == AppPhase::AuthCode ||
           phase == AppPhase::AuthPasswordLoading ||
           phase == AppPhase::AuthPassword ||
           phase == AppPhase::AuthSigningIn;
}

void draw_boot_top(const AppModel& model) {
    r::begin_top();
    const bool test_dc = client_config::kUseTestEnvironment;
    stereo::set_layer(stereo::depth::kNear);

    if (is_sign_in_step(model.phase)) {
        // Identity stays present but quiet; the question being asked leads.
        r::line(14, 12, r::type::meta, r::color::brand, app::kBrand, 140);
        r::centered(r::surface_width() / 2, 96, r::type::large, r::color::ink,
                    r::boot_line(model), 372);
        stereo::set_layer(stereo::depth::kDeep);
        if (!model.detail.empty()) {
            const auto lines = r::wrap(model.detail, r::type::secondary, 320, 2);
            for (std::size_t i = 0; i < lines.size(); ++i) {
                r::centered(r::surface_width() / 2, 128 + i * 16.0f, r::type::secondary,
                            r::color::dim, lines[i], 340);
            }
        }
        const bool working = model.phase == AppPhase::AuthSendingCode ||
                             model.phase == AppPhase::AuthPasswordLoading ||
                             model.phase == AppPhase::AuthSigningIn;
        if (working) r::waiting_dots(200, 166, r::color::brand);
        if (test_dc) {
            r::centered(r::surface_width() / 2, 222, r::type::meta, r::color::warning,
                        "TEST ENVIRONMENT. Accounts here are not real.", (r::surface_width() - 20));
        }
        return;
    }

    r::centered(r::surface_width() / 2, 78, r::type::hero, r::color::brand, app::kBrand, 200);
    r::centered(r::surface_width() / 2, 116, r::type::title, r::color::ink, app::kProduct, 340);
    stereo::set_layer(stereo::depth::kDeep);
    // "Connect your account" is an invitation, not a failure: accent, not red.
    const bool invite = model.phase == AppPhase::SessionUnavailable;
    const bool trouble = model.phase == AppPhase::Error ||
                         model.phase == AppPhase::SessionRevoked ||
                         model.phase == AppPhase::NetworkUnavailable;
    r::centered(r::surface_width() / 2, 158, r::type::body,
                invite ? r::color::blue : trouble ? r::color::danger : r::color::dim,
                r::boot_line(model), 340);
    // Telegram's terms require the user to know whose client this is. Once, as
    // a footnote on the screen that introduces the app - not stacked beside
    // the password field, where it reads as boilerplate and crowds the task.
    if (model.phase == AppPhase::AuthConnecting ||
        model.phase == AppPhase::Connecting ||
        model.phase == AppPhase::Starting) {
        r::waiting_dots(200, 186, r::color::brand);
    }
    r::centered(r::surface_width() / 2, test_dc ? 212 : 216,
                test_dc ? r::type::secondary : r::type::meta,
                test_dc ? r::color::warning : r::color::faint,
                test_dc ? "TEST ENVIRONMENT. Accounts here are not real."
                        : app::kUnofficialNotice, (r::surface_width() - 20));
}

void draw_boot_bottom(const AppModel& model) {
    r::begin_bottom();
    const bool retryable = r::can_retry_connection(model);
    if (retryable) {
        std::string title = r::boot_line(model);
        std::string body;
        if (model.phase == AppPhase::NetworkUnavailable) {
            body = "Turn on Wi-Fi in System Settings, then try again.";
        } else {
            body = model.detail.empty()
                       ? "Telegram did not answer. Your local data is untouched."
                       : model.detail;
        }
        r::rounded(14, 14, 292, 77, 12, r::color::panel);
        r::line(28, 24, r::type::title, r::color::ink, title, 264);
        const auto lines = r::wrap(body, r::type::secondary, 256, 2);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            r::line(28, 47 + i * 15.0f, r::type::secondary, r::color::muted,
                    lines[i], 256);
        }
        draw_action_button(14, 101, 292, r::color::blue, r::color::white,
                           "Y", "Try again");
    } else {
        // A card gives the wait somewhere to live; the dots say it is alive.
        std::string hint = model.detail.empty() ? model.status : model.detail;
        if (model.phase == AppPhase::Starting) hint = "Opening your chats...";
        r::rounded(24, 78, 272, 84, 12, r::color::panel);
        r::centered(r::surface_width() / 2, 96, r::type::title, r::color::ink,
                    model.status.empty() ? "Working" : model.status, 248);
        const auto lines = r::wrap(hint, r::type::secondary, 240, 2);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            r::centered(r::surface_width() / 2, 120 + i * 15.0f, r::type::secondary,
                        r::color::dim, lines[i], 248);
        }
        r::waiting_dots(160, 152, r::color::brand);
    }
    r::footer();
    float x = r::key_hint(8, "START", "Exit");
    if (retryable) {
        r::key_hint(x, "Y", "Try again");
    } else if (model.phase == AppPhase::SessionUnavailable) {
        // A and Y both start the login flow (handle_dialog_input).
        r::key_hint(x, "A", "Sign in");
    }
}

void draw_session_revoked_bottom(const AppModel& model) {
    r::begin_bottom();
    r::rounded(14, 14, 292, 77, 12, r::color::panel);
    r::line(28, 24, r::type::title, r::color::ink,
            "This console was signed out", 264);
    const std::string body = model.dialogs.empty()
        ? "Sign in again to use Telegram on this console."
        : "Sign in again to update and send. Saved chats are still readable.";
    const auto lines = r::wrap(body, r::type::secondary, 256, 2);
    for (std::size_t index = 0; index < lines.size(); ++index) {
        r::line(28, 47 + index * 15.0f, r::type::secondary,
                r::color::muted, lines[index], 256);
    }
    draw_action_button(14, 101, 292, r::color::blue, r::color::white,
                       "A", "Sign in again");
    if (!model.dialogs.empty()) {
        draw_action_button(14, 151, 292, r::color::panel_high,
                           r::color::ink, "B", "Read saved chats");
    }
    // draw_boot_bottom lists its buttons' keys in the footer as well; this
    // screen listed only START, so two of its three keys were named in one
    // style and the third in another.
    r::footer();
    float x = r::key_hint(8, "A", "Sign in");
    if (!model.dialogs.empty()) x = r::key_hint(x, "B", "Saved chats");
    r::key_hint(x, "START", "Exit");
}

void draw_inbox_top(const AppModel& model, const DraftMap& drafts,
                    bool filtering, const std::string& filter_text) {
    r::begin_top();
    r::line(10, 1, r::type::title, r::color::ink,
            filter_text.empty()
                ? (model.dialog_section == DialogSection::All
                       ? std::string(model.archive_open ? "Archive" : "Dialogs")
                       : (model.archive_open ? std::string("Archive / ") : std::string()) +
                             dialog_section_label(model.dialog_section))
                : "Search: " + filter_text,
            300);
    r::status_pill((r::surface_width() - 10), 2, model);

    const bool show_banner = !model.connected;
    const std::size_t visible_rows =
        r::visible_dialog_rows(show_banner);
    const float rows_top = r::metric::list_top + (show_banner ? 18.0f : 0.0f);
    if (show_banner) {
        const bool resumed = model.status == "Resumed";
        const std::string label = resumed
                                      ? "Resumed · reconnecting"
                                      : (model.phase == AppPhase::SessionRevoked
                                             ? "Saved chats · sign in to update"
                                             : "Offline · showing saved chats");
        r::rounded(8, r::metric::list_top, (r::surface_width() - 16), 16, 8,
                   r::color::banner);
        r::centered(r::surface_width() / 2, r::metric::list_top + 2, r::type::meta,
                    r::color::banner_ink, label, 370);
    }

    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < model.dialogs.size(); ++i) {
        if (filter_text.empty() || model.dialogs[i].server_search_match ||
            matches_contact_filter(model.dialogs[i].title, filter_text)) {
            indices.push_back(i);
        }
    }
    const auto selected_it =
        std::find(indices.begin(), indices.end(), model.selected_dialog);
    const std::size_t selected_pos =
        selected_it == indices.end()
            ? 0
            : static_cast<std::size_t>(selected_it - indices.begin());
    const std::size_t first =
        r::page_first(selected_pos, indices.size(), visible_rows);

    for (std::size_t row = 0;
         row < visible_rows && first + row < indices.size(); ++row) {
        const std::size_t index = indices[first + row];
        const Dialog& dialog = model.dialogs[index];
        const float y = rows_top + row * r::metric::dialog_row;
        // The row under the cursor is the one you are acting on: it sits at
        // the screen surface while the rest of the list steps back behind it.
        const stereo::ScopedLayer row_layer(index == model.selected_dialog
                                                ? stereo::depth::kGlass
                                                : stereo::depth::kNear);
        if (index == model.selected_dialog) {
            r::rounded(6, y, (r::surface_width() - 12), r::metric::dialog_row, 8, r::color::panel_high);
            if (filtering) r::focus_rail(7, y + 4, r::metric::dialog_row - 8);
        }
        if (dialog.kind == DialogKind::Saved) {
            r::avatar_saved(25, y + 17, 13);
        } else if (dialog.kind == DialogKind::Folder) {
            r::circle(25, y + 17, 13, r::color::panel);
            r::icon(r::Icon::Archive, 25, y + 17, 8, r::color::blue,
                    r::color::panel);
        } else {
            r::dialog_avatar(model,dialog,25,y+17,13);
        }
        r::line(46, y + 2, r::type::body, r::color::ink, dialog.title, 250);

        // Time and delivery mark, right-aligned.
        float right = (r::surface_width() - 12.0f);
        if (!dialog.time.empty()) {
            r::line(right, y + 4, r::type::meta, r::color::dim, dialog.time, 70,
                    C2D_AlignRight);
            right -= r::text_width(r::type::meta, dialog.time) + 6.0f;
        }
        if (dialog.pinned) {
            r::icon(r::Icon::Pin, right - 5, y + 10, 9,
                    dialog.pin_pending ? r::color::warning : r::color::dim);
            right -= 16.0f;
        }
        if (dialog.preview_outgoing) {
            switch (dialog.preview_state) {
                case MessageState::Confirmed:
                    r::icon(r::Icon::Check, right - 5, y + 11, 9, r::color::check);
                    break;
                case MessageState::Failed:
                    r::line(right, y + 4, r::type::meta, r::color::danger, "!", 10,
                            C2D_AlignRight);
                    break;
                case MessageState::Unknown:
                    r::line(right, y + 4, r::type::meta, r::color::warning, "?", 10,
                            C2D_AlignRight);
                    break;
                default:
                    r::icon(r::Icon::Clock, right - 5, y + 11, 9, r::color::dim);
                    break;
            }
        }

        // Second line: draft, "You:" prefix, or the incoming preview.
        float preview_right = (r::surface_width() - 12.0f);
        if (dialog.unread > 0) {
            const std::string unread =
                dialog.unread > 99 ? "99+" : std::to_string(dialog.unread);
            const float badge_w =
                std::max(17.0f, r::text_width(r::type::meta, unread) + 9.0f);
            r::badge((r::surface_width() - 12) - badge_w, y + 18, badge_w, 18, 9, r::color::blue,
                     r::color::white, unread);
            preview_right = (r::surface_width() - 12) - badge_w - 8;
        }
        if (!dialog.writable && dialog.kind != DialogKind::Folder) {
            r::icon(r::Icon::Lock, preview_right - 5, y + 26, 9,
                    r::color::dim);
            preview_right -= 16;
        }
        float text_x = 46.0f;
        const auto draft = drafts.find(dialog.id);
        std::string preview = dialog.preview.empty() ? "No messages yet"
                                                     : dialog.preview;
        if (draft != drafts.end() && !draft->second.text.empty()) {
            r::line(text_x, y + 17, r::type::secondary, r::color::danger,
                    "Draft:", 40);
            text_x += r::text_width(r::type::secondary, "Draft:") + 4.0f;
            preview = draft->second.text;
        } else if (dialog.preview_outgoing && !dialog.preview.empty()) {
            r::line(text_x, y + 17, r::type::secondary, r::color::muted, "You:",
                    30);
            text_x += r::text_width(r::type::secondary, "You:") + 4.0f;
        }
        r::line(text_x, y + 17, r::type::secondary, r::color::dim, preview,
                preview_right - text_x);
    }
    if (indices.empty()) {
        r::centered(r::surface_width() / 2, 103, r::type::body, r::color::dim,
                    filter_text.empty()
                        ? empty_dialog_label(model)
                        : (model.contact_search_loading
                               ? "Searching Telegram..."
                               : "Nothing matches \"" + filter_text + "\""),
                    360);
    }
}

void draw_inbox_bottom(const AppModel& model, const DraftMap& drafts) {
    r::begin_bottom();
    r::rounded(10, 10, 300, 32, 16, r::color::panel_high);
    r::icon(r::Icon::Search, 27, 26, 11, r::color::dim);
    if (model.contact_filter.empty()) {
        r::line(38, 17, r::type::body, r::color::dim,
                "Search dialogs and contacts", 230);
    } else {
        r::line(38, 17, r::type::body, r::color::ink, model.contact_filter, 230);
        r::rounded(280, 17, 18, 18, 9, r::color::key);
        r::icon(r::Icon::Cross, 289, 26, 8, r::color::ink);
    }

    for (int i = 0; i < 4; ++i) {
        const auto section = static_cast<DialogSection>(i);
        const bool selected = section == model.dialog_section;
        r::rounded(10 + i * 75, 48, 73, 30, 9,
                   selected ? r::color::blue_dark : r::color::panel);
        r::centered(46.5f + i * 75, 56, r::type::secondary,
                    selected ? r::color::blue : r::color::dim,
                    dialog_section_label(section), 69);
    }

    if (!model.dialogs.empty() && model.selected_dialog < model.dialogs.size()) {
        const Dialog& dialog = model.dialogs[model.selected_dialog];
        r::rounded(10, 82, 300, 136, 14, r::color::panel);
        if (dialog.kind == DialogKind::Saved) {
            r::avatar_saved(160, 111, 20);
        } else if (dialog.kind == DialogKind::Folder) {
            r::circle(160, 111, 20, r::color::panel_high);
            r::icon(r::Icon::Archive, 160, 111, 14, r::color::blue,
                    r::color::panel_high);
        } else {
            r::dialog_avatar(model, dialog, 160, 111, 20);
        }
        r::centered(r::surface_width() / 2, 135, r::type::large, r::color::ink, dialog.title, 276);
        r::centered(r::surface_width() / 2, 161, r::type::secondary, r::color::dim,
                    dialog_type_label(dialog),
                    276);
        std::vector<Chip> chips;
        if (dialog.unread > 0) {
            chips.push_back({std::to_string(dialog.unread) + " unread",
                             r::color::blue_dark, r::color::blue});
        } else {
            chips.push_back({"All read", r::color::panel_high, r::color::muted});
        }
        const auto draft = drafts.find(dialog.id);
        if (draft != drafts.end() && !draft->second.text.empty()) {
            chips.push_back({"Draft", r::color::panel_high, r::color::muted});
        }
        if (dialog.preview_state == MessageState::Failed) {
            chips.push_back({"1 failed send", r::color::failed, r::color::danger});
        } else if (dialog.preview_state == MessageState::Sending ||
                   dialog.preview_state == MessageState::Unknown) {
            chips.push_back({"Pending send", r::color::panel_high, r::color::muted});
        }
        if (model.contact_filter.empty() &&
            dialog.kind != DialogKind::Saved &&
            dialog.kind != DialogKind::Folder) {
            chips.push_back({dialog.pin_pending
                                 ? "Updating pin"
                                 : (dialog.pinned ? "X+A Unpin" : "X+A Pin"),
                             r::color::panel_high,
                             dialog.pin_pending ? r::color::warning
                                                : r::color::muted});
        }
        draw_chip_row(185, chips);
    } else {
        r::centered(r::surface_width() / 2, 111, r::type::body, r::color::dim,
                    empty_dialog_label(model),
                    270);
    }

    r::footer();
    // A first, then the way out, as on every other screen; the archive hid
    // "X Search" although X opens search there too and the field is drawn.
    // "L R" was the app's only spelling of the shoulder pair without a slash.
    float x = r::key_hint(8, "A", "Open");
    if (model.archive_open) x = r::key_hint(x, "B", "Back");
    x = r::key_hint(x, "X", "Search");
    const char* refresh_label =
        model.phase == AppPhase::SessionRevoked
            ? "Sign in"
            : (r::can_retry_connection(model) ? "Connect" : "Refresh");
    x = r::key_hint(x, "Y", refresh_label);
    r::key_hint(x, "L/R", "Page");
}

void draw_forum_top(const AppModel& model) {
    r::begin_top();
    const std::string parent =
        model.selected_dialog < model.dialogs.size()
            ? model.dialogs[model.selected_dialog].title
            : "Forum";
    r::line(10, 1, r::type::title, r::color::ink, parent, 300);
    r::line(10, 19, r::type::meta, r::color::dim, "Topics", 90);
    r::status_pill((r::surface_width() - 10), 2, model);

    const bool show_banner = !model.connected || model.forum_loading;
    const std::size_t visible_rows =
        r::visible_dialog_rows(show_banner);
    const float rows_top =
        r::metric::list_top + (show_banner ? 18.0f : 0.0f);
    if (show_banner) {
        const std::string label = !model.connected
                                      ? "Offline · showing saved topics"
                                      : "Updating topics...";
        r::rounded(8, r::metric::list_top, (r::surface_width() - 16), 16, 8,
                   model.connected ? r::color::blue_dark : r::color::banner);
        r::centered(r::surface_width() / 2, r::metric::list_top + 2, r::type::meta,
                    model.connected ? r::color::blue : r::color::banner_ink,
                    label, 370);
    }

    const std::size_t first = r::page_first(
        model.selected_forum_topic, model.forum_topics.size(), visible_rows);
    for (std::size_t row = 0;
         row < visible_rows && first + row < model.forum_topics.size(); ++row) {
        const std::size_t index = first + row;
        const ForumTopic& topic = model.forum_topics[index];
        const float y = rows_top + row * r::metric::dialog_row;
        if (index == model.selected_forum_topic) {
            r::rounded(6, y, (r::surface_width() - 12), r::metric::dialog_row, 8,
                       r::color::panel_high);
        }
        r::circle(25, y + 17, 13,
                  topic.closed ? r::color::key : r::color::blue_dark);
        r::centered(25, y + 9, r::type::body,
                    topic.closed ? r::color::dim : r::color::blue, "#", 20);
        r::line(46, y + 2, r::type::body, r::color::ink, topic.title, 250);

        float right = (r::surface_width() - 12.0f);
        if (!topic.time.empty()) {
            r::line(right, y + 4, r::type::meta, r::color::dim, topic.time,
                    70, C2D_AlignRight);
            right -= r::text_width(r::type::meta, topic.time) + 6.0f;
        }
        if (topic.pinned) {
            r::icon(r::Icon::Pin, right - 5, y + 10, 9, r::color::dim);
        }

        float preview_right = (r::surface_width() - 12.0f);
        if (topic.unread > 0) {
            const std::string unread =
                topic.unread > 99 ? "99+" : std::to_string(topic.unread);
            const float badge_w =
                std::max(17.0f, r::text_width(r::type::meta, unread) + 9.0f);
            r::badge((r::surface_width() - 12) - badge_w, y + 18, badge_w, 18, 9, r::color::blue,
                     r::color::white, unread);
            preview_right = (r::surface_width() - 12) - badge_w - 8;
        }
        r::line(46, y + 17, r::type::secondary, r::color::dim,
                topic.preview, preview_right - 46);
    }
    if (model.forum_topics.empty()) {
        r::centered(r::surface_width() / 2, 103, r::type::body, r::color::dim,
                    model.forum_loading ? "Loading topics..."
                                        : "No topics yet",
                    360);
    }
}

void draw_forum_bottom(const AppModel& model) {
    r::begin_bottom();
    r::rounded(10, 10, 300, 32, 16, r::color::panel_high);
    r::centered(r::surface_width() / 2, 18, r::type::body, r::color::muted,
                "Forum topics", 276);
    if (!model.forum_topics.empty() &&
        model.selected_forum_topic < model.forum_topics.size()) {
        const ForumTopic& topic =
            model.forum_topics[model.selected_forum_topic];
        r::rounded(10, 52, 300, 166, 14, r::color::panel);
        r::circle(160, 99, 24,
                  topic.closed ? r::color::key : r::color::blue_dark);
        r::centered(r::surface_width() / 2, 84, r::type::large,
                    topic.closed ? r::color::dim : r::color::blue, "#", 38);
        r::centered(r::surface_width() / 2, 127, r::type::large, r::color::ink, topic.title, 276);
        r::centered(r::surface_width() / 2, 153, r::type::secondary, r::color::dim,
                    topic.closed ? "Closed topic" : "Forum topic", 276);
        std::vector<Chip> chips;
        chips.push_back(topic.unread > 0
                            ? Chip{std::to_string(topic.unread) + " unread",
                                   r::color::blue_dark, r::color::blue}
                            : Chip{"All read", r::color::panel_high,
                                   r::color::muted});
        if (topic.pinned) {
            chips.push_back({"Pinned", r::color::panel_high,
                             r::color::muted});
        }
        draw_chip_row(175, chips);
    } else {
        r::centered(r::surface_width() / 2, 111, r::type::body, r::color::dim,
                    model.forum_loading ? "Loading topics..."
                                        : "No topics loaded",
                    270);
    }
    r::footer();
    float x = 8;
    if (!model.forum_topics.empty()) x = r::key_hint(x, "A", "Open");
    x = r::key_hint(x, "B", "Chats");
    x = r::key_hint(x, "Y", "Refresh");
    r::key_hint(x, "L/R", "Page");
}

}  // namespace tg3ds::ui
