#include "tg3ds/mtproto/sponsored.hpp"
#include "tg3ds/mtproto/compression.hpp"
#include "tg3ds/mtproto/message_parser.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"

namespace tg3ds::mtproto {
namespace {
constexpr std::uint32_t kVector = 0x1cb5c415;
bool count(TlReader& r, std::int32_t& n, std::int32_t limit) {
    std::uint32_t ctor = 0;
    return r.get_u32(ctor) && ctor == kVector && r.get_i32(n) && n >= 0 && n <= limit;
}
bool text(TlReader& r, std::string& value, std::size_t limit = 4096) {
    return r.get_string(value) && value.size() <= limit;
}
bool valid_id(const std::vector<std::uint8_t>& id) { return !id.empty() && id.size() <= 256; }
class ColorVisitor final : public TlVisitor {
public:
    std::int32_t color = -1;
    void on_integer(std::uint32_t ctor, std::uint16_t field, std::int64_t value) override {
        if (ctor == 0xb54b5acf && field == 1) color = static_cast<std::int32_t>(value);
    }
};
bool read_message(TlReader& r, ApiSponsoredMessage& m, std::string& error) {
    std::uint32_t ctor = 0, flags = 0;
    if (!r.get_u32(ctor) || ctor != 0x7dbf8673 || !r.get_u32(flags)) return false;
    constexpr std::uint32_t known = (1u<<1)|(1u<<5)|(1u<<6)|(1u<<7)|(1u<<8)|
                                    (1u<<12)|(1u<<13)|(1u<<14)|(1u<<15);
    if (flags & ~known) return false;
    m.recommended = (flags & (1u<<5)) != 0;
    m.can_report = (flags & (1u<<12)) != 0;
    if (!r.get_bytes(m.random_id) || !valid_id(m.random_id) || !text(r,m.url,2048) ||
        !text(r,m.title,512) || !text(r,m.text)) return false;
    if ((flags & (1u<<1)) && !parse_text_entity_vector(r,m.text,m.entities,error)) return false;
    if ((flags & (1u<<6)) && !parse_photo_object(r,m.photo,error)) return false;
    if ((flags & (1u<<14)) && !parse_media_object(r,m.media,error)) return false;
    if (flags & (1u<<13)) {
        ColorVisitor v;
        if (!walk_object(r,tl_schema::type::PeerColor,&v,error)) return false;
        m.color=v.color;
    }
    if (!text(r,m.button_text,512)) return false;
    if ((flags & (1u<<7)) && !text(r,m.sponsor_info)) return false;
    if ((flags & (1u<<8)) && !text(r,m.additional_info)) return false;
    if ((flags & (1u<<15)) && (!r.get_i32(m.min_display_duration) ||
        !r.get_i32(m.max_display_duration) || m.min_display_duration < 0 ||
        m.max_display_duration < m.min_display_duration)) return false;
    return !m.url.empty() && !m.title.empty() && !m.button_text.empty();
}
}
bool unwrap_sponsored_rpc_body(const std::vector<std::uint8_t>& body,
                               std::vector<std::uint8_t>& bytes, std::string& error) {
    bytes.clear();error.clear();
    if(body.size()>512*1024){error="Sponsored response exceeds limit";return false;}
    TlReader reader(body);std::uint32_t ctor=0;
    if(!reader.get_u32(ctor))return false;
    if(ctor!=0x3072cfa1){bytes=body;return true;}
    std::vector<std::uint8_t> compressed;
    if(!reader.get_bytes(compressed)||reader.remaining()!=0||
       !unpack_gzip_packed(compressed,bytes,error)||bytes.size()>512*1024){
        bytes.clear();return false;
    }
    return true;
}
std::vector<std::uint8_t> make_get_sponsored_messages(const ApiInputPeer& peer) {
    TlWriter w;
    if (peer.user_id <= 0 || peer.access_hash == 0 ||
        (peer.kind != ApiPeerKind::Channel && peer.kind != ApiPeerKind::User)) return {};
    w.put_u32(0x3d6ce850);w.put_u32(0);
    w.put_u32(peer.kind == ApiPeerKind::Channel ? 0x27bcbbfc : 0xdde8a54c);
    w.put_i64(peer.user_id);w.put_i64(peer.access_hash);
    return w.take();
}
std::vector<std::uint8_t> make_view_sponsored_message(const std::vector<std::uint8_t>& id) {
    if (!valid_id(id)) return {};
    TlWriter w;w.put_u32(0x269e3643);w.put_bytes(id);return w.take();
}
std::vector<std::uint8_t> make_click_sponsored_message(const std::vector<std::uint8_t>& id, std::int32_t flags) {
    if (!valid_id(id) || flags < 0 || (flags & ~3)) return {};
    TlWriter w;w.put_u32(0x8235057e);w.put_i32(flags);w.put_bytes(id);return w.take();
}
std::vector<std::uint8_t> make_report_sponsored_message(const std::vector<std::uint8_t>& id, const std::vector<std::uint8_t>& option) {
    if (!valid_id(id) || option.size() > 1024) return {};
    TlWriter w;w.put_u32(0x12cbf0c4);w.put_bytes(id);w.put_bytes(option);return w.take();
}
bool parse_sponsored_messages(const std::vector<std::uint8_t>& body, SponsoredResult& out, std::string& error) {
    out={};std::vector<std::uint8_t> bytes;
    if(!unwrap_sponsored_rpc_body(body,bytes,error))return false;
    TlReader r(bytes);std::uint32_t ctor=0,flags=0;SponsoredResult result;
    if(!r.get_u32(ctor))return false;
    if(ctor==0x1839490f)return r.remaining()==0;
    if(ctor!=0xffda656d || !r.get_u32(flags) || (flags & ~7u)) {
        error="Unsupported sponsored messages response";return false;
    }
    if(((flags&1) && (!r.get_i32(result.posts_between)||result.posts_between<0)) ||
       ((flags&2) && (!r.get_i32(result.start_delay)||result.start_delay<0)) ||
       ((flags&4) && (!r.get_i32(result.between_delay)||result.between_delay<0)))return false;
    std::int32_t n=0;
    if(!count(r,n,64))return false;
    for(std::int32_t i=0;i<n;++i){
        ApiSponsoredMessage m;
        if(!read_message(r,m,error)){if(error.empty())error="Malformed sponsored message";return false;}
        for(const auto& prior:result.messages)if(prior.random_id==m.random_id){error="Duplicate sponsored message id";return false;}
        result.messages.push_back(std::move(m));
    }
    if(!parse_chat_vector(r,result.chats,error) || !parse_user_vector(r,result.users,error) || r.remaining()!=0)return false;
    out=std::move(result);return true;
}
bool parse_sponsored_report(const std::vector<std::uint8_t>& body, SponsoredReportResult& out, std::string& error) {
    out={};std::vector<std::uint8_t> bytes;if(!unwrap_sponsored_rpc_body(body,bytes,error))return false;
    TlReader r(bytes);std::uint32_t ctor=0;if(!r.get_u32(ctor))return false;
    SponsoredReportResult result;
    if(ctor==0xad798849)result.reported=true;
    else if(ctor==0x3e3bcf2f)result.hidden=true;
    else if(ctor==0x846f9e42){
        std::int32_t n=0;if(!text(r,result.title,512)||!count(r,n,32))return false;
        for(std::int32_t i=0;i<n;++i){
            SponsoredReportOption o;
            if(!r.get_u32(ctor)||ctor!=0x430d3150||!text(r,o.text,512)||
               !r.get_bytes(o.option)||o.option.empty()||o.option.size()>1024)return false;
            result.options.push_back(std::move(o));
        }
    }else {error="Unsupported sponsored report response";return false;}
    if(r.remaining()!=0)return false;out=std::move(result);return true;
}
}  // namespace tg3ds::mtproto
