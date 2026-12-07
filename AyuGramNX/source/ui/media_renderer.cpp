#include "tg3ds/ui/media_renderer.hpp"

#include "tg3ds/ui/animated_sticker.hpp"
#include "tg3ds/ui/media_cpu.hpp"
#include "tg3ds/ui/tgs_loop_cache.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/platform/slow_trace.hpp"
#include "tg3ds/ui/image_decode.hpp"
#include "tg3ds/ui/gif_player.hpp"
#include "tg3ds/ui/media_format.hpp"
#include "tg3ds/ui/stereo.hpp"

#include <3ds.h>
#include <citro2d.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <new>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace tg3ds::ui {
namespace {

constexpr float kMinMediaHeight = 34.0f;
constexpr float kMaxPhotoHeight = 120.0f;
// A normal sticker page has twelve cards, plus its larger selected preview.
// Metadata slots are cheap; actual GPU storage is governed separately.
constexpr std::size_t kTextureSlots = 64;
constexpr std::size_t kTextureByteBudget = 4U * 1024U * 1024U;
constexpr std::size_t kLargeAnimationSlots = 2;
constexpr std::size_t kSmallAnimationSlots = 6;
constexpr std::size_t kAnimationSlots = kLargeAnimationSlots + kSmallAnimationSlots;
// Each visible animation targets 15 fps; all animations share one software
// update per UI frame. Small reactions cannot evict large sticker scenes.
constexpr std::uint64_t kAnimationFrameBudgetMs = 16;
constexpr std::uint64_t kAnimationItemPeriodMs = 67;

std::uint64_t thumbnail_hash(const std::vector<std::uint8_t>& bytes) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const std::uint8_t byte : bytes) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::uint64_t file_hash(const std::string& path, std::int64_t size) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char byte : path) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    // Keep file-backed textures in a separate cache namespace from byte
    // thumbnails, and invalidate them if a partial file is replaced.
    hash ^= 0xffU;
    hash *= 1099511628211ULL;
    for (std::size_t index = 0; index < sizeof(size); ++index) {
        hash ^= static_cast<std::uint8_t>(
            static_cast<std::uint64_t>(size) >> (index * 8U));
        hash *= 1099511628211ULL;
    }
    return hash;
}

struct CachedTexture {
    bool occupied = false;
    bool failed = false;
    bool texture_ready = false;
    std::int64_t message_id = 0;
    std::uint64_t hash = 0;
    std::uint32_t last_used = 0;
    std::uint64_t last_seen_frame = 0;
    int dimension = 320;
    std::size_t texture_bytes = 0;
    std::uint64_t cpu_token = 0;
    C3D_Tex texture{};
    Tex3DS_SubTexture subtexture{};
};

std::array<CachedTexture, kTextureSlots> g_cache{};
std::uint32_t g_use_counter = 0;
std::uint64_t g_texture_frame = 0;
bool g_texture_work_done = false;
CachedTexture g_full_photo;
std::string g_full_photo_path;
void cancel_hidden_document_preview();

struct CachedAnimation {
    bool occupied = false;
    bool failed = false;
    bool texture_ready = false;
    std::int64_t message_id = 0;
    std::uint64_t hash = 0;
    std::uint32_t last_used = 0;
    std::uint64_t started_ms = 0;
    std::uint64_t last_seen_frame = 0;
    std::uint64_t last_render_ms = 0;
    std::string path;
    unsigned renders=0,loads=0;
    std::uint64_t load_us=0,render_us=0,max_render_us=0;
    TgsLoopCache loop;
    std::uint64_t json_bytes = 0;
    unsigned cache_hits = 0;
    int uploaded_sample = -1;
    int rendered_frame = -1;
    int render_dimension = 0;
    std::uint64_t cpu_token = 0, generation = 0;
    unsigned pending_sample = 0;
    float pending_frame = 0;
    TgsMetadata metadata;
    bool scene_loaded = false;
    C3D_Tex texture{};
    Tex3DS_SubTexture subtexture{};
};

std::array<CachedAnimation, kAnimationSlots> g_animation_cache{};
std::uint64_t g_next_animation_render_ms = 0;
std::uint64_t g_animation_frame = 0;
CachedAnimation* g_animation_turn = nullptr;
bool g_animation_work_done = false;
std::uint64_t g_animation_generation = 0;
#if defined(TG3DS_AUDIT_ACCEPTANCE)
std::uint64_t g_test_animation_time = 0;
#endif
std::uint64_t animation_time() {
#if defined(TG3DS_AUDIT_ACCEPTANCE)
    if (g_test_animation_time) return g_test_animation_time;
#endif
    return osGetTime();
}
bool needs_raster(const CachedAnimation& entry, std::uint64_t now) {
    if (entry.cpu_token) return false;
    if (entry.loop.enabled()) return !entry.loop.has(entry.loop.sample(now - entry.started_ms));
    return !entry.texture_ready || now - entry.last_render_ms >= kAnimationItemPeriodMs;
}

void discard(CachedTexture& entry) {
    cancel_media_cpu_job(entry.cpu_token);
    if (entry.texture_ready) {
        C3D_TexDelete(&entry.texture);
    }
    entry = {};
}

void discard(CachedAnimation& entry) {
    if (entry.texture_ready) C3D_TexDelete(&entry.texture);
    cancel_media_cpu_job(entry.cpu_token);
    if (entry.generation) release_media_cpu_tgs(
        static_cast<std::size_t>(&entry - g_animation_cache.data()), entry.generation);
    entry = {};
}

CachedTexture* find_texture(const Message& message, std::uint64_t hash,
                            int dimension) {
    for (CachedTexture& entry : g_cache) {
        if (entry.occupied && entry.message_id == message.id &&
            entry.hash == hash && entry.dimension == dimension) {
            entry.last_used = ++g_use_counter;
            entry.last_seen_frame = g_texture_frame;
            return &entry;
        }
    }
    return nullptr;
}

CachedTexture* allocate_texture(const Message& message, std::uint64_t hash,
                                int dimension) {
    CachedTexture* selected = nullptr;
    for (CachedTexture& entry : g_cache) {
        if (!entry.occupied) {
            selected = &entry;
            break;
        }
        // Keep this frame's textures alive until the GPU has consumed them,
        // and retain the previous visible working set while drawing this one.
        // An overflowing page must not evict itself in draw order.
        if (entry.last_seen_frame + 1 >= g_texture_frame) continue;
        if (selected == nullptr || entry.last_used < selected->last_used) {
            selected = &entry;
        }
    }
    if (selected == nullptr) return nullptr;
    discard(*selected);
    selected->occupied = true;
    selected->message_id = message.id;
    selected->hash = hash;
    selected->dimension = dimension;
    selected->last_seen_frame = g_texture_frame;
    selected->last_used = ++g_use_counter;
    return selected;
}

bool reserve_texture_bytes(CachedTexture& target, std::size_t bytes) {
    if (bytes > kTextureByteBudget) return false;
    for (;;) {
        std::size_t used = 0;
        CachedTexture* oldest = nullptr;
        for (auto& entry : g_cache) {
            used += entry.texture_bytes;
            if (&entry == &target || !entry.texture_ready ||
                entry.last_seen_frame + 1 >= g_texture_frame) continue;
            if (!oldest || entry.last_used < oldest->last_used) oldest = &entry;
        }
        if (used + bytes <= kTextureByteBudget) return true;
        if (!oldest) return false;
        discard(*oldest);
    }
}

int thumbnail_dimension(float width, float height) {
    // Keep at least twice the displayed resolution for tiny cards/emoji.
    // A 14px emoji must not occupy a 512x512 texture. The large preview keeps
    // the previous 320px decode; each size has its own cache key.
    const float longest = std::max(width, height);
    return longest <= 32 ? 64 : longest <= 64 ? 128 : 320;
}

CachedAnimation* find_animation(const Message&, std::uint64_t hash,
                                int render_dimension) {
    for (CachedAnimation& entry : g_animation_cache) {
        if (entry.occupied &&
            entry.hash == hash &&
            entry.render_dimension == render_dimension) {
            entry.last_used = ++g_use_counter;
            return &entry;
        }
    }
    return nullptr;
}

CachedAnimation* allocate_animation(const Message& message,
                                    std::uint64_t hash,
                                    int render_dimension) {
    const std::size_t first=render_dimension>64?0:kLargeAnimationSlots;
    const std::size_t end=render_dimension>64?kLargeAnimationSlots:kAnimationSlots;
    CachedAnimation* selected=nullptr;
    for(std::size_t i=first;i<end;++i) {
        auto& entry=g_animation_cache[i];
        if(!entry.occupied){selected=&entry;break;}
        // Never churn parsed scenes merely because the grid/history has more
        // visible items than slots. Overflow keeps its Telegram thumbnail.
        if(entry.last_seen_frame+1>=g_animation_frame)continue;
        if(!selected||entry.last_seen_frame<selected->last_seen_frame)selected=&entry;
    }
    if(!selected)return nullptr;
    if(g_animation_turn==selected)g_animation_turn=nullptr;
    discard(*selected);
    selected->occupied=true;selected->message_id=message.id;
    selected->hash=hash;selected->render_dimension=render_dimension;
    selected->path=message.media.local_path;selected->started_ms=animation_time();
    selected->generation=++g_animation_generation;
    return selected;
}

CachedTexture* upload_texture(CachedTexture* entry, DecodedImage& decoded) {
    platform::ScopedSlowTrace trace("ui-gpu/create-upload");
    if (entry == nullptr ||
        !C3D_TexInit(&entry->texture, static_cast<u16>(decoded.texture_width),
                     static_cast<u16>(decoded.texture_height), GPU_RGBA8)) {
        if (entry != nullptr) entry->failed = true;
        return nullptr;
    }
    const float u_max = static_cast<float>(decoded.width) /
                        static_cast<float>(decoded.texture_width);
    const float v_min = 1.0f - static_cast<float>(decoded.height) /
                                  static_cast<float>(decoded.texture_height);
    // Citro2D's texture coordinates are bottom-up. The decoded pixels occupy
    // the top-left logical rectangle of the power-of-two texture, so using
    // {0, 0, uMax, vMax} samples its cleared padding on real hardware.
    entry->subtexture = {static_cast<u16>(decoded.width),
                         static_cast<u16>(decoded.height), 0.0f, 1.0f, u_max,
                         v_min};
    C3D_TexSetFilter(&entry->texture, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&entry->texture, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexUpload(&entry->texture, decoded.pixels.data());
    C3D_TexFlush(&entry->texture);
    entry->texture_ready = true;
    entry->texture_bytes = static_cast<std::size_t>(decoded.texture_width) *
                           decoded.texture_height * sizeof(std::uint32_t);
    return entry;
}

CachedTexture* finish_texture(CachedTexture& entry, bool bounded_cache) {
    if (entry.failed) return nullptr;
    if (entry.texture_ready) return &entry;
    if (!entry.cpu_token || g_texture_work_done) return nullptr;
    MediaCpuResult result;
    if (!take_media_cpu_result(entry.cpu_token, result)) return nullptr;
    entry.cpu_token = 0;
    g_texture_work_done = true;
    if (!result.ok || (bounded_cache && !reserve_texture_bytes(
            entry, result.image.pixels.size() * sizeof(std::uint32_t)))) {
        entry.failed = true;
        return nullptr;
    }
    return upload_texture(&entry, result.image);
}

CachedTexture* texture_for(const Message& message, int dimension) {
    if (message.media.thumbnail.empty()) return nullptr;
    const std::uint64_t hash = message.media.thumbnail_fingerprint != 0
        ? message.media.thumbnail_fingerprint : thumbnail_hash(message.media.thumbnail);
    CachedTexture* entry = find_texture(message, hash, dimension);
    if (!entry) entry = allocate_texture(message, hash, dimension);
    if (!entry) return nullptr;
    if (auto* ready = finish_texture(*entry, true)) return ready;
    if (!entry->failed && !entry->cpu_token && !g_texture_work_done) {
        MediaCpuJob job;
        job.kind = MediaCpuKind::DecodeMemory;
        job.dimension = dimension;
        job.bytes = message.media.thumbnail;
        g_texture_work_done = true;
        entry->cpu_token = submit_media_cpu_job(std::move(job));
    }
    return nullptr;
}

CachedTexture* full_texture_for(const Message& message, int dimension) {
    if (message.media.local_path.empty()) return nullptr;
    // Completion publishes a new identity; warm drawing performs no SD I/O.
    const std::uint64_t hash = file_hash(message.media.local_path,
                                         message.media.transfer_bytes);
    CachedTexture* entry = find_texture(message, hash, dimension);
    if (!entry) entry = allocate_texture(message, hash, dimension);
    if (!entry) return nullptr;
    if (auto* ready = finish_texture(*entry, true)) return ready;
    if (!entry->failed && !entry->cpu_token && !g_texture_work_done) {
        MediaCpuJob job;
        job.kind = MediaCpuKind::DecodeFile;
        job.dimension = dimension;
        job.path = message.media.local_path;
        g_texture_work_done = true;
        entry->cpu_token = submit_media_cpu_job(std::move(job));
    }
    return nullptr;
}

int animation_dimension_for(float width, float height) {
    const float largest = std::max(width, height);
    if (largest <= 32.0f) return 32;
    if (largest <= 64.0f) return 64;
    return kMaxTgsRenderDimension;
}

CachedAnimation* animation_for(const Message& message,
                               int render_dimension) {
    if (message.media.kind != MediaKind::Sticker ||
        !is_tgs_mime_type(message.media.mime_type) || message.media.local_path.empty())
        return nullptr;
    const std::uint64_t hash = file_hash(message.media.local_path,
                                         message.media.transfer_bytes);
    CachedAnimation* entry = find_animation(message, hash, render_dimension);
    if (!entry) entry = allocate_animation(message, hash, render_dimension);
    if (!entry) return nullptr;
    entry->last_seen_frame = g_animation_frame;
    if (entry->failed) return nullptr;
    const auto now = animation_time();
    unsigned sample = entry->loop.sample(now - entry->started_ms);
    DecodedImage decoded;
    const std::uint32_t* pixels = nullptr;
    MediaCpuResult result;
    if (entry->cpu_token && take_media_cpu_result(entry->cpu_token, result)) {
        entry->cpu_token = 0;
        if (!result.ok) {
            entry->failed = true;
            release_media_cpu_tgs(static_cast<std::size_t>(entry - g_animation_cache.data()), entry->generation);
            entry->scene_loaded = false;
            return nullptr;
        }
        if (result.tgs_loaded || entry->loads == 0) {
            ++entry->loads;
            entry->load_us += result.load_us;
            entry->metadata = result.metadata;
            entry->json_bytes = result.metadata.json_bytes;
            entry->loop.initialize(result.metadata.total_frames,
                                     result.metadata.duration_seconds, render_dimension);
            entry->started_ms = now;
            entry->scene_loaded = true;
        }
        ++entry->renders;
        entry->render_us += result.render_us;
        entry->max_render_us = std::max(entry->max_render_us, result.render_us);
        entry->rendered_frame = static_cast<int>(std::floor(entry->pending_frame));
        sample = entry->pending_sample;
        decoded = std::move(result.image);
        {
            platform::ScopedSlowTrace trace("ui-tgs/cache-put");
            entry->loop.put(sample, decoded.pixels.data());
        }
        pixels = decoded.pixels.data();
        if (entry->loop.complete()) {
            release_media_cpu_tgs(static_cast<std::size_t>(entry - g_animation_cache.data()), entry->generation);
            entry->scene_loaded = false;
        }
    } else {
        {
            platform::ScopedSlowTrace trace("ui-tgs/cache-get");
            pixels = entry->loop.get(sample);
        }
        if (pixels) {
            if (entry->uploaded_sample == static_cast<int>(sample)) return entry;
            ++entry->cache_hits;
        }
    }
    if (!pixels) {
        if (!entry->cpu_token && !g_animation_work_done &&
            now >= g_next_animation_render_ms &&
            (!g_animation_turn || g_animation_turn == entry) && needs_raster(*entry, now)) {
            MediaCpuJob job;
            job.kind = MediaCpuKind::RenderTgs;
            job.path = entry->path;
            job.dimension = render_dimension;
            job.tgs_slot = static_cast<std::size_t>(entry - g_animation_cache.data());
            job.tgs_generation = entry->generation;
            job.frame = entry->loop.enabled() ? entry->loop.source_frame(sample) :
                entry->metadata.duration_seconds > 0 ? static_cast<float>(
                    std::fmod(static_cast<double>(now - entry->started_ms),
                              entry->metadata.duration_seconds * 1000.0) /
                    (entry->metadata.duration_seconds * 1000.0) * entry->metadata.total_frames) : 0;
            entry->pending_frame = job.frame;
            entry->pending_sample = sample;
            g_animation_work_done = true;
            entry->cpu_token = submit_media_cpu_job(std::move(job));
            if (entry->cpu_token) {
                g_next_animation_render_ms = now + kAnimationFrameBudgetMs;
            }
        }
        return entry->texture_ready ? entry : nullptr;
    }
    platform::ScopedSlowTrace upload_trace("ui-gpu/tgs-upload");
    if (!entry->texture_ready) {
        if (!C3D_TexInit(&entry->texture, static_cast<u16>(render_dimension),
                         static_cast<u16>(render_dimension), GPU_RGBA8)) {
            entry->failed = true;
            release_media_cpu_tgs(static_cast<std::size_t>(entry - g_animation_cache.data()), entry->generation);
            entry->scene_loaded = false;
            return nullptr;
        }
        entry->subtexture = {static_cast<u16>(render_dimension),
                             static_cast<u16>(render_dimension), 0.0f, 1.0f, 1.0f, 0.0f};
        C3D_TexSetFilter(&entry->texture, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&entry->texture, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        entry->texture_ready = true;
    }
    C3D_TexUpload(&entry->texture, pixels);
    C3D_TexFlush(&entry->texture);
    entry->uploaded_sample = entry->loop.enabled() ? static_cast<int>(sample) : -1;
    entry->last_render_ms = now;
    return entry;
}

bool draw_texture(C3D_Tex& texture, const Tex3DS_SubTexture& subtexture,
                  float x, float y, float width, float height) {
    const float source_ratio = static_cast<float>(subtexture.width) /
                               static_cast<float>(subtexture.height);
    float draw_width = width;
    float draw_height = draw_width / source_ratio;
    if (draw_height > height) {
        draw_height = height;
        draw_width = draw_height * source_ratio;
    }
    const C2D_Image image{&texture, &subtexture};
    if (stereo::suppressed()) return true;
    return C2D_DrawImageAt(
        image, x + stereo::shift() + (width - draw_width) * 0.5f,
        y + (height - draw_height) * 0.5f, 0.49f, nullptr,
        draw_width / static_cast<float>(subtexture.width),
        draw_height / static_cast<float>(subtexture.height));
}

bool draw_texture(CachedTexture& entry, float x, float y, float width,
                  float height) {
    // UI panels are drawn at z=0.40. A smaller value is behind them on the
    // 3DS depth buffer, so the old 0.20 value made successfully decoded
    // photos disappear underneath the card/viewer background.
    return draw_texture(entry.texture, entry.subtexture, x, y, width, height);
}

}  // namespace

void begin_media_frame() {
    ++g_texture_frame;
    g_texture_work_done = false;
    const auto cancel_hidden = [](CachedTexture& entry) {
        if (entry.cpu_token && entry.last_seen_frame + 1 < g_texture_frame) {
            cancel_media_cpu_job(entry.cpu_token);
            entry.cpu_token = 0;
        }
    };
    for (auto& entry : g_cache) cancel_hidden(entry);
    cancel_hidden(g_full_photo);
    cancel_hidden_document_preview();
    ++g_animation_frame;g_animation_turn=nullptr;g_animation_work_done=false;
    for (auto& entry : g_animation_cache) {
        if (entry.cpu_token && entry.last_seen_frame + 1 < g_animation_frame) {
            cancel_media_cpu_job(entry.cpu_token);
            entry.cpu_token = 0;
        }
    }
    const auto now=animation_time();
    if(now<g_next_animation_render_ms)return;
    for(auto& entry:g_animation_cache) {
        if(!entry.occupied||entry.failed||entry.last_seen_frame+1<g_animation_frame)continue;
        if(!needs_raster(entry,now))continue;
        if(!g_animation_turn||entry.last_render_ms<g_animation_turn->last_render_ms)
            g_animation_turn=&entry;
    }
}
#if defined(TG3DS_AUDIT_ACCEPTANCE)
void set_media_animation_test_time(std::uint64_t now) { g_test_animation_time = now; }
AnimationStats media_animation_stats(const std::string& path,int dimension) {
    for(const auto& e:g_animation_cache)if(e.occupied&&e.path==path&&e.render_dimension==dimension)
        return {e.renders,e.loads,e.rendered_frame,e.load_us,e.render_us,e.max_render_us,e.json_bytes,e.cache_hits,e.loop.populated(),e.loop.count(),e.loop.bytes(),e.scene_loaded};
    return {};
}
#endif

float media_preview_height(const Message& message, float max_width) {
    if ((message.media.kind == MediaKind::Photo ||
         message.media.kind == MediaKind::Sticker) &&
        message.media.width > 0 &&
        message.media.height > 0 && max_width > 0.0f) {
        const float ratio = static_cast<float>(message.media.height) /
                            static_cast<float>(message.media.width);
        return std::clamp(max_width * ratio, kMinMediaHeight, kMaxPhotoHeight);
    }
    if (message.media.kind == MediaKind::Photo &&
        !message.media.local_path.empty()) {
        return std::min(92.0f, kMaxPhotoHeight);
    }
    return message.media.kind == MediaKind::None ? 0.0f : kMinMediaHeight;
}

bool draw_media_thumbnail(const Message& message, float x, float y, float width,
                          float height, bool animate) {
    if (message.media.spoiler || message.media.ttl_seconds != 0) return false;
    if ((message.media.kind != MediaKind::Photo &&
         message.media.kind != MediaKind::Sticker &&
         message.media.kind != MediaKind::Video && message.media.kind != MediaKind::VideoNote &&
         message.media.kind != MediaKind::Gif) || width <= 0.0f ||
        height <= 0.0f) {
        return false;
    }
    // A downloaded TGS owns the primary presentation. The Telegram thumbnail
    // remains the honest fallback while the first bounded frame is waiting
    // for the global software-raster budget or if the document is unsupported.
    if (CachedAnimation* animation = animate ? animation_for(
            message, animation_dimension_for(width, height)) : nullptr) {
        return draw_texture(animation->texture, animation->subtexture, x, y,
                            width, height);
    }
    const int dimension = thumbnail_dimension(width, height);
    CachedTexture* entry = texture_for(message, dimension);
    // A static sticker's complete WebP file is just as useful a render source
    // as a photo.  Keep the inline Telegram thumbnail as the cheap first
    // paint, then replace it with the bounded local decode after an explicit
    // sticker download completes.
    if (entry == nullptr &&
        (message.media.kind == MediaKind::Photo ||
         message.media.kind == MediaKind::Sticker) &&
        !message.media.local_path.empty() && !is_tgs_mime_type(message.media.mime_type)) {
        entry = full_texture_for(message, dimension);
    }
    if (entry == nullptr) return false;
    return draw_texture(*entry, x, y, width, height);
}

bool media_file_available(const std::string& path) {
    struct stat info{};
    return !path.empty() && stat(path.c_str(), &info) == 0 &&
        S_ISREG(info.st_mode) && info.st_size > 0;
}

void close_media_full() {
    discard(g_full_photo);
    g_full_photo_path.clear();
}

bool draw_media_full(const Message& message, float x, float y, float width,
                     float height, PhotoViewport* viewport) {
    if (message.media.ttl_seconds != 0) return false;
    if (message.media.kind != MediaKind::Photo || width <= 0 || height <= 0 ||
        message.media.local_path.empty()) return false;
    const std::uint64_t hash = file_hash(message.media.local_path, message.media.transfer_bytes);
    if (!g_full_photo.occupied || g_full_photo.hash != hash ||
        g_full_photo_path != message.media.local_path) {
        discard(g_full_photo);
        g_full_photo_path = message.media.local_path;
        g_full_photo.occupied = true;
        g_full_photo.hash = hash;
    }
    g_full_photo.last_seen_frame = g_texture_frame;
    if (!finish_texture(g_full_photo, false)) {
        if (!g_full_photo.failed && !g_full_photo.cpu_token && !g_texture_work_done) {
            MediaCpuJob job;job.kind=MediaCpuKind::DecodePhotoFile;job.path=message.media.local_path;
            g_texture_work_done=true;
            g_full_photo.cpu_token=submit_media_cpu_job(std::move(job));
        }
        return false;
    }
    if (viewport == nullptr) return draw_texture(g_full_photo, x, y, width, height);
    const auto& sub = g_full_photo.subtexture;
    viewport->set_image_size(sub.width, sub.height);
    const PhotoRect rect = viewport->image_rect();
    // Crop UVs to the viewer rectangle instead of drawing over its header.
    const float left = std::max(0.0f, rect.x), top = std::max(0.0f, rect.y);
    const float right = std::min(PhotoViewport::width, rect.x + rect.width);
    const float bottom = std::min(PhotoViewport::height, rect.y + rect.height);
    const float fx = (left - rect.x) / rect.width;
    const float fy = (top - rect.y) / rect.height;
    const float fw = (right - left) / rect.width;
    const float fh = (bottom - top) / rect.height;
    const float du = sub.right - sub.left, dv = sub.bottom - sub.top;
    const Tex3DS_SubTexture crop{1, 1, sub.left + fx * du, sub.top + fy * dv,
                                sub.left + (fx + fw) * du, sub.top + (fy + fh) * dv};
    const C2D_Image image{&g_full_photo.texture, &crop};
    if (stereo::suppressed()) return true;
    return C2D_DrawImageAt(image, x + left + stereo::shift(), y + top, 0.49f, nullptr,
                           right - left, bottom - top);
}

namespace {
struct DocumentPreview {
    std::string path;
    std::int64_t transfer_bytes = -1;
    std::string error;
    CachedTexture texture;
    bool gif = false;
    std::uint64_t generation = 0, next_frame_ms = 0;
};
DocumentPreview g_document;
std::uint64_t g_gif_generation = 0;
void cancel_hidden_document_preview() {
    auto& texture = g_document.texture;
    if (texture.cpu_token && texture.last_seen_frame + 1 < g_texture_frame) {
        cancel_media_cpu_job(texture.cpu_token);
        texture.cpu_token = 0;
    }
}
}

void close_media_document_preview() {
    discard(g_document.texture);
    if (g_document.generation) release_media_cpu_gif(g_document.generation);
    g_document = {};
}
void restart_media_document_preview() {
    if (!g_document.gif) return;
    cancel_media_cpu_job(g_document.texture.cpu_token);
    g_document.texture.cpu_token = 0;
    release_media_cpu_gif(g_document.generation);
    g_document.generation = ++g_gif_generation;
    g_document.error.clear();g_document.next_frame_ms = 0;
}
const std::string& media_document_preview_error() { return g_document.error; }
bool media_document_preview_loading() {
    return g_document.texture.occupied && !g_document.texture.texture_ready &&
           !g_document.texture.failed && g_document.error.empty();
}
bool media_full_loading() {
    return g_full_photo.occupied && !g_full_photo.failed && !g_full_photo.texture_ready;
}
bool draw_media_document_preview(const Message& message, float x, float y,
                                  float width, float height) {
    if (message.media.ttl_seconds != 0) return false;
    if (width <= 0 || height <= 0 || message.media.local_path.empty()) return false;
    if (g_document.path != message.media.local_path ||
        g_document.transfer_bytes != message.media.transfer_bytes) {
        close_media_document_preview();
        g_document.path = message.media.local_path;
        g_document.transfer_bytes = message.media.transfer_bytes;
        const MediaFileInfo info = inspect_media_file(g_document.path);
        if (info.available && (info.format == MediaFormat::Gif || media_format_is_image(info.format))) {
            g_document.texture.occupied = true;
            g_document.gif = info.format == MediaFormat::Gif;
            if (g_document.gif) g_document.generation = ++g_gif_generation;
        }
    }
    auto& texture = g_document.texture;
    texture.last_seen_frame = g_texture_frame;
    if (!texture.occupied || !g_document.error.empty()) return false;
    if (g_document.gif) {
        MediaCpuResult result;
        if (texture.cpu_token && !g_texture_work_done && take_media_cpu_result(texture.cpu_token,result)) {
            texture.cpu_token=0;g_texture_work_done=true;
            if (!result.ok) g_document.error=result.error;
            else {
                if (!texture.texture_ready) {
                    if (!upload_texture(&texture,result.image)) g_document.error="Not enough memory to display GIF";
                } else {
                    platform::ScopedSlowTrace upload_trace("ui-gpu/gif-upload");
                    C3D_TexUpload(&texture.texture,result.image.pixels.data());
                    C3D_TexFlush(&texture.texture);
                }
                g_document.next_frame_ms=osGetTime()+std::max(67,result.frame_delay_ms);
            }
        }
        if (!texture.cpu_token && !g_texture_work_done && g_document.error.empty() &&
            osGetTime()>=g_document.next_frame_ms) {
            MediaCpuJob job;job.kind=MediaCpuKind::RenderGif;job.path=g_document.path;
            job.gif_generation=g_document.generation;g_texture_work_done=true;
            texture.cpu_token=submit_media_cpu_job(std::move(job));
        }
    } else if (!finish_texture(texture,false)) {
        if (texture.failed) g_document.error="Image is damaged or exceeds playback limits";
        else if (!texture.cpu_token && !g_texture_work_done) {
            MediaCpuJob job;job.kind=MediaCpuKind::DecodeFile;job.path=g_document.path;
            g_texture_work_done=true;texture.cpu_token=submit_media_cpu_job(std::move(job));
        }
    }
    if (!texture.texture_ready || texture.failed || !g_document.error.empty()) return false;
    return draw_texture(texture,x,y,width,height);
}

void shutdown_media_renderer() {
    close_media_document_preview();
    discard(g_full_photo);
    g_full_photo_path.clear();
    for (CachedTexture& entry : g_cache) discard(entry);
    for (CachedAnimation& entry : g_animation_cache) discard(entry);
    g_use_counter = 0;
    g_texture_frame = 0;
    g_texture_work_done = false;
    g_next_animation_render_ms = 0;
    g_animation_frame=0;g_animation_turn=nullptr;g_animation_work_done=false;
}

}  // namespace tg3ds::ui
