#include "tg3ds/app/content_receipts.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/ui/local_store.hpp"
#include <algorithm>

namespace tg3ds::app {
namespace {
constexpr std::size_t kMaxBytes = 24 + kMaxContentReceipts * 24;
std::uint32_t checksum(const std::vector<std::uint8_t>& b, std::size_t n) {
    std::uint32_t h = 2166136261U;
    for (std::size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 16777619U;
    return h;
}
bool parse(const std::vector<std::uint8_t>& b, std::int64_t account,
           std::vector<ContentReceipt>& out) {
    if (account <= 0 || b.size() < 24 || b.size() > kMaxBytes) return false;
    mtproto::TlReader rd(b);
    std::uint32_t magic, version, count, sum;
    std::int64_t owner;
    if (!rd.get_u32(magic) || magic != 0x52433354U ||
        !rd.get_u32(version) || version != 1 || !rd.get_i64(owner) ||
        owner != account || !rd.get_u32(count) || count > kMaxContentReceipts) return false;
    std::vector<ContentReceipt> records;
    for (std::uint32_t i = 0; i < count; ++i) {
        ContentReceipt r; std::uint32_t kind;
        if (!rd.get_u32(kind) || kind < 1 || kind > 3 ||
            !rd.get_i64(r.peer.user_id) || r.peer.user_id <= 0 ||
            !rd.get_i64(r.peer.access_hash) || !rd.get_i32(r.message)) return false;
        r.peer.kind = kind == 1 ? mtproto::ApiPeerKind::User :
                      kind == 2 ? mtproto::ApiPeerKind::Chat : mtproto::ApiPeerKind::Channel;
        if (mtproto::make_read_contents(r.peer, {r.message}).empty() ||
            std::any_of(records.begin(), records.end(), [&](const auto& p) {
                return p.peer.kind == r.peer.kind && p.peer.user_id == r.peer.user_id &&
                       p.message == r.message;
            })) return false;
        records.push_back(r);
    }
    if (!rd.get_u32(sum) || rd.remaining() || sum != checksum(b, b.size() - 4)) return false;
    out = std::move(records); return true;
}
}
bool load_content_receipts(const std::string& path, std::int64_t account,
                           std::vector<ContentReceipt>& records) {
    std::vector<std::uint8_t> b;
    auto valid = [account](const auto& bytes) { std::vector<ContentReceipt> r; return parse(bytes, account, r); };
    if (!ui::load_local_store(path, kMaxBytes, valid, b)) return false;
    if (b.empty()) { records.clear(); return true; }
    return parse(b, account, records);
}
bool save_content_receipts(const std::string& path, std::int64_t account,
                           const std::vector<ContentReceipt>& records) {
    if (account <= 0 || records.size() > kMaxContentReceipts) return false;
    mtproto::TlWriter w;
    w.put_u32(0x52433354U); w.put_u32(1); w.put_i64(account); w.put_u32(records.size());
    for (const auto& r : records) {
        w.put_u32(r.peer.kind == mtproto::ApiPeerKind::User ? 1 :
                  r.peer.kind == mtproto::ApiPeerKind::Chat ? 2 :
                  r.peer.kind == mtproto::ApiPeerKind::Channel ? 3 : 0);
        w.put_i64(r.peer.user_id); w.put_i64(r.peer.access_hash); w.put_i32(r.message);
    }
    w.put_u32(checksum(w.data(), w.data().size()));
    auto valid = [account](const auto& b) { std::vector<ContentReceipt> r; return parse(b, account, r); };
    return valid(w.data()) && ui::save_local_store(path, kMaxBytes, valid, w.data());
}
}
