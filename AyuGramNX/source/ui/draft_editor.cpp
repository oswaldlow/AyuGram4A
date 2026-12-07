#include "tg3ds/ui/draft_editor.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <vector>

#include "tg3ds/ui/emoji_categories.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include "tg3ds/ui/unicode.hpp"

namespace tg3ds::ui {
namespace {

using Row = std::array<const char*, 12>;
using Layout = std::array<Row, DraftEditor::kTextRows>;
static_assert(std::size(detail::kEmojiCategories) == DraftEditor::kEmojiCategories);

const Layout kLatin{{
    {{"q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "", ""}},
    {{"a", "s", "d", "f", "g", "h", "j", "k", "l", "", "", ""}},
    {{"z", "x", "c", "v", "b", "n", "m", "", "", "", "", ""}},
    {{"ç", "ğ", "ı", "ö", "ş", "ü", ",", ".", "?", "!", "'", "@"}},
}};
const Layout kLatinUpper{{
    {{"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "", ""}},
    {{"A", "S", "D", "F", "G", "H", "J", "K", "L", "", "", ""}},
    {{"Z", "X", "C", "V", "B", "N", "M", "", "", "", "", ""}},
    {{"Ç", "Ğ", "I", "Ö", "Ş", "Ü", ",", ".", "?", "!", "'", "@"}},
}};
const std::array<std::size_t, 4> kLatinLengths{{10, 9, 7, 12}};

const Layout kCyrillic{{
    {{"й", "ц", "у", "к", "е", "н", "г", "ш", "щ", "з", "х", "ъ"}},
    {{"ф", "ы", "в", "а", "п", "р", "о", "л", "д", "ж", "э", ""}},
    {{"я", "ч", "с", "м", "и", "т", "ь", "б", "ю", "", "", ""}},
    {{"ё", ",", ".", "?", "!", "", "", "", "", "", "", ""}},
}};
const Layout kCyrillicUpper{{
    {{"Й", "Ц", "У", "К", "Е", "Н", "Г", "Ш", "Щ", "З", "Х", "Ъ"}},
    {{"Ф", "Ы", "В", "А", "П", "Р", "О", "Л", "Д", "Ж", "Э", ""}},
    {{"Я", "Ч", "С", "М", "И", "Т", "Ь", "Б", "Ю", "", "", ""}},
    {{"Ё", ",", ".", "?", "!", "", "", "", "", "", "", ""}},
}};
const std::array<std::size_t, 4> kCyrillicLengths{{12, 11, 9, 5}};

const Layout kSymbols{{
    {{"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "="}},
    {{"!", "@", "#", "$", "%", "^", "&", "*", "(", ")", "_", "+"}},
    {{"[", "]", "{", "}", "\\", "|", ";", ":", "'", "\"", ",", "."}},
    {{"<", ">", "/", "?", "`", "~", "€", "£", "₺", "…", "", ""}},
}};
const std::array<std::size_t, 4> kSymbolLengths{{12, 12, 12, 10}};

std::int32_t utf16_units(std::uint32_t codepoint) {
    return codepoint > 0xffffU ? 2 : 1;
}

bool valid_utf8(const std::string& value) {
    for (std::size_t offset = 0; offset < value.size();) {
        const Utf8Codepoint decoded = utf8_decode(value, offset);
        if (!decoded.valid || decoded.width == 0) return false;
        offset += decoded.width;
    }
    return true;
}

bool byte_offset_for_utf16(const std::string& text, std::int32_t target,
                           std::size_t& byte_offset) {
    if (target < 0) return false;
    std::int32_t units = 0;
    std::size_t byte = 0;
    while (byte < text.size() && units < target) {
        const Utf8Codepoint decoded = utf8_decode(text, byte);
        if (!decoded.valid || decoded.width == 0) return false;
        const std::int32_t width = utf16_units(decoded.value);
        if (units > target - width) return false;
        units += width;
        byte += decoded.width;
    }
    if (units != target) return false;
    byte_offset = byte;
    return true;
}

const Layout& keys(KeyboardLayout layout, bool uppercase) {
    switch (layout) {
        case KeyboardLayout::Latin: return uppercase ? kLatinUpper : kLatin;
        case KeyboardLayout::Cyrillic:
            return uppercase ? kCyrillicUpper : kCyrillic;
        case KeyboardLayout::Symbols: return kSymbols;
        case KeyboardLayout::Emoji: return kLatin;
    }
    return kLatin;
}

// Linear-space edit alignment over Unicode scalars. Native SWKBD returns a whole string,
// so independent edits must not erase entities on unchanged text between them.
// At most 4096 UTF-16 units: two rows use <=16 KiB, not a quadratic matrix.
void common_pairs(const std::vector<std::uint32_t>& a,std::size_t a0,std::size_t a1,
    const std::vector<std::uint32_t>& b,std::size_t b0,std::size_t b1,
    std::vector<std::pair<std::size_t,std::size_t>>& pairs) {
    if(a0==a1||b0==b1)return;
    if(a1-a0==1) {
        for(auto j=b0;j<b1;++j)if(a[a0]==b[j]){pairs.emplace_back(a0,j);break;}
        return;
    }
    const auto mid=a0+(a1-a0)/2,n=b1-b0;
    std::size_t split=0;
    {
        std::vector<std::uint16_t> left(n+1),right(n+1);
        for(std::size_t j=0;j<=n;++j)left[j]=right[j]=j;
        for(auto i=a0;i<mid;++i) {
            auto diagonal=left[0];++left[0];
            for(std::size_t j=1;j<=n;++j) {
                auto previous=left[j];left[j]=std::min<unsigned>({static_cast<unsigned>(diagonal)+(a[i]==b[b0+j-1]?0U:1U),static_cast<unsigned>(left[j])+1U,static_cast<unsigned>(left[j-1])+1U});diagonal=previous;
            }
        }
        for(auto i=a1;i>mid;) {
            --i;auto diagonal=right[0];++right[0];
            for(std::size_t j=1;j<=n;++j) {
                auto previous=right[j];right[j]=std::min<unsigned>({static_cast<unsigned>(diagonal)+(a[i]==b[b1-j]?0U:1U),static_cast<unsigned>(right[j])+1U,static_cast<unsigned>(right[j-1])+1U});diagonal=previous;
            }
        }
        unsigned best=std::numeric_limits<unsigned>::max();
        for(std::size_t j=0;j<=n;++j)if(static_cast<unsigned>(left[j]+right[n-j])<best){best=left[j]+right[n-j];split=j;}
    }
    common_pairs(a,a0,mid,b,b0,b0+split,pairs);common_pairs(a,mid,a1,b,b0+split,b1,pairs);
}
struct ScalarText {
    std::vector<std::uint32_t> values;
    std::vector<int> units{0};
    explicit ScalarText(const std::string& text) {
        for(std::size_t byte=0;byte<text.size();) {auto cp=utf8_decode(text,byte);values.push_back(cp.value);units.push_back(units.back()+utf16_units(cp.value));byte+=cp.width;}
    }
};

const std::array<std::size_t, 4>& lengths(KeyboardLayout layout) {
    switch (layout) {
        case KeyboardLayout::Latin: return kLatinLengths;
        case KeyboardLayout::Cyrillic: return kCyrillicLengths;
        case KeyboardLayout::Symbols: return kSymbolLengths;
        case KeyboardLayout::Emoji: return kLatinLengths;
    }
    return kLatinLengths;
}

}  // namespace

void DraftEditor::open(const DraftState& draft) {
    draft_ = draft;
    draft_.cursor = std::min(draft_.cursor,
                             utf8_codepoint_count(draft_.text));
    if (!valid_state(draft_)) draft_.entities.clear();
    anchor_ = draft_.cursor;
    open_ = true;
    uppercase_ = false;
    reset_emoji_picker();
}

void DraftEditor::close() { open_ = false; }
bool DraftEditor::is_open() const { return open_; }
const std::string& DraftEditor::text() const { return draft_.text; }
bool DraftEditor::has_text() const { return !draft_.text.empty(); }
std::size_t DraftEditor::character_count() const {
    return utf8_codepoint_count(draft_.text);
}
std::size_t DraftEditor::cursor() const { return draft_.cursor; }
KeyboardLayout DraftEditor::layout() const { return draft_.layout; }
const std::vector<DraftEntity>& DraftEditor::entities() const {
    return draft_.entities;
}
DraftState DraftEditor::snapshot() const { return draft_; }

bool DraftEditor::valid_state(const DraftState& draft) {
    if (draft.text.size() > kMaxBytes ||
        draft.entities.size() > kMaxEntities ||
        draft.reply_to_message_id < 0) {
        return false;
    }
    std::size_t units=0;
    // UTF-16 units bound codepoint count too. Validate and count in one pass;
    // persistence validates every local/base/remote draft, often together.
    for(std::size_t byte=0;byte<draft.text.size();) {
        const auto cp=utf8_decode(draft.text,byte);
        if(!cp.valid || !cp.width)return false;
        units+=utf16_units(cp.value);
        if(units>kMaxCharacters)return false;
        byte+=cp.width;
    }
    std::size_t customs=0,payload_bytes=0;
    std::vector<MessageEntity> ranges;
    for(const auto& e:draft.entities) {
        payload_bytes+=e.alt.size();if(payload_bytes>kMaxEntityDataBytes)return false;
        if(static_cast<unsigned>(e.kind)>static_cast<unsigned>(MessageEntityKind::CustomEmoji) ||
           e.offset<0 || e.length<=0 || e.offset>std::numeric_limits<std::int32_t>::max()-e.length ||
           e.alt.size()>kMaxEntityDataBytes || !valid_utf8(e.alt) ||
           (e.collapsed && e.kind!=MessageEntityKind::Blockquote))return false;
        std::size_t begin=0,end=0;
        if(!byte_offset_for_utf16(draft.text,e.offset,begin)||
           !byte_offset_for_utf16(draft.text,e.offset+e.length,end)||begin>=end)return false;
        if(e.kind==MessageEntityKind::CustomEmoji) {
            if(++customs>kMaxCustomEmojiEntities || !e.document_id || e.alt.empty() ||
               e.alt.size()>kMaxCustomEmojiAltBytes || draft.text.substr(begin,end-begin)!=e.alt)return false;
        } else if(e.kind==MessageEntityKind::MentionName) {
            if(e.document_id<=0)return false;
        } else if(e.document_id!=0)return false;
        if(e.kind==MessageEntityKind::TextUrl && e.alt.empty())return false;
        if(e.kind!=MessageEntityKind::CustomEmoji && e.kind!=MessageEntityKind::TextUrl &&
           e.kind!=MessageEntityKind::Pre && !e.alt.empty())return false;
        ranges.push_back({e.kind,e.offset,e.length,e.alt,e.document_id,e.collapsed});
    }
    if(!valid_entity_nesting(ranges))return false;
    return true;
}

void DraftEditor::clear() {
    draft_.text.clear();
    draft_.cursor = anchor_ = 0;
    draft_.entities.clear();
    draft_.reply_to_message_id = 0;
}

void DraftEditor::cycle_layout() {
    const KeyboardLayout previous = draft_.layout;
    switch (draft_.layout) {
        case KeyboardLayout::Latin:
            draft_.layout = KeyboardLayout::Cyrillic;
            break;
        case KeyboardLayout::Cyrillic:
            draft_.layout = KeyboardLayout::Symbols;
            break;
        case KeyboardLayout::Symbols:
            draft_.layout = KeyboardLayout::Emoji;
            break;
        case KeyboardLayout::Emoji:
            draft_.layout = KeyboardLayout::Latin;
            break;
    }
    uppercase_ = false;
    if (draft_.layout == KeyboardLayout::Emoji &&
        previous != KeyboardLayout::Emoji) {
        reset_emoji_picker();
    } else {
        clamp_focus();
    }
}

void DraftEditor::cycle_password_layout() {
    switch (draft_.layout) {
        case KeyboardLayout::Latin:
            draft_.layout = KeyboardLayout::Symbols;
            break;
        case KeyboardLayout::Symbols:
            draft_.layout = KeyboardLayout::Cyrillic;
            break;
        case KeyboardLayout::Cyrillic:
        case KeyboardLayout::Emoji:
            draft_.layout = KeyboardLayout::Latin;
            break;
    }
    uppercase_ = false;
    clamp_focus();
}

void DraftEditor::toggle_case() {
    if (draft_.layout == KeyboardLayout::Latin ||
        draft_.layout == KeyboardLayout::Cyrillic) {
        uppercase_ = !uppercase_;
    }
}

bool DraftEditor::case_available() const {
    return draft_.layout == KeyboardLayout::Latin ||
           draft_.layout == KeyboardLayout::Cyrillic;
}

const char* DraftEditor::case_label() const {
    return uppercase_ ? "abc" : "ABC";
}

bool DraftEditor::move_cursor(int delta) {
    const std::size_t count = character_count();
    std::size_t next=draft_.cursor;
    std::size_t previous=0,index=0;
    for(std::size_t byte=0;byte<draft_.text.size();) {
        const auto end=utf8_grapheme_end(draft_.text,byte);
        index+=utf8_codepoint_count(draft_.text.substr(byte,end-byte));
        if(delta<0&&index>=draft_.cursor){next=previous;break;}
        if(delta>=0&&index>draft_.cursor){next=index;break;}
        previous=index;byte=end;
    }
    next=std::min(next,count);
    const std::int32_t next_utf16 = utf16_offset(next);
    for (const DraftEntity& entity : draft_.entities) {
        const std::int32_t end = entity.offset + entity.length;
        if (entity.kind == MessageEntityKind::CustomEmoji && next_utf16 > entity.offset && next_utf16 < end) {
            next = character_index_for_utf16(delta < 0 ? entity.offset : end);
            break;
        }
    }
    if (next == draft_.cursor) return false;
    draft_.cursor = anchor_ = next;
    return true;
}

bool DraftEditor::edit_range(std::size_t begin,std::size_t end,const std::string& value) {
    if(begin>end||end>character_count()||!valid_utf8(value))return false;
    DraftState next=draft_;
    const auto start=utf16_offset(begin),finish=utf16_offset(end);
    std::int32_t added=0;
    for(std::size_t i=0;i<value.size();) {auto cp=utf8_decode(value,i);added+=utf16_units(cp.value);i+=cp.width;}
    const auto delta=added-(finish-start);
    next.entities.clear();
    for(auto e:draft_.entities) {
        const auto stop=e.offset+e.length;
        if(stop<=start) {next.entities.push_back(e);continue;}
        if(e.offset>=finish) {e.offset+=delta;next.entities.push_back(e);continue;}
        if(!(simple_entity_style(e.kind)||entity_mono(e.kind)||e.kind==MessageEntityKind::Blockquote||e.kind==MessageEntityKind::TextUrl))continue;
        if(e.offset<=start&&stop>=finish)e.length+=delta;
        else if(e.offset<start)e.length=start-e.offset;
        else if(stop>finish) {e.offset=start+added;e.length=stop-finish;}
        else continue;
        if(e.length>0)next.entities.push_back(e);
    }
    next.text.replace(byte_offset(begin),byte_offset(end)-byte_offset(begin),value);
    next.cursor=begin+utf8_codepoint_count(value);
    if(!valid_state(next))return false;
    draft_=std::move(next);anchor_=draft_.cursor;return true;
}
bool DraftEditor::insert(const std::string& value) {
    if(value.empty())return false;
    return edit_range(selection_start(),selection_end(),value);
}
bool DraftEditor::replace_text(const std::string& value) {
    if(value.size()>kMaxBytes||!valid_utf8(value)||utf8_codepoint_count(value)>kMaxCharacters)return false;
    if(value==draft_.text)return true;
    DraftState next=draft_;next.text=value;next.cursor=utf8_codepoint_count(value);
    if(draft_.entities.empty()) {
        if(!valid_state(next))return false;
        draft_=std::move(next);anchor_=draft_.cursor;return true;
    }
    const ScalarText old(draft_.text),fresh(value);
    if(fresh.units.back()>static_cast<int>(kMaxCharacters))return false;
    std::size_t prefix=0;
    while(prefix<old.values.size()&&prefix<fresh.values.size()&&old.values[prefix]==fresh.values[prefix])++prefix;
    auto old_end=old.values.size(),new_end=fresh.values.size();
    while(old_end>prefix&&new_end>prefix&&old.values[old_end-1]==fresh.values[new_end-1]){--old_end;--new_end;}
    std::vector<std::pair<std::size_t,std::size_t>> matches;
    common_pairs(old.values,prefix,old_end,fresh.values,prefix,new_end,matches);
    matches.emplace_back(old_end,new_end);
    struct Edit {int begin,end,added;};std::vector<Edit> edits;
    auto old_at=prefix,new_at=prefix;
    for(const auto& match:matches) {
        if(old_at!=match.first||new_at!=match.second)
            edits.push_back({old.units[old_at],old.units[match.first],fresh.units[match.second]-fresh.units[new_at]});
        old_at=match.first+1;new_at=match.second+1;
    }
    for(auto it=edits.rbegin();it!=edits.rend();++it) {
        const auto start=it->begin,finish=it->end,added=it->added,delta=added-(finish-start);
        std::vector<DraftEntity> remapped;
        for(auto e:next.entities) {
            const auto stop=e.offset+e.length;
            if(stop<=start){remapped.push_back(e);continue;}
            if(e.offset>=finish){e.offset+=delta;remapped.push_back(e);continue;}
            if(!(simple_entity_style(e.kind)||entity_mono(e.kind)||e.kind==MessageEntityKind::Blockquote||e.kind==MessageEntityKind::TextUrl))continue;
            if(e.offset<=start&&stop>=finish)e.length+=delta;
            else if(e.offset<start)e.length=start-e.offset;
            else if(stop>finish){e.offset=start+added;e.length=stop-finish;}
            else continue;
            if(e.length>0)remapped.push_back(e);
        }
        next.entities=std::move(remapped);
    }
    if(!valid_state(next))return false;
    draft_=std::move(next);anchor_=draft_.cursor;return true;
}

bool DraftEditor::insert_custom_emoji(const std::string& alt,
                                      std::int64_t document_id) {
    if (document_id == 0 || alt.empty() ||
        alt.size() > kMaxCustomEmojiAltBytes ||
        draft_.entities.size() >= kMaxEntities ||
        std::count_if(draft_.entities.begin(),draft_.entities.end(),[](const auto& e){return e.kind==MessageEntityKind::CustomEmoji;}) >= static_cast<int>(kMaxCustomEmojiEntities) ||
        !valid_utf8(alt)) {
        return false;
    }
    const DraftState before=draft_;const auto old_anchor=anchor_;
    const std::size_t start_cursor = selection_start();
    const std::int32_t start = utf16_offset(start_cursor);
    if (!insert(alt)) return false;
    DraftEntity entity;
    entity.offset = start;
    entity.length = utf16_offset(draft_.cursor) - start;
    entity.document_id = document_id;
    entity.alt = alt;
    if (entity.length <= 0) return false;
    draft_.entities.push_back(std::move(entity));
    std::sort(draft_.entities.begin(), draft_.entities.end(),
              [](const DraftEntity& left, const DraftEntity& right) {
                  return left.offset < right.offset;
              });
    if(!valid_state(draft_)) {draft_=before;anchor_=old_anchor;return false;}
    return true;
}

bool DraftEditor::insert_key(std::size_t row, std::size_t column) {
    if (row >= kTextRows || column >= row_length(row)) return false;
    return insert(key_label(row, column));
}
bool DraftEditor::insert_space() { return insert(" "); }
bool DraftEditor::insert_newline() { return insert("\n"); }

bool DraftEditor::backspace() {
    if(selection_start()!=selection_end())return edit_range(selection_start(),selection_end(),{});
    if(!draft_.cursor)return false;
    const auto end=draft_.cursor;
    move_cursor(-1);const auto begin=draft_.cursor;draft_.cursor=anchor_=end;
    return edit_range(begin,end,{});
}

std::vector<MessageEntity> DraftEditor::message_entities() const {
    std::vector<MessageEntity> result;
    for(const auto& e:draft_.entities)result.push_back({e.kind,e.offset,e.length,e.alt,e.document_id,e.collapsed});
    return result;
}
std::size_t DraftEditor::selection_start() const {return std::min(anchor_,draft_.cursor);}
std::size_t DraftEditor::selection_end() const {return std::max(anchor_,draft_.cursor);}
void DraftEditor::select_range(std::size_t start,std::size_t end) {
    start=std::min(start,character_count());end=std::min(end,character_count());
    if(start>end)std::swap(start,end);
    std::size_t index=0;
    for(std::size_t byte=0;byte<draft_.text.size();) {
        auto stop=utf8_grapheme_end(draft_.text,byte);
        auto next=index+utf8_codepoint_count(draft_.text.substr(byte,stop-byte));
        if(start>index&&start<next)start=index;
        if(end>index&&end<next)end=next;
        index=next;byte=stop;
    }
    for(const auto& e:draft_.entities)if(e.kind==MessageEntityKind::CustomEmoji) {
        auto a=character_index_for_utf16(e.offset),b=character_index_for_utf16(e.offset+e.length);
        if(start>a&&start<b)start=a;
        if(end>a&&end<b)end=b;
    }
    anchor_=start;draft_.cursor=end;
}
bool DraftEditor::move_selection(int delta,bool extend) {
    const auto anchor=anchor_;
    const bool changed=move_cursor(delta);
    if(extend)anchor_=anchor;
    return changed;
}
bool DraftEditor::selection_has_format(MessageEntityKind kind) const {
    auto covered=utf16_offset(selection_start()),end=utf16_offset(selection_end());
    if(covered==end)return false;
    for(const auto& e:draft_.entities)if(e.kind==kind&&e.offset<=covered&&e.offset+e.length>covered)covered=e.offset+e.length;
    return covered>=end;
}
bool DraftEditor::clear_format() {
    const auto a=utf16_offset(selection_start()),b=utf16_offset(selection_end());
    if(a==b)return false;
    DraftState next=draft_;next.entities.clear();
    for(auto e:draft_.entities) {
        auto end=e.offset+e.length;
        if(e.kind==MessageEntityKind::CustomEmoji||e.offset>=b||end<=a) {next.entities.push_back(e);continue;}
        if(e.offset<a){auto part=e;part.length=a-e.offset;next.entities.push_back(part);}
        if(end>b){e.offset=b;e.length=end-b;next.entities.push_back(e);}
    }
    if(!valid_state(next))return false;
    draft_=std::move(next);return true;
}
bool DraftEditor::apply_format(MessageEntityKind kind,const std::string& data,bool collapsed) {
    if(!(simple_entity_style(kind)||entity_mono(kind)||kind==MessageEntityKind::Blockquote||kind==MessageEntityKind::TextUrl))return false;
    const auto a=utf16_offset(selection_start()),b=utf16_offset(selection_end());
    if(a==b)return false;
    bool remove=selection_has_format(kind);
    if(kind==MessageEntityKind::Blockquote)for(const auto& e:draft_.entities)
        if(e.kind==kind&&e.offset<b&&e.offset+e.length>a&&e.collapsed!=collapsed)remove=false;
    DraftState next=draft_;next.entities.clear();
    std::vector<int> cuts={a,b};
    for(auto e:draft_.entities) {
        const auto end=e.offset+e.length;
        if(e.offset>=b||end<=a){next.entities.push_back(e);continue;}
        const bool conflict=e.kind==kind||entity_mono(kind)||
            (kind==MessageEntityKind::TextUrl&&!simple_entity_style(e.kind)&&e.kind!=MessageEntityKind::Blockquote);
        if(conflict) {
            if(e.offset<a){auto part=e;part.length=a-e.offset;next.entities.push_back(part);}
            if(end>b){e.offset=b;e.length=end-b;next.entities.push_back(e);}
        } else {
            next.entities.push_back(e);
            if(e.offset>a&&e.offset<b)cuts.push_back(e.offset);
            if(end>a&&end<b)cuts.push_back(end);
        }
    }
    std::sort(cuts.begin(),cuts.end());cuts.erase(std::unique(cuts.begin(),cuts.end()),cuts.end());
    if(!remove)for(std::size_t i=1;i<cuts.size();++i) {
        const auto begin=cuts[i-1],end=cuts[i];
        bool blocked=false;
        for(const auto& e:next.entities)if(entity_mono(e.kind)&&e.offset<end&&e.offset+e.length>begin)blocked=true;
        if(!blocked)next.entities.push_back({begin,end-begin,0,data,kind,collapsed});
    }
    std::sort(next.entities.begin(),next.entities.end(),[](const auto& x,const auto& y){
        if(x.offset!=y.offset)return x.offset<y.offset;
        if(x.length!=y.length)return x.length>y.length;
        return x.kind<y.kind;
    });
    if(!valid_state(next))return false;
    draft_=std::move(next);return true;
}

bool DraftEditor::emoji_picker_active() const {
    return draft_.layout == KeyboardLayout::Emoji;
}

std::size_t DraftEditor::emoji_category() const { return emoji_category_; }

std::size_t DraftEditor::emoji_page() const { return emoji_page_; }

std::size_t DraftEditor::emoji_page_count() const {
    if (!emoji_picker_active()) return 0;
    const auto& entries = detail::kEmojiCategories[emoji_category_];
    return std::max<std::size_t>(
        1, (entries.size() + kEmojiPageSize - 1) / kEmojiPageSize);
}

bool DraftEditor::select_emoji_category(std::size_t category) {
    if (!emoji_picker_active() || category >= kEmojiCategories) return false;
    const bool changed = emoji_category_ != category;
    emoji_category_ = category;
    emoji_page_ = 0;
    focus_row_ = 0;
    focus_column_ = 0;
    return changed;
}

bool DraftEditor::cycle_emoji_category(int delta) {
    if (!emoji_picker_active() || delta == 0) return false;
    const int count = static_cast<int>(kEmojiCategories);
    int next = (static_cast<int>(emoji_category_) + delta) % count;
    if (next < 0) next += count;
    return select_emoji_category(static_cast<std::size_t>(next));
}

bool DraftEditor::cycle_emoji_page(int delta) {
    if (!emoji_picker_active() || delta == 0) return false;
    const int count = static_cast<int>(emoji_page_count());
    if (count <= 1) return false;
    int next = (static_cast<int>(emoji_page_) + delta) % count;
    if (next < 0) next += count;
    if (static_cast<std::size_t>(next) == emoji_page_) return false;
    emoji_page_ = static_cast<std::size_t>(next);
    focus_row_ = 0;
    focus_column_ = 0;
    return true;
}

const char* DraftEditor::emoji_category_label(std::size_t category) {
    return category < kEmojiCategories ? detail::kEmojiCategories[category].label : "";
}

const char* DraftEditor::emoji_category_icon(std::size_t category) {
    return category < kEmojiCategories ? detail::kEmojiCategories[category].icon : "";
}

std::size_t DraftEditor::row_length(std::size_t row) const {
    if (row >= kTextRows) return 0;
    if (!emoji_picker_active()) return lengths(draft_.layout)[row];
    if (row >= kEmojiRows) return 0;
    const auto& entries = detail::kEmojiCategories[emoji_category_];
    const std::size_t first = emoji_page_ * kEmojiPageSize +
                              row * kEmojiColumns;
    if (first >= entries.size()) return 0;
    return std::min(kEmojiColumns, entries.size() - first);
}

const char* DraftEditor::key_label(std::size_t row,
                                   std::size_t column) const {
    if (row >= kTextRows || column >= row_length(row)) return "";
    if (emoji_picker_active()) {
        const auto& entries = detail::kEmojiCategories[emoji_category_];
        const std::size_t index = emoji_page_ * kEmojiPageSize +
                                  row * kEmojiColumns + column;
        return index < entries.size() ? entries[index] : "";
    }
    return keys(draft_.layout, uppercase_)[row][column];
}

const char* DraftEditor::layout_label() const {
    switch (draft_.layout) {
        case KeyboardLayout::Latin: return uppercase_ ? "ABC" : "abc";
        case KeyboardLayout::Cyrillic: return uppercase_ ? "АБВ" : "абв";
        case KeyboardLayout::Symbols: return "?12";
        case KeyboardLayout::Emoji: return "😀";
    }
    return "ABC";
}

const char* DraftEditor::space_label() const {
    return draft_.layout == KeyboardLayout::Cyrillic ? "ПРОБЕЛ" : "SPACE";
}

std::size_t DraftEditor::focus_row() const { return focus_row_; }
std::size_t DraftEditor::focus_column() const { return focus_column_; }

void DraftEditor::move_focus(int row_delta, int column_delta) {
    const std::size_t rows = kTextRows + 1;
    if (row_delta != 0) {
        const int step = row_delta < 0 ? -1 : 1;
        for (std::size_t attempts = 0; attempts < rows; ++attempts) {
            const int next = (static_cast<int>(focus_row_) +
                              static_cast<int>(rows) + step) %
                             static_cast<int>(rows);
            focus_row_ = static_cast<std::size_t>(next);
            if (focus_row_ == kTextRows || row_length(focus_row_) > 0) break;
        }
    }
    clamp_focus();
    const std::size_t length = focused_row_length(focus_row_);
    if (column_delta < 0)
        focus_column_ = (focus_column_ + length - 1) % length;
    else if (column_delta > 0)
        focus_column_ = (focus_column_ + 1) % length;
    focus_column_ = std::min(focus_column_, length - 1);
}

bool DraftEditor::activate_focused() {
    if (focus_row_ < kTextRows)
        return insert_key(focus_row_, focus_column_);
    switch (focus_column_) {
        case 0: cycle_layout(); return true;
        case 1:
            if (!case_available()) return false;
            toggle_case();
            return true;
        case 2: return insert_space();
        case 3: return backspace();
        case 4: return insert_newline();
    }
    return false;
}

void DraftEditor::set_focus(std::size_t row, std::size_t column) {
    focus_row_ = std::min(row, kTextRows);
    focus_column_ = column;
    clamp_focus();
}

std::string DraftEditor::text_with_cursor_marker() const {
    std::string result = draft_.text;
    result.insert(byte_offset(draft_.cursor), "|");
    return result;
}

std::size_t DraftEditor::byte_offset(std::size_t character_index) const {
    std::size_t offset = 0;
    for (std::size_t i = 0;
         i < character_index && offset < draft_.text.size(); ++i) {
        offset = utf8_next(draft_.text, offset);
    }
    return offset;
}

std::size_t DraftEditor::character_index_for_utf16(
    std::int32_t target) const {
    if (target <= 0) return 0;
    std::int32_t units = 0;
    std::size_t characters = 0;
    for (std::size_t byte = 0; byte < draft_.text.size();) {
        const Utf8Codepoint decoded = utf8_decode(draft_.text, byte);
        if (!decoded.valid || decoded.width == 0) break;
        const std::int32_t width = utf16_units(decoded.value);
        if (units + width > target) break;
        units += width;
        byte += decoded.width;
        ++characters;
        if (units == target) break;
    }
    return characters;
}

std::int32_t DraftEditor::utf16_offset(std::size_t character_index) const {
    std::int32_t units = 0;
    std::size_t characters = 0;
    for (std::size_t byte = 0;
         byte < draft_.text.size() && characters < character_index;
         ++characters) {
        const Utf8Codepoint decoded = utf8_decode(draft_.text, byte);
        if (!decoded.valid || decoded.width == 0) break;
        units += utf16_units(decoded.value);
        byte += decoded.width;
    }
    return units;
}

std::size_t DraftEditor::focused_row_length(std::size_t row) const {
    return row < kTextRows ? row_length(row) : kControlKeys;
}

void DraftEditor::reset_emoji_picker() {
    emoji_category_ = 0;
    emoji_page_ = 0;
    focus_row_ = 0;
    focus_column_ = 0;
}

void DraftEditor::clamp_focus() {
    if (focus_row_ >= kTextRows) {
        focus_row_ = kTextRows;
        focus_column_ = std::min(focus_column_, kControlKeys - 1);
        return;
    }
    if (row_length(focus_row_) == 0) {
        for (std::size_t row = 0; row < kTextRows; ++row) {
            if (row_length(row) > 0) {
                focus_row_ = row;
                focus_column_ = 0;
                return;
            }
        }
        focus_row_ = kTextRows;
        focus_column_ = 0;
        return;
    }
    focus_column_ = std::min(focus_column_, row_length(focus_row_) - 1);
}

}  // namespace tg3ds::ui
