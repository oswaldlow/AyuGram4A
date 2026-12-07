#include "tg3ds/ui/edit_entities.hpp"
#include "tg3ds/ui/unicode.hpp"
#include <algorithm>

namespace tg3ds::ui {
namespace {
std::vector<std::uint32_t> scalars(const std::string& text) {
    std::vector<std::uint32_t> result;
    for (std::size_t i=0;i<text.size();) {
        const auto cp=utf8_decode(text,i);
        if (!cp.valid || !cp.width) return {};
        result.push_back(cp.value); i+=cp.width;
    }
    return result;
}
std::int32_t units(const std::vector<std::uint32_t>& chars,std::size_t end) {
    std::int32_t count=0;
    for (std::size_t i=0;i<end;++i) count+=chars[i]>0xffff?2:1;
    return count;
}
bool formatting(MessageEntityKind kind) {
    return kind==MessageEntityKind::Bold || kind==MessageEntityKind::Italic ||
        kind==MessageEntityKind::Underline || kind==MessageEntityKind::Strike ||
        kind==MessageEntityKind::Code || kind==MessageEntityKind::Pre ||
        kind==MessageEntityKind::Spoiler || kind==MessageEntityKind::Blockquote ||
        kind==MessageEntityKind::TextUrl;
}
}
std::vector<MessageEntity> remap_edited_entities(const std::string& original,
    const std::string& edited,const std::vector<MessageEntity>& entities) {
    if (original==edited) return entities;
    const auto old=scalars(original), next=scalars(edited);
    if ((!original.empty() && old.empty()) || (!edited.empty() && next.empty())) return {};
    std::size_t prefix=0;
    while (prefix<old.size() && prefix<next.size() && old[prefix]==next[prefix]) ++prefix;
    std::size_t old_end=old.size(),next_end=next.size();
    while (old_end>prefix && next_end>prefix && old[old_end-1]==next[next_end-1]) {
        --old_end;--next_end;
    }
    const auto begin=units(old,prefix),end=units(old,old_end);
    const auto delta=units(next,next_end)-end;
    std::vector<MessageEntity> result;
    for (auto entity:entities) {
        if (entity.offset<0 || entity.length<=0 || entity.offset>units(old,old.size())-entity.length) continue;
        const auto finish=entity.offset+entity.length;
        if (finish<=begin) { result.push_back(entity); continue; }
        if (entity.offset>=end) { entity.offset+=delta; result.push_back(entity); continue; }
        if (!formatting(entity.kind)) continue;
        // Insertions/replacements wholly within a formatted span inherit it.
        if (entity.offset<=begin && finish>=end) entity.length+=delta;
        else if (entity.offset<begin) entity.length=begin-entity.offset;
        else if (finish>end) { entity.offset=units(next,next_end); entity.length=finish-end; }
        else continue;
        if (entity.length>0) result.push_back(std::move(entity));
    }
    return result;
}
}
