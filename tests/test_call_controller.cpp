#include <unistd.h>
#include "call_test_gzip.hpp"

#include <cassert>
#include <cstdlib>
#include <iostream>

#include "tg3ds/app/controller.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
namespace tg3ds::app {
struct AppControllerTestAccess {
    static void run(const std::string& root) {
        AppController c(root + "/session", root + "/state");
        c.session_.user_id = 22;
        c.session_.api_id = 1;
        c.model_.account_id = 22;
        // Console wall clock is deliberately an hour behind Telegram's clock.
        c.runtime_state_.time_offset_seconds = 3600;
        c.has_update_state_ = true;
        c.update_state_ = {100, 0, 1700000000, 1, 0};
        c.model_.phase = AppPhase::Ready;
        mtproto::TlWriter w;
        namespace k = mtproto::tl_schema::ctor;
        const auto date =
            static_cast<std::int32_t>(platform::unix_time_microseconds() / 1000000 + 3600);
        w.put_u32(k::updateShort);
        w.put_u32(k::updatePhoneCall);
        w.put_u32(k::phoneCallRequested);
        w.put_u32(0);
        w.put_i64(77);
        w.put_i64(99);
        w.put_i32(date);
        w.put_i64(11);
        w.put_i64(22);
        w.put_bytes(std::vector<std::uint8_t>(32, 7));
        w.put_u32(k::phoneCallProtocol);
        w.put_u32(2);
        w.put_i32(65);
        w.put_i32(92);
        w.put_u32(0x1cb5c415);
        w.put_i32(1);
        w.put_string("2.7.7");
        w.put_i32(date);
        mtproto::ConnectionEvent event;
        event.type = mtproto::ConnectionEventType::IncomingMessage;
        event.body = call_test_gzip(w.take());
        c.handle_connection_event(event);
        assert(c.model_.call.phase == calls::CallPhase::Incoming && c.model_.call.peer_id == 11);
        assert(!c.update_sync_again_ && !c.force_dialog_refresh_after_updates_ &&
               !c.updates_request_id_);
        assert(c.update_state_.seq == 1 && c.update_state_.pts == 100);
        // Repeated signaling does not turn the fast media-control stream into
        // dialog reconciliation or read-receipt/cache work.
        c.has_update_state_ = false;
        for (unsigned i = 0; i < 100; ++i) {
            mtproto::TlWriter signal;
            signal.put_u32(k::updateShort);
            signal.put_u32(k::updatePhoneCallSignalingData);
            signal.put_i64(77);
            signal.put_bytes({1, 2, 3});
            signal.put_i32(date);
            event.body = call_test_gzip(signal.take());
            c.handle_connection_event(event);
        }
        assert(!c.update_sync_again_ && !c.force_dialog_refresh_after_updates_);
        ui::UiAction stale;
        stale.type = ui::UiActionType::AcceptCall;
        stale.account_id = 123;
        c.dispatch(stale);
        assert(c.model_.call.phase == calls::CallPhase::Incoming);
        ui::UiAction decline;
        decline.type = ui::UiActionType::HangupCall;
        decline.account_id = 22;
        c.dispatch(decline);
        assert(c.model_.call.phase == calls::CallPhase::Ended);
        decline.type = ui::UiActionType::CloseCall;
        c.dispatch(decline);
        assert(!c.model_.call.visible());
        // A fresh session must publish its state despite equal revision counters.
        c.calls_.reset();
        c.ensure_calls();
        c.pump_calls();
        assert(!c.model_.call.visible());
        // Valid profile click while offline must show an actionable call error,
        // rather than hiding the reason behind the still-open profile.
        c.model_.dialogs.resize(1);
        c.model_.dialogs[0].id=11;
        c.model_.dialogs[0].kind=DialogKind::Direct;
        c.model_.dialogs[0].title="Offline peer";
        ui::UiAction start;
        start.type=ui::UiActionType::StartCall;start.account_id=22;
        start.dialog_index=0;start.dialog_id=11;
        c.dispatch(start);
        assert(c.model_.call.phase==calls::CallPhase::Failed);
        assert(c.model_.call.detail=="Connect to Telegram first");
        assert(c.model_.phase==AppPhase::Ready);
        c.dispatch(decline);
        assert(!c.model_.call.visible());
        c.dispatch(start);
        assert(c.model_.call.phase==calls::CallPhase::Failed);
    }
};
}  // namespace tg3ds::app
int main() {
    char root[] = "/tmp/tg3ds-call-controller.XXXXXX";
    assert(mkdtemp(root));
    tg3ds::app::AppControllerTestAccess::run(root);
    std::cout << "CALL CONTROLLER PASS: pushed incoming call, server-adjusted clock, no signaling "
                 "sync churn, stale account input, decline/close/recreation\n";
}
