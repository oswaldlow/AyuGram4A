#include <cassert>
#include <iostream>
#include <zlib.h>
#include "tg3ds/mtproto/sponsored.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/app/sponsored_messages.hpp"

using namespace tg3ds::mtproto;
namespace {
void vector(TlWriter& w,int n) {w.put_u32(0x1cb5c415);w.put_i32(n);}
std::vector<std::uint8_t> packed(const std::vector<std::uint8_t>& input) {
    std::vector<std::uint8_t> gzip(input.size()+128);
    z_stream z{};assert(deflateInit2(&z,Z_DEFAULT_COMPRESSION,Z_DEFLATED,31,8,Z_DEFAULT_STRATEGY)==Z_OK);
    z.next_in=const_cast<Bytef*>(input.data());z.avail_in=input.size();
    z.next_out=gzip.data();z.avail_out=gzip.size();
    assert(deflate(&z,Z_FINISH)==Z_STREAM_END);gzip.resize(z.total_out);deflateEnd(&z);
    TlWriter w;w.put_u32(0x3072cfa1);w.put_bytes(gzip);return w.take();
}
std::vector<std::uint8_t> response(bool rich=false) {
    TlWriter w;w.put_u32(0xffda656d);w.put_u32(7);w.put_i32(4);w.put_i32(1);w.put_i32(2);
    vector(w,1);w.put_u32(0x7dbf8673);w.put_u32(rich?((1<<1)|(1<<5)|(1<<6)|(1<<7)|(1<<8)|(1<<12)|(1<<13)|(1<<14)|(1<<15)):0);
    w.put_bytes({1,0,255});w.put_string("https://t.me/test_channel/7");w.put_string("Title");w.put_string("Hi 😀 there");
    if(rich){
        vector(w,1);w.put_u32(0xbd610bc9);w.put_i32(3);w.put_i32(2);
        w.put_u32(0x2331b22d);w.put_i64(11); // photoEmpty
        w.put_u32(0x3ded6320); // messageMediaEmpty
        w.put_u32(0xb54b5acf);w.put_u32(1);w.put_i32(5);
    }
    w.put_string("Open channel");
    if(rich){w.put_string("Sponsor details");w.put_string("Extra details");w.put_i32(3);w.put_i32(8);}
    vector(w,0);vector(w,0);return w.take();
}
}
int main() {
    SponsoredResult out;std::string error;
    for(bool rich:{false,true}){
        const auto bytes=response(rich);
        assert(parse_sponsored_messages(bytes,out,error));
        assert(parse_sponsored_messages(packed(bytes),out,error));
        assert(out.messages.size()==1&&out.posts_between==4&&out.start_delay==1&&out.between_delay==2);
        const auto& ad=out.messages[0];assert(ad.random_id==std::vector<std::uint8_t>({1,0,255}));
        assert(ad.title=="Title"&&ad.text=="Hi 😀 there"&&ad.url=="https://t.me/test_channel/7");
        if(rich)assert(ad.recommended&&ad.can_report&&ad.entities.size()==1&&ad.entities[0].length==2&&ad.color==5&&ad.sponsor_info=="Sponsor details"&&ad.max_display_duration==8);
        for(std::size_t n=0;n<bytes.size();++n){
            assert(!parse_sponsored_messages({bytes.begin(),bytes.begin()+n},out,error));assert(out.messages.empty());
        }
        auto trailing=bytes;trailing.push_back(0);assert(!parse_sponsored_messages(trailing,out,error));
    }
    assert(parse_sponsored_messages({0x0f,0x49,0x39,0x18},out,error)&&out.messages.empty());
    auto bytes=make_get_sponsored_messages({ApiPeerKind::Channel,123,456});
    TlReader r(bytes);std::uint32_t v;std::int64_t id,hash;
    assert(r.get_u32(v)&&v==0x3d6ce850&&r.get_u32(v)&&v==0&&r.get_u32(v)&&v==0x27bcbbfc);
    assert(r.get_i64(id)&&id==123&&r.get_i64(hash)&&hash==456&&r.remaining()==0);
    assert(make_get_sponsored_messages({ApiPeerKind::Chat,123,456}).empty());
    assert(make_get_sponsored_messages({ApiPeerKind::Channel,123,0}).empty());
    assert(make_view_sponsored_message({}).empty());assert(make_click_sponsored_message({1},4).empty());
    bytes=make_click_sponsored_message({1,2},3);TlReader click(bytes);std::vector<std::uint8_t> random;
    assert(click.get_u32(v)&&v==0x8235057e&&click.get_u32(v)&&v==3&&click.get_bytes(random)&&random==std::vector<std::uint8_t>({1,2})&&click.remaining()==0);
    TlWriter report;report.put_u32(0x846f9e42);report.put_string("Why?");vector(report,1);
    report.put_u32(0x430d3150);report.put_string("Spam");report.put_bytes({7});
    SponsoredReportResult result;assert(parse_sponsored_report(report.data(),result,error));
    assert(parse_sponsored_report(packed(report.data()),result,error));
    assert(result.title=="Why?"&&result.options.size()==1&&result.options[0].option==std::vector<std::uint8_t>({7}));
    assert(parse_sponsored_report({0x49,0x88,0x79,0xad},result,error)&&result.reported);
    assert(parse_sponsored_report({0x2f,0xcf,0x3b,0x3e},result,error)&&result.hidden);
    using tg3ds::app::can_open_telegram_link;
    using tg3ds::app::parse_sponsored_telegram_link;
    tg3ds::app::SponsoredLink link;
    assert(parse_sponsored_telegram_link("https://t.me/test_name/42",link)&&link.username=="test_name"&&link.post==42);
    assert(parse_sponsored_telegram_link("tg://resolve?domain=test_bot&start=a-b_1",link)&&link.start=="a-b_1");
    for(const auto* url:{"https://t.me.evil/name","https://t.me@evil/name","https://evil/t.me/name","javascript:alert(1)","https://t.me/name/0","https://t.me/name/2147483648","https://t.me/name?start=x&start=y","https://t.me/name?admin=1","https://t.me/name%2F42","https://t.me/+invite","https://t.me/name\n"})assert(!can_open_telegram_link(url));
    std::cout<<"sponsored protocol: requests, optional fields, all truncations, report flow and link boundaries passed\n";
}
