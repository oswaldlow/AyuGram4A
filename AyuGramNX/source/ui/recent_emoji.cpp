#include "tg3ds/ui/recent_emoji.hpp"
#include "tg3ds/ui/local_store.hpp"
#include "tg3ds/ui/unicode.hpp"
#include <algorithm>
#include <cstdint>
namespace tg3ds::ui {
namespace {
constexpr std::size_t kMaximum = 1050;
using Bytes = std::vector<std::uint8_t>;
bool valid(const std::string& value) {
    if(value.empty() || value.size()>128) return false;
    for(std::size_t i=0;i<value.size();) {
        const auto cp=utf8_decode(value,i);
        if(!cp.valid || cp.value<0x80) return false;
        i+=cp.width;
    }
    return true;
}
std::uint32_t checksum(const Bytes& bytes,std::size_t count) {
    std::uint32_t hash=2166136261U;
    for(std::size_t i=0;i<count;++i) hash=(hash^bytes[i])*16777619U;
    return hash;
}
bool parse(const Bytes& bytes,RecentEmoji& result) {
    result.clear();
    if(bytes.size()<10 || bytes.size()>kMaximum ||
       !std::equal(bytes.begin(),bytes.begin()+5,"TGER1") || bytes[5]>kRecentEmojiLimit) return false;
    const std::size_t end=bytes.size()-4;
    std::uint32_t stored=0;
    for(int i=0;i<4;++i) stored|=static_cast<std::uint32_t>(bytes[end+i])<<(i*8);
    if(stored!=checksum(bytes,end)) return false;
    RecentEmoji parsed;std::size_t offset=6;
    for(unsigned i=0;i<bytes[5];++i) {
        if(offset>=end) return false;
        const std::size_t size=bytes[offset++];
        if(size>end-offset) return false;
        std::string text(bytes.begin()+offset,bytes.begin()+offset+size);offset+=size;
        if(!valid(text) || std::find(parsed.begin(),parsed.end(),text)!=parsed.end()) return false;
        parsed.push_back(std::move(text));
    }
    if(offset!=end) return false;
    result=std::move(parsed);return true;
}
bool validate(const Bytes& bytes) {RecentEmoji value;return parse(bytes,value);}
}
bool remember_emoji(RecentEmoji& recent,const std::string& emoji) {
    if(!valid(emoji) || (!recent.empty()&&recent.front()==emoji)) return false;
    recent.erase(std::remove(recent.begin(),recent.end(),emoji),recent.end());
    recent.insert(recent.begin(),emoji);
    if(recent.size()>kRecentEmojiLimit) recent.resize(kRecentEmojiLimit);
    return true;
}
bool load_recent_emoji(const std::string& path,RecentEmoji& recent) {
    recent.clear();Bytes bytes;
    return !path.empty()&&load_local_store(path,kMaximum,validate,bytes)&&parse(bytes,recent);
}
bool save_recent_emoji(const std::string& path,const RecentEmoji& recent) {
    if(path.empty()||recent.size()>kRecentEmojiLimit) return false;
    Bytes bytes={'T','G','E','R','1',static_cast<std::uint8_t>(recent.size())};
    for(const auto& value:recent) {
        if(!valid(value)) return false;
        bytes.push_back(static_cast<std::uint8_t>(value.size()));bytes.insert(bytes.end(),value.begin(),value.end());
    }
    const auto hash=checksum(bytes,bytes.size());
    for(int i=0;i<4;++i)bytes.push_back(static_cast<std::uint8_t>(hash>>(i*8)));
    return validate(bytes)&&save_local_store(path,kMaximum,validate,bytes);
}
}
