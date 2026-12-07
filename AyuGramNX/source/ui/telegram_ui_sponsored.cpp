#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/app/sponsored_messages.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/ui/sponsored_links.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/media_renderer.hpp"
#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include <algorithm>
#include <citro2d.h>

namespace tg3ds::ui {
namespace r = render;
namespace {
float width(void*, float size, const std::string& text) { return r::text_width(size, text); }
std::vector<std::string> full_lines(const std::string& text) {
    return wrap_verbatim_lines({nullptr, width}, text, r::type::body, 372);
}
}

void TelegramUi::bind_sponsored(const Message& message) {
    sponsored_context_ = message.sponsored;
    sponsored_message_id_ = message.id;
    sponsored_account_ = model_.account_id;
    sponsored_dialog_ = selected_dialog_id();
    sponsored_topic_ = model_.active_topic_id;
    sponsored_choice_ = sponsored_line_ = 0;
    sponsored_links_ = message_links(message, false);
    sponsored_has_media_link_ = message.media.kind != MediaKind::None;
    if (sponsored_has_media_link_) sponsored_links_.push_back({"Open media destination", message.sponsored->url});
}
UiAction TelegramUi::sponsored_action(UiActionType type) const {
    UiAction action{type, model_.selected_dialog};
    action.account_id = sponsored_account_; action.dialog_id = sponsored_dialog_;
    action.topic_id = sponsored_topic_;
    if (sponsored_context_) action.random_id = sponsored_context_->random_id;
    return action;
}
void TelegramUi::reconcile_sponsored() {
    if (!model_.chat_open || sponsored_account_ != model_.account_id ||
        sponsored_dialog_ != selected_dialog_id() || sponsored_topic_ != model_.active_topic_id) {
        if (sponsored_link_viewer_) close_link_viewer();
        sponsored_panel_ = SponsoredPanel::None;
        sponsored_context_.reset(); sponsored_links_.clear(); sponsored_pending_url_.clear();
    }
    if (last_account_id_ != model_.account_id) { sponsored_viewed_at_.clear(); sponsored_media_requested_at_.clear(); }
    if (!model_.chat_open) sponsored_scroll_open_ = false;
    if (sponsored_context_ && sponsored_panel_ != SponsoredPanel::Report) {
        const bool exists = std::any_of(model_.messages.begin(), model_.messages.end(), [this](const Message& m) {
            return m.id == sponsored_message_id_ && m.sponsored && m.sponsored->random_id == sponsored_context_->random_id;
        });
        if (!exists) {
            if (sponsored_link_viewer_) close_link_viewer();
            sponsored_panel_ = SponsoredPanel::None; sponsored_context_.reset();
        }
    }
}
void TelegramUi::report_sponsored_view(const Message& message) {
    if (!message.sponsored || message.sponsored->random_id.empty()) return;
    const auto& id = message.sponsored->random_id;
    std::string key = std::to_string(selected_dialog_id()) + ":";
    key.append(reinterpret_cast<const char*>(id.data()), id.size());
    const auto now = platform::monotonic_time_microseconds();
    const auto prior = sponsored_viewed_at_.find(key);
    if (prior != sponsored_viewed_at_.end() && now - prior->second < 5000000) return;
    if (sponsored_viewed_at_.size() >= 256 && prior == sponsored_viewed_at_.end()) sponsored_viewed_at_.clear();
    sponsored_viewed_at_[key] = now; // Controller owns pending/acked dedup and retry policy.
    UiAction action{UiActionType::ViewSponsoredMessage, model_.selected_dialog};
    action.account_id = model_.account_id; action.dialog_id = selected_dialog_id();
    action.topic_id = model_.active_topic_id; action.random_id = id;
    queue(std::move(action));
}
void TelegramUi::click_sponsored_link(const std::string& url, int flags) {
    if (!sponsored_context_ || url.empty()) return;
    auto click = sponsored_action(UiActionType::ClickSponsoredMessage);
    click.value = flags; queue(std::move(click));
    sponsored_pending_url_ = url; sponsored_line_ = 0;
    if (!app::can_open_telegram_link(url) && sponsored_link_needs_confirmation(url))
        sponsored_panel_ = SponsoredPanel::Confirm;
    else open_sponsored_target();
}
void TelegramUi::open_sponsored_target() {
    if (!sponsored_context_ || sponsored_pending_url_.empty()) return;
    if (app::can_open_telegram_link(sponsored_pending_url_)) {
        auto action = sponsored_action(UiActionType::OpenSponsoredLink);
        action.path = sponsored_pending_url_; queue(std::move(action));
    } else {
        link_targets_ = {{sponsored_context_->title, sponsored_pending_url_}};
        link_target_choice_ = link_scroll_line_ = 0;
        link_viewer_open_ = sponsored_link_viewer_ = true;
    }
    sponsored_panel_ = SponsoredPanel::None;
}

bool TelegramUi::handle_sponsored_history(u32 down, const touchPosition& touch) {
    const auto* message = selected_message();
    if (!message || !message->sponsored) return false;
    const bool tap = (down & KEY_TOUCH) && touch.px >= 12 && touch.px < 308;
    if ((down & KEY_A) || (tap && touch.py >= 26 && touch.py < 100)) {
        bind_sponsored(*message); click_sponsored_link(sponsored_context_->url); return true;
    }
    if ((down & KEY_X) || (tap && touch.py >= 104 && touch.py < 140)) {
        bind_sponsored(*message); sponsored_panel_ = SponsoredPanel::Info; return true;
    }
    if (tap && touch.py >= 140 && touch.py < 176) {
        bind_sponsored(*message); sponsored_panel_ = SponsoredPanel::Links; return true;
    }
    if ((down & KEY_Y) || (tap && touch.py >= 176 && touch.py < 212)) {
        if (message->sponsored->can_report) {
            bind_sponsored(*message); sponsored_panel_ = SponsoredPanel::Report;
            sponsored_report_revision_ = model_.sponsored_report.revision; sponsored_report_waiting_ = true;
            queue(sponsored_action(UiActionType::ReportSponsoredMessage));
        }
        return true;
    }
    // Ads have their own actions; SELECT cannot create a reply and their
    // bottom screen cannot accidentally hit the chat switcher/composer.
    return (down & (KEY_SELECT | KEY_TOUCH)) != 0;
}
void TelegramUi::handle_sponsored_input(u32 down, u32 held, const touchPosition& touch) {
    if (!sponsored_context_ || (down & KEY_B)) { sponsored_panel_ = SponsoredPanel::None; return; }
    const bool tap = (down & KEY_TOUCH) && touch.px >= 12 && touch.px < 308;
    if (sponsored_panel_ == SponsoredPanel::Confirm) {
        if ((down & KEY_A) || (tap && touch.py >= 80 && touch.py < 124)) open_sponsored_target();
        else if (tap && touch.py >= 136 && touch.py < 180) sponsored_panel_ = SponsoredPanel::None;
        else if (repeated(down, held, KEY_DUP | KEY_CPAD_UP) && sponsored_line_ > 0) --sponsored_line_;
        else if (repeated(down, held, KEY_DDOWN | KEY_CPAD_DOWN)) {
            const auto count = full_lines(sponsored_panel_text()).size();
            sponsored_line_ = std::min(sponsored_line_ + 1, count > 11 ? count - 11 : 0);
        }
        return;
    }
    if (sponsored_panel_ == SponsoredPanel::Info) {
        if ((down & KEY_A) || (tap && touch.py >= 64 && touch.py < 104)) {
            sponsored_panel_ = SponsoredPanel::Links; sponsored_choice_ = sponsored_line_ = 0;
        } else if (repeated(down, held, KEY_DUP | KEY_CPAD_UP) && sponsored_line_ > 0) --sponsored_line_;
        else if (repeated(down, held, KEY_DDOWN | KEY_CPAD_DOWN)) {
            const auto count = full_lines(sponsored_panel_text()).size();
            sponsored_line_ = std::min(sponsored_line_ + 1, count > 11 ? count - 11 : 0);
        }
        return;
    }
    const bool report = sponsored_panel_ == SponsoredPanel::Report;
    const auto& result = model_.sponsored_report;
    if (report && sponsored_report_revision_ != result.revision) {
        sponsored_report_revision_ = result.revision; sponsored_choice_ = 0; sponsored_report_waiting_ = false;
        return; // The options changed while a tap was in flight.
    }
    if (report && (sponsored_report_waiting_ || result.pending || result.random_id != sponsored_context_->random_id)) return;
    const std::size_t count = report ? result.options.size() : sponsored_links_.size();
    if (count == 0) return;
    if (repeated(down, held, KEY_DUP | KEY_CPAD_UP) && sponsored_choice_ > 0) --sponsored_choice_;
    if (repeated(down, held, KEY_DDOWN | KEY_CPAD_DOWN) && sponsored_choice_ + 1 < count) ++sponsored_choice_;
    sponsored_choice_ = std::min(sponsored_choice_, count - 1);
    bool accept = (down & KEY_A) != 0;
    if (tap && touch.py >= 44 && touch.py < 194) {
        const auto index = (sponsored_choice_ / 5) * 5 + (touch.py - 44) / 30;
        if (index < count) { sponsored_choice_ = index; accept = true; }
    }
    if (!accept) return;
    if (report) {
        auto action = sponsored_action(UiActionType::ReportSponsoredMessage);
        action.report_option = result.options[sponsored_choice_].second; queue(std::move(action));
        sponsored_report_waiting_ = true;
    } else click_sponsored_link(sponsored_links_[sponsored_choice_].target,
        sponsored_has_media_link_ && sponsored_choice_ + 1 == sponsored_links_.size() ? 1 : 0);
}
std::string TelegramUi::sponsored_panel_text() const {
    if (!sponsored_context_) return {};
    const bool confirm = sponsored_panel_ == SponsoredPanel::Confirm;
    const bool info = sponsored_panel_ == SponsoredPanel::Info;
    const bool report = sponsored_panel_ == SponsoredPanel::Report;
    std::string text = confirm ? sponsored_pending_url_ : sponsored_context_->title;
    if (info) {
        if (!sponsored_context_->sponsor_info.empty()) text += "\n\n" + sponsored_context_->sponsor_info;
        if (!sponsored_context_->additional_info.empty()) text += "\n\n" + sponsored_context_->additional_info;
        if (sponsored_context_->sponsor_info.empty() && sponsored_context_->additional_info.empty())
            text += "\n\nNo additional sponsor information";
    }
    if (report) {
        const auto& result = model_.sponsored_report;
        text = result.random_id != sponsored_context_->random_id || result.pending ? "Loading..." :
            !result.feedback.empty() ? result.feedback : result.title;
    }
    if (sponsored_panel_ == SponsoredPanel::Links && sponsored_choice_ < sponsored_links_.size())
        text = sponsored_links_[sponsored_choice_].label + "\n\n" + sponsored_links_[sponsored_choice_].target;
    return text;
}
void TelegramUi::draw_sponsored_panel() const {
    r::begin_top();
    if (!sponsored_context_) { r::begin_bottom(); return; }
    const bool report = sponsored_panel_ == SponsoredPanel::Report;
    const bool confirm = sponsored_panel_ == SponsoredPanel::Confirm;
    const bool info = sponsored_panel_ == SponsoredPanel::Info;
    std::string title = confirm ? "Open external link?" : report ? "Report ad" : info ? "Sponsor info" : "Ad links";
    r::line(12, 8, r::type::title, r::color::ink, title, 376);
    const auto text = sponsored_panel_text();
    const auto rows = full_lines(text);
    const auto first = std::min(sponsored_line_, rows.size() > 11 ? rows.size()-11 : 0);
    for (std::size_t i = first; i < rows.size() && i < first+11; ++i)
        r::line(14, 36 + (i-first)*17, r::type::body, r::color::ink, rows[i], 372);
    r::begin_bottom();
    if (confirm) {
        r::line(14, 20, r::type::body, r::color::dim, "Review the address above", 292);
        r::action_button(12, 80, 296, 44, 8, r::color::blue_dark, r::color::blue, "A", "Continue to QR");
        r::action_button(12, 136, 296, 44, 8, r::color::panel, r::color::ink, "B", "Cancel");
    } else if (info) {
        r::action_button(12, 64, 296, 40, 8, r::color::panel, r::color::blue, "A", "Links and media");
        r::line(14, 126, r::type::body, r::color::dim, "Pad: scroll sponsor information", 292);
    } else {
        const auto& result = model_.sponsored_report;
        const auto count = report ? (result.random_id == sponsored_context_->random_id && !result.pending ? result.options.size() : 0) : sponsored_links_.size();
        const auto first_choice = (sponsored_choice_ / 5) * 5;
        for (std::size_t i = first_choice; i < count && i < first_choice+5; ++i) {
            const float y = 44 + (i-first_choice)*30;
            if (i == sponsored_choice_) r::rounded(12, y, 296, 28, 6, r::color::panel_high);
            const auto& label = report ? result.options[i].first : sponsored_links_[i].label;
            r::line(20, y+5, r::type::body, r::color::ink, label, 280);
        }
        if (!count && !report) r::line(14, 64, r::type::body, r::color::dim, "No links in this ad", 292);
    }
    r::line(12, 222, r::type::meta, r::color::dim, "A: Choose   B: Back   Pad: Scroll", 296);
}
void TelegramUi::after_draw_sponsored(const ConversationMetrics& metrics, float scroll) {
    if (!sponsored_scroll_open_) return;
    const auto visible = conversation_visible_range(metrics, scroll);
    for (auto i = visible.first; i < visible.second; ++i) {
        const auto& message = model_.messages[i];
        if (!message.sponsored) continue;
        const auto g = sponsored_card_geometry(layout_.line_count(i, message, model_.custom_emoji_documents,
            model_.custom_emoji_revision, model_.message_layout_revision), message.media.kind != MediaKind::None);
        load_sponsored_previews(message,
            g.media_height > 0 && metrics.offsets[i] + g.media_top < scroll + metrics.viewport &&
                metrics.offsets[i] + g.media_top + g.media_height > scroll,
            metrics.offsets[i] + 4 < scroll + metrics.viewport && metrics.offsets[i] + 34 > scroll);
        if (sponsored_text_visible(metrics.offsets[i], g, scroll, metrics.viewport)) report_sponsored_view(message);
    }
}
void TelegramUi::load_sponsored_previews(const Message& message, bool main_visible, bool photo_visible) {
    if (!message.sponsored) return;
    for (int profile = 0; profile < 2; ++profile) {
        if (!(profile ? photo_visible : main_visible)) continue;
        const auto& media = profile ? message.sponsored->photo : message.media;
        if (media.kind == MediaKind::None || !media.thumbnail.empty() || media.spoiler || media.ttl_seconds) continue;
        const auto& id = message.sponsored->random_id;
        std::string key = std::to_string(selected_dialog_id()) + ":" + std::to_string(profile) + ":";
        key.append(reinterpret_cast<const char*>(id.data()), id.size());
        const auto now = platform::monotonic_time_microseconds();
        const auto prior = sponsored_media_requested_at_.find(key);
        if (prior != sponsored_media_requested_at_.end() && now - prior->second < 5000000) continue;
        if (sponsored_media_requested_at_.size() >= 256 && prior == sponsored_media_requested_at_.end()) sponsored_media_requested_at_.clear();
        sponsored_media_requested_at_[key] = now;
        UiAction action{UiActionType::LoadSponsoredMedia, model_.selected_dialog};
        action.random_id = id; action.account_id = model_.account_id;
        action.dialog_id = selected_dialog_id(); action.topic_id = model_.active_topic_id;
        action.value = profile; queue(std::move(action));
    }
}
void TelegramUi::remember_playing_message(const Message& message) {
    playing_message_id_ = message.id; playing_account_ = model_.account_id;
    playing_dialog_ = selected_dialog_id(); playing_media_id_ = message.media.id;
    playing_path_ = message.media.local_path; playing_spoiler_ = message.media.spoiler;
}
void TelegramUi::reconcile_playing_message() {
    if (!playing_message_id_) return;
    const auto found = std::find_if(model_.messages.begin(), model_.messages.end(), [this](const Message& m) {
        return m.id == playing_message_id_;
    });
    if (!model_.chat_open || playing_account_ != model_.account_id || playing_dialog_ != selected_dialog_id() ||
        found == model_.messages.end() || found->media.ttl_seconds || found->media.id != playing_media_id_ ||
        found->media.local_path != playing_path_ || (found->media.spoiler && !playing_spoiler_)) {
        stop_audio_player(); playing_message_id_ = 0; playing_path_.clear();
    }
}
} // namespace tg3ds::ui
