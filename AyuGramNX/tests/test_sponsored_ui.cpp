#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/ui/sponsored_links.hpp"
#include <cassert>
#include <iostream>
#include <limits>
namespace tg3ds::platform { extern std::int64_t ui_test_time; }
namespace tg3ds::ui {
std::size_t measure_calls=0;
extern int audio_stops;
struct NativeUiAcceptance {
static std::vector<UiAction> actions(TelegramUi& ui) {
    std::vector<UiAction> a; UiAction item; while(ui.take_action(item)) a.push_back(std::move(item)); return a;
}
static void run() {
    AppModel model; model.account_id=77;model.chat_open=true;model.connected=true;
    model.dialogs.resize(1);model.dialogs[0].id=44;model.dialogs[0].kind=DialogKind::Channel;
    Message post;post.id=123;post.text=std::string(500,'x');
    Message ad;ad.id=std::numeric_limits<std::int64_t>::min()+1;ad.text="A short sponsored body";
    ad.sponsored=std::make_shared<SponsoredMessageInfo>();ad.sponsored->random_id={0,255,12};
    ad.sponsored->title="Sponsor";ad.sponsored->url="https://outside.example/ad";ad.sponsored->can_report=true;
    model.messages={post,ad}; TelegramUi ui(model);ui.last_account_id_=77;
    ui.jump_to_latest();assert(ui.focused_message_id_==123);assert(!ui.sponsored_scroll_open_);
    const auto& metrics=measure_conversation(model,ui.layout_);
    const auto offset=metrics.offsets[1];
    assert(ui.effective_conversation_scroll()==latest_regular_scroll(model.messages,metrics));
    ui.after_draw_sponsored(metrics,offset);for(const auto& a:actions(ui))assert(a.type!=UiActionType::ViewSponsoredMessage);
    ui.select_message(1);assert(ui.focused_message_id_==ad.id&&ui.sponsored_scroll_open_);
    for(const auto& a:actions(ui))if(a.type==UiActionType::SetHistoryAnchor)assert(a.value==0);
    // A clipped first character/last line must not report an impression.
    const auto g=sponsored_card_geometry(ui.layout_.line_count(1,ad,{},0),false);
    ui.after_draw_sponsored(metrics,offset+g.text_top+0.1f);assert(actions(ui).empty());
    ui.after_draw_sponsored(metrics,offset+g.text_bottom-metrics.viewport-0.1f);assert(actions(ui).empty());
    ui.after_draw_sponsored(metrics,offset+g.text_top);auto a=actions(ui);
    assert(a.size()==1&&a[0].type==UiActionType::ViewSponsoredMessage&&a[0].random_id==ad.sponsored->random_id);
    assert(a[0].account_id==77&&a[0].dialog_id==44&&a[0].topic_id==0);
    ui.after_draw_sponsored(metrics,offset+g.text_top);assert(actions(ui).empty());
    platform::ui_test_time += 4999999;ui.after_draw_sponsored(metrics,offset+g.text_top);assert(actions(ui).empty());
    ++platform::ui_test_time;ui.after_draw_sponsored(metrics,offset+g.text_top);a=actions(ui);
    assert(a.size()==1&&a[0].type==UiActionType::ViewSponsoredMessage); // controller retries failed views
    model.can_compose=model.can_react=model.can_forward=true;
    assert(!ui.selected_message_manageable()&&!ui.selected_message_reactable()&&!ui.selected_message_forwardable());
    const auto normal_actions=ui.message_actions();assert(!normal_actions.reply&&!normal_actions.link&&!normal_actions.react&&!normal_actions.forward);
    assert(ui.handle_sponsored_history(KEY_SELECT,{}));assert(actions(ui).empty());
    assert(ui.handle_sponsored_history(KEY_A,{}));a=actions(ui);
    assert(a.size()==1&&a[0].type==UiActionType::ClickSponsoredMessage&&a[0].value==0);
    assert(ui.sponsored_panel_==TelegramUi::SponsoredPanel::Confirm&&!ui.link_viewer_open_);
    ui.handle_sponsored_input(KEY_B,0,{});assert(!ui.link_viewer_open_&&actions(ui).empty());
    ui.handle_sponsored_history(KEY_A,{});actions(ui);ui.handle_sponsored_input(KEY_A,0,{});
    assert(ui.sponsored_link_viewer_&&ui.link_targets_[0].target==ad.sponsored->url);assert(actions(ui).empty());
    ui.close_link_viewer();model.messages[1].sponsored->url="https://t.me/telegram/123";
    ui.handle_sponsored_history(KEY_A,{});a=actions(ui);
    assert(a.size()==2&&a[0].type==UiActionType::ClickSponsoredMessage&&a[1].type==UiActionType::OpenSponsoredLink);
    assert(a[1].path=="https://t.me/telegram/123"&&a[1].random_id==ad.sponsored->random_id);
    ui.handle_sponsored_history(KEY_Y,{});a=actions(ui);
    assert(a.size()==1&&a[0].type==UiActionType::ReportSponsoredMessage&&a[0].report_option.empty());
    ui.handle_sponsored_input(KEY_A,0,{});assert(actions(ui).empty());
    model.sponsored_report.random_id=ad.sponsored->random_id;model.sponsored_report.revision=1;
    model.sponsored_report.options={{"Reason",{1,2}},{"Other",{4,5}}};
    ui.handle_sponsored_input(KEY_A,0,{});assert(actions(ui).empty()); // stale tap on changed options
    ui.handle_sponsored_input(KEY_DDOWN,0,{});ui.handle_sponsored_input(KEY_A,0,{});a=actions(ui);
    assert(a.size()==1&&a[0].report_option==std::vector<std::uint8_t>({4,5}));
    ui.handle_sponsored_input(KEY_A,0,{});assert(actions(ui).empty()); // no duplicate pending report
    model.sponsored_report.feedback="Ad reported";model.sponsored_report.revision=2;model.sponsored_report.options.clear();
    model.messages.pop_back();ui.reconcile_sponsored();
    assert(ui.sponsored_panel_==TelegramUi::SponsoredPanel::Report&&ui.sponsored_panel_text()=="Ad reported");
    ++model.account_id;ui.reconcile_sponsored();assert(!ui.sponsored_context_&&!ui.link_viewer_open_);
    // Media loads only when that exact rectangle is visible, once per random ID.
    model.account_id=77;ad.media.kind=MediaKind::Video;ad.sponsored->photo.kind=MediaKind::Photo;
    model.messages={post,ad};ui.focused_message_=1;ui.sponsored_scroll_open_=true;
    ui.report_sponsored_view(ad);actions(ui);
    auto media_metrics=measure_conversation(model,ui.layout_);
    auto media_g=sponsored_card_geometry(ui.layout_.line_count(1,ad,{},0),true);
    media_metrics.viewport=20;
    ui.after_draw_sponsored(media_metrics,media_metrics.offsets[1]+media_g.text_top);assert(actions(ui).empty());
    ui.after_draw_sponsored(media_metrics,media_metrics.offsets[1]);a=actions(ui);
    assert(a.size()==1&&a[0].type==UiActionType::LoadSponsoredMedia&&a[0].value==1);
    ui.after_draw_sponsored(media_metrics,media_metrics.offsets[1]+media_g.media_top);a=actions(ui);
    assert(a.size()==1&&a[0].type==UiActionType::LoadSponsoredMedia&&a[0].value==0);
    ui.after_draw_sponsored(media_metrics,media_metrics.offsets[1]+media_g.media_top);assert(actions(ui).empty());
    ui.bind_sponsored(ad);ui.sponsored_panel_=TelegramUi::SponsoredPanel::Links;
    ui.sponsored_choice_=ui.sponsored_links_.size()-1;ui.handle_sponsored_input(KEY_A,0,{});a=actions(ui);
    assert(a.size()==2&&a[0].type==UiActionType::ClickSponsoredMessage&&a[0].value==1);
    // Removal, replacement, TTL and newly applied spoiler stop active audio.
    for(int cause=0;cause<4;++cause) {
        Message voice;voice.id=9;voice.media.id=55;voice.media.kind=MediaKind::Voice;voice.media.local_path="voice.ogg";
        model.messages={voice};ui.remember_playing_message(voice);const auto before=audio_stops;
        ui.reconcile_playing_message();assert(audio_stops==before);
        if(cause==0)model.messages.clear();else if(cause==1)model.messages[0].media.ttl_seconds=5;
        else if(cause==2)model.messages[0].media.spoiler=true;else model.messages[0].media.id=56;
        ui.reconcile_playing_message();assert(audio_stops==before+1&&ui.playing_message_id_==0);
    }
}
};
}
int main() {
    using tg3ds::ui::sponsored_link_needs_confirmation;
    for(const auto& url:{"https://t.me/a","https://telegram.org/a","https://x.telegram.org/a","https://telegra.ph/a","https://te.legra.ph/a","https://fragment.com/a"})assert(!sponsored_link_needs_confirmation(url));
    for(const auto& url:{"https://t.me.evil.test/a","https://telegram.org@evil.test","https://evil.test/?t.me","https://telegraph/a","https://t.me:443/a","https://t.me\\@evil.test","javascript:alert(1)"})assert(sponsored_link_needs_confirmation(url));
    tg3ds::ui::NativeUiAcceptance::run();
    std::cout<<"SPONSORED UI PASS: explicit scroll, full-text impression bounds/dedup, real click flags, URL confirmation/cancel/deep link, report options/races, context reset, visible media loads, playback expiry/spoiler\n";
}
