#include "tg3ds/app/sponsored_messages.hpp"
#include <algorithm>
#include <cctype>
#include <limits>

namespace tg3ds::app {
namespace {
bool username_ok(const std::string& s) {
    return !s.empty() && s.size() <= 64 && std::all_of(s.begin(),s.end(),[](unsigned char c) {
        return (c>='a'&&c<='z') || (c>='A'&&c<='Z') || (c>='0'&&c<='9') || c=='_';
    });
}
bool post_id(const std::string& text, std::int32_t& out) {
    std::int64_t n=0;
    if(text.empty() || text.size()>10)return false;
    for(char c:text){if(c<'0'||c>'9')return false;n=n*10+c-'0';}
    if(n<=0 || n>std::numeric_limits<std::int32_t>::max())return false;
    out=static_cast<std::int32_t>(n);return true;
}
}
bool parse_sponsored_telegram_link(const std::string& url, SponsoredLink& out) {
    out={};if(url.size()>2048 || url.find_first_of("\r\n\t#%")!=std::string::npos)return false;
    std::string rest;
    bool tg=false;
    if(url.rfind("tg://resolve?",0)==0){rest=url.substr(13);tg=true;}
    else {
        const auto scheme=url.find("://");
        if(scheme==std::string::npos || (url.substr(0,scheme)!="https" && url.substr(0,scheme)!="http"))return false;
        const auto slash=url.find('/',scheme+3);if(slash==std::string::npos)return false;
        std::string host=url.substr(scheme+3,slash-scheme-3);
        std::transform(host.begin(),host.end(),host.begin(),[](unsigned char c){return std::tolower(c);});
        if(host!="t.me" && host!="telegram.me" && host!="telegram.dog")return false;
        rest=url.substr(slash+1);
        const auto query=rest.find('?');const auto path=rest.substr(0,query);
        const auto post=path.find('/');out.username=path.substr(0,post);
        if(post!=std::string::npos && !post_id(path.substr(post+1),out.post))return false;
        rest=query==std::string::npos?"":rest.substr(query+1);
    }
    while(!rest.empty()) {
        const auto amp=rest.find('&');const auto item=rest.substr(0,amp);
        const auto eq=item.find('=');if(eq==std::string::npos)return false;
        const auto key=item.substr(0,eq),value=item.substr(eq+1);
        if(key=="domain" && tg && out.username.empty())out.username=value;
        else if(key=="post" && tg && !out.post){if(!post_id(value,out.post))return false;}
        else if(key=="start" && out.start.empty()){
            if(value.empty()||value.size()>64||!std::all_of(value.begin(),value.end(),[](unsigned char c){
                return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-';
            }))return false;
            out.start=value;
        }else return false;
        if(amp==std::string::npos)break;rest.erase(0,amp+1);
    }
    return username_ok(out.username);
}
bool can_open_telegram_link(const std::string& url) {
    // Start/invite/web-app links keep their complete payload in the QR viewer
    // until this client implements those actions end to end.
    SponsoredLink link;return parse_sponsored_telegram_link(url,link)&&link.start.empty();
}
}  // namespace tg3ds::app
