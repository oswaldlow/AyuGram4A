#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>
namespace tg3ds {
// UI-facing mirror of Telegram's rich-text metadata. Offsets stay in the
// protocol's UTF-16 coordinate system until a renderer/action needs them;
// converting them to byte offsets at cache time would corrupt astral emoji.
enum class MessageEntityKind : std::uint8_t {
    Url,
    TextUrl,
    Email,
    Phone,
    Mention,
    MentionName,
    Hashtag,
    BotCommand,
    Cashtag,
    Bold,
    Italic,
    Underline,
    Strike,
    Code,
    Pre,
    Spoiler,
    Blockquote,
    CustomEmoji,
};

struct MessageEntity {
    MessageEntityKind kind = MessageEntityKind::Url;
    std::int32_t offset = 0;
    std::int32_t length = 0;
    std::string data;
    std::int64_t related_id = 0;
    bool collapsed = false;
};


inline bool simple_entity_style(MessageEntityKind k) {
    return k==MessageEntityKind::Bold || k==MessageEntityKind::Italic ||
        k==MessageEntityKind::Underline || k==MessageEntityKind::Strike || k==MessageEntityKind::Spoiler;
}
inline bool entity_mono(MessageEntityKind k) {
    return k==MessageEntityKind::Code || k==MessageEntityKind::Pre;
}
inline bool valid_entity_nesting(const std::vector<MessageEntity>& entities) {
    for(std::size_t i=0;i<entities.size();++i) for(std::size_t j=0;j<i;++j) {
        const auto& a=entities[i];const auto& b=entities[j];
        const auto ae=a.offset+a.length,be=b.offset+b.length;
        if(a.offset>=be || b.offset>=ae)continue;
        if(entity_mono(a.kind)||entity_mono(b.kind))return false;
        if(!((a.offset<=b.offset&&ae>=be)||(b.offset<=a.offset&&be>=ae)))return false;
        if(a.kind==b.kind)return false;
        if(!simple_entity_style(a.kind)&&!simple_entity_style(b.kind) &&
           a.kind!=MessageEntityKind::Blockquote&&b.kind!=MessageEntityKind::Blockquote)return false;
        if(a.kind==MessageEntityKind::Blockquote&&b.kind==MessageEntityKind::Blockquote)return false;
    }
    return true;
}
}
