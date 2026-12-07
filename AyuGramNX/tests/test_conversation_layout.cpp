#include "tg3ds/ui/conversation_view.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>
std::size_t alloc_count=0;bool track=false;
void* operator new(std::size_t n){if(track)++alloc_count;if(void* p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void operator delete(void* p)noexcept{std::free(p);}
void* operator new[](std::size_t n){return ::operator new(n);}void operator delete[](void* p)noexcept{std::free(p);}
namespace tg3ds::ui {std::size_t measure_calls=0;bool is_tgs_mime_type(const std::string& s){return s=="application/x-tgsticker";}}
using namespace tg3ds;using namespace tg3ds::ui;
static Message msg(int id){Message m{id,"Alice", "A ordinary message to wrap. It contains a few words and should stay in the same cache.","12:30",false};m.timestamp=1700000000;return m;}
int main(){
 AppModel model;model.account_id=1;model.dialogs={{42,"Alice","","",0}};model.connected=true;model.phase=AppPhase::Ready;model.chat_open=true;model.message_layout_revision=1;
 for(int i=0;i<1000;++i)model.messages.push_back(msg(i+1));MessageLayoutCache cache;
 const auto& initial=measure_conversation(model,cache);const auto old_total=initial.total;const auto* offsets=initial.offsets.data();measure_calls=0;alloc_count=0;track=true;
 const auto start=std::chrono::steady_clock::now();for(int frame=0;frame<200;++frame)for(int pass=0;pass<5;++pass){const auto& m=measure_conversation(model,cache);assert(m.offsets.data()==offsets);assert(m.total==old_total);const auto visible=conversation_visible_range(m,m.total-m.viewport);assert(visible.second==1000);}
 const auto elapsed=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();track=false;assert(measure_calls==0);assert(alloc_count==0);std::cout<<"1000 messages, 200 frames x5 passes: measure_calls=0 allocations=0 us_per_frame="<<elapsed/200<<"\n";
 const auto builds=cache.geometry_rebuilds();++model.custom_emoji_revision;measure_calls=0;assert(measure_conversation(model,cache).total==old_total);assert(measure_calls==0&&cache.geometry_rebuilds()==builds);
 model.messages[999].text+=std::string(300,'x');++model.message_layout_revision;assert(measure_conversation(model,cache).total>old_total);
 auto before=measure_conversation(model,cache);model.connected=false;const auto header_builds=cache.geometry_rebuilds();assert(measure_conversation(model,cache).content_top==before.content_top+22);assert(cache.geometry_rebuilds()==header_builds);model.connected=true;
 // A prepend keeps the original message at the identical pixel position when
 // the UI adds the offset difference to its scroll anchor.
 before=measure_conversation(model,cache);const std::size_t anchor=450;const float scroll=before.offsets[anchor]+13;
 model.messages.insert(model.messages.begin(),msg(12345));++model.message_layout_revision;const auto& after=measure_conversation(model,cache);const float moved_scroll=scroll+after.offsets[anchor+1]-before.offsets[anchor];assert(after.offsets[anchor+1]-moved_scroll==before.offsets[anchor]-scroll);
 // Binary visible range matches the previous complete scan at boundaries and
 // within very tall bubbles, including separator margin.
 for(float margin:{0.f,.5f,21.f})for(float y=0;y<after.total;y+=97){const auto range=conversation_visible_range(after,y,margin);for(std::size_t i=0;i<after.offsets.size();++i){const bool expected=after.offsets[i]+after.heights[i]>=y-margin&&after.offsets[i]<=y+after.viewport+margin;assert(expected==(i>=range.first&&i<range.second));}}
 model.messages[0].text=std::string(300,'q');model.messages[0].entities={{MessageEntityKind::Blockquote,0,300,{},0,true}};++model.message_layout_revision;const auto folded=measure_conversation(model,cache).heights[0];cache.quotes.toggle(model.messages[0]);assert(measure_conversation(model,cache).heights[0]>folded);cache.quotes.toggle(model.messages[0]);assert(measure_conversation(model,cache).heights[0]==folded);
 // Reusing a cache for another immutable owner with the same epoch/id must
 // not trust the old owner's document signature.
 {AppModel other=model;other.messages[1].text+=std::string(500,'r');const auto expected=measure_conversation(model,cache).total;assert(measure_conversation(other,cache).total>expected);assert(measure_conversation(model,cache).total==expected);}
 // Standalone revision-zero models retain safe content invalidation.
 model.message_layout_revision=0;const auto prior=measure_conversation(model,cache).total;model.messages[1].text+=std::string(800,'z');assert(measure_conversation(model,cache).total>prior);
 // Real custom emoji still refresh fallback wrapping when assets become drawable.
 RichTextDocumentCache rich;std::size_t count=0;TextMeasure measure{&count,[](void* p,float,const std::string& s){++*static_cast<std::size_t*>(p);return float(s.size()*10);},nullptr};Message emoji{1,"","A*","",false};emoji.entities={{MessageEntityKind::CustomEmoji,1,1,{},77}};CustomEmojiAsset asset;asset.document_id=77;asset.media.kind=MediaKind::Sticker;asset.media.mime_type="image/webp";asset.media.alt="*";
 const auto fallback=rich.lines(0,emoji,{asset},1,measure,1,100,false,1)[0].width;asset.media.thumbnail={1};const auto ready=rich.lines(0,emoji,{asset},2,measure,1,100,false,1)[0].width;assert(fallback==20&&ready==24);
 for(int i=1;i<20;++i)rich.lines(i,msg(i),{},2,measure,1,100,false,1);assert(rich.cached_messages()<=8);assert(rich.cached_row_bytes()<=RichTextDocumentCache::kRowCacheBytes);rich.clear();assert(rich.cached_messages()==0&&rich.cached_row_bytes()==0);
 // Emoji-only messages get a sticker-sized row; surrounding UI is additive.
 { AppModel emojis;emojis.connected=true;emojis.phase=AppPhase::Ready;emojis.dialogs={{42,"Alice","","",0}};
   MessageLayoutCache layout;
   for(const auto& text:{u8"😀",u8"❤️",u8"👍🏽",u8"👨‍👩‍👧‍👦",u8"🇹🇷",u8"1️⃣",u8"🫨"}) {
     emojis.messages={Message{1,"Alice",text,"12:30",false}};
     assert(measure_conversation(emojis,layout).heights[0]==142);
   }
   for(const auto& text:{u8"😀😀",u8"😀 hi",u8"1",u8"A",u8"❤️\n",u8"❤︎"}) {
     emojis.messages={Message{1,"Alice",text,"12:30",false}};
     assert(measure_conversation(emojis,layout).heights[0]<142);
   }
   emojis.messages={Message{1,"Alice",u8"😀","12:30",true}};
   emojis.messages[0].reply_to_message_id=2;emojis.messages[0].reactions={{MessageReactionKind::Emoji,u8"👍",0,1,false}};
   assert(measure_conversation(emojis,layout).heights[0]==142+44+28);
   emojis.messages[0].entities={{MessageEntityKind::Spoiler,0,2,{},0}};
   assert(measure_conversation(emojis,layout).heights[0]==38+44+28);
   emojis.messages[0].entities={{MessageEntityKind::CustomEmoji,0,2,{},77}};
   assert(measure_conversation(emojis,layout).heights[0]==142+44+28);
 }
 std::cout<<"geometry epochs, plain emoji isolation, custom fallback, prepend anchors, binary viewport, quotes, revision-zero fallback, bounded row cache PASS\n";
}
