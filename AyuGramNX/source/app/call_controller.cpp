#include <algorithm>

#include "tg3ds/app/controller.hpp"
#include "tg3ds/mtproto/message_parser.hpp"
#include "tg3ds/platform/slow_trace.hpp"
namespace tg3ds::app {
void AppController::ensure_calls() {
    if (calls_) return;
    model_.call.revision = ~std::uint64_t{0};
    calls_ = std::make_unique<calls::CallSession>(
        [this](const calls::Bytes& body, std::int64_t& request) {
            if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open ||
                auth_mode_ || suspended_)
                return false;
            std::string error;
            const bool sent = connection_->send_rpc(body, request, error);
            // Call packets are ephemeral. The existing transport-state checkpoint
            // persists MTProto counters; no voice or call keys go to disk.
            return sent;
        });
}
void AppController::pump_calls() {
    if (!calls_) return;
    if (model_.account_id && model_.account_id != session_.user_id) calls_->disconnect();
    calls_->pump(platform::monotonic_time_microseconds() / 1000);
    if (model_.call.revision != calls_->view().revision) {
        model_.call = calls_->view();
        for (const auto& contact : contacts_)
            if (contact.peer.kind == mtproto::ApiPeerKind::User &&
                contact.peer.user_id == model_.call.peer_id && !contact.title.empty()) {
                model_.call.title = contact.title;
                break;
            }
    }
}
void AppController::dispatch_call(const ui::UiAction& action) {
    ensure_calls();
    const auto now = platform::monotonic_time_microseconds() / 1000;
    if (action.type == ui::UiActionType::StartCall) {
        platform::record_diagnostic_event("call/start-click");
        if (action.account_id != session_.user_id || action.dialog_index >= model_.dialogs.size() ||
            model_.dialogs[action.dialog_index].id != action.dialog_id ||
            model_.dialogs[action.dialog_index].kind != DialogKind::Direct)
            return;
        if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
            calls_->report_start_error(title_for_dialog(action.dialog_index),
                                       "Connect to Telegram first");
            pump_calls();
            return;
        }
        const auto peer = peer_for_dialog(action.dialog_index);
        if (peer.kind != mtproto::ApiPeerKind::User || !peer.access_hash ||
            peer.user_id == session_.user_id) {
            calls_->report_start_error(title_for_dialog(action.dialog_index),
                                       "This chat cannot receive calls");
            pump_calls();
            return;
        }
        if (!calls_->dial(session_.user_id, peer.user_id, peer.access_hash,
                          title_for_dialog(action.dialog_index), now))
            if (!calls_->view().visible())
                calls_->report_start_error(title_for_dialog(action.dialog_index),
                                           "Could not start call");
    } else {
        if (action.account_id != session_.user_id) return;
        if (action.type == ui::UiActionType::AcceptCall) (void)calls_->accept(now);
        if (action.type == ui::UiActionType::HangupCall) calls_->hangup(now);
        if (action.type == ui::UiActionType::MuteCall) calls_->toggle_mute();
        if (action.type == ui::UiActionType::CloseCall) calls_->close();
    }
    pump_calls();
}
bool AppController::handle_call_event(const mtproto::ConnectionEvent& event) {
    if (!calls_) return false;
    if (event.type == mtproto::ConnectionEventType::Closed ||
        event.type == mtproto::ConnectionEventType::Error) {
        calls_->disconnect();
        pump_calls();
        return false;
    }
    if (event.type == mtproto::ConnectionEventType::OutgoingMessageRetried) {
        calls_->rpc_retried(event.value, event.replacement_message_id);
        return false;
    }
    if (event.type != mtproto::ConnectionEventType::RpcResult &&
        event.type != mtproto::ConnectionEventType::RpcError)
        return false;
    const bool handled = calls_->rpc_result(
        event.value, event.body,
        event.type == mtproto::ConnectionEventType::RpcError ? event.detail : std::string{},
        platform::monotonic_time_microseconds() / 1000);
    if (handled) {
        // discardCall returns ordinary Updates, including the call-history
        // service message. Reconcile their pts/seq through the normal ledger.
        if (event.type == mtproto::ConnectionEventType::RpcResult && event.body.size() >= 4) {
            const auto constructor =
                std::uint32_t(event.body[0]) | (std::uint32_t(event.body[1]) << 8) |
                (std::uint32_t(event.body[2]) << 16) | (std::uint32_t(event.body[3]) << 24);
            if (mtproto::is_updates_constructor(constructor)) {
                mtproto::UpdatesResult updates;
                std::string error;
                if (mtproto::parse_updates(event.body, updates, error)) {
                    apply_call_updates(event.body, updates);
                    apply_updates(updates);
                } else {
                    require_dialog_reconciliation();
                    schedule_update_sync("call result updates could not be decoded");
                }
            }
        }
        pump_calls();
    }
    return handled;
}
void AppController::apply_call_updates(const std::vector<std::uint8_t>& body,
                                       const mtproto::UpdatesResult& updates) {
    if (auth_mode_ || session_.user_id <= 0 ||
        !std::any_of(updates.updates.begin(), updates.updates.end(),
                     [](const mtproto::ApiUpdate& u) {
                         return u.kind == mtproto::ApiUpdateKind::PhoneCall ||
                                u.kind == mtproto::ApiUpdateKind::PhoneSignaling;
                     }))
        return;
    calls::PhoneUpdates phone;
    if (!calls::parse_phone_updates(body, phone)) return;
    ensure_calls();
    calls_->updates(
        phone, session_.user_id,
        platform::unix_time_microseconds() / 1000000 + runtime_state_.time_offset_seconds,
        platform::monotonic_time_microseconds() / 1000);
    pump_calls();
    if (model_.call.title.rfind("Telegram user ", 0) == 0)
        for (const auto& user : updates.users)
            if (user.id == model_.call.peer_id) {
                model_.call.title = user.title();
                break;
            }
}
void AppController::stop_calls(bool notify) {
    if (!calls_) return;
    if (notify) {
        calls_->hangup(platform::monotonic_time_microseconds() / 1000);
        // send_rpc queues bytes; give the nonblocking transport one chance to
        // flush the hangup before sleep/shutdown closes the socket.
        if (connection_ && connection_->phase() == mtproto::ConnectionPhase::Open)
            connection_->pump();
    }
    calls_->disconnect();
    pump_calls();
}
}  // namespace tg3ds::app
