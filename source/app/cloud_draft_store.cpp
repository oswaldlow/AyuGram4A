#include "tg3ds/cloud_draft.hpp"
#include "tg3ds/ui/draft_store.hpp"
#include "tg3ds/ui/local_store.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include <algorithm>
#include <cerrno>
#include <fstream>
#include <sys/stat.h>

namespace tg3ds {
namespace {
constexpr std::size_t kMaxBytes = 16 * 1024 * 1024;
constexpr std::size_t kMaxRecords = 256;
std::uint32_t checksum(const std::vector<std::uint8_t>& bytes, std::size_t count) {
    std::uint32_t h = 2166136261U;
    for (std::size_t i=0;i<count;++i) h=(h^bytes[i])*16777619U;
    return h;
}
void write_value(mtproto::TlWriter& w, const CloudDraftValue& v, std::int64_t account) {
    w.put_u32((v.supported?1U:0U)|(v.no_webpage?2U:0U));
    w.put_i32(v.state.reply_to_message_id);
    // Empty/reply-only drafts still carry their tombstone in the outer record.
    w.put_bytes(ui::serialize_drafts({{1,v.state}},account));
}
bool read_value(mtproto::TlReader& rd, CloudDraftValue& v, std::int64_t account) {
    std::uint32_t flags; std::int32_t reply; std::vector<std::uint8_t> bytes; ui::DraftMap map;
    if (!rd.get_u32(flags)||flags>3||!rd.get_i32(reply)||reply<0||!rd.get_bytes(bytes)||
        !ui::parse_drafts(bytes,map,account,false)||map.size()>1) return false;
    v.supported=(flags&1)!=0; v.no_webpage=(flags&2)!=0;
    if (!map.empty()) {if(map.count(1)!=1)return false;v.state=std::move(map.at(1));}
    // parse_drafts validated the complete nested state. The only overridden
    // field is reply, already checked nonnegative above; an empty map starts
    // with a valid empty state. Do not scan the same text/entities again.
    v.state.reply_to_message_id=reply; return true;
}
bool parse(const std::vector<std::uint8_t>& bytes, std::int64_t account, std::vector<CloudDraftRecord>& out) {
    if(bytes.size()<24 || bytes.size()>kMaxBytes)return false;
    mtproto::TlReader rd(bytes);std::uint32_t magic,version,count,stored;std::int64_t owner;
    if(!rd.get_u32(magic)||magic!=0x44433354U||!rd.get_u32(version)||version!=1||
        !rd.get_i64(owner)||owner!=account||!rd.get_u32(count)||count>kMaxRecords)return false;
    std::vector<CloudDraftRecord> result;
    for(std::uint32_t i=0;i<count;++i) {
        CloudDraftRecord r;std::uint32_t flags;
        if(!rd.get_i64(r.dialog_id)||r.dialog_id==0||!rd.get_i32(r.topic_id)||r.topic_id<0||
           !rd.get_u32(flags)||flags>15||!read_value(rd,r.local,account)||
           !read_value(rd,r.base,account)||!read_value(rd,r.remote,account))return false;
        if(std::any_of(result.begin(),result.end(),[&](const auto& p){return p.dialog_id==r.dialog_id&&p.topic_id==r.topic_id;}))return false;
        r.registered=flags&8;r.known=flags&1;r.dirty=flags&2;r.conflict=flags&4;
        result.push_back(std::move(r));
    }
    if(!rd.get_u32(stored)||rd.remaining()!=0||stored!=checksum(bytes,bytes.size()-4))return false;
    out=std::move(result);return true;
}
bool valid_foreign_generation(const std::string& path, std::int64_t account) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input ? input.tellg() : std::streampos(-1);
    if (size < 24 || static_cast<std::uint64_t>(size) > kMaxBytes) return false;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!input) return false;
    mtproto::TlReader reader(bytes);
    std::uint32_t magic = 0, version = 0;
    std::int64_t owner = 0;
    std::vector<CloudDraftRecord> ignored;
    return reader.get_u32(magic) && reader.get_u32(version) &&
        reader.get_i64(owner) && owner > 0 && owner != account &&
        parse(bytes, owner, ignored);
}
}
bool load_cloud_drafts(const std::string& path, std::int64_t account,
    std::vector<CloudDraftRecord>& records, CloudDraftLoadStatus* status) {
    if (status) *status = CloudDraftLoadStatus::Unreadable;
    records.clear();std::vector<std::uint8_t> bytes;
    auto valid=[account](const auto& b){std::vector<CloudDraftRecord> r;return parse(b,account,r);};
    if (!ui::load_local_store(path,kMaxBytes,valid,bytes)) {
        // A valid live generation owned by another login is not an SD error.
        // Never classify a damaged primary via a foreign backup: it may be
        // this account's unsynced draft, which must remain fail-closed.
        struct stat metadata {};
        const bool primary_missing = !path.empty() &&
            stat(path.c_str(), &metadata) != 0 && errno == ENOENT;
        if (valid_foreign_generation(path, account) ||
            (primary_missing && valid_foreign_generation(path + ".previous", account))) {
            if (status) *status = CloudDraftLoadStatus::ForeignAccount;
        }
        return false;
    }
    if (bytes.empty()) {
        if (status) *status = CloudDraftLoadStatus::Missing;
        return true;
    }
    if (!parse(bytes, account, records)) return false;
    if (status) *status = CloudDraftLoadStatus::Loaded;
    return true;
}
bool save_cloud_drafts(const std::string& path, std::int64_t account, const std::vector<CloudDraftRecord>& records) {
    if(account==0||records.size()>kMaxRecords)return false;
    mtproto::TlWriter w;w.put_u32(0x44433354U);w.put_u32(1);w.put_i64(account);w.put_u32(records.size());
    for(const auto& r:records) {
        w.put_i64(r.dialog_id);w.put_i32(r.topic_id);
        w.put_u32((r.known?1U:0U)|(r.dirty?2U:0U)|(r.conflict?4U:0U)|(r.registered?8U:0U));
        write_value(w,r.local,account);write_value(w,r.base,account);write_value(w,r.remote,account);
    }
    w.put_u32(checksum(w.data(),w.data().size()));
    auto valid=[account](const auto& b){std::vector<CloudDraftRecord> r;return parse(b,account,r);};
    return ui::save_local_store(path,kMaxBytes,valid,w.take());
}
bool clear_cloud_drafts(const std::string& path) {
    return ui::clear_local_store(path);
}
} // namespace tg3ds
