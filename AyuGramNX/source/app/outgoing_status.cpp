#include "tg3ds/app/controller.hpp"
#include "ayu/ayu.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include <algorithm>

namespace tg3ds::app {
namespace {
constexpr std::int64_t kSecond = 1000000;
bool same_peer(const mtproto::ApiInputPeer& a, const mtproto::ApiInputPeer& b) {
    return a.kind == b.kind && a.user_id == b.user_id;
}
std::vector<std::uint8_t> after(std::int64_t request, std::vector<std::uint8_t> body) {
    if (!request) return body;
    mtproto::TlWriter w; w.put_u32(0xcb9f372dU); w.put_i64(request);
    auto result = w.take(); result.insert(result.end(), body.begin(), body.end()); return result;
}
}

void AppController::set_foreground(bool foreground, bool interaction) {
    outgoing_enabled_ = true;
    if (foreground && (!foreground_ || interaction))
        last_interaction_us_ = platform::monotonic_time_microseconds();
    foreground_ = foreground;
    if (!foreground) { activity_wanted_ = {}; native_input_ = false; }
}

void AppController::set_native_input(bool active) {
    native_input_ = active;
    if (active) last_interaction_us_ = platform::monotonic_time_microseconds();
    else { activity_wanted_ = {}; activity_until_us_ = 0; }
}

std::string AppController::content_store_path() const {
    return state_path_ + ".content-read-" + std::to_string(outgoing_account_);
}

void AppController::reconcile_outgoing_context() {
    const bool account_changed = outgoing_account_ != session_.user_id;
    if (!account_changed && outgoing_generation_ == connection_generation_) return;
    if (account_changed) {
        // Each account owns a separate file; never upload the previous owner's queue.
        content_receipts_.clear(); content_dirty_ = false;
        outgoing_account_ = session_.user_id;
        content_store_ok_ = outgoing_account_ > 0 &&
            load_content_receipts(content_store_path(), outgoing_account_, content_receipts_);
    }
    outgoing_generation_ = connection_generation_;
    online_request_ = activity_request_ = content_request_ = 0;
    online_due_us_ = activity_due_us_ = content_due_us_ = 0;
    online_known_ = online_sent_ = false;
    activity_wanted_ = activity_sent_ = {};
    activity_until_us_ = 0;
}

void AppController::dispatch_activity(const ui::UiAction& a) {
    reconcile_outgoing_context();
    if (a.account_id != session_.user_id || session_.user_id <= 0) return;
    // AyuGram ghost mode: no "typing…", no "recording voice…".
    if (a.value == 0 || !ayu::config().send_typing_packets) { activity_wanted_ = {}; return; }
    if (!foreground_ || !model_.chat_open || !model_.can_compose ||
        a.dialog_index != model_.selected_dialog || a.dialog_index >= model_.dialogs.size() ||
        a.dialog_id != model_.dialogs[a.dialog_index].id || a.topic_id != model_.active_topic_id ||
        !model_.dialogs[a.dialog_index].writable ||
        model_.dialogs[a.dialog_index].kind == DialogKind::Channel) return;
    const auto peer = peer_for_dialog(a.dialog_index);
    if (peer.kind == mtproto::ApiPeerKind::Self ||
        (peer.kind == mtproto::ApiPeerKind::User && peer.user_id == session_.user_id)) return;
    const auto kind = a.value == 1 ? mtproto::ApiActivity::Typing :
                      a.value == 2 ? mtproto::ApiActivity::RecordVoice : mtproto::ApiActivity::None;
    if (kind == mtproto::ApiActivity::None || mtproto::make_set_typing(peer, a.topic_id, kind).empty()) return;
    activity_wanted_ = {peer, a.topic_id, kind};
    last_interaction_us_ = platform::monotonic_time_microseconds();
    activity_until_us_ = last_interaction_us_ + 6 * kSecond;
}

bool AppController::persist_content_receipts() {
    if (!content_store_ok_) return false; // Preserve an unreadable store for recovery.
    if (!save_content_receipts(content_store_path(), outgoing_account_, content_receipts_)) {
        content_dirty_ = true; return false;
    }
    content_dirty_ = false; return true;
}

void AppController::dispatch_content_receipt(const ui::UiAction& a) {
    reconcile_outgoing_context();
    if (a.account_id != session_.user_id || a.account_id <= 0 ||
        !model_.chat_open || a.dialog_index != model_.selected_dialog ||
        a.dialog_index >= model_.dialogs.size() ||
        model_.dialogs[a.dialog_index].id != a.dialog_id ||
        model_.active_topic_id != a.topic_id || a.value <= 0) return;
    const auto peer = peer_for_dialog(a.dialog_index);
    if (peer.kind == mtproto::ApiPeerKind::Self ||
        (peer.kind == mtproto::ApiPeerKind::User && peer.user_id == session_.user_id)) return;
    // AyuGram ghost mode: a played voice message stays "unplayed" for its
    // sender, as a read message stays unread.
    if (!ayu::config().send_read_packets) return;
    const auto m = std::find_if(model_.messages.begin(), model_.messages.end(), [&](const auto& message) {
        return message.id == a.value && !message.outgoing && message.state == MessageState::Confirmed &&
            message.media.kind == MediaKind::Voice && message.media.local_path == a.path && !a.path.empty();
    });
    if (m == model_.messages.end()) return;
    const std::vector<mtproto::ApiMessage>* history = nullptr;
    if (a.topic_id > 0) {
        if (auto* h = forum_topic_history(peer, a.topic_id, false)) history = &h->messages;
    } else {
        const auto index = canonical_index_for_peer(peer);
        if (index < histories_.size()) history = &histories_[index];
    }
    if (!history || std::none_of(history->begin(), history->end(), [&](const auto& message) {
        return message.id == a.value && !message.outgoing && message.media_unread &&
               message.media_info.kind == mtproto::ApiMediaKind::Voice;
    })) return;
    if (std::any_of(content_receipts_.begin(), content_receipts_.end(), [&](const auto& r) {
        return same_peer(r.peer, peer) && r.message == a.value;
    })) return;
    if (!content_store_ok_ || content_receipts_.size() == kMaxContentReceipts) {
        model_.detail = "Played locally; read status could not be saved"; return;
    }
    content_receipts_.push_back({peer, a.value}); content_dirty_ = true;
    if (!persist_content_receipts()) model_.detail = "Played locally; read status is waiting for SD storage";
}

void AppController::pump_outgoing_status(std::int64_t now) {
    reconcile_outgoing_context();
    if (content_dirty_ && now >= content_due_us_) {
        if (!persist_content_receipts()) content_due_us_ = now + 5 * kSecond;
    }
    if (auth_mode_ || session_.user_id <= 0 || !api_initialized_ || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open || model_.cached_read_only ||
        model_.phase == AppPhase::SessionRevoked || model_.logout_pending ||
        flood_wait_until_us_ > platform::unix_time_microseconds()) return;
    std::string error;
    // AyuGram ghost mode: the account reports offline, always.
    const bool online = ayu::config().send_online_packets && foreground_ && (native_input_ ||
        (last_interaction_us_ > 0 && now - last_interaction_us_ < 60 * kSecond));
    if (online_known_ && online != online_sent_ && !online_request_) online_due_us_ = 0;
    if (outgoing_enabled_ && !online_request_ && now >= online_due_us_ &&
        (!online_known_ || online != online_sent_ || online)) {
        if (connection_->send_rpc(mtproto::make_update_status(!online), online_request_, error)) {
            online_sent_ = online; online_known_ = true;
            online_due_us_ = now + 50 * kSecond;
        } else online_due_us_ = now + 5 * kSecond;
    }

    if (!online || !model_.chat_open || model_.selected_dialog >= model_.dialogs.size() ||
        !model_.can_compose || !same_peer(activity_wanted_.peer, peer_for_dialog(model_.selected_dialog)) ||
        activity_wanted_.topic != model_.active_topic_id ||
        (!native_input_ && now >= activity_until_us_)) activity_wanted_ = {};
    const bool changed = !same_peer(activity_wanted_.peer, activity_sent_.peer) ||
        activity_wanted_.topic != activity_sent_.topic || activity_wanted_.kind != activity_sent_.kind;
    if (changed && activity_sent_.kind != mtproto::ApiActivity::None && !activity_request_) activity_due_us_ = 0;
    if (!activity_request_ && now >= activity_due_us_) {
        ActivityTarget next = activity_wanted_;
        if (changed && activity_sent_.kind != mtproto::ApiActivity::None) {
            next = activity_sent_; next.kind = mtproto::ApiActivity::None;
        }
        if (next.kind != mtproto::ApiActivity::None || activity_sent_.kind != mtproto::ApiActivity::None) {
            if (connection_->send_rpc(mtproto::make_set_typing(next.peer, next.topic, next.kind), activity_request_, error)) {
                activity_sent_ = next.kind == mtproto::ApiActivity::None ? ActivityTarget{} : next;
                activity_due_us_ = now + (next.kind == mtproto::ApiActivity::None ? 0 : 4 * kSecond);
            } else activity_due_us_ = now + 5 * kSecond;
        }
    }
    // Content receipts participate in the account cursor; wait for gap recovery.
    if (content_request_ || content_receipts_.empty() || content_dirty_ || !content_store_ok_ ||
        now < content_due_us_ || updates_request_id_ || update_sync_phase_ != UpdateSyncPhase::Idle) return;
    const auto& r = content_receipts_.front();
    if (!connection_->send_rpc(mtproto::make_read_contents(r.peer, {r.message}), content_request_, error))
        content_due_us_ = now + 5 * kSecond;
}

void AppController::stop_outgoing_status() {
    foreground_ = native_input_ = false; activity_wanted_ = {};
    if (auth_mode_ || !api_initialized_ || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_until_us_ > platform::unix_time_microseconds()) return;
    std::int64_t ignored = 0; std::string error;
    if (activity_sent_.kind != mtproto::ApiActivity::None)
        connection_->send_rpc(after(activity_request_, mtproto::make_set_typing(
            activity_sent_.peer, activity_sent_.topic, mtproto::ApiActivity::None)), ignored, error);
    if (online_known_ && online_sent_)
        connection_->send_rpc(after(online_request_, mtproto::make_update_status(true)), ignored, error);
    // Best effort before the socket closes, never wait for a network response.
    connection_->pump();
    online_known_ = online_sent_ = false; activity_sent_ = {};
}

bool AppController::handle_outgoing_status_event(const mtproto::ConnectionEvent& e) {
    reconcile_outgoing_context();
    auto* slot = e.value && e.value == online_request_ ? &online_request_ :
                 e.value && e.value == activity_request_ ? &activity_request_ :
                 e.value && e.value == content_request_ ? &content_request_ : nullptr;
    if (!slot) return false;
    if (e.type == mtproto::ConnectionEventType::OutgoingMessageRetried) {
        *slot = e.replacement_message_id; return true;
    }
    if (e.type != mtproto::ConnectionEventType::RpcResult && e.type != mtproto::ConnectionEventType::RpcError) return false;
    const auto now = platform::monotonic_time_microseconds();
    *slot = 0;
    bool accepted = false; std::string error; mtproto::AffectedMessagesResult affected;
    const bool content = slot == &content_request_;
    const bool channel = content && !content_receipts_.empty() &&
                         content_receipts_.front().peer.kind == mtproto::ApiPeerKind::Channel;
    if (e.type == mtproto::ConnectionEventType::RpcResult) {
        if (content && !channel) accepted = mtproto::parse_affected_messages(e.body, affected, error);
        else if (!mtproto::parse_bool_result(e.body, accepted, error)) accepted = false;
    }
    if (slot == &online_request_) {
        if (!accepted) { online_known_ = false; online_due_us_ = now + 10 * kSecond; }
    } else if (slot == &activity_request_) {
        if (!accepted) { activity_sent_ = {}; activity_due_us_ = now + 6 * kSecond; }
        else if (activity_wanted_.kind != activity_sent_.kind ||
                 !same_peer(activity_wanted_.peer, activity_sent_.peer) ||
                 activity_wanted_.topic != activity_sent_.topic) activity_due_us_ = 0;
    } else if (!content_receipts_.empty()) {
        if (!accepted) {
            if (e.type == mtproto::ConnectionEventType::RpcError &&
                (e.detail == "MESSAGE_ID_INVALID" || e.detail == "MSG_ID_INVALID" ||
                 e.detail == "CHANNEL_PRIVATE" || e.detail == "CHAT_ID_INVALID")) {
                content_receipts_.erase(content_receipts_.begin()); content_dirty_ = true;
                persist_content_receipts();
            }
            content_due_us_ = now + 10 * kSecond; return true;
        }
        const auto receipt = content_receipts_.front();
        const auto old_state = update_state_;
        if (!channel) {
            if (has_update_state_ && update_state_.valid() && affected.pts_count >= 0 &&
                affected.pts >= update_state_.pts &&
                static_cast<std::int64_t>(affected.pts) == static_cast<std::int64_t>(update_state_.pts) + affected.pts_count)
                update_state_.pts = affected.pts;
            else if (!has_update_state_ || affected.pts > update_state_.pts)
                schedule_update_sync("content receipt cursor gap");
        }
        apply_read_message_contents({receipt.message}, channel ? peer_ref_for(receipt.peer) : mtproto::ApiPeerRef{});
        if (!save_dialog_cache(error)) {
            update_state_ = old_state; read_cache_dirty_ = true;
            read_cache_retry_us_ = platform::unix_time_microseconds() + kSecond;
            schedule_update_sync("content receipt checkpoint pending");
        }
        content_receipts_.erase(content_receipts_.begin()); content_dirty_ = true;
        persist_content_receipts(); content_due_us_ = now + kSecond;
        rebuild_model();
    }
    return true;
}
}
