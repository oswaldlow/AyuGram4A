#pragma once
#include "tg3ds/profile_photo.hpp"
#include "tg3ds/ui/image_decode.hpp"
#include <array>
#include <cstdio>
#include <cstring>
#include <string>

namespace tg3ds::ui {
// Worker-only fixed-size disk cache. Sixty-four deterministic slots cap disk
// usage without directory scans. Every read checks full account/peer/photo
// identity, dimensions/version, exact length and pixel checksum.
inline constexpr std::size_t kAvatarPixels = 32*32*4;
inline constexpr std::size_t kAvatarDiskSlots = 64;
inline std::uint32_t avatar_crc(const std::uint8_t* bytes,std::size_t size) {
    std::uint32_t crc=0xffffffffU;
    for(std::size_t i=0;i<size;++i) {
        crc^=bytes[i];
        for(int bit=0;bit<8;++bit)crc=(crc>>1U)^(0xedb88320U&(0U-(crc&1U)));
    }
    return ~crc;
}
inline std::string avatar_disk_path(const std::string& prefix,const AvatarKey& key) {
    const auto hash=static_cast<std::uint64_t>(key.account)*0x9e3779b97f4a7c15ULL ^
        static_cast<std::uint64_t>(key.dialog)*0xbf58476d1ce4e5b9ULL ^
        static_cast<std::uint64_t>(key.photo);
    return prefix+"-"+std::to_string(hash%kAvatarDiskSlots)+".bin";
}
inline void avatar_put64(std::uint8_t* out,std::uint64_t value) {
    for(int i=0;i<8;++i)out[i]=static_cast<std::uint8_t>(value>>(i*8));
}
inline std::array<std::uint8_t,40> avatar_header(const AvatarKey& key) {
    std::array<std::uint8_t,40> result{};
    // TG3AVA2, not TG3AVA1: the pixel layout changed with tiled_rgba8_index, and
    // the header has a CRC but no layout field — a v1 file would pass every
    // check and then draw as noise. Bumping the magic invalidates them instead.
    std::memcpy(result.data(),"TG3AVA2",7);
    avatar_put64(result.data()+8,key.account);
    avatar_put64(result.data()+16,key.dialog);
    avatar_put64(result.data()+24,key.photo);
    result[36]=32;result[37]=32;result[38]=4;
    return result;
}
inline bool load_avatar_pixels(const std::string& path,const AvatarKey& key,
                               DecodedImage& image) {
    if(!key.valid()||path.empty())return false;
    FILE* file=std::fopen(path.c_str(),"rb");if(!file)return false;
    std::array<std::uint8_t,40+kAvatarPixels> bytes{};
    const auto count=std::fread(bytes.data(),1,bytes.size(),file);
    const bool valid=count==bytes.size()&&std::fgetc(file)==EOF&&!std::ferror(file);
    std::fclose(file);if(!valid)return false;
    const auto header=avatar_header(key);
    if(std::memcmp(bytes.data(),header.data(),32)!=0||
       std::memcmp(bytes.data()+36,header.data()+36,4)!=0)return false;
    const auto crc=avatar_crc(bytes.data()+40,kAvatarPixels);
    for(int i=0;i<4;++i)if(bytes[32+i]!=static_cast<std::uint8_t>(crc>>(i*8)))return false;
    image.width=image.height=image.texture_width=image.texture_height=32;
    image.pixels.resize(kAvatarPixels/4);
    std::memcpy(image.pixels.data(),bytes.data()+40,kAvatarPixels);return true;
}
inline bool save_avatar_pixels(const std::string& path,const AvatarKey& key,
                               const DecodedImage& image) {
    if(!key.valid()||path.empty()||image.width!=32||image.height!=32||
       image.texture_width!=32||image.texture_height!=32||image.pixels.size()!=kAvatarPixels/4)return false;
    auto header=avatar_header(key);const auto crc=avatar_crc(reinterpret_cast<const std::uint8_t*>(image.pixels.data()),kAvatarPixels);
    for(int i=0;i<4;++i)header[32+i]=static_cast<std::uint8_t>(crc>>(i*8));
    const auto temporary=path+".tmp";
    FILE* file=std::fopen(temporary.c_str(),"wb");if(!file)return false;
    bool ok=std::fwrite(header.data(),1,header.size(),file)==header.size()&&
        std::fwrite(image.pixels.data(),1,kAvatarPixels,file)==kAvatarPixels;
    if(std::fflush(file)!=0)ok=false;
    if(std::fclose(file)!=0)ok=false;
    if(ok&&std::rename(temporary.c_str(),path.c_str())==0)return true;
    // A cosmetic cache can lose a slot on FAT replacement failure, but never
    // expose unverified/partial pixels or block the foreground with rollback.
    if(ok) { (void)std::remove(path.c_str());ok=std::rename(temporary.c_str(),path.c_str())==0; }
    if(!ok)(void)std::remove(temporary.c_str());return ok;
}
inline void mask_avatar_pixels(DecodedImage& image) {
    if(image.width!=32||image.height!=32||image.texture_width!=32||image.texture_height!=32||image.pixels.size()!=kAvatarPixels/4)return;
    for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x) {
        // Through the shared addresser rather than a second copy of the Morton
        // maths: the mask has to land on the same pixels the decoder wrote, and
        // two implementations of one layout is how that stops being true.
        const auto index=tiled_rgba8_index(static_cast<int>(x),static_cast<int>(y),32);
        const float dx=x+0.5f-16,dy=y+0.5f-16;
        // One pixel antialias ring, computed once on the worker.
        const float radius2=dx*dx+dy*dy;
        auto& pixel=image.pixels[index];
        if(radius2>=256)pixel&=0xffffff00U;
        else if(radius2>225)pixel=(pixel&0xffffff00U)|static_cast<std::uint8_t>((pixel&0xffU)*(256-radius2)/31);
    }
}
} // namespace tg3ds::ui
