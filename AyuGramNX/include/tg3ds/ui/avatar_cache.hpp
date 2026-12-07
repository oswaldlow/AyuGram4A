#pragma once
#include "tg3ds/profile_photo.hpp"
#include <string>
#include <vector>
namespace tg3ds::ui {
struct AvatarDownloadRequest { AvatarKey key; std::uint64_t ticket=0; };
struct AvatarCacheStats {
    std::uint64_t disk_jobs=0, decode_jobs=0, uploads=0, evictions=0;
    std::size_t texture_bytes=0, peak_texture_bytes=0;
};
void begin_avatar_frame(std::int64_t account,const std::string& prefix,std::uint64_t epoch);
void pump_avatar_cache();
bool draw_avatar_photo(const AvatarKey& key,float cx,float cy,float radius);
bool take_avatar_download_request(AvatarDownloadRequest& request);
bool avatar_download_requested(const AvatarDownloadRequest& request);
void complete_avatar_download(const AvatarDownloadRequest& request,std::vector<std::uint8_t> bytes);
void clear_avatar_cache();
AvatarCacheStats avatar_cache_stats();
} // namespace tg3ds::ui
