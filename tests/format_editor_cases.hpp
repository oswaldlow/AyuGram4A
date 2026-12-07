#pragma once
#include <cassert>
#include "tg3ds/ui/draft_editor.hpp"
#include "tg3ds/ui/draft_store.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include "tg3ds/app/outbox.hpp"
#include "tg3ds/mtproto/api.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
inline void test_format_editor() {
    using namespace tg3ds;using namespace tg3ds::ui;using namespace tg3ds::mtproto;
    using K=MessageEntityKind;using A=ApiTextEntityKind;
    DraftEditor e;DraftState d;d.text="Привет 🔥 мир";d.cursor=12;d.entities={{7,2,-99,"🔥"}};e.open(d);
    e.select_range(0,6);assert(e.apply_format(K::Bold));assert(e.selection_has_format(K::Bold));
    e.select_range(2,5);assert(e.apply_format(K::Italic));assert(e.entities().size()==3);
    auto nested=e.snapshot();assert(DraftEditor::valid_state(nested));
    // Native keyboard retains nested styles around an insertion and shifts the custom emoji.
    assert(e.replace_text("Приветик 🔥 мир"));assert(e.entities().back().offset==9);
    assert(e.entities()[0].kind==K::Bold&&e.entities()[0].length==6); // insertion at the edge is unstyled
    e.open(nested);e.select_range(3,3);assert(e.insert("Я"));
    assert(e.entities()[0].length==7&&e.entities()[1].length==4);
    const auto stable=e.snapshot();assert(!e.replace_text(std::string(20000,'x')));assert(e.entities()==stable.entities&&e.text()==stable.text);
    e.select_range(0,7);assert(e.clear_format());assert(e.entities().size()==1&&e.entities()[0].kind==K::CustomEmoji);
    // Selection never splits astral/custom/ZWJ emoji, flag pairs or combining marks.
    d={};d.text="A 👩🏽‍💻 🇹🇷 é Z";e.open(d);e.select_range(3,4);assert(e.selection_start()==2&&e.selection_end()==6);
    e.select_range(6,6);assert(e.backspace());assert(e.text()=="A  🇹🇷 é Z");
    d={};d.text="abcdefghij";e.open(d);e.select_range(0,6);assert(e.apply_format(K::Bold));
    e.select_range(3,9);assert(e.apply_format(K::Italic));assert(DraftEditor::valid_state(e.snapshot()));
    e.select_range(2,5);assert(e.apply_format(K::Code));assert(DraftEditor::valid_state(e.snapshot()));
    e.select_range(2,5);assert(e.selection_has_format(K::Code));assert(e.apply_format(K::Code));
    // Separate native edits around unchanged formatted text and a custom emoji.
    d={};d.text="one middle 🔥 tail";d.entities={{4,6,0,{},K::Bold},{11,2,99,"🔥"}};e.open(d);
    assert(e.replace_text("ONE middle 🔥 TAIL"));assert(e.entities().size()==2&&e.entities()[0].offset==4&&e.entities()[0].length==6&&e.entities()[1].offset==11);
    assert(e.replace_text("HEAD ONE middle 🔥 TAIL END"));assert(e.entities()[0].offset==9&&e.entities()[1].offset==16);
    // Maximum input, sparse changes: bounded alignment preserves the unchanged middle.
    d={};d.text=std::string(4096,'a');d.entities={{1500,10,0,{},K::Italic}};e.open(d);
    auto multi=d.text;multi[100]='b';multi[3900]='c';assert(e.replace_text(multi));assert(e.entities()[0].offset==1500&&e.entities()[0].length==10);
    // Unstyled selection and payload survive a rich v5 checkpoint; account boundary stays enforced.
    d={};d.text="hello world\ncode\nquote";
    d.entities={{0,5,0,{},K::Bold},{0,5,0,{},K::Spoiler},{6,5,0,"https://example.com",K::TextUrl},
                {12,4,0,"cpp",K::Pre},{17,5,0,{},K::Blockquote,true}};
    assert(DraftEditor::valid_state(d));
    auto bytes=serialize_drafts({{42,d}},123);assert(bytes[7]=='5');DraftMap restored;
    assert(parse_drafts(bytes,restored,123,false));assert(restored.at(42).entities==d.entities);
    assert(!parse_drafts(bytes,restored,124,false));
    for(std::size_t n=0;n<bytes.size();++n)assert(!parse_drafts({bytes.begin(),bytes.begin()+n},restored,123,false));
    // Historical account-bound v4 file encoded independently of the current writer.
    TlWriter old;for(char c:std::string("TG3DSDR4"))old.put_raw({static_cast<std::uint8_t>(c)});
    old.put_u32(4);old.put_u32(1);old.put_i64(123);old.put_i64(42);old.put_u32(3);old.put_u32(0);
    old.put_u32(3);old.put_raw({'o','l','d'});old.put_u32(0);old.put_i32(7);
    auto legacy=old.take();std::uint32_t checksum=0x811c9dc5U;for(auto c:legacy)checksum=(checksum^c)*0x01000193U;
    for(unsigned i=0;i<4;++i)legacy.push_back(checksum>>(8*i));
    assert(parse_drafts(legacy,restored,123,false));assert(restored.at(42).text=="old"&&restored.at(42).reply_to_message_id==7);
    std::vector<ApiTextEntity> entities;for(auto x:d.entities)entities.push_back({static_cast<A>(x.kind),x.offset,x.length,x.alt,x.document_id,x.collapsed});
    assert(valid_outgoing_text_entities(d.text,entities));
    DraftState oversized;oversized.text="ab";oversized.entities={{0,1,0,std::string(4096,'x'),K::TextUrl},{1,1,0,std::string(4096,'y'),K::TextUrl}};
    assert(!DraftEditor::valid_state(oversized));assert(serialize_drafts({{42,oversized}},123).empty());
    assert(!valid_outgoing_text_entities("ab",{{A::TextUrl,0,1,std::string(4096,'x'),0},{A::TextUrl,1,1,std::string(4096,'y'),0}}));
    ApiInputPeer peer{ApiPeerKind::Self};ApiDraft draft;draft.text=d.text;draft.entities=entities;
    bytes=make_save_draft(peer,draft);assert(!bytes.empty());TlReader rd(bytes);std::uint32_t c=0,f=0;std::string text;std::int32_t n=0,o=0,l=0;
    assert(rd.get_u32(c)&&c==0xad0fa15c&&rd.get_u32(f)&&f==8&&rd.get_u32(c)&&c==0x7da07ec9);
    assert(rd.get_string(text)&&text==d.text&&rd.get_u32(c)&&c==0x1cb5c415&&rd.get_i32(n)&&n==5);
    for(unsigned i=0;i<5;++i) {
        const std::uint32_t constructors[]={0xbd610bc9,0x32ca960f,0x76a6d327,0x73924be0,0xf1ccaaac};
        assert(rd.get_u32(c)&&c==constructors[i]);if(i==4)assert(rd.get_u32(f)&&f==1);
        assert(rd.get_i32(o)&&o==entities[i].offset&&rd.get_i32(l)&&l==entities[i].length);
        if(i==2||i==3)assert(rd.get_string(text)&&text==entities[i].data);
    }
    assert(rd.remaining()==0);
    // Server draft entities use the same pinned TL shapes, including pre language and quote flags.
    namespace cts=tg3ds::mtproto::tl_schema::ctor;
    TlWriter incoming;incoming.put_u32(cts::updates);incoming.put_u32(0x1cb5c415);incoming.put_i32(1);
    incoming.put_u32(cts::updateDraftMessage);incoming.put_u32(0);incoming.put_u32(cts::peerUser);incoming.put_i64(42);
    incoming.put_u32(cts::draftMessage);incoming.put_u32(8);incoming.put_string(d.text);
    // Reuse only the independently decoded entity vector from the outgoing packet.
    TlReader seek(bytes);seek.get_u32(c);seek.get_u32(c);seek.get_u32(c);seek.get_string(text);
    incoming.put_raw(std::vector<std::uint8_t>(bytes.end()-seek.remaining(),bytes.end()));incoming.put_i32(1700000000);
    incoming.put_u32(0x1cb5c415);incoming.put_i32(0);incoming.put_u32(0x1cb5c415);incoming.put_i32(0);incoming.put_i32(1700000000);incoming.put_i32(0);
    UpdatesResult updates;std::string error;assert(parse_updates(incoming.data(),updates,error));
    assert(updates.updates[0].draft.supported&&updates.updates[0].draft.entities.size()==5);
    assert(updates.updates[0].draft.entities[2].data=="https://example.com"&&updates.updates[0].draft.entities[3].data=="cpp"&&updates.updates[0].draft.entities[4].collapsed);
    app::outbox::Record record;record.active=true;record.account_id=123;record.text=d.text;record.peer=peer;record.random_id=-123;record.entities=entities;
    bytes=app::outbox::serialize(app::outbox::Records{record});assert(!bytes.empty()&&bytes[7]=='C');app::outbox::Records records;
    assert(app::outbox::parse(bytes,123,records,error));assert(records.size()==1&&records[0].entities.size()==5);
    for(std::size_t i=0;i<5;++i) {auto& x=records[0].entities[i];assert(x.kind==entities[i].kind&&x.data==entities[i].data&&x.collapsed==entities[i].collapsed);}
    assert(!make_send_message_to_peer(peer,d.text,123,0,entities).empty());
    auto bad=entities;bad.push_back({A::Code,0,5,{},0});assert(!valid_outgoing_text_entities(d.text,bad));
    bad={{A::Bold,1,2,{},0},{A::Italic,2,2,{},0}};assert(!valid_outgoing_text_entities(d.text,bad));
}
