#include <cassert>
#include <cstdlib>
#include <iostream>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "tg3ds/app/controller.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/platform/slow_trace.hpp"

namespace tg3ds::app {
struct AppControllerTestAccess {
    static void seed(AppController& c) {
        c.session_.user_id=1;c.session_.api_id=1;
        c.histories_.assign(1,{});c.history_loaded_.assign(1,true);
        c.history_complete_.assign(1,false);c.unread_counts_.assign(1,0);
        c.dialog_previews_.assign(1,{});c.read_inbox_max_ids_.assign(1,0);
        c.server_read_inbox_max_ids_.assign(1,0);c.read_outbox_max_ids_.assign(1,0);
        c.read_report_due_us_.assign(1,0);c.model_.phase=AppPhase::Ready;
        mtproto::ApiContact contact;contact.peer={mtproto::ApiPeerKind::Channel,99,8};
        contact.title="Synthetic channel";contact.broadcast=true;contact.from_dialogs=true;
        c.contacts_.push_back(contact);c.append_canonical_slot();c.history_loaded_[1]=true;
        mtproto::ApiMessage message;message.id=10;message.text="Ordinary post";
        message.peer={mtproto::ApiPeerType::Channel,99};c.histories_[1]={message};
        c.recent_dialog_peers_.push_back(contact.peer);c.rebuild_model();
        for(std::size_t i=0;i<c.model_.dialogs.size();++i)
            if(c.model_.dialogs[i].kind==DialogKind::Channel)c.model_.selected_dialog=i;
        c.model_.chat_open=true;c.rebuild_model();c.reset_sponsored();
        assert(c.model_.messages.size()==1);
    }
    struct Loopback {
        AppController& c;int listener=-1,peer=-1;
        explicit Loopback(AppController& controller):c(controller) {
            listener=socket(AF_INET,SOCK_STREAM,0);assert(listener>=0);
            sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
            assert(bind(listener,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0);
            socklen_t size=sizeof(address);assert(getsockname(listener,reinterpret_cast<sockaddr*>(&address),&size)==0);
            assert(listen(listener,1)==0);c.session_.server_address="127.0.0.1";
            c.session_.port=ntohs(address.sin_port);c.session_.dc_id=2;c.runtime_state_.session_id=12345;
            c.connection_=std::make_unique<mtproto::Connection>(c.session_,c.runtime_state_);
            std::string error;assert(c.connection_->start(error));peer=accept(listener,nullptr,nullptr);assert(peer>=0);
            c.connection_->pump();assert(c.connection_->phase()==mtproto::ConnectionPhase::Open);c.api_initialized_=true;
        }
        ~Loopback(){c.connection_->close();close(peer);close(listener);}
    };
    static std::vector<std::uint8_t> response() {
        mtproto::TlWriter w;w.put_u32(0xffda656d);w.put_u32(0);w.put_u32(0x1cb5c415);w.put_i32(1);
        w.put_u32(0x7dbf8673);w.put_u32(1<<12);w.put_bytes({1,2,3});
        w.put_string("https://t.me/synthetic");w.put_string("Synthetic ad");w.put_string("Sponsored text");w.put_string("Open");
        for(int i=0;i<2;++i){w.put_u32(0x1cb5c415);w.put_i32(0);}return w.take();
    }
    static mtproto::ConnectionEvent event(std::int64_t id,std::vector<std::uint8_t> body) {
        mtproto::ConnectionEvent e;e.type=mtproto::ConnectionEventType::RpcResult;e.value=id;e.body=std::move(body);return e;
    }
    static ui::UiAction action(AppController& c,ui::UiActionType type) {
        ui::UiAction a{type};a.account_id=1;a.dialog_id=c.model_.dialogs[c.model_.selected_dialog].id;
        a.random_id={1,2,3};return a;
    }
    static void run(const std::string& base) {
        AppController c(base+".session",base);seed(c);Loopback socket(c);
        c.pump_sponsored();assert(c.sponsored_.requests.size()==1);
        c.pump_sponsored();assert(c.sponsored_.requests.size()==1); // no duplicate query
        const auto query=c.sponsored_.requests.begin()->first;
        assert(c.handle_sponsored_event(event(query,response())));
        assert(c.model_.messages.size()==2&&c.model_.messages.back().sponsored);
        assert(c.histories_[1].size()==1&&c.read_inbox_max_ids_[1]==0&&c.queued_sends_.empty()&&!c.pending_send_.active);
        c.pump_sponsored();assert(c.sponsored_.requests.empty()); // 5 minute cache
        auto view=action(c,ui::UiActionType::ViewSponsoredMessage);
        view.account_id=2;c.dispatch_sponsored(view);assert(c.sponsored_.requests.empty());
        view.account_id=1;view.dialog_id++;c.dispatch_sponsored(view);assert(c.sponsored_.requests.empty());
        view=action(c,ui::UiActionType::ViewSponsoredMessage);c.dispatch_sponsored(view);
        assert(c.sponsored_.requests.size()==1);c.dispatch_sponsored(view);assert(c.sponsored_.requests.size()==1);
        auto id=c.sponsored_.requests.begin()->first;
        mtproto::ConnectionEvent failed;failed.type=mtproto::ConnectionEventType::RpcError;failed.value=id;failed.detail="TEMPORARY";
        assert(c.handle_sponsored_event(failed));assert(!c.sponsored_.channels.at(99).ads[0].view_pending);
        c.dispatch_sponsored(view);assert(c.sponsored_.requests.empty());
        c.sponsored_.channels.at(99).ads[0].view_retry_at=0;c.dispatch_sponsored(view);
        id=c.sponsored_.requests.begin()->first;assert(c.handle_sponsored_event(event(id,{0xb5,0x75,0x72,0x99})));
        c.dispatch_sponsored(view);assert(c.sponsored_.requests.empty()); // acked impression exactly once
        auto report=action(c,ui::UiActionType::ReportSponsoredMessage);report.report_option={9};
        c.dispatch_sponsored(report);assert(c.sponsored_.requests.empty()); // unbound option rejected
        report.report_option.clear();c.dispatch_sponsored(report);assert(c.model_.sponsored_report.pending);
        id=c.sponsored_.requests.begin()->first;
        mtproto::TlWriter options;options.put_u32(0x846f9e42);options.put_string("Why?");
        options.put_u32(0x1cb5c415);options.put_i32(1);options.put_u32(0x430d3150);options.put_string("Spam");options.put_bytes({7});
        c.handle_sponsored_event(event(id,options.take()));assert(c.model_.sponsored_report.options.size()==1);
        report.report_option={7};c.dispatch_sponsored(report);assert(c.sponsored_.requests.size()==1);
        id=c.sponsored_.requests.begin()->first;c.handle_sponsored_event(event(id,{0x49,0x88,0x79,0xad}));
        assert(c.model_.messages.size()==1&&c.histories_[1].size()==1&&c.model_.sponsored_report.feedback=="Report sent");
        // An expired ad disappears and is queried again. Old generation's
        // response/timeout must not replace or unblock the fresh request.
        auto& channel=c.sponsored_.channels.at(99);channel.fetched_at-=300000001;c.pump_sponsored();
        assert(c.sponsored_.requests.size()==1);id=c.sponsored_.requests.begin()->first;
        auto stale=c.sponsored_.requests.begin()->second;stale.sent_at-=30000001;
        ++channel.generation;c.sponsored_.requests.emplace(id+4,stale);
        c.sponsored_.requests.at(id).generation=channel.generation;
        c.pump_sponsored();assert(channel.pending&&c.sponsored_.requests.size()==1);
        c.sponsored_.requests.emplace(id+4,stale);c.handle_sponsored_event(event(id+4,response()));
        assert(channel.pending&&!channel.loaded&&c.model_.messages.size()==1);
        c.handle_sponsored_event(event(id,response()));assert(c.model_.messages.size()==2);
        // Ads cannot be injected into an older history window.
        c.dialog_previews_[1].id=20;c.rebuild_model();assert(c.model_.messages.size()==1);
        c.dialog_previews_[1].id=10;c.rebuild_model();assert(c.model_.messages.size()==2);
        // Main-controller error processing must retain Telegram flood limits.
        auto click=action(c,ui::UiActionType::ClickSponsoredMessage);c.dispatch_sponsored(click);
        id=c.sponsored_.requests.begin()->first;failed.value=id;failed.detail="FLOOD_WAIT_123";
        c.handle_connection_event(failed);assert(c.flood_wait_until_us_>platform::unix_time_microseconds()+120000000);
        c.dispatch_sponsored(click);assert(c.sponsored_.requests.empty());c.flood_wait_until_us_=0;
        // Thumbnail completion is RAM-only and scoped to the exact cache generation.
        AppController::PendingMedia media;media.active=true;media.kind=AppController::MediaRequestKind::SponsoredThumbnail;
        media.peer={mtproto::ApiPeerKind::Channel,99,8};media.sponsored_account=1;media.sponsored_random_id={1,2,3};
        media.sponsored_generation=channel.generation-1;media.media.id=77;
        channel.ads[0].data.media.id=77;c.complete_sponsored_media(media,{1,2,3});assert(channel.ads[0].data.media.thumbnail.empty());
        media.sponsored_generation=channel.generation;c.complete_sponsored_media(media,{1,2,3});
        assert(channel.ads[0].data.media.thumbnail==std::vector<std::uint8_t>({1,2,3}));
        assert(c.model_.messages.back().media.local_path.empty());
        c.session_.user_id=2;c.pump_sponsored();assert(c.sponsored_.account==2);
        assert(c.sponsored_.channels.empty()&&c.model_.sponsored_report.random_id.empty());
    }
};
}
int main(){char base[]="/tmp/tg3ds-sponsored-controller.XXXXXX";auto* dir=mkdtemp(base);assert(dir);
 tg3ds::app::AppControllerTestAccess::run(std::string(dir)+"/cache");
 std::cout<<"sponsored controller: loopback query, cache/identity, impression retry, report, stale generations, flood and RAM media passed\n";
}
