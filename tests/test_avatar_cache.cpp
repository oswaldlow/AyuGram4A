#include "tg3ds/ui/avatar_cache.hpp"
#include "tg3ds/ui/media_cpu.hpp"
#include <cassert>
#include <map>
#include <iostream>
using namespace tg3ds; using namespace tg3ds::ui;
namespace { std::uint64_t serial=0; bool busy=false,ready=false,ok=false; MediaCpuJob active; std::map<std::uint64_t,bool> tokens; }
namespace tg3ds::platform { std::int64_t monotonic_time_microseconds(){return 1000000;} }
namespace tg3ds::ui {
std::uint64_t try_submit_media_cpu_job(MediaCpuJob& job){if(busy)return 0;assert(tokens.empty());active=std::move(job);job={};tokens[++serial]=true;return serial;}
void cancel_media_cpu_job(std::uint64_t token){tokens.erase(token);}
bool take_media_cpu_result(std::uint64_t token,MediaCpuResult& result){if(!ready)return false;assert(tokens.erase(token)==1);ready=false;result.ok=ok;if(ok){result.image.width=result.image.height=result.image.texture_width=result.image.texture_height=32;result.image.pixels.resize(1024);}return true;}
}
void finish(bool success){ready=true;ok=success;pump_avatar_cache();}
void frame(const AvatarKey& key){begin_avatar_frame(key.account,"/tmp/avatar-cache-test",1);draw_avatar_photo(key,0,0,13);}
AvatarDownloadRequest miss(const AvatarKey& key){frame(key);pump_avatar_cache();assert(active.kind==MediaCpuKind::DecodeAvatarFile);finish(false);AvatarDownloadRequest r;assert(take_avatar_download_request(r));assert(r.key==key);return r;}
int main(){
AvatarKey key{1,2,3};auto r=miss(key);assert(avatar_download_requested(r));AvatarDownloadRequest other;assert(!take_avatar_download_request(other));
complete_avatar_download(r,{1,2,3});busy=true;pump_avatar_cache();busy=false;pump_avatar_cache();assert(active.kind==MediaCpuKind::DecodeAvatarMemory&&active.bytes==std::vector<std::uint8_t>({1,2,3}));finish(true);assert(draw_avatar_photo(key,0,0,13));
auto warm=avatar_cache_stats();for(int i=0;i<1000;++i){frame(key);pump_avatar_cache();assert(draw_avatar_photo(key,0,0,13));}auto stable=avatar_cache_stats();assert(stable.disk_jobs==warm.disk_jobs&&stable.decode_jobs==warm.decode_jobs&&stable.uploads==warm.uploads);
// Photo replacement and late network response cannot paint another identity.
AvatarKey changed{1,2,4};auto old=miss(changed);frame(key);frame(key);frame(key);assert(!avatar_download_requested(old));complete_avatar_download(old,{9});assert(!draw_avatar_photo(changed,0,0,13));pump_avatar_cache();finish(true);assert(draw_avatar_photo(changed,0,0,13));
// Failed network is negatively cached; reconnect epoch allows retry.
AvatarKey failed{1,3,5};auto f=miss(failed);complete_avatar_download(f,{});auto before=avatar_cache_stats();for(int i=0;i<20;++i){frame(failed);pump_avatar_cache();assert(!take_avatar_download_request(other));}assert(avatar_cache_stats().disk_jobs==before.disk_jobs);
begin_avatar_frame(1,"/tmp/avatar-cache-test",2);draw_avatar_photo(failed,0,0,13);pump_avatar_cache();assert(!tokens.empty());finish(true);
// 40 visited ready photos use at most 32 textures, then LRU evicts.
clear_avatar_cache();for(int i=0;i<40;++i){AvatarKey k{1,100+i,200+i};frame(k);pump_avatar_cache();finish(true);assert(draw_avatar_photo(k,0,0,13));}assert(avatar_cache_stats().texture_bytes==32*4096&&avatar_cache_stats().peak_texture_bytes<=32*4096&&avatar_cache_stats().evictions>=8);
// Account switch cancels active CPU work; old network completion is ignored.
clear_avatar_cache();auto stale=miss(key);begin_avatar_frame(2,"/tmp/avatar-cache-test",1);complete_avatar_download(stale,{7});assert(!avatar_download_requested(stale)&&avatar_cache_stats().texture_bytes==0);assert(!draw_avatar_photo(key,0,0,13));AvatarKey second{2,2,3};frame(second);pump_avatar_cache();assert(tokens.size()==1);begin_avatar_frame(3,"/tmp/avatar-cache-test",1);assert(tokens.empty());clear_avatar_cache();
std::cout<<"avatar cache: warm no-work, backpressure byte ownership, stale photo/account, negative cache, reconnect, scroll cancellation, 128KiB LRU cap passed\n";
}
