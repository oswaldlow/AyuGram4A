#include "tg3ds/ui/draft_store.hpp"
#pragma once
// Offline native acceptance only. No controller, credentials or Telegram RPC.
#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/ui/message_actions_view.hpp"
#include "tg3ds/ui/link_view.hpp"
#include "tg3ds/ui/media_view.hpp"
#include "tg3ds/ui/media_renderer.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/editor_view.hpp"
#include "tg3ds/ui/visual_fixture.hpp"
#include "tg3ds/ui/peer_profile_view.hpp"
#include "tg3ds/ui/unicode.hpp"
#include "tg3ds/ui/fonts.hpp"
#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/ui/avatar_cache.hpp"
#include "tg3ds/calls/audio.hpp"
#include "tg3ds/calls/wire.hpp"
#include "native_call_benchmark.hpp"
#include "native_call_lifecycle.hpp"
#include "native_call_media.hpp"
#include "tg3ds/platform/memory_usage.hpp"
#include <array>
#include <cstdio>
#include <memory>
#include <limits>

namespace tg3ds::ui {
struct NativeUiAcceptance {
    static constexpr unsigned kFramesPerScene = 72;
    static constexpr const char* names[] = {
        "short-first", "short-last", "long-first", "long-last", "modal-incoming",
        "draft-reject", "group-dates", "native-shell", "fallback-draft", "long-post",
        "long-link", "poll", "contact", "search", "seven-actions", "dialog-reorder", "generic-file", "photo-ready-editor", "light-outgoing-quote", "sections-private", "sections-channels", "sections-empty", "sections-archive", "emoji-large", "emoji-sparse", "recent-emoji", "recent-empty", "recent-full-draft", "shared-files", "shared-empty", "touch-history", "touch-dialogs", "touch-search", "touch-cancel", "touch-tap", "touch-offline", "touch-footer", "touch-attachments", "profile-personal", "profile-group", "profile-long", "profile-error", "presence-online", "presence-typing", "presence-topic", "presence-offline", "tgs-three-reactions", "tgs-mixed", "tgs-picker", "tgs-loop-cache", "tgs-large-loop-cache", "tgs-large-picker-cache", "cloud-draft-import", "cloud-draft-local-choice", "cloud-draft-remote-choice", "cloud-draft-rich-protected", "cloud-draft-open-editor", "cloud-draft-sd-recovery", "rich-mixed", "rich-light", "rich-code-quote", "rich-spoiler-reveal", "rich-spoiler-context", "rich-long-post", "rich-expandable-quote", "format-bold", "format-touch", "format-long", "format-link", "format-edit", "format-cloud", "format-send", "format-recovery", "format-native-multiple-edits", "format-link-input", "outgoing-native-input", "outgoing-voice-receipt", "single-emoji", "single-emoji-reply", "single-custom-emoji", "emoji-flags", "avatars-cold", "avatars-warm", "avatars-disk", "avatars-changed", "avatars-sidebar", "avatars-account", "call-incoming", "call-active", "call-muted", "call-error", "call-ended", "call-profile", "unread-divider", "mixed-script", "sponsored-latest", "sponsored-card-info", "sponsored-external", "sponsored-report", "expired-photo-viewer", "spoiler-photo-viewer"
    };
    std::string label;
    void record_tgs_stats(const char* label,const AnimationStats& stats,int dimension) {
        FILE* f=std::fopen("sdmc:/3ds/telegram-3ds/qa-tgs-performance.tsv","a");
        if(f){std::fprintf(f,"%s\t%d\t%u\t%llu\t%llu\t%llu\t%llu\t%u\t%u\t%u\n",label,dimension,stats.renders,
            static_cast<unsigned long long>(stats.load_us),static_cast<unsigned long long>(stats.renders?stats.render_us/stats.renders:0),
            static_cast<unsigned long long>(stats.max_render_us),static_cast<unsigned long long>(stats.json_bytes),stats.cached_frames,stats.cache_bytes,stats.cache_hits);std::fclose(f);}
    }
    AvatarCacheStats avatar_before{};
    unsigned avatar_wait_frames=0;
    unsigned scene = 0;
    unsigned failures = 0;
    FILE* log = nullptr;
    // Font metrics behind text and emoji placement, so the sizes below are
    // read from the fonts that ship rather than guessed from a screenshot.
    void record_font_metrics() {
        FILE* f = std::fopen("sdmc:/3ds/telegram-3ds/qa-font-metrics.tsv", "w");
        if (!f) return;
        std::fprintf(f, "face\tcell_height\tcell_width\tascent\tline_feed\tsheet\n");
        const auto dump = [f](const char* name, C2D_Font font) {
            const FINF_s* info = font ? C2D_FontGetInfo(font) : nullptr;
            if (!info) { std::fprintf(f, "%s\tmissing\n", name); return; }
            std::fprintf(f, "%s\t%u\t%u\t%u\t%u\t%u\n", name,
                         info->tglp->cellHeight, info->tglp->cellWidth, info->ascent,
                         info->lineFeed, info->tglp->nSheets);
        };
        dump("content", content_font_handle());
        {   // citro2d falls back to the console shared font for a null handle
            const FINF_s* info = C2D_FontGetInfo(nullptr);
            if (info && info->tglp)
                std::fprintf(f, "shared-default\t%u\t%u\t%u\t%u\t%u\n", info->tglp->cellHeight,
                             info->tglp->cellWidth, info->ascent, info->lineFeed, info->tglp->nSheets);
            else std::fprintf(f, "shared-default\tmissing\n");
        }
        dump("system", system_font_handle());
        dump("reading11", reading_font_handle());
        std::fprintf(f, "emoji_em_units\t%.2f\n", static_cast<double>(emoji_em_units()));
        std::fclose(f);
    }
    NativeUiAcceptance() {
        record_font_metrics();
        native_call_benchmark();
        native_call_lifecycle();
        native_call_media();
        FILE* performance=std::fopen("sdmc:/3ds/telegram-3ds/qa-tgs-performance.tsv","w");
        if(performance){std::fprintf(performance,"scene\tdimension\trenders\tload_us\tmean_frame_us\tmax_frame_us\tjson_bytes\tcached_frames\tcache_bytes\tcache_hits\n");std::fclose(performance);}
        std::remove("sdmc:/3ds/telegram-3ds/qa-avatar-memory.tsv");
        log = std::fopen("sdmc:/3ds/telegram-3ds/qa-audit-fixes-state.tsv", "wb");
        if (log) std::fprintf(log,"scene\tcheck\tpass\tfocus\ttarget\tscroll\n");
    }
    ~NativeUiAcceptance() { if(log)std::fclose(log); }
    void check(bool passed, const char* name, const TelegramUi& ui) {
        if (!passed) ++failures;
        if (log) {
            std::fprintf(log,"%s\t%s\t%d\t%lld\t%lld\t%.1f\n", names[scene],name,passed,
                static_cast<long long>(ui.focused_message_id_),static_cast<long long>(ui.action_message_id_),ui.conversation_scroll_);
            std::fflush(log);
        }
    }
    static Message message(int id, std::string text, bool own=false) {
        Message result{id,own?"You":"Alice",std::move(text),"12:30",own};
        result.timestamp=1788600000; return result;
    }
    static void discard_actions(TelegramUi& ui) { UiAction action;while(ui.take_action(action)){} }
    static void press(TelegramUi& ui,u32 key) {
        ui.handle_input(key,0,touchPosition{});
        // Render the production native shell; do not invoke SWKBD applet.
        ui.native_keyboard_requested_=false;
    }
    static void focus(TelegramUi& ui, std::size_t index) {
        ui.focused_message_=index;ui.focused_message_id_=ui.model_.messages[index].id;
        ui.follow_latest_=false;
        const auto metrics=measure_conversation(ui.model_,ui.layout_);
        ui.conversation_scroll_=std::min(metrics.offsets[index],std::max(0.0f,metrics.total-metrics.viewport));
        ui.focused_content_offset_=metrics.offsets[index];
    }
    static std::string draft() { return "Line 1\nLine 2\nLine 3\nLine 4\nLine 5\nLine 6\nLine 7 — хвост"; }
    static void section_fixture(AppModel& model, DialogSection section, bool empty=false) {
        model.chat_open=false;model.forum_open=false;model.messages.clear();
        model.dialog_section=section;model.dialogs.clear();model.selected_dialog=0;
        const char* titles[]={"Saved Messages","Archived Chats","Alice", "Bob", "Project team", "Friends forum", "Nintendo news", "Daily digest"};
        const DialogKind kinds[]={DialogKind::Saved,DialogKind::Folder,DialogKind::Direct,DialogKind::Direct,DialogKind::Group,DialogKind::Group,DialogKind::Channel,DialogKind::Channel};
        for(int i=0;!empty&&i<8;++i) if(dialog_in_section(kinds[i],section)) {
            Dialog d{500+i,titles[i],"The latest message stays readable", "12:30",i};
            d.kind=kinds[i];d.pinned=i==4;model.dialogs.push_back(d);
        }
    }
    void setup(AppModel& model,std::unique_ptr<TelegramUi>& ui) {
        model=make_visual_fixture(28).model;
        model.phase=AppPhase::Ready;model.chat_open=true;model.forum_open=false;model.active_topic_id=0;
        model.can_compose=true;model.can_react=true;model.can_forward=true;model.connected=true;
        model.selected_dialog=0;model.dialogs[0].id=100;model.dialogs[0].title="Audit conversation";
        model.dialogs[0].kind=DialogKind::Direct;model.messages.clear();model.compose_draft.clear();
        model.messages={message(1001,"First"),message(1002,"Middle"),message(1003,"Last")};
        if(scene>=81 && scene<=86) {
            model.account_id=scene==86?9002:9001;model.avatar_epoch=1;
            model.avatar_cache_prefix="sdmc:/3ds/telegram-3ds/qa-avatar";
            model.chat_open=scene==85;model.dialog_section=DialogSection::All;
            model.dialogs.resize(6);model.messages={message(1001,"Аватарки в боковом списке")};
            for(unsigned i=0;i<6;++i){auto& d=model.dialogs[i];d.id=100+i;d.kind=DialogKind::Direct;d.title=std::string("Avatar ")+std::to_string(i+1);d.photo.known=true;d.photo.id=200;d.photo.dc_id=4;}
            if(scene==81) {clear_avatar_cache();for(unsigned i=0;i<64;++i)std::remove((model.avatar_cache_prefix+"-"+std::to_string(i)+".bin").c_str());}
            if(scene==83) clear_avatar_cache();
            if(scene==84){model.dialogs[0].photo.id=201;model.dialogs[1].photo.id=0;}
            avatar_before=avatar_cache_stats();avatar_wait_frames=0;
        }
        if (scene >= 77 && scene <= 79) {
            model.messages = {message(1001, "Single emoji"), message(1002, u8"😀", scene == 78)};
            if (scene == 78) {
                auto& emoji = model.messages.back();emoji.text=u8"👍🏽";
                emoji.reply_to_message_id=1001;emoji.reply_author="Alice";emoji.reply_preview="Does this work?";
                emoji.reactions={{MessageReactionKind::Emoji,u8"❤️",0,3,false}};
            }
            if (scene == 79) {
                auto& emoji=model.messages.back();emoji.entities={{MessageEntityKind::CustomEmoji,0,2,{},23002}};
                CustomEmojiAsset asset;asset.document_id=23002;asset.media.kind=MediaKind::Sticker;
                asset.media.id=23002;asset.media.mime_type="application/x-tgsticker";
                asset.media.local_path="sdmc:/3ds/telegram-3ds/visual-tgs-0.tgs";
                asset.media.transfer_state=MediaTransferState::Ready;
                model.custom_emoji_documents={asset};++model.custom_emoji_revision;
            }
        }
        if(scene==2||scene==3||scene==30||scene==33||scene==35) {
            model.messages.clear();for(int i=0;i<20;++i)model.messages.push_back(message(1100+i,"Message "+std::to_string(i+1)));
        }
        if(scene==94) {
            // One line of every script the client mixes: bundled Cyrillic and
            // Latin, shared-font Japanese, and an emoji. They must share one
            // baseline and one apparent size.
            model.messages={message(1001,u8"Русский 日本語 and emoji \U0001f5a4"),
                            message(1002,u8"日本語 mixed \U0001f525 line",true)};
        }
        if(scene==93) {
            // Three unread incoming messages: the chat must open at the first
            // of them under an "Unread messages" divider, not at the newest.
            model.messages.clear();for(int i=0;i<20;++i)model.messages.push_back(message(1100+i,"Message "+std::to_string(i+1)));
            model.dialogs[0].unread=3;
            // Every other scene reuses dialog 100; a fresh id makes the UI treat
            // this as opening the chat, which is when the divider is placed.
            model.dialogs[0].id=101;model.dialogs[0].title="Unread audit";
        }
        if(scene==4||scene==14) {
            model.messages={message(1001,"Original"),message(1002,"https://example.com",true)};
            auto& last=model.messages.back();
            last.entities.push_back({MessageEntityKind::Url,0,19,{}});
            if(scene==14) {
                last.reply_to_message_id=1001;last.reply_author="Alice";last.reply_preview="Original";
                last.reply_markup.kind=ReplyMarkupKind::Inline;
                BotButton button;button.kind=BotButtonKind::Copy;button.text="Copy text";button.value="Copied";
                last.reply_markup.rows.push_back({{button}});
            }
        }
        if(scene==6) {
            model.dialogs[0].kind=DialogKind::Group;model.dialogs[0].title="Audit group";
            model.messages={message(1201,"Yesterday from Alice"),message(1202,"Today from Bob")};
            model.messages[0].timestamp=1788513600;model.messages[1].author="Bob";
        }
        if(scene==9) {
            std::string text;for(int i=1;i<=70;++i){if(i>1)text+='\n';text+="Line "+std::to_string(i)+(i==70?" — FULL POST END":"");}
            model.messages={message(1301,text)};
        }
        if(scene==10) {
            const std::string target="https://example.com/path?data="+std::string(700,'x')+"&tail=FULL-END";
            model.messages={message(1401,"Open full URL")};
            model.messages[0].entities.push_back({MessageEntityKind::TextUrl,0,13,target});
        }
        if(scene==11) {
            model.messages={message(1501,"Poll")};
            auto& poll=model.messages[0].poll;poll.id=42;poll.question="Which option should stay visible?";poll.multiple_choice=true;
            for(int i=0;i<7;++i)poll.options.push_back({"Option "+std::to_string(i+1),{static_cast<std::uint8_t>(i)},i,false,false,true});
        }
        if(scene==12) {
            model.messages={message(1601,"")};
            model.messages[0].contact={true,"+90 555 123 4567","Alice","Example",22};
        }
        if(scene==13) {
            model.message_search_query="audit";model.message_search_results.clear();
            for(int i=0;i<6;++i)model.message_search_results.push_back(message(1700+i,"Search hit "+std::to_string(i+1)));
        }
        if(scene==16) {
            model.messages={message(1801,"File attachment")};
            auto& m=model.messages[0].media;m.kind=MediaKind::Video;m.file_name="A video from Telegram.mp4";
            m.mime_type="video/mp4";m.size=12345678;m.local_path="sdmc:/3ds/telegram-3ds/runtime-state.tgs.media-video-1801.mp4";
            m.transfer_state=MediaTransferState::Remote;
        }
        if(scene==17) {
            model.messages=make_visual_fixture(29).model.messages;
            model.messages[0].media.transfer_state=MediaTransferState::Remote;
        }
        if(scene==18) {
            model.messages={message(1901,"Original message from Alice"),message(1902,"My reply stays readable in the light theme",true)};
            auto& reply=model.messages.back();reply.reply_to_message_id=1901;
            reply.reply_author="Alice";reply.reply_preview="Original message from Alice";
        }
        if(scene>=19&&scene<=22) {
            section_fixture(model,scene==19?DialogSection::All:scene==20?DialogSection::Groups:DialogSection::Channels,scene==21);
            model.archive_open=scene==22;
        }
        if(scene>=87 && scene<=91) {
            model.call.phase=scene==87?calls::CallPhase::Incoming:scene==90?calls::CallPhase::Failed:scene==91?calls::CallPhase::Ended:calls::CallPhase::Active;
            model.call.title="Алексей · Telegram";model.call.peer_id=100;model.call.revision=1;
            model.call.muted=scene==89;model.call.duration_seconds=scene==87?0:67;
            if(scene!=87)model.call.verification={u8"🐶",u8"🍉",u8"🚀",u8"🎸"};
            if(scene==90)model.call.detail="Call connection lost";
        }
        if(scene>=95 && scene<=98) {
            model.account_id=9001;model.dialogs[0].kind=DialogKind::Channel;
            model.dialogs[0].title="Sponsored audit";model.dialogs[0].unread=0;model.can_compose=false;
            auto ad=message(std::numeric_limits<std::int32_t>::min(),"Read this sponsored message in full. The button opens the destination after your confirmation.");
            ad.id=std::numeric_limits<std::int64_t>::min()+1;
            ad.sponsored=std::make_shared<SponsoredMessageInfo>();
            auto& info=*ad.sponsored;info.random_id={1,0,255};info.title="Example sponsor";
            info.button_text="Learn more";info.url="https://outside.example/sponsored?source=3ds";
            info.sponsor_info="Example sponsor\nThis placement is paid for by Example Company.";
            info.additional_info="The sponsor provided this message.\nLegal address: 1 Example Street.\nContact: info@example.com.\nMore information follows on a separate line.\nAll sponsor information remains available by scrolling.";
            info.can_report=true;info.color=3;
            model.messages={message(1001,"The last channel post. Scroll down to see a sponsored message."),ad};
        }
        if(scene==99 || scene==100) {
            auto photo=message(1001,scene==99?"This photo will expire":"This photo has a spoiler");
            photo.media.kind=MediaKind::Photo;photo.media.id=6001;
            photo.media.local_path="sdmc:/3ds/telegram-3ds/visual-smoke-photo.jpg";
            photo.media.transfer_state=MediaTransferState::Ready;photo.media.width=320;photo.media.height=240;
            photo.media.spoiler=scene==100;model.messages={photo};
        }
        ui=std::make_unique<TelegramUi>(model);press(*ui,0);
        if(scene>=96 && scene<=98) {
            ui->select_message(1);
            if(scene==97)press(*ui,KEY_A);
            if(scene==98) {
                press(*ui,KEY_Y);
                model.sponsored_report.random_id=model.messages.back().sponsored->random_id;
                model.sponsored_report.title="Why are you reporting this ad?";
                model.sponsored_report.options={{"Irrelevant",{1}},{"Misleading",{2}},{"Other",{3}}};
                model.sponsored_report.revision=1;press(*ui,0);
            }
        }
        if(scene==99)press(*ui,KEY_A);

        if(scene>=19&&scene<=22){ui->preferences_.theme=ThemePreference::Dark;render::set_light_theme(false);}
        if(scene==18) {ui->preferences_.theme=ThemePreference::Light;render::set_light_theme(true);}
        if(scene==17) {
            press(*ui,KEY_A);
            check(ui->pending_media_open_id_==model.messages[0].id,"photo-download-requested",*ui);
            DraftState state;state.text=draft();state.cursor=utf8_codepoint_count(state.text);
            ui->open_composer(&state);ui->native_keyboard_requested_=false;
        }
        if(scene==0||scene==2)focus(*ui,model.messages.size()-1);
        if(scene==1||scene==3)focus(*ui,0);
        if(scene==4||scene==14)press(*ui,KEY_X);
        if(scene==5||scene==7||scene==8||scene==15) {
            DraftState state;state.text=draft();state.cursor=utf8_codepoint_count(state.text);
            ui->open_composer(&state);ui->native_keyboard_requested_=false;
            if(scene==8)ui->native_keyboard_failed_=true;
        }
        if(scene==6||scene==9)focus(*ui,0);
        if(scene==10){press(*ui,KEY_X);ui->open_link_viewer();}
        if(scene==11||scene==12)press(*ui,KEY_A);
        if(scene==13)ui->open_message_search(false);
        if(scene==16)press(*ui,KEY_A);
        if(scene==23||scene==24||scene==80) {
            DraftState state;state.layout=KeyboardLayout::Emoji;ui->open_composer(&state);ui->native_keyboard_requested_=false;
            if(scene==80) ui->editor_.select_emoji_category(8);
            if(scene==24) for(std::size_t i=1;i<ui->editor_.emoji_page_count();++i)ui->editor_.cycle_emoji_page(1);
        }
        if(scene>=25&&scene<=27) {
            DraftState state;
            if(scene==27){state.text=std::string(DraftEditor::kMaxCharacters,'x');state.cursor=DraftEditor::kMaxCharacters;}
            ui->open_composer(&state);ui->native_keyboard_requested_=false;
            if(scene!=26) ui->recent_emoji_={"🔥","👍","❤","😂","🙏","🎉","🚀","✨"};
        }
        if(scene>=28&&scene<=29) {
            model.message_search_filter=scene==28?MessageSearchFilter::Files:MessageSearchFilter::Photos;
            model.message_search_results.clear();model.message_search_query.clear();
            if(scene==28) {auto hit=message(1801,"A document caption");hit.media.file_name="travel-plan-september.pdf";model.message_search_results.push_back(hit);model.message_search_more=true;}
            ui->open_message_search(false);
        }
        if(scene>=42&&scene<=45) {
            model.dialogs[0].title="Alice Example";
            model.active_presence=scene==42?"Online":"recording voice…";
            if(scene==44){model.active_topic_id=55;model.active_topic_title="Travel plans";model.dialogs[0].kind=DialogKind::Group;model.dialogs[0].title="Friends";model.active_presence="Alice: sending photo…";}
            if(scene==45){model.connected=false;model.phase=AppPhase::NetworkUnavailable;model.active_presence.clear();}
        }
        if(scene==35){model.connected=false;model.phase=AppPhase::NetworkUnavailable;}
        if(scene==30||scene==33||scene==35)focus(*ui,10);
        if(scene==31||scene==34){model.chat_open=false;model.selected_dialog=0;}
        if(scene==32){model.message_search_results.clear();for(int i=0;i<8;++i)model.message_search_results.push_back(message(2000+i,"Shared result "+std::to_string(i)));model.message_search_filter=MessageSearchFilter::Files;ui->open_message_search(false);}
        if(scene==37){
            DraftState state;state.text="Keep this caption";state.cursor=17;ui->open_composer(&state);ui->native_keyboard_requested_=false;
            ui->attachment_picker_open_=true;ui->attachment_sources_.clear();ui->attachment_visible_.clear();ui->attachment_selected_=0;
            for(int i=0;i<8;++i){app::upload::SourceFile file;file.name="Document "+std::to_string(i+1)+".pdf";file.size=1024;ui->attachment_sources_.push_back(file);ui->attachment_visible_.push_back(i);}
        }
        if(scene>=38&&scene<=41){
            auto& profile=model.peer_profile;profile={};profile.loaded=true;profile.title=scene==39?"Project group":"Alice Example";profile.kind=scene==39?"Group":"Personal profile";profile.username="alice_example";profile.about="Information shared by this person in Telegram.";profile.status="Last seen recently";
            if(scene==38)profile.phone="905550001122";
            if(scene==39){profile.members_count=50;profile.admins_count=3;for(int i=0;i<12;++i)profile.members.push_back("Member "+std::to_string(i+1));}
            if(scene==40){profile.about.clear();for(int i=1;i<=70;++i)profile.about+="Biography line "+std::to_string(i)+(i==70?" PROFILE END\n":"\n");}
            if(scene==41){profile.loaded=false;profile.error="Profile unavailable. Reconnect and retry";}
            model.peer_profile_serial=scene+1;ui->open_peer_profile();
        }
        if(scene>=46&&scene<=51) {
            shutdown_media_renderer();model.custom_emoji_documents.clear();
            model.messages={message(3000,"Three animated reactions")};
            for(int i=0;i<3;++i){
                CustomEmojiAsset asset;asset.document_id=9000+i;auto& m=asset.media;
                m.kind=MediaKind::Sticker;m.id=asset.document_id;m.mime_type="application/x-tgsticker";
                m.local_path="sdmc:/3ds/telegram-3ds/visual-tgs-"+std::to_string(i)+".tgs";
                m.width=m.height=512;m.transfer_state=MediaTransferState::Ready;
                model.custom_emoji_documents.push_back(asset);
                model.messages[0].reactions.push_back({MessageReactionKind::CustomEmoji,{},asset.document_id,i+2,i==1});
            }
            ++model.custom_emoji_revision;
            if(scene==50) {
                model.messages[0].text.clear();model.messages[0].media=model.custom_emoji_documents[0].media;
                model.messages[0].media.local_path="sdmc:/3ds/telegram-3ds/qa-large-real-0.tgs";
                auto second=message(3001,"");second.media=model.custom_emoji_documents[1].media;second.media.local_path="sdmc:/3ds/telegram-3ds/qa-large-real-1.tgs";model.messages.push_back(second);
                focus(*ui,0);ui->conversation_scroll_=70;
            }
            if(scene==47){auto sticker=message(3001,"");sticker.media=model.custom_emoji_documents[0].media;model.messages.push_back(sticker);}
            if(scene==48||scene==51){ui->open_composer();ui->native_keyboard_requested_=false;model.recent_stickers.clear();for(int i=0;i<12;++i){auto m=model.custom_emoji_documents[i%3].media;m.id=9100+i;if(scene==51)m.local_path="sdmc:/3ds/telegram-3ds/qa-large-real-"+std::to_string(i%2)+".tgs";model.recent_stickers.push_back(m);}ui->open_sticker_picker();}
        }
        if(scene>=52 && scene<=57) {
            CloudDraftRecord r;r.dialog_id=100;r.registered=true;r.known=true;r.revision=10;
            r.local.state.text="3DS: bring the console and charger.\nЛокальные заметки остаются здесь.";
            r.local.state.cursor=utf8_codepoint_count(r.local.state.text);r.base=r.local;
            r.remote.state.text="Phone: meet at 18:30 near the harbour.\nВерсия с телефона тоже сохранена.";
            r.remote.state.cursor=utf8_codepoint_count(r.remote.state.text);
            if(scene==52||scene==56||scene==57){r.local=r.base=r.remote;}
            else {r.conflict=true;r.dirty=true;}
            if(scene==55)r.remote.supported=false;
            model.cloud_drafts={r};++model.cloud_draft_serial;
            if(scene==52){auto local=r.local.state;local.cursor=3;local.layout=KeyboardLayout::Cyrillic;ui->drafts_[100]=local;}
            if(scene==57){DraftState recovered;recovered.text="Newer SD checkpoint survives restart";ui->drafts_[100]=recovered;ui->reconcile_model();}
            ui->open_composer();ui->native_keyboard_requested_=false;
            if(scene==56)ui->editor_.replace_text("Open keyboard: my unsaved 3DS text");
        }
        if(scene==57) {
            UiAction action;bool recovery=false;while(ui->take_action(action))if(action.type==UiActionType::BeginDraft)recovery=action.value==2;
            check(recovery,"divergent-checkpoint-enters-conflict-reconciliation",*ui);
        }
        if(scene>=58 && scene<=64) {
            ui->preferences_.theme=scene==59?ThemePreference::Light:ThemePreference::Dark;
            render::set_light_theme(scene==59);
            model.messages={message(4000,"",scene==59)};
            auto& m=model.messages[0];
            const auto add=[&](const std::string& text, MessageEntityKind kind) {
                int offset=0,length=0;
                for(std::size_t p=0;p<m.text.size();){auto cp=utf8_decode(m.text,p);offset+=cp.value>0xffff?2:1;p+=cp.width;}
                for(std::size_t p=0;p<text.size();){auto cp=utf8_decode(text,p);length+=cp.value>0xffff?2:1;p+=cp.width;}
                m.text+=text;m.entities.push_back({kind,offset,length,{},0});
            };
            if(scene==58||scene==59) {
                m.text="Обычный текст. ";add("Жирный текст",MessageEntityKind::Bold);
                m.text+="\n";add("Курсив / italic",MessageEntityKind::Italic);m.text+=" + ";
                add("оба / both",MessageEntityKind::Bold);auto italic=m.entities.back();italic.kind=MessageEntityKind::Italic;m.entities.push_back(italic);
                m.text+="\n";add("Подчёркнутый",MessageEntityKind::Underline);m.text+=" ";add("зачёркнутый",MessageEntityKind::Strike);
                m.text+="\nКод: ";add("hello(42)",MessageEntityKind::Code);m.text+="\n";
                add("example.com",MessageEntityKind::Url);m.text+=" 👩🏽‍💻 🇹🇷 🔥";
                m.reply_to_message_id=3999;m.reply_author="Alice";m.reply_preview="Цитата в ответе остаётся читаемой";
                m.reactions={{MessageReactionKind::Emoji,"👍",0,3,true}};
            } else if(scene==60) {
                m.text="Цитата внутри сообщения:\n";
                add("Строки цитаты переносятся с отступом и не наезжают на соседний текст.",MessageEntityKind::Blockquote);
                m.text+="\nКод с сохранёнными пробелами:\n";
                add("if (ready) {\n    send(message);\n    return true;\n}",MessageEntityKind::Pre);
                m.text+="\nОбычный текст после блока.";
            } else if(scene==61||scene==62) {
                m.text="Ответ на загадку: ";add("секретный ответ 🔥",MessageEntityKind::Spoiler);
                m.text+="\nСсылка: ";add("https://example.com/secret",MessageEntityKind::Url);
                auto hidden=m.entities.back();hidden.kind=MessageEntityKind::Spoiler;m.entities.push_back(hidden);
                m.text+="\nX Actions → Show spoiler";
            } else if(scene==64) {
                add("First quote line\nSecond quote line\nThird quote line\nFourth quote line\nFifth quote line\nSixth quote line",MessageEntityKind::Blockquote);
                m.entities.back().collapsed=true;m.text+="\nText after the quote stays visible.";
                model.can_compose=false;model.can_react=false;model.can_forward=false;
            } else {
                for(int i=1;i<=80;++i) {add("Строка "+std::to_string(i)+" — полный длинный текст",i%2?MessageEntityKind::Bold:MessageEntityKind::Italic);m.text+='\n';}
                m.text+="КОНЕЦ СООБЩЕНИЯ";
            }
            ui->layout_.clear();focus(*ui,0);ui->conversation_scroll_=0;
            if(scene==61||scene==62||scene==64)ui->open_message_actions();
        }
        if(scene>=65&&scene<=74) {
            DraftState d;d.text="Привет! Выдели этот текст.\nСтили сохраняются вместе с черновиком.\nEmoji: 👩🏽‍💻 🔥";
            d.cursor=utf8_codepoint_count(d.text);
            if(scene==67){d.text.clear();for(int i=1;i<=35;++i)d.text+="Строка "+std::to_string(i)+" — длинный черновик\n";d.cursor=utf8_codepoint_count(d.text);}
            if(scene==69) {
                model.messages={message(5000,"Formatted original",true)};
                model.messages[0].entities={{MessageEntityKind::Bold,0,9,{},0}};
                focus(*ui,0);ui->open_message_actions();ui->start_confirmed_edit();
            } else if(scene==70) {
                d.entities={{0,7,0,{},MessageEntityKind::Bold}};
                CloudDraftRecord c;c.dialog_id=100;c.registered=c.known=true;c.revision=20;
                c.local.state=c.base.state=c.remote.state=d;model.cloud_drafts={c};++model.cloud_draft_serial;
                ui->reconcile_model();ui->open_composer();
            } else ui->open_composer(&d);
            ui->native_keyboard_requested_=false;
            press(*ui,KEY_R);
        }
        if(scene==74) {
            ui->editor_.select_range(0,6);ui->format_choice_=9;ui->format_styles_=true;press(*ui,KEY_A);
            ui->format_link_requested_=false;
        }
        if(scene==75) {
            model.account_id=1;DraftState d;d.text="Обычный Telegram: пишем с 3DS";
            ui->open_composer(&d);ui->native_keyboard_requested_=false;
        }
        if(scene==76) {
            model.account_id=1;
            const std::string path="sdmc:/3ds/telegram-3ds/qa-outgoing-voice.wav";
            FILE* f=std::fopen(path.c_str(),"wb");
            if(f) {
                const unsigned char header[]={82,73,70,70,36,125,0,0,87,65,86,69,102,109,116,32,16,0,0,0,1,0,1,0,64,31,0,0,128,62,0,0,2,0,16,0,100,97,116,97,0,125,0,0};
                std::fwrite(header,1,sizeof(header),f);std::array<unsigned char,1000> silence{};
                for(int i=0;i<32;++i)std::fwrite(silence.data(),1,silence.size(),f);std::fclose(f);
            }
            auto voice=message(1003,"Голосовое сообщение");voice.media.kind=MediaKind::Voice;
            voice.media.local_path=path;voice.media.transfer_state=MediaTransferState::Ready;voice.media.duration=2;
            model.messages={voice};ui->layout_.clear();focus(*ui,0);
        }
        if(scene==92)ui->open_peer_profile();
        discard_actions(*ui);
    }
    void exercise(AppModel& model,TelegramUi& ui) {
        if(scene>=95 && scene<=100) {
            discard_actions(ui);
            if(scene==95) {
                check(!ui.sponsored_scroll_open_ && ui.focused_message_id_==1001,"sponsored-arrival-does-not-autoscroll",ui);
                press(ui,KEY_DDOWN);check(ui.sponsored_scroll_open_ && ui.selected_message()->sponsored,"sponsored-explicit-scroll-opens-card",ui);
                check(message_action_count(ui.message_actions())==0,"sponsored-has-no-normal-message-actions",ui);
            } else if(scene==96) {
                press(ui,KEY_X);check(ui.sponsored_panel_==TelegramUi::SponsoredPanel::Info,"sponsored-info-opens",ui);
            } else if(scene==97) {
                check(ui.sponsored_panel_==TelegramUi::SponsoredPanel::Confirm && !ui.link_viewer_open_,"sponsored-external-requires-confirmation",ui);
                press(ui,KEY_B);check(!ui.link_viewer_open_ && ui.sponsored_panel_==TelegramUi::SponsoredPanel::None,"sponsored-external-cancel",ui);
            } else if(scene==98) {
                press(ui,KEY_DDOWN);press(ui,KEY_A);UiAction action;bool sent=false;
                while(ui.take_action(action))if(action.type==UiActionType::ReportSponsoredMessage)
                    sent=action.report_option==std::vector<std::uint8_t>{2} && action.account_id==model.account_id && action.dialog_id==100;
                check(sent,"sponsored-report-selected-option-scoped",ui);
                model.sponsored_report.options.clear();model.sponsored_report.feedback="Ad reported";++model.sponsored_report.revision;
                model.messages.pop_back();++model.message_layout_revision;press(ui,0);
                check(ui.sponsored_panel_==TelegramUi::SponsoredPanel::Report && ui.sponsored_panel_text()=="Ad reported","sponsored-report-feedback-survives-removal",ui);
            } else if(scene==99) {
                check(ui.media_viewer_open_,"expired-photo-was-open",ui);
                model.messages.clear();++model.message_layout_revision;press(ui,0);
                check(!ui.media_viewer_open_ && !media_full_loading(),"expired-photo-closes-viewer-decode",ui);
            } else {
                check(!ui.media_viewer_open_,"spoiler-inline-hidden-before-open",ui);
                press(ui,KEY_A);check(ui.media_viewer_open_ && ui.media_viewer_spoiler_authorized_,"spoiler-explicit-open-authorizes",ui);
                ++model.messages[0].media.id;++model.message_layout_revision;press(ui,0);
                check(!ui.media_viewer_open_ && !media_full_loading(),"spoiler-new-media-revokes-viewer",ui);
            }
            discard_actions(ui);return;
        }

        if(scene>=87 && scene<=92) {
            discard_actions(ui);const auto old_count=model.messages.size();
            const auto expected=scene==87?UiActionType::AcceptCall:scene==88||scene==89?UiActionType::MuteCall:scene==92?UiActionType::StartCall:UiActionType::CloseCall;
            press(ui,scene==87?KEY_A:scene==90||scene==91?KEY_B:KEY_X);
            UiAction action;bool found=false;while(ui.take_action(action))if(action.type==expected)found=action.account_id==model.account_id;
            check(found,"call-button-emits-account-bound-action",ui);
            check(model.messages.size()==old_count,"call-preserves-chat-history",ui);
            if(scene<=91){
                discard_actions(ui);ui.visible_read_max_id_=0;ui.after_draw();bool read=false,media=false;
                while(ui.take_action(action)){read=read||action.type==UiActionType::MarkVisibleRead;media=media||(action.type==UiActionType::SetMediaViewport&&!action.message_ids.empty());}
                check(!read&&!media,"call-overlay-does-not-read-or-load-hidden-messages",ui);
            }
            if(scene>=87 && scene<=89) {
                press(ui,KEY_B);found=false;while(ui.take_action(action))if(action.type==UiActionType::HangupCall)found=true;
                check(found,"call-b-declines-or-hangs-up",ui);
            }
            return;
        }

        if(scene<=3) {
            const bool first=scene==0||scene==2;
            for(int i=0;i<25;++i)press(ui,first?KEY_DUP:KEY_DDOWN);
            check(ui.focused_message_id_==(first?model.messages.front().id:model.messages.back().id),"edge-selected",ui);
            press(ui,KEY_X);
            check(ui.action_message_id_==ui.focused_message_id_,"edge-action-target",ui);
            press(ui,KEY_B);
        } else if(scene==4) {
            const auto target=ui.action_message_id_;
            const auto scroll=ui.conversation_scroll_;
            model.messages.push_back(message(1003,"New incoming while menu is open"));press(ui,0);
            check(ui.message_actions_open_&&ui.selected_message()&&ui.selected_message()->id==target,"menu-target-stable",ui);
            check(ui.focused_message_id_==target&&ui.conversation_scroll_==scroll,"menu-reader-anchor-stable",ui);
        } else if(scene==5) {
            press(ui,KEY_Y);UiAction action;bool found=false;
            while(ui.take_action(action))if(action.type==UiActionType::Compose){found=true;ui.complete_action(action,false);}
            check(found&&ui.editor_.text()==draft()&&!ui.submission_waiting_,"rejected-send-preserves-draft",ui);
            ui.checkpoint_draft();const auto ordinary=ui.drafts_.at(ui.editor_dialog_id_).text;
            ui.editing_message_id_=1002;ui.editor_.replace_text("Editing existing message");ui.checkpoint_draft();
            check(ui.drafts_.at(ui.editor_dialog_id_).text==ordinary,"editing-preserves-ordinary-draft",ui);
            ui.editing_message_id_=0;ui.editor_.replace_text(draft());
            ui.native_send_pending_=true;ui.native_send_account_=model.account_id;
            ui.native_send_dialog_=ui.editor_dialog_id_;ui.native_send_edit_id_=0;ui.native_send_text_=ui.editor_.text();
            model.can_compose=false;ui.pump();check(ui.native_send_pending_,"native-send-waits-restore",ui);
            model.can_compose=true;ui.pump();found=false;
            while(ui.take_action(action))if(action.type==UiActionType::Compose){found=true;ui.complete_action(action,false);}
            check(found&&!ui.native_send_pending_&&ui.editor_.text()==draft(),"native-send-after-restore",ui);
            ui.editor_.clear();ui.checkpoint_draft();
            check(ui.drafts_.find(ui.editor_dialog_id_)==ui.drafts_.end(),"empty-checkpoint-forgets-draft",ui);
            ui.editor_.replace_text(draft());ui.checkpoint_draft();
        } else if(scene==6) {
            press(ui,KEY_DDOWN);check(ui.focused_message_id_==1202,"group-author-date-tail",ui);
        } else if(scene==7) {
            press(ui,KEY_A);check(ui.editor_.text()==draft(),"native-edit-request-preserves-text",ui);
        } else if(scene==8) {
            ui.editor_.move_cursor(-2);check(ui.editor_.has_text(),"fallback-cursor",ui);
        } else if(scene==9) {
            const auto previous_scroll=ui.conversation_scroll_;
            press(ui,KEY_CPAD_LEFT);press(ui,KEY_CPAD_RIGHT);
            check(!ui.message_search_open_&&ui.conversation_scroll_==previous_scroll,"circle-pad-horizontal-keeps-reader",ui);
            for(int i=0;i<200;++i)press(ui,KEY_CPAD_DOWN);
            check(ui.conversation_scroll_>=conversation_scroll_max(model,ui.layout_)-0.5f,"full-post-scroll-reaches-bottom",ui);
            const auto& rows=ui.layout_.lines(0,model.messages[0],model.custom_emoji_documents,model.custom_emoji_revision);
            check(rows.size()>=70,"full-post-70-lines",ui);
        } else if(scene==10) {
            for(int i=0;i<100;++i)press(ui,KEY_DDOWN);
            const auto count=link_target_line_count(ui.link_targets_[0]);
            check(count>8&&ui.link_scroll_line_==count-8,"full-url-end",ui);
        } else if(scene==11) {
            for(int i=0;i<6;++i)press(ui,KEY_DDOWN);
            press(ui,KEY_A);
            check(ui.message_details_choice_==6&&ui.poll_vote_choices_==std::vector<std::size_t>{6},"seventh-poll-option",ui);
        } else if(scene==12) {
            check(ui.message_details_open_&&ui.selected_message()->contact.present,"contact-details",ui);
        } else if(scene==13) {
            for(int i=0;i<5;++i)press(ui,KEY_DDOWN);
            check(ui.message_search_choice_==5,"sixth-search-result",ui);
        } else if(scene==14) {
            for(int i=0;i<8;++i)press(ui,KEY_DDOWN);
            const auto actions=ui.message_actions();
            check(message_action_count(actions)==7&&message_action_at(actions,ui.message_action_choice_)==MessageAction::Delete,"seventh-action-delete",ui);
            model.can_forward=false;press(ui,KEY_A);
            check(ui.delete_confirmation_open_,"shrinking-action-count-matches-highlight",ui);
            press(ui,KEY_B);model.can_forward=true;
            for(int i=0;i<8;++i)press(ui,KEY_DDOWN);
        } else if(scene==15) {
            const auto identity=ui.selected_dialog_id();std::swap(model.dialogs[0],model.dialogs[1]);model.selected_dialog=1;press(ui,0);
            check(ui.selected_dialog_id()==identity&&ui.editor_mode_==TelegramUi::EditorMode::Message&&ui.editor_.text()==draft(),"same-dialog-reorder-keeps-editor",ui);
        } else if(scene==16) {
            press(ui,KEY_A);UiAction action;bool download=false;
            while(ui.take_action(action))if(action.type==UiActionType::DownloadMedia)download=true;
            check(download&&ui.media_viewer_open_,"generic-file-explicit-download",ui);
        }
        else if(scene==17) {
            model.messages[0].media.transfer_state=MediaTransferState::Ready;
            press(ui,0);
            check(ui.editor_mode_==TelegramUi::EditorMode::Message&&ui.editor_.text()==draft()&&!ui.media_viewer_open_&&ui.pending_media_open_id_==0,"delayed-photo-keeps-composer",ui);
        } else if(scene==18) {
            check(ui.preferences_.theme==ThemePreference::Light&&model.messages.back().outgoing&&!model.messages.back().reply_preview.empty(),"light-outgoing-quote-render",ui);
        }
        if(scene>=19&&scene<=22) {
            check(!render::is_boot_surface(model),"section-keeps-list-surface",ui);
            if(scene==19||scene==21) press(ui,KEY_DRIGHT);
            else {
                touchPosition touch{};touch.px=scene==20?280:195;touch.py=63;
                ui.handle_input(KEY_TOUCH,0,touch);
            }
            UiAction action;bool changed=false;const int expected=scene==19?1:scene==20?3:scene==21?0:2;
            while(ui.take_action(action)) if(action.type==UiActionType::SetDialogSection) {
                changed=action.value==expected;
                section_fixture(model,static_cast<DialogSection>(action.value),scene==21);
            }
            check(changed,"section-input-target",ui);
            if(scene!=21) {
                touchPosition touch{};touch.px=160;touch.py=111;ui.handle_input(KEY_TOUCH,KEY_TOUCH,touch);ui.handle_input(0,0,{});
                bool opened=false;while(ui.take_action(action)) if(action.type==UiActionType::OpenDialog)opened=true;
                check(opened,"section-card-opens-chat",ui);
            } else {
                touchPosition touch{};touch.px=160;touch.py=26;ui.handle_input(KEY_TOUCH,0,touch);
                check(ui.editor_mode_==TelegramUi::EditorMode::Search,"empty-section-search-accessible",ui);
                ui.native_keyboard_requested_=false;press(ui,KEY_B);
            }
        }
        if(scene==23||scene==24||scene==80) {
            const auto geometry=keyboard_geometry(false,true);
            check(geometry.top+DraftEditor::kEmojiRows*(geometry.key_h+geometry.gap)-geometry.gap<=geometry.control_y,"emoji-rows-clear-controls",ui);
            check(ui.editor_.row_length(3)==0&&DraftEditor::kEmojiPageSize==30,"emoji-three-rows",ui);
            if(scene==23) {
                std::size_t row=99,column=99;
                check(keyboard_hit(ui.editor_,false,20,112,row,column)&&row==0&&column==0,"emoji-touch-cell",ui);
                // All nine compact tabs use the same geometry for draw/touch.
                for(std::size_t i=0;i<DraftEditor::kEmojiCategories;++i) {
                    const int x=4+static_cast<int>((i+0.5f)*312.0f/DraftEditor::kEmojiCategories);
                    check(keyboard_hit(ui.editor_,false,x,88,row,column)&&row==DraftEditor::kEmojiCategoryRow&&column==i,"emoji-category-touch",ui);
                }
                ui.editor_.cycle_emoji_page(1);
                const std::string selected=ui.editor_.key_label(1,1);
                ui.editor_.set_focus(1,1);press(ui,KEY_A);
                check(ui.editor_.text()==selected&&!ui.recent_emoji_.empty()&&ui.recent_emoji_.front()==selected,"emoji-next-page-inserts-correct-glyph",ui);
            } else if(scene==24) {
                for(int i=0;i<5;++i) {
                    ui.editor_.move_focus(1,0);
                    check(ui.editor_.focus_row()==DraftEditor::kTextRows||ui.editor_.row_length(ui.editor_.focus_row())>0,"emoji-sparse-skips-empty-rows",ui);
                }
            }
        }
        if(scene==80) {
            check(ui.editor_.emoji_category()==8&&std::string(ui.editor_.key_label(0,0))=="🏁","flags-category-canonical-first",ui);
            touchPosition touch{};touch.px=52;touch.py=112;ui.handle_input(KEY_TOUCH,0,touch);
            check(ui.editor_.text()=="🚩"&&!ui.recent_emoji_.empty()&&ui.recent_emoji_.front()=="🚩","flag-touch-inserts-complete-emoji",ui);
        }
        if(scene>=25&&scene<=27) {
            const auto before=ui.editor_.text();const auto recent=ui.recent_emoji_;
            touchPosition touch{};touch.px=60;touch.py=185;
            ui.handle_input(KEY_TOUCH,0,touch);
            check(!ui.native_keyboard_requested_&&!ui.editor_.emoji_picker_active()&&ui.editor_mode_==TelegramUi::EditorMode::Message,"recent-inserts-without-keyboard",ui);
            if(scene==25) check(ui.editor_.text()=="👍"&&ui.recent_emoji_.front()=="👍","recent-tap-promotes-and-inserts",ui);
            else check(ui.editor_.text()==before&&ui.recent_emoji_==recent,"recent-empty-or-full-no-change",ui);
            UiAction action;bool send=false;while(ui.take_action(action))if(action.type==UiActionType::Compose)send=true;
            check(!send,"recent-tap-never-sends",ui);
        }
        if(scene>=28&&scene<=29) {
            touchPosition touch{};touch.px=183;touch.py=45;ui.handle_input(KEY_TOUCH,0,touch);
            UiAction action;bool filter=false,jump=false;
            while(ui.take_action(action)){if(action.type==UiActionType::SearchMessages)filter=action.search_filter==MessageSearchFilter::Links&&action.draft.empty()&&action.dialog_id==ui.selected_dialog_id();if(action.type==UiActionType::JumpToMessage)jump=true;}
            check(filter&&!jump&&ui.message_search_open_,"category-touch-only-searches",ui);
            if(scene==28) {
                press(ui,KEY_R);bool more=false;while(ui.take_action(action))if(action.type==UiActionType::LoadMoreMessageSearch)more=true;
                check(more,"shared-load-more",ui);
                press(ui,KEY_A);jump=false;while(ui.take_action(action))if(action.type==UiActionType::JumpToMessage)jump=action.value==1801;
                check(jump&&!ui.message_search_open_,"shared-open-original",ui);
                press(ui,KEY_B);check(ui.message_search_open_,"shared-return-to-results",ui);
            } else {
                model.message_search_error="Reconnect and try again";press(ui,KEY_Y);bool retry=false;
                while(ui.take_action(action))if(action.type==UiActionType::SearchMessages)retry=action.search_filter==MessageSearchFilter::Photos;
                check(retry,"shared-empty-retry",ui);
            }
        }
        if(scene>=30&&scene<=35) {
            const float before=ui.effective_conversation_scroll();
            touchPosition touch{};touch.px=110;touch.py=scene==30||scene==33||scene==35?70:170;
            ui.handle_input(KEY_TOUCH,KEY_TOUCH,touch);
            UiAction action;bool activated=false;
            while(ui.take_action(action))if(action.type==UiActionType::OpenDialog||action.type==UiActionType::OpenDialogAt||action.type==UiActionType::JumpToMessage)activated=true;
            check(!activated,"touch-press-defers-activation",ui);
            if(scene==33){model.dialogs[0].id+=900;}
            if(scene!=34){touch.py=scene==30||scene==33||scene==35?140:90;ui.handle_input(0,KEY_TOUCH,touch);}
            ui.handle_input(0,0,{});
            int moves=0;activated=false;
            while(ui.take_action(action)){if(action.type==UiActionType::SelectNext)++moves;if(action.type==UiActionType::OpenDialog||action.type==UiActionType::OpenDialogAt||action.type==UiActionType::JumpToMessage)activated=true;}
            if(scene==34)check(activated,"touch-release-opens-tap",ui);
            else check(!activated,"touch-drag-never-activates",ui);
            if(scene==30||scene==35)check(ui.effective_conversation_scroll()<before,"touch-history-scrolls",ui);
            if(scene==31)check(moves==2,"touch-dialogs-selects-two",ui);
            if(scene==32)check(ui.message_search_choice_==2,"touch-search-selects-two",ui);
            if(scene==33)check(moves==0,"touch-context-change-cancels",ui);
        }
        if(scene==36) {
            touchPosition touch{};touch.px=90;touch.py=230;ui.handle_input(KEY_TOUCH,KEY_TOUCH,touch);ui.handle_input(0,0,{});
            check(ui.editor_mode_==TelegramUi::EditorMode::None,"footer-does-not-open-keyboard",ui);
        }
        if(scene==37){
            touchPosition touch{};touch.px=100;touch.py=165;ui.handle_input(KEY_TOUCH,KEY_TOUCH,touch);touch.py=85;ui.handle_input(0,KEY_TOUCH,touch);ui.handle_input(0,0,{});
            check(ui.attachment_selected_==2&&!ui.attachment_preview_open_,"attachment-drag-selects-without-preview",ui);
            check(ui.editor_.text()=="Keep this caption"&&ui.attachment_picker_open_,"attachment-drag-keeps-composer",ui);
        }
        if(scene>=38&&scene<=41){
            if(scene==38){
                press(ui,KEY_B);discard_actions(ui);touchPosition touch{};touch.px=25;touch.py=10;ui.handle_input(KEY_TOUCH,0,touch);UiAction action;bool load=false;
                while(ui.take_action(action))if(action.type==UiActionType::LoadPeerProfile)load=action.dialog_id==ui.selected_dialog_id();
                check(load&&ui.peer_profile_open_,"profile-info-entry-identity",ui);press(ui,KEY_A);
                check(!ui.peer_profile_open_&&ui.message_search_open_,"profile-opens-shared-media",ui);
                press(ui,KEY_B);ui.open_peer_profile();
            } else if(scene==39){
                touchPosition touch{};touch.px=100;touch.py=125;ui.handle_input(KEY_TOUCH,KEY_TOUCH,touch);touch.py=65;ui.handle_input(0,KEY_TOUCH,touch);ui.handle_input(0,0,{});
                check(ui.peer_profile_scroll_>0&&ui.peer_profile_open_&&!ui.message_search_open_,"profile-drag-scrolls-without-opening-button",ui);
            } else if(scene==40){
                for(int i=0;i<30;++i)press(ui,KEY_R);
                check(ui.peer_profile_scroll_+10==peer_profile_line_count(model),"profile-long-description-end",ui);
            } else {
                press(ui,KEY_Y);UiAction action;bool retry=false;while(ui.take_action(action))if(action.type==UiActionType::LoadPeerProfile)retry=true;
                check(retry&&ui.peer_profile_open_,"profile-error-retry",ui);
            }
        }
        if(scene==46||scene==47){
            for(int i=0;i<3;++i){const auto stats=media_animation_stats("sdmc:/3ds/telegram-3ds/visual-tgs-"+std::to_string(i)+".tgs",32);
                record_tgs_stats(names[scene],stats,32);
                check(stats.renders>=2&&stats.loads==1,("tgs-reaction-"+std::to_string(i)+"-advances-without-reload").c_str(),ui);}
            check(model.messages[0].reactions[0].count==2&&model.messages[0].reactions[1].chosen&&model.messages[0].reactions[2].count==4,"tgs-reaction-counts-choice-kept",ui);
            if(scene==47){const auto stats=media_animation_stats("sdmc:/3ds/telegram-3ds/visual-tgs-0.tgs",128);record_tgs_stats(names[scene],stats,128);check(stats.renders>=2&&stats.loads==1,"tgs-large-and-small-share-time",ui);}
        }
        if(scene==48){
            const auto stats=media_animation_stats("sdmc:/3ds/telegram-3ds/visual-tgs-0.tgs",128);
            check(stats.renders>=2&&stats.loads==1,"tgs-picker-preview-advances",ui);
            check(media_animation_stats("sdmc:/3ds/telegram-3ds/visual-tgs-0.tgs",64).loads==0,"tgs-grid-does-not-evict-preview",ui);
            discard_actions(ui);ui.preview_sticker_id_=0;ui.after_draw();UiAction action;bool requested=false;
            while(ui.take_action(action))if(action.type==UiActionType::PreviewSticker)requested=action.document_id==9100&&action.account_id==model.account_id;
            check(requested,"tgs-picker-requests-selected-document",ui);
            ui.close_sticker_picker();ui.after_draw();bool cancelled=false;while(ui.take_action(action))if(action.type==UiActionType::PreviewSticker)cancelled=action.document_id==0;
            check(cancelled,"tgs-picker-close-clears-request",ui);ui.open_sticker_picker();
        }
        if(scene>=42&&scene<=45){
            const auto metrics=measure_conversation(model,ui.layout_);
            const float before=ui.conversation_scroll_;
            const auto old=model.active_presence;model.active_presence=scene==45?"":"typing…";
            const auto after=measure_conversation(model,ui.layout_);
            check(metrics.content_top==after.content_top&&metrics.total==after.total,
                  "presence-does-not-reflow-history",ui);
            check(before==ui.conversation_scroll_,"presence-keeps-scroll-position",ui);
            model.active_presence=old;
        }
        if(scene==52) {
            check(ui.editor_.text()==model.cloud_drafts[0].remote.state.text,"cloud-text-imports-into-composer",ui);
            check(!ui.cloud_choice_open_,"clean-draft-no-conflict-dialog",ui);
            check(ui.editor_.cursor()==3 && ui.editor_.layout()==KeyboardLayout::Cyrillic,"cloud-reopen-retains-local-cursor-and-layout",ui);
            ui.close_composer(true);UiAction action;bool end=false;
            while(ui.take_action(action))if(action.type==UiActionType::EndDraft)end=action.dialog_id==100&&action.account_id==model.account_id&&action.draft==model.cloud_drafts[0].remote.state.text;
            check(end,"close-publishes-account-peer-scoped-draft",ui);
        }
        if(scene==53||scene==54) {
            check(ui.cloud_choice_open_&&!ui.editor_.is_open(),"conflict-requires-explicit-choice",ui);
            if(scene==54)press(ui,KEY_DDOWN);
            press(ui,KEY_A);ui.native_keyboard_requested_=false;
            check(ui.editor_.text()==(scene==54?model.cloud_drafts[0].remote.state.text:model.cloud_drafts[0].local.state.text),"chosen-version-opens",ui);
            UiAction action;bool resolved=false;
            while(ui.take_action(action))if(action.type==UiActionType::ResolveDraft)resolved=action.value==(scene==54?1:0)&&action.draft_revision==10;
            check(resolved,"resolution-bound-to-reviewed-revision",ui);
        }
        if(scene==55) {
            check(ui.cloud_choice_open_,"unsupported-draft-explained",ui);press(ui,KEY_A);ui.native_keyboard_requested_=false;
            UiAction action;bool resolved=false;while(ui.take_action(action))if(action.type==UiActionType::ResolveDraft)resolved=true;
            check(!resolved&&ui.editor_.is_open(),"unsupported-cloud-never-overwritten-by-choice",ui);
            check(ui.editor_.text()==model.cloud_drafts[0].local.state.text,"unsupported-cloud-keeps-existing-local-version",ui);
        }
        if(scene==56) {
            auto& r=model.cloud_drafts[0];r.remote.state.text="New phone text while keyboard is open";r.conflict=true;++r.revision;++model.cloud_draft_serial;
            ui.reconcile_model();check(ui.editor_.text()=="Open keyboard: my unsaved 3DS text","incoming-draft-does-not-replace-open-editor",ui);
            ui.close_composer(true);UiAction action;bool kept=false;while(ui.take_action(action))if(action.type==UiActionType::EndDraft)kept=action.draft=="Open keyboard: my unsaved 3DS text";
            check(kept,"open-editor-text-checkpoints-before-close",ui);
        }
        if(scene==57) {
            check(ui.editor_.text()=="Newer SD checkpoint survives restart","sd-recovery-is-not-overwritten-by-old-sync-store",ui);
            bool synchronous=false;ui.set_draft_sink([&](const UiAction& a){synchronous=a.type==UiActionType::UpdateDraft&&a.draft=="Newer SD checkpoint survives restart";});
            ui.checkpoint_draft();check(synchronous,"sleep-checkpoint-persists-sync-intent-without-next-frame",ui);ui.set_draft_sink({});
        }
        if(scene>=58 && scene<=64) {
            const auto& m=model.messages[0];
            const auto& rows=ui.layout_.lines(0,m,model.custom_emoji_documents,model.custom_emoji_revision);
            bool fits=true;for(const auto& row:rows) fits=fits && row.width<=MessageLayoutCache::kWrapWidth+0.01f;
            check(fits,"rich-all-rows-fit-bubble",ui);
            check(measure_styled_text(render::type::body,"Жирный WWW",TextBold)>measure_text(render::type::body,"Жирный WWW"),"native-bold-has-real-face-metrics",ui);
            check(measure_styled_text(render::type::body,"iii",TextMono)==measure_styled_text(render::type::body,"WWW",TextMono),"native-code-is-monospace",ui);
            if(scene==61||scene==62) {
                check(ui.message_actions().spoiler&&!ui.message_actions().link,"spoiler-action-hides-secret-link",ui);
                press(ui,KEY_A);
                check(ui.layout_.spoilers.revealed(m)&&!ui.message_actions_open_,"spoiler-explicit-action-reveals",ui);
                check(ui.message_actions().link,"revealed-spoiler-link-becomes-available",ui);
                if(scene==62) {
                    model.messages[0].text+=" edited";press(ui,0);
                    check(!ui.layout_.spoilers.revealed(model.messages[0]),"message-edit-hides-spoiler-again",ui);
                    ui.layout_.spoilers.toggle(model.messages[0]);model.dialogs[0].id=101;press(ui,0);
                    check(!ui.layout_.spoilers.revealed(model.messages[0]),"different-chat-never-inherits-reveal",ui);
                    ui.open_message_actions();touchPosition touch{};touch.px=100;
                    touch.py=message_action_row_geometry(std::min<std::size_t>(5,message_action_count(ui.message_actions())),0).y+10;
                    ui.handle_input(KEY_TOUCH,0,touch);
                    check(ui.layout_.spoilers.revealed(model.messages[0]),"touch-action-reveals-spoiler",ui);
                    ui.open_message_actions();press(ui,KEY_A);
                    check(!ui.layout_.spoilers.revealed(model.messages[0]),"spoiler-can-be-hidden-again",ui);
                    press(ui,KEY_X);
                    const auto react_index=message_action_index(ui.message_actions(),MessageAction::React);
                    for(std::size_t i=0;i<react_index;++i)press(ui,KEY_DDOWN);
                    press(ui,KEY_A);
                    check(ui.reaction_picker_open_&&!ui.layout_.spoilers.revealed(model.messages[0]),"reaction-preview-does-not-reveal-spoiler",ui);
                }
            }
            if(scene==64) {
                const auto before=rows.size();check(ui.message_actions().quote,"read-only-quote-action-available",ui);
                press(ui,KEY_A);
                check(ui.layout_.quotes.revealed(m)&&ui.layout_.line_count(0,m,model.custom_emoji_documents,model.custom_emoji_revision)>before,"quote-expands-with-complete-content",ui);
                ui.open_message_actions();press(ui,KEY_A);
                check(!ui.layout_.quotes.revealed(m)&&ui.layout_.line_count(0,m,model.custom_emoji_documents,model.custom_emoji_revision)==before,"quote-collapse-restores-height",ui);
                ui.open_message_actions();press(ui,KEY_A);
            }
            if(scene==60) {for(int i=0;i<5;++i)press(ui,KEY_CPAD_DOWN);}
            if(scene==63) {
                for(int i=0;i<400;++i)press(ui,KEY_CPAD_DOWN);
                check(ui.conversation_scroll_>=conversation_scroll_max(model,ui.layout_)-0.5f,"rich-long-post-reaches-end",ui);
                check(!rows.empty()&&rows.back().runs.back().text=="КОНЕЦ СООБЩЕНИЯ","rich-tail-not-truncated",ui);
            }
        }
        if(scene>=65&&scene<=74) {
            check(ui.format_open_&&!ui.native_keyboard_requested_,"format-opens-without-replacing-native-keyboard",ui);
            if(scene==65) {
                press(ui,KEY_SELECT);press(ui,KEY_A);
                check(ui.editor_.selection_has_format(MessageEntityKind::Bold),"format-bold-by-buttons",ui);
                press(ui,KEY_B);const auto saved=ui.drafts_.find(ui.editor_dialog_id_);
                ui.checkpoint_draft();check(saved!=ui.drafts_.end()&&!saved->second.entities.empty(),"format-checkpoint-keeps-entities",ui);
                press(ui,KEY_R);ui.format_styles_=true;
            }
            if(scene==66) {
                touchPosition p{};p.px=12;p.py=32;ui.handle_input(KEY_TOUCH,KEY_TOUCH,p);
                p.px=112;ui.handle_input(0,KEY_TOUCH,p);ui.handle_input(0,0,p);
                check(ui.editor_.selection_end()>ui.editor_.selection_start(),"format-touch-drag-selects",ui);
                p.px=160;p.py=115;ui.handle_input(KEY_TOUCH,0,p);
                check(ui.editor_.selection_has_format(MessageEntityKind::Italic),"format-touch-applies-italic",ui);
            }
            if(scene==67) {
                press(ui,KEY_A);for(int i=0;i<40;++i)press(ui,KEY_DLEFT);
                press(ui,KEY_SELECT);ui.format_choice_=4;press(ui,KEY_A);
                check(ui.editor_.selection_has_format(MessageEntityKind::Spoiler),"format-long-tail-selects-and-styles",ui);
                check(ui.editor_.text().find("Строка 35")!=std::string::npos,"format-long-draft-complete",ui);
            }
            if(scene==68) {
                ui.editor_.select_range(0,6);ui.format_styles_=true;ui.format_choice_=9;press(ui,KEY_A);
                ui.format_link_requested_=false;ui.format_link_editor_.replace_text("https://example.com/3ds");press(ui,KEY_Y);
                check(!ui.format_link_open_&&ui.editor_.selection_has_format(MessageEntityKind::TextUrl),"format-link-applies-to-selection",ui);
            }
            if(scene==69) {
                check(!ui.editor_.entities().empty()&&ui.editor_.entities()[0].kind==MessageEntityKind::Bold,"format-edit-imports-existing-styles",ui);
                ui.editor_.select_range(0,9);ui.format_styles_=true;ui.format_choice_=1;press(ui,KEY_A);press(ui,KEY_B);press(ui,KEY_Y);
                UiAction a;bool matched=false;while(ui.take_action(a))if(a.type==UiActionType::EditConfirmedMessage)matched=a.message_entities.size()==2;
                check(matched,"format-edit-submits-complete-entities",ui);press(ui,KEY_R);
                ui.editor_.select_range(0,9);ui.format_styles_=true;ui.format_choice_=4;press(ui,KEY_A);
                ++model.confirmed_edit_serial;model.edited_message_id=5000;ui.reconcile_model();
                check(ui.editor_.is_open()&&ui.editor_.selection_has_format(MessageEntityKind::Spoiler),"format-late-edit-ack-keeps-new-style",ui);
            }
            if(scene==70) {
                check(!ui.editor_.entities().empty()&&ui.editor_.entities()[0].kind==MessageEntityKind::Bold,"format-cloud-style-arrives-in-editor",ui);
                ui.editor_.select_range(0,7);ui.format_styles_=true;ui.format_choice_=4;press(ui,KEY_A);
                UiAction a;bool matched=false;while(ui.take_action(a))if(a.type==UiActionType::UpdateDraft)matched=a.entities.size()==2;
                check(matched,"format-cloud-checkpoint-includes-styles",ui);
            }
            if(scene==71) {
                ui.format_styles_=true;press(ui,KEY_A);press(ui,KEY_B);press(ui,KEY_Y);
                UiAction a;bool matched=false;while(ui.take_action(a))if(a.type==UiActionType::Compose)matched=!a.entities.empty()&&a.entities[0].kind==MessageEntityKind::Bold;
                check(matched,"format-send-queues-styles-not-only-text",ui);
            }
            if(scene==72) {
                ui.format_styles_=true;ui.format_choice_=8;press(ui,KEY_A);
                const auto saved=ui.editor_.snapshot();auto bytes=serialize_drafts({{100,saved}},model.account_id);DraftMap restored;
                check(parse_drafts(bytes,restored,model.account_id,false)&&restored.at(100).entities==saved.entities,"format-sd-recovery-retains-folded-quote",ui);
                ui.format_choice_=9;press(ui,KEY_A);ui.format_link_requested_=false;press(ui,KEY_B);
                check(ui.editor_.entities()==saved.entities,"format-link-cancel-keeps-existing-styles",ui);
            }
        }
        if(scene==73) {
            DraftState d;d.text="one middle 🔥 tail";d.entities={{4,6,0,{},MessageEntityKind::Bold},{11,2,99,"🔥"}};ui.editor_.open(d);
            check(ui.editor_.replace_text("ONE middle 🔥 TAIL")&&ui.editor_.entities().size()==2&&ui.editor_.entities()[0].offset==4&&ui.editor_.entities()[1].offset==11,"native-independent-edits-retain-middle-styles",ui);
            ui.editor_.select_range(0,ui.editor_.character_count());ui.format_first_=0;
        }
        if(scene==74) {
            const auto before=ui.editor_.snapshot();press(ui,KEY_Y);
            check(ui.format_link_open_&&ui.editor_.entities()==before.entities,"format-empty-host-link-rejected-without-changing-draft",ui);
            ui.format_link_editor_.replace_text("https://example.com/3ds");
        }
        if(scene==75) {
            std::vector<UiAction> activity;std::vector<bool> service;
            ui.set_activity_sink([&](const auto& a){activity.push_back(a);});
            ui.set_keyboard_service([&](bool active,const auto& a){service.push_back(active);activity.push_back(a);});
            const auto text=ui.editor_.text();
            ui.native_text(platform::KeyboardPurpose::Message,text,true);
            check(service==std::vector<bool>({true,false})&&activity.size()==2&&activity[0].account_id==1&&
                activity[0].dialog_id==100&&activity[0].value==1,"native-service-transfers-and-returns-ownership-with-peer",ui);
            activity.clear();service.clear();ui.native_text(platform::KeyboardPurpose::Search,"https://example.com",false);
            check(service.size()==2&&activity[0].value==0&&ui.editor_.text()==text,"link-entry-does-not-announce-typing-or-change-draft",ui);
            activity.clear();ui.close_composer(true);
            check(!activity.empty()&&activity.back().value==0,"composer-close-cancels-activity",ui);
            ui.set_keyboard_service({});ui.set_activity_sink({});ui.open_composer();ui.native_keyboard_requested_=false;
        }
        if(scene==76) {
            stop_audio_player();discard_actions(ui);ui.report_playback(model.messages[0]);
            UiAction a;check(!ui.take_action(a),"voice-not-played-does-not-send-content-receipt",ui);
            press(ui,KEY_A);bool receipt=false;
            while(ui.take_action(a))if(a.type==UiActionType::ReadMediaContents)
                receipt=a.account_id==1&&a.dialog_id==100&&a.value==1003&&a.path==model.messages[0].media.local_path;
            check(receipt&&audio_player_is_playing(model.messages[0].media.local_path),"voice-successful-playback-emits-scoped-receipt",ui);
            press(ui,KEY_A);receipt=false;while(ui.take_action(a))if(a.type==UiActionType::ReadMediaContents)receipt=true;
            check(!receipt&&!audio_player_is_playing(model.messages[0].media.local_path),"voice-stop-does-not-emit-second-receipt",ui);
        }
        if (ui.peer_profile_open_ || ui.link_viewer_open_ || ui.message_details_open_) {
            discard_actions(ui);ui.visible_read_max_id_=0;ui.after_draw();
            UiAction action;bool read=false;while(ui.take_action(action))if(action.type==UiActionType::MarkVisibleRead)read=true;
            ui.visible_read_dialog_id_=ui.selected_dialog_id();ui.visible_read_topic_id_=model.active_topic_id;ui.visible_read_max_id_=99999;
            check(!read&&!ui.has_seen_notice({1,ui.selected_dialog_id(),model.active_topic_id,1001}),"modal-does-not-read-hidden-history",ui);
        }
        if (scene >= 77 && scene <= 79) {
            const auto& metrics=measure_conversation(model,ui.layout_);
            check(metrics.heights.back()==(scene==78?214.0f:142.0f),"single-emoji-reserves-sticker-height",ui);
            focus(ui,model.messages.size()-1);
            check(ui.focused_message_id_==1002,"single-emoji-selectable-at-bottom",ui);
        }
        if (scene == 30) {
            model.message_layout_revision = 1;
            const auto& metrics = measure_conversation(model, ui.layout_);
            const auto builds = ui.layout_.geometry_rebuilds();
            const auto total = metrics.total;
            for (unsigned repeat=0; repeat<10; ++repeat) {
                (void)measure_conversation(model, ui.layout_);
                (void)ui.effective_conversation_scroll();
            }
            check(ui.layout_.geometry_rebuilds()==builds,"layout-epoch-reuses-one-geometry-snapshot",ui);
            ++model.custom_emoji_revision;
            check(measure_conversation(model,ui.layout_).total==total&&ui.layout_.geometry_rebuilds()==builds,
                  "plain-history-ignores-unrelated-emoji-revision",ui);
            const auto previous=model.messages.front().text;
            model.messages.front().text+="\nAdditional line";++model.message_layout_revision;
            check(measure_conversation(model,ui.layout_).total>total&&ui.layout_.geometry_rebuilds()==builds+1,
                  "layout-message-epoch-rebuilds-geometry",ui);
            model.messages.front().text=previous;++model.message_layout_revision;
            const auto& restored=measure_conversation(model,ui.layout_);
            const auto scroll=ui.effective_conversation_scroll();
            const auto visible=conversation_visible_range(restored,scroll);
            discard_actions(ui);ui.media_viewport_count_=0;ui.media_viewport_account_=0;
            ui.after_draw();UiAction action;std::vector<std::int64_t> ids;bool scoped=false;
            while(ui.take_action(action))if(action.type==UiActionType::SetMediaViewport){
                ids=action.message_ids;scoped=action.account_id==model.account_id&&action.dialog_id==100&&action.topic_id==0;
            }
            bool includes_visible=scoped&&!ids.empty()&&ids.size()<=12;
            for(auto i=visible.first;i<visible.second;++i)
                includes_visible=includes_visible&&std::find(ids.begin(),ids.end(),model.messages[i].id)!=ids.end();
            check(includes_visible,"media-viewport-scoped-includes-partial-bubbles",ui);
            ui.after_draw();bool repeat=false;while(ui.take_action(action))if(action.type==UiActionType::SetMediaViewport)repeat=true;
            check(!repeat,"media-viewport-idle-does-not-repeat-action",ui);
            ui.message_actions_open_=true;ui.after_draw();bool empty=false;
            while(ui.take_action(action))if(action.type==UiActionType::SetMediaViewport)empty=action.message_ids.empty();
            check(empty,"media-viewport-modal-clears-background-window",ui);
            ui.message_actions_open_=false;ui.after_draw();bool resumed=false;
            while(ui.take_action(action))if(action.type==UiActionType::SetMediaViewport)resumed=!action.message_ids.empty();
            check(resumed,"media-viewport-reader-restores-window",ui);
            ui.settings_open_=true;ui.after_draw();unsigned stats=0;
            while(ui.take_action(action))if(action.type==UiActionType::RequestStorageStats)stats+=action.account_id==model.account_id;
            ui.after_draw();while(ui.take_action(action))if(action.type==UiActionType::RequestStorageStats)++stats;
            check(stats==1,"settings-storage-scan-requested-once",ui);
            ui.settings_open_=false;ui.after_draw();discard_actions(ui);
            model.message_layout_revision=0;
        }
        discard_actions(ui);
    }
    unsigned media_wait_frames=0,media_scene_wait_base=0;
    std::uint64_t media_wait_started_ms=0;
    bool media_loop_ready(int id,int dimension,bool repeated_hits=false) const {
        const auto path=std::string("sdmc:/3ds/telegram-3ds/")+(scene>=50 && dimension==128?"qa-large-real-":"visual-tgs-")+std::to_string(id)+".tgs";
        const auto stats=media_animation_stats(path,dimension);
        return stats.total_cached_frames>0 && stats.cached_frames==stats.total_cached_frames &&
            stats.renders==stats.cached_frames && stats.cache_hits>(repeated_hits?stats.cached_frames:0) &&
            stats.loads==1 && !stats.scene_loaded;
    }
    bool wait_media_loops(unsigned tick) {
        const bool checkpoint=(scene==49 || scene==50)?tick==590:scene==51&&(tick==300||tick==590);
        if(!checkpoint)return false;
        bool ready=true;
        if(scene==49)for(int i=0;i<3;++i)ready=media_loop_ready(i,32,true)&&ready;
        if(scene==50) {
            for(int i=0;i<2;++i)ready=media_loop_ready(i,128)&&ready;
            for(int i=0;i<3;++i)ready=media_loop_ready(i,32)&&ready;
        }
        if(scene==51)ready=media_loop_ready(tick==300?0:1,128);
        if(ready){media_wait_started_ms=0;return false;}
        const auto now=osGetTime();
        if(!media_wait_started_ms)media_wait_started_ms=now;
        // A UI frame no longer waits for the asynchronous CPU raster. Keep
        // rendering/advancing animation while awaiting complete loop coverage,
        // but fail with the original strict assertions after a bounded wait.
        if(now-media_wait_started_ms<90000){++media_wait_frames;return true;}
        if(log){std::fprintf(log,"MEDIA_TIMEOUT\t%s\t%u\t%llu\t0\t0\n",names[scene],tick,
            static_cast<unsigned long long>(now-media_wait_started_ms));std::fflush(log);}
        const auto progress=[&](int id,int dimension) {
            const auto path=std::string("sdmc:/3ds/telegram-3ds/")+(scene>=50&&dimension==128?"qa-large-real-":"visual-tgs-")+std::to_string(id)+".tgs";
            const auto stats=media_animation_stats(path,dimension);
            record_tgs_stats("timeout-progress",stats,dimension);
            if(log)std::fprintf(log,"MEDIA_PROGRESS\t%d:%d\t%u/%u\t%u\t%u\t%u\n",id,dimension,
                stats.cached_frames,stats.total_cached_frames,stats.renders,stats.loads,stats.cache_hits);
        };
        if(scene==49||scene==50)for(int i=0;i<3;++i)progress(i,32);
        if(scene==50)for(int i=0;i<2;++i)progress(i,128);
        if(scene==51)progress(tick==300?0:1,128);
        if(log)std::fflush(log);
        media_wait_started_ms=0;
        return false;
    }
    void check_cached_loop(int id,int dimension,const char* name,TelegramUi& ui) {
        const auto path=std::string("sdmc:/3ds/telegram-3ds/")+(scene>=50 && dimension==128?"qa-large-real-":"visual-tgs-")+std::to_string(id)+".tgs";
        const auto stats=media_animation_stats(path,dimension);
        check(stats.total_cached_frames>0 && stats.cached_frames==stats.total_cached_frames &&
            stats.renders==stats.cached_frames && stats.cache_hits>0 &&
            stats.loads==1 && !stats.scene_loaded,name,ui);
        record_tgs_stats(name,stats,dimension);
    }
    bool step(AppModel& model,std::unique_ptr<TelegramUi>& ui,unsigned frame) {
        label.clear();
        frame-=media_wait_frames;
        const unsigned long_start=49*kFramesPerScene;
        const unsigned long_end=long_start+3*600;
        scene=frame<long_start?frame/kFramesPerScene:frame<long_end?49+(frame-long_start)/600:52+(frame-long_end)/kFramesPerScene;
        if(scene>=sizeof(names)/sizeof(names[0])) {
            if(log){std::fprintf(log,"TOTAL\tfailures\t%u\t0\t0\t0\n",failures);std::fflush(log);}return false;
        }
        const unsigned tick=scene<49?frame%kFramesPerScene:scene<52?(frame-long_start)%600:(frame-long_end)%kFramesPerScene;
        if(tick==0)media_scene_wait_base=media_wait_frames;
        set_media_animation_test_time(scene>=49 && scene<=51 ? 100000 + (tick+media_wait_frames-media_scene_wait_base)*17 : 0);
        if(tick==0)setup(model,ui);
        if(tick==30)exercise(model,*ui);
        if(wait_media_loops(tick)){ui->native_keyboard_requested_=false;return true;}
        if(scene==49 && tick==590) {
            for(int i=0;i<3;++i) {
                auto stats=media_animation_stats("sdmc:/3ds/telegram-3ds/visual-tgs-"+std::to_string(i)+".tgs",32);
                check(stats.total_cached_frames>0 && stats.cached_frames==stats.total_cached_frames &&
                    stats.renders==stats.cached_frames && stats.cache_hits>stats.cached_frames &&
                    stats.loads==1 && !stats.scene_loaded,
                    ("tgs-loop-"+std::to_string(i)+"-repeats-without-raster-or-scene").c_str(),*ui);
            }
        }
        if(scene==50 && tick==590) {
            for(int i=0;i<2;++i)check_cached_loop(i,128,("large-"+std::to_string(i)+"-repeats-without-raster").c_str(),*ui);
            for(int i=0;i<3;++i)check_cached_loop(i,32,("reaction-"+std::to_string(i)+"-beside-two-large").c_str(),*ui);
        }
        if(scene==51 && tick==300) {
            check_cached_loop(0,128,"picker-first-loop-cached",*ui);
            press(*ui,KEY_DRIGHT);ui->after_draw();
            UiAction a;bool preview=false;while(ui->take_action(a))if(a.type==UiActionType::PreviewSticker)preview=a.document_id==9101;
            check(preview && ui->sticker_selected_==1,"picker-switch-requests-next-preview",*ui);
        }
        if(scene==51 && tick==590) {
            check_cached_loop(1,128,"picker-second-loop-cached",*ui);
            check(media_animation_stats("sdmc:/3ds/telegram-3ds/qa-large-real-0.tgs",128).loads==1,"picker-switch-keeps-first-cache",*ui);
        }
        if(scene==79 && tick==50) {
            const auto stats=media_animation_stats("sdmc:/3ds/telegram-3ds/visual-tgs-0.tgs",128);
            check(stats.loads==1 && stats.renders>0,"single-custom-emoji-renders-document-at-128px",*ui);
        }
        if(scene>=81 && scene<=86) {
            ui->after_draw();
            const bool full_list=scene==81||scene==82||scene==83||scene==86;
            if(tick==50 && full_list && avatar_cache_stats().texture_bytes<6*4096 && avatar_wait_frames++<600) {
                ++media_wait_frames;return true;
            }
            if(tick==65) {
                const auto a=avatar_cache_stats();
                check(a.texture_bytes>0 && a.texture_bytes<=128*1024,"avatars-bounded-textures",*ui);
                if(full_list)check(a.texture_bytes==6*4096,"all-six-avatar-textures-ready",*ui);
                if(scene==81||scene==86)check(a.decode_jobs>avatar_before.decode_jobs,"avatars-cold-network-decode",*ui);
                if(scene==82)check(a.disk_jobs==avatar_before.disk_jobs&&a.decode_jobs==avatar_before.decode_jobs&&a.uploads==avatar_before.uploads,"avatars-warm-no-io-decode-upload",*ui);
                if(scene==83)check(a.disk_jobs>avatar_before.disk_jobs&&a.decode_jobs==avatar_before.decode_jobs,"avatars-restart-raw-pixels-no-jpeg",*ui);
                if(scene==84)check(a.decode_jobs>avatar_before.decode_jobs&&model.dialogs[1].photo.id==0,"avatars-photo-replacement-and-removal",*ui);
                const auto& m=platform::memory_usage();check(m.valid,"memory-sample-valid",*ui);
                FILE* f=std::fopen("sdmc:/3ds/telegram-3ds/qa-avatar-memory.tsv","a");
                if(f){std::fprintf(f,"%s\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\n",names[scene],(unsigned long long)m.budget,(unsigned long long)m.live_estimate,(unsigned long long)m.free_estimate,(unsigned long long)m.sampled_peak,(unsigned long long)a.disk_jobs,(unsigned long long)a.decode_jobs,(unsigned long long)a.uploads,(unsigned long long)a.texture_bytes);std::fclose(f);}
            }
        }
        if(tick==20||tick==((scene==50||scene==51)?590:50))label="audit-fix-"+std::to_string(scene)+"-"+names[scene]+(tick==20?"-before":"-after");
        ui->native_keyboard_requested_=false;
        return true;
    }
    const char* capture_label() const {return label.empty()?nullptr:label.c_str();}
};
}  // namespace tg3ds::ui
