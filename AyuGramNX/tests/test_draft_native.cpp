#include <cassert>
#include <cstdint>
#include <iostream>
#include "tg3ds/ui/draft_editor.hpp"
#include "tg3ds/ui/draft_store.hpp"
#include "tg3ds/ui/edit_entities.hpp"

using namespace tg3ds::ui;
template<class T> void le(std::vector<std::uint8_t>& out,T value) {
    for (std::size_t i=0;i<sizeof(T);++i)
        out.push_back(static_cast<std::uint8_t>(static_cast<std::uint64_t>(value)>>(8*i)));
}
void checksum(std::vector<std::uint8_t>& bytes) {
    std::uint32_t hash=0x811c9dc5;
    for (auto byte:bytes) {hash^=byte;hash*=0x01000193;}
    le(bytes,hash);
}
int main() {
    DraftState boundary;
    boundary.text=std::string(4096,'a');assert(DraftEditor::valid_state(boundary));
    boundary.text.push_back('a');assert(!DraftEditor::valid_state(boundary));
    boundary.text.clear();for(int i=0;i<2048;++i)boundary.text+="🔥";
    assert(DraftEditor::valid_state(boundary));
    boundary.text+="🔥";assert(!DraftEditor::valid_state(boundary));
    for(const std::string& bad:{std::string("\xc0\x80"),std::string("\xed\xa0\x80"),std::string("\xf4\x90\x80\x80"),std::string("\xf0\x9f\x94")}) {
        boundary.text="valid prefix"+bad;assert(!DraftEditor::valid_state(boundary));
    }
    DraftEditor editor;
    DraftState initial;
    initial.text="A 🔥 Z"; initial.cursor=5; initial.reply_to_message_id=78;
    initial.entities.push_back({2,2,900,"🔥"});
    editor.open(initial);
    assert(editor.replace_text("Привет A 🔥 Z"));
    assert(editor.entities().size()==1 && editor.entities()[0].offset==9);
    assert(editor.snapshot().reply_to_message_id==78);
    assert(editor.replace_text("Привет A 🔥 Z конец\nновая строка"));
    assert(editor.entities().size()==1 && editor.entities()[0].offset==9);
    const auto before=editor.snapshot();
    assert(!editor.replace_text(std::string(20000,'a')));
    assert(editor.text()==before.text && editor.entities()==before.entities);
    assert(!editor.replace_text(std::string("broken\xff")));
    assert(editor.text()==before.text);
    assert(editor.replace_text("Привет A 😀 Z конец\nновая строка"));
    assert(editor.entities().empty());
    DraftMap drafts{{draft_storage_key(100,12),editor.snapshot()}};
    const auto bytes=serialize_drafts(drafts);
    DraftMap restored;
    assert(parse_drafts(bytes,restored));
    assert(restored.begin()->second.reply_to_message_id==78);
    assert(restored.begin()->second.text==editor.text());
    // Historical v2 fixture encoded independently, including a custom emoji.
    std::vector<std::uint8_t> old={'T','G','3','D','S','D','R','2'};
    le(old,std::uint32_t{2});le(old,std::uint32_t{1});le(old,std::int64_t{42});
    le(old,std::uint32_t{1});le(old,std::uint32_t{3});le(old,std::uint32_t{4});
    const std::string fire="🔥";old.insert(old.end(),fire.begin(),fire.end());
    le(old,std::uint32_t{1});le(old,std::int32_t{0});le(old,std::int32_t{2});
    le(old,std::int64_t{900});le(old,std::uint32_t{4});
    old.insert(old.end(),fire.begin(),fire.end());checksum(old);
    assert(parse_drafts(old,restored));
    assert(restored.at(42).text==fire && restored.at(42).reply_to_message_id==0);
    assert(restored.at(42).entities.size()==1);
    editor.clear();assert(editor.snapshot().reply_to_message_id==0);
    using K=tg3ds::MessageEntityKind;
    const std::vector<tg3ds::MessageEntity> semantic={
        {K::Bold,0,8,{},0},{K::TextUrl,0,5,"https://example.test",0},
        {K::CustomEmoji,6,2,{},900}};
    auto mapped=remap_edited_entities("hello 🔥","hello! 🔥",semantic);
    assert(mapped.size()==3 && mapped[0].length==9 && mapped[1].length==5 && mapped[2].offset==7);
    mapped=remap_edited_entities("hello 🔥","hallo 🔥",semantic);
    assert(mapped.size()==3 && mapped[1].data=="https://example.test" && mapped[2].offset==6);
    mapped=remap_edited_entities("hello 🔥","hello 😀",semantic);
    assert(mapped.size()==2 && mapped[0].length==8);
    mapped=remap_edited_entities("hello 🔥","",semantic);
    assert(mapped.empty());
    std::cout<<"native text replacement, rejected input, reply persistence, v2 migration PASS\n";
}
