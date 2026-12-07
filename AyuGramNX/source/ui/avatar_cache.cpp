#include "tg3ds/ui/stereo.hpp"
#include "tg3ds/ui/avatar_cache.hpp"
#include "tg3ds/ui/avatar_pixels.hpp"
#include "tg3ds/ui/media_cpu.hpp"
#include "tg3ds/platform/network.hpp"
#include <algorithm>
#include <array>
#ifdef __3DS__
#include <citro2d.h>
#endif

#ifdef __SWITCH__
#include <SDL2/SDL.h>
// The renderer lives in the Switch draw layer; the cache owns its own textures
// because their lifetime follows the slot, not the frame.
#include "ui/draw.hpp"
#endif

namespace tg3ds::ui {
namespace {
enum class State { Empty, Disk, LoadingDisk, NeedNetwork, Network, Bytes, Decoding, Ready, Failed };
struct Slot {
    AvatarKey key;
    State state=State::Empty;
    std::uint64_t ticket=0, token=0, seen=0, retry=0;
    std::string path;
    std::vector<std::uint8_t> bytes;
#ifdef __3DS__
    C3D_Tex texture{};
#endif
#ifdef __SWITCH__
    SDL_Texture* texture=nullptr;
#endif
    bool uploaded=false;
};
std::array<Slot,32> slots;
std::int64_t account=0;
std::string prefix;
std::uint64_t frame=0,ticket_serial=0,epoch=0;
AvatarCacheStats stats;
void release(Slot& slot) {
    if(slot.token)cancel_media_cpu_job(slot.token);
    if(slot.uploaded) {
#ifdef __3DS__
        C3D_TexDelete(&slot.texture);
#endif
#ifdef __SWITCH__
        if(slot.texture!=nullptr)SDL_DestroyTexture(slot.texture);
#endif
        stats.texture_bytes-=4096;
    }
    slot={};
}
Slot* find(const AvatarKey& key) {
    for(auto& slot:slots)if(slot.state!=State::Empty&&slot.key==key)return &slot;
    return nullptr;
}
bool visible(const Slot& slot) { return frame<=slot.seen+1; }
void failed(Slot& slot) {
    slot.state=State::Failed;
    slot.retry=platform::monotonic_time_microseconds()+60000000;
    std::vector<std::uint8_t>().swap(slot.bytes);
}
bool upload(Slot& slot,const DecodedImage& image) {
    if(image.width!=32||image.height!=32||image.texture_width!=32||image.texture_height!=32||image.pixels.size()!=1024)return false;
#ifdef __3DS__
    if(!C3D_TexInit(&slot.texture,32,32,GPU_RGBA8))return false;
    C3D_TexSetFilter(&slot.texture,GPU_LINEAR,GPU_LINEAR);
    C3D_TexSetWrap(&slot.texture,GPU_CLAMP_TO_EDGE,GPU_CLAMP_TO_EDGE);
    C3D_TexUpload(&slot.texture,image.pixels.data());C3D_TexFlush(&slot.texture);
#endif
#ifdef __SWITCH__
    // RGBA8888 and a plain 128-byte pitch: tiled_rgba8_index writes rows on
    // this platform, and the channel packing is shared with the PICA path.
    SDL_Renderer* render=sporegram::draw::renderer();
    if(render==nullptr)return false;
    if(slot.texture!=nullptr) { SDL_DestroyTexture(slot.texture);slot.texture=nullptr; }
    slot.texture=SDL_CreateTexture(render,SDL_PIXELFORMAT_RGBA8888,
                                   SDL_TEXTUREACCESS_STATIC,32,32);
    if(slot.texture==nullptr)return false;
    SDL_SetTextureBlendMode(slot.texture,SDL_BLENDMODE_BLEND);
    if(SDL_UpdateTexture(slot.texture,nullptr,image.pixels.data(),32*4)!=0) {
        SDL_DestroyTexture(slot.texture);slot.texture=nullptr;return false;
    }
#endif
    slot.uploaded=true;stats.texture_bytes+=4096;
    stats.peak_texture_bytes=std::max(stats.peak_texture_bytes,stats.texture_bytes);
    ++stats.uploads;slot.state=State::Ready;return true;
}
}
void clear_avatar_cache() {
    for(auto& slot:slots)release(slot);
    account=0;prefix.clear();epoch=0;
}
void begin_avatar_frame(std::int64_t value,const std::string& path,std::uint64_t revision) {
    if(account!=value||prefix!=path) {clear_avatar_cache();account=value;prefix=path;}
    if(epoch!=revision)for(auto& slot:slots)if(slot.state==State::Failed)slot.state=State::Disk;
    epoch=revision;++frame;
    for(auto& slot:slots)if(!visible(slot)&&slot.state!=State::Empty&&slot.state!=State::Ready&&slot.state!=State::Failed) {
        // No wait: the worker owns any active input; late completion cannot
        // resurrect a cancelled slot or cross account/photo generations.
        release(slot);
    }
}
bool draw_avatar_photo(const AvatarKey& key,float cx,float cy,float radius) {
    if(!key.valid()||key.account!=account||prefix.empty())return false;
    auto* slot=find(key);
    if(!slot) {
        for(auto& entry:slots)if(entry.state==State::Empty) {slot=&entry;break;}
        if(!slot) {
            for(auto& entry:slots)if(entry.seen!=frame&&(!slot||entry.seen<slot->seen))slot=&entry;
            if(!slot)return false;
            release(*slot);++stats.evictions;
        }
        slot->key=key;slot->ticket=++ticket_serial;slot->state=State::Disk;
        slot->path=avatar_disk_path(prefix,key);
    }
    slot->seen=frame;
    if(slot->state==State::Failed&&static_cast<std::uint64_t>(platform::monotonic_time_microseconds())>=slot->retry)slot->state=State::Disk;
    if(slot->state!=State::Ready)return false;
#ifdef __3DS__
    if(stereo::suppressed())return true;
    const Tex3DS_SubTexture sub{32,32,0,1,1,0};
    const C2D_Image image{&slot->texture,&sub};
    return C2D_DrawImageAt(image,cx-radius+stereo::shift(),cy-radius,0.51f,nullptr,radius/16,radius/16);
#elif defined(__SWITCH__)
    // cx, cy and radius arrive in design units; the draw layer's scale turns
    // them into pixels, the same conversion every other primitive makes.
    SDL_Renderer* render=sporegram::draw::renderer();
    if(render==nullptr||slot->texture==nullptr)return false;
    const float unit=sporegram::draw::scale();
    const SDL_FRect destination{(cx-radius)*unit,(cy-radius)*unit,
                                radius*2.0f*unit,radius*2.0f*unit};
    return SDL_RenderCopyF(render,slot->texture,nullptr,&destination)==0;
#else
    (void)cx;(void)cy;(void)radius;return true;
#endif
}
void pump_avatar_cache() {
    // Only one avatar job can occupy the shared worker. At most one upload
    // per pump; no SD, decoder, or content hash executes on this thread.
    for(auto& slot:slots)if(slot.token) {
        MediaCpuResult result;if(!take_media_cpu_result(slot.token,result))return;
        slot.token=0;
        if(result.ok) {if(!upload(slot,result.image))failed(slot);}
        else if(slot.state==State::LoadingDisk)slot.state=State::NeedNetwork;
        else failed(slot);
        return;
    }
    Slot* selected=nullptr;
    for(auto& slot:slots)if(visible(slot)&&slot.state==State::Bytes){selected=&slot;break;}
    if(!selected)for(auto& slot:slots)if(visible(slot)&&slot.state==State::Disk){selected=&slot;break;}
    if(!selected)return;
    MediaCpuJob job;job.avatar_key=selected->key;job.path=selected->path;job.dimension=32;
    const bool decode=selected->state==State::Bytes;
    job.kind=decode?MediaCpuKind::DecodeAvatarMemory:MediaCpuKind::DecodeAvatarFile;
    if(decode)job.bytes=std::move(selected->bytes);
    selected->token=try_submit_media_cpu_job(job);
    if(!selected->token) {if(decode)selected->bytes=std::move(job.bytes);return;}
    selected->state=decode?State::Decoding:State::LoadingDisk;
    if(decode)++stats.decode_jobs;else ++stats.disk_jobs;
}
bool take_avatar_download_request(AvatarDownloadRequest& request) {
    for(const auto& slot:slots)if(slot.state==State::Network||slot.state==State::Bytes||slot.state==State::Decoding)return false;
    for(auto& slot:slots)if(visible(slot)&&slot.state==State::NeedNetwork) {
        slot.state=State::Network;request={slot.key,slot.ticket};return true;
    }
    return false;
}
bool avatar_download_requested(const AvatarDownloadRequest& request) {
    const auto* slot=find(request.key);
    return slot&&slot->ticket==request.ticket&&slot->state==State::Network&&visible(*slot);
}
void complete_avatar_download(const AvatarDownloadRequest& request,std::vector<std::uint8_t> bytes) {
    auto* slot=find(request.key);
    if(!slot||slot->ticket!=request.ticket||slot->state!=State::Network)return;
    if(bytes.empty()||bytes.size()>128U*1024U){failed(*slot);return;}
    slot->bytes=std::move(bytes);slot->state=State::Bytes;
}
AvatarCacheStats avatar_cache_stats(){return stats;}
} // namespace tg3ds::ui
