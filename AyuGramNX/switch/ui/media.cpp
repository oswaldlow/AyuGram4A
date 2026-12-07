// Sporegram — pictures in the conversation.

#include "media.hpp"

#include <SDL2/SDL.h>

#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "draw.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/ui/animated_sticker.hpp"
#include "tg3ds/ui/image_decode.hpp"
#include "tg3ds/ui/tgs_loop_cache.hpp"
#include "webm.hpp"

namespace sporegram::ui::media {
namespace {

namespace d = sporegram::draw;

// Thumbnails: enough for a screenful of a picture-heavy conversation with room
// to scroll off either edge. Sixteen of these at their worst case — a square
// picture padded to 512x512 — is 16 MB of textures, which is the reason the
// count came down when the size went up.
constexpr std::size_t kThumbnailSlots = 16;
// Matched to what is actually drawn, not to the source: a bubble picture is at
// most about 520x390 design units, which is 780x585 physical on a docked 1080p
// screen. 512 covers that with nothing upscaled, and the 800px variant the
// parser now asks for on this platform downsamples into it cleanly.
constexpr int kThumbnailDimension = 512;

// The viewer holds one picture, at the largest size the decoder will produce.
constexpr std::size_t kFullSlots = 1;
constexpr int kFullDimension = tg3ds::ui::kMaxScaledDimension;

// Both sizes are checked here rather than discovered on the console. A decode
// asked for more than the entry point admits is refused **before the bytes are
// read**, and a refused decode is indistinguishable from one that has not
// happened yet: no error, no log, just a picture that never appears. That is
// how 512 blanked every photograph in the conversation while the build stayed
// green.
static_assert(kThumbnailDimension <= tg3ds::ui::kMaxScaledDimension,
              "decode_image_scaled would refuse this outright");
static_assert(kFullDimension <= tg3ds::ui::kMaxScaledDimension,
              "decode_image_file_scaled would refuse this outright");

// What a texture is of. `source` is the file path for a downloaded image and
// empty for the inline thumbnail, so the upgrade from one to the other is a
// cache miss rather than a stale hit; `fingerprint` moves when the thumbnail
// bytes themselves change.
struct Key {
    // Telegram's own id for the picture, so the same photograph forwarded twice
    // is cached once — and so a sticker in the picker and the same sticker in
    // the conversation share an entry. Falls back to the message id only for
    // media that has no id of its own.
    std::int64_t owner = 0;
    std::uint64_t fingerprint = 0;
    std::string source;

    bool operator==(const Key& other) const {
        return owner == other.owner && fingerprint == other.fingerprint &&
               source == other.source;
    }
};

// The id a cache entry is filed under.
std::int64_t owner_of(const tg3ds::MessageMedia& media, std::int64_t fallback) {
    return media.id != 0 ? media.id : fallback;
}

// Whether this sticker's own file is an image the decoder can open. Telegram
// has three sticker formats and only one of them is: static WebP. TGS is a
// gzipped Lottie document, and WebM — which is what most people's own animated
// packs are — is video. Handing either to the image decoder wastes the download
// and, worse, records a failure that then blocks the static thumbnail those
// formats *do* have.
bool sticker_file_is_image(const tg3ds::MessageMedia& media) {
    return media.mime_type == "image/webp";
}

struct Slot {
    Key key;
    SDL_Texture* texture = nullptr;
    int width = 0;
    int height = 0;
    std::uint64_t seen = 0;
    bool failed = false;
};

// Frames advance for the whole module, so the one-decode-per-frame budget is
// shared: the viewer opening does not also pay for six bubbles.
std::uint64_t g_frame = 0;
bool g_decoded_this_frame = false;

// Written on every decode, read by the log. A decode is the one step here that
// can fail invisibly — the box keeps its room either way — so this is the only
// place that can say whether the bytes were there and whether they parsed.
std::string g_decode_note;

// "No frame yet", distinct from sample zero.
constexpr unsigned kNoSample = ~0U;

// Whether a path names a real, non-empty file. `transfer_state` alone outlives
// the file it describes: a card the user has since cleared still reports Ready,
// and the decoder would be handed a path to nothing.
bool file_present(const std::string& path) {
    struct stat info{};
    return !path.empty() && stat(path.c_str(), &info) == 0 &&
           S_ISREG(info.st_mode) && info.st_size > 0;
}

void release(Slot& slot) {
    if (slot.texture != nullptr) SDL_DestroyTexture(slot.texture);
    slot = {};
}

bool upload(Slot& slot, const tg3ds::ui::DecodedImage& image) {
    SDL_Renderer* renderer = d::renderer();
    if (renderer == nullptr || image.texture_width <= 0 || image.width <= 0) {
        return false;
    }

    // RGBA8888 with a plain pitch: on this platform tiled_rgba8_index writes
    // ordinary rows, and 0xRRGGBBAA is exactly what SDL means by that name. The
    // picture sits in the top-left of a power-of-two buffer, so the source
    // rectangle crops the padding away at draw time.
    SDL_Texture* texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC,
        image.texture_width, image.texture_height);
    if (texture == nullptr) return false;
    if (SDL_UpdateTexture(texture, nullptr, image.pixels.data(),
                          image.texture_width * 4) != 0) {
        SDL_DestroyTexture(texture);
        return false;
    }
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    slot.texture = texture;
    slot.width = image.width;
    slot.height = image.height;
    return true;
}

// A fixed set of slots and the decode size they hold. Two instances: the
// conversation's thumbnails and the viewer's single full picture.
class Cache {
   public:
    Cache(std::size_t slots, int dimension)
        : slots_(slots), dimension_(dimension) {}

    void begin_frame() {
        // Two frames of grace: a slot that has just scrolled off the edge is
        // very often about to come back.
        for (Slot& slot : slots_) {
            if (slot.key.owner != 0 && slot.seen + 2 < g_frame) {
                release(slot);
            }
        }
    }

    void shutdown() {
        for (Slot& slot : slots_) release(slot);
    }

    // Returns the slot to draw from, or nullptr when there is nothing yet:
    // no decode budget left this frame, no free slot, or a picture the decoder
    // refused. A refusal is remembered so a corrupt file is not retried sixty
    // times a second.
    const Slot* acquire(const Key& key, const tg3ds::MessageMedia& media) {
        Slot* slot = find(key);
        if (slot == nullptr) {
            if (g_decoded_this_frame) return nullptr;
            slot = claim();
            if (slot == nullptr) return nullptr;

            slot->key = key;
            tg3ds::ui::DecodedImage image;
            const bool decoded =
                key.source.empty()
                    ? tg3ds::ui::decode_image_scaled(media.thumbnail,
                                                     dimension_, image)
                    : tg3ds::ui::decode_image_file_scaled(key.source,
                                                          dimension_, image);
            g_decoded_this_frame = true;
            const bool uploaded = decoded && upload(*slot, image);
            slot->failed = !uploaded;

            g_decode_note =
                (key.source.empty()
                     ? "thumb " + std::to_string(media.thumbnail.size()) +
                           "B"
                     : "file " + key.source) +
                " at " + std::to_string(dimension_) + " -> " +
                (decoded ? "decoded " + std::to_string(image.width) + "x" +
                               std::to_string(image.height) + " tex " +
                               std::to_string(image.texture_width) + "x" +
                               std::to_string(image.texture_height) +
                               (uploaded ? " uploaded" : " UPLOAD FAILED")
                         : "DECODE FAILED");
        }
        slot->seen = g_frame;
        if (slot->failed || slot->texture == nullptr) return nullptr;
        return slot;
    }

   private:
    Slot* find(const Key& key) {
        for (Slot& slot : slots_) {
            if (slot.key == key) return &slot;
        }
        return nullptr;
    }

    Slot* claim() {
        for (Slot& slot : slots_) {
            if (slot.key.owner == 0) return &slot;
        }
        // Least recently seen, and never one already drawn this frame:
        // evicting that would set a tall page fighting the cache instead of
        // using it.
        Slot* oldest = nullptr;
        for (Slot& slot : slots_) {
            if (slot.seen == g_frame) continue;
            if (oldest == nullptr || slot.seen < oldest->seen) oldest = &slot;
        }
        if (oldest != nullptr) release(*oldest);
        return oldest;
    }

    std::vector<Slot> slots_;
    int dimension_;
};

Cache g_thumbnails{kThumbnailSlots, kThumbnailDimension};
Cache g_full{kFullSlots, kFullDimension};

// ── Animated stickers ────────────────────────────────────────────────────────

// TgsPlayer accepts 32, 64 or 128 and nothing else, and TgsLoopCache agrees —
// so this is not a size to tune, it is the size.
constexpr int kTgsSide = tg3ds::ui::kMaxTgsRenderDimension;
static_assert(kTgsSide == 32 || kTgsSide == 64 || kTgsSide == 128,
              "TgsPlayer and TgsLoopCache both refuse anything else");

// Four at once. A conversation rarely shows more, and each one costs a parsed
// Lottie scene plus its frame cache.
// Six, not four. A slot drawn this frame cannot be evicted — that is what
// stops a page from thrashing — so with four slots a conversation showing five
// animated stickers leaves the fifth permanently static, and which one loses
// is decided by draw order rather than by anything the reader can see. At
// kTgsSide (128 at most) a full loop cache is under 3 MiB, so six is affordable
// where it matters; the count is the ceiling on how many animate at once, and
// `animation_note` now reports when it is the binding constraint.
constexpr std::size_t kAnimatedSlots = 6;

struct AnimatedSlot {
    std::int64_t owner = 0;
    std::string source;
    // Neither of these can be moved or copied, which is why the slots live in
    // an array and are reset field by field rather than assigned over.
    tg3ds::ui::TgsPlayer player;
    tg3ds::ui::TgsLoopCache cache;

    SDL_Texture* texture = nullptr;
    // Which cached sample the texture is currently holding, so a frame that has
    // not changed is not uploaded again.
    unsigned shown = kNoSample;
    std::uint64_t seen = 0;
    // When this slot last rasterised, so an uncached animation runs at the
    // cache's own rate instead of at the screen's. Without it one long sticker
    // rasterises on every frame forever and no other sticker can even load.
    std::uint64_t rastered_ms = 0;
    bool loaded = false;
    bool failed = false;
    // A video sticker's frames are all decoded at load, so there is no player
    // to rasterise from later. Without this the playback path would reach into
    // an unloaded TgsPlayer.
    bool video = false;
    // Whether `cache` holds *this* animation. Not the same as its own
    // `enabled()`: TgsLoopCache::initialize refuses an animation longer than
    // three seconds by returning **before** it resets, so a refusal leaves the
    // previous sticker's frames in place and `enabled()` still true. Reusing a
    // slot would then play one sticker's frames under another's name.
    bool cache_ready = false;
};

std::array<AnimatedSlot, kAnimatedSlots> g_animated;

// Parsing a Lottie scene and rasterising one of its frames are both expensive,
// and they get **separate** budgets on purpose. Sharing one was the bug that
// showed a single sticker and then stopped: TgsLoopCache refuses an animation
// longer than three seconds, so anything between three and the player's ten
// rasterises on every frame forever — and with one shared budget that one
// sticker held it permanently, leaving nothing for any other sticker to load
// with.
//
// Reading a frame back out of the cache is not expensive and is not budgeted:
// that is the whole point of the cache, and it is what lets four stickers
// animate at once.
bool g_loaded_this_frame = false;
bool g_rastered_this_frame = false;

// An uncached animation is held to the rate the cache itself samples at, so it
// leaves most frames free for everything else rather than taking every one.
constexpr std::uint64_t kUncachedFrameIntervalMs = 66;

// The project's own clock, not SDL's. `monotonic_time_microseconds` is what the
// controller's timers and the log's own timestamps run on, so it is the one
// clock here that is known to advance at the rate the wall does.
std::uint64_t now_ms() {
    const std::int64_t micros = tg3ds::platform::monotonic_time_microseconds();
    return micros > 0 ? static_cast<std::uint64_t>(micros / 1000) : 0;
}

void release(AnimatedSlot& slot) {
    if (slot.texture != nullptr) SDL_DestroyTexture(slot.texture);
    slot.texture = nullptr;
    slot.owner = 0;
    slot.source.clear();
    slot.shown = kNoSample;
    slot.seen = 0;
    slot.rastered_ms = 0;
    slot.loaded = false;
    slot.failed = false;
    slot.video = false;
    // **And the frames.** They belong to the slot, not to the sticker that
    // just left it: a released slot holding megabytes of someone else's frames
    // is exactly what makes the next sticker's `initialize()` refuse, and a
    // TGS without a cache rasterises one frame per 66 ms — which on screen is
    // a sticker that does not move.
    slot.cache.release();
    slot.cache_ready = false;
}

// Which of the two animated formats a sticker's file holds, if it is here.
enum class AnimKind { None, Tgs, Webm };

// Frame 10's "Анимация стикеров и эмодзи": off, every sticker falls back to
// the static picture it already has, and no player is started at all — which
// is the point, since the players are what costs the battery.
bool g_animation_enabled = true;

AnimKind animated_source(const tg3ds::MessageMedia& media,
                         std::string& source) {
    if (!g_animation_enabled) return AnimKind::None;
    if (media.kind != tg3ds::MediaKind::Sticker ||
        media.transfer_state != tg3ds::MediaTransferState::Ready ||
        !file_present(media.local_path)) {
        return AnimKind::None;
    }
    source = media.local_path;
    if (tg3ds::ui::is_tgs_mime_type(media.mime_type)) return AnimKind::Tgs;
    if (webm::is_webm_mime_type(media.mime_type)) return AnimKind::Webm;
    source.clear();
    return AnimKind::None;
}

// How many stickers asked for a slot this frame and were refused. Starvation
// and a failed decode look identical on screen — both draw the static
// thumbnail — so the difference has to be written down.
std::size_t g_denied_this_frame = 0;

AnimatedSlot* claim_animated() {
    for (AnimatedSlot& slot : g_animated) {
        if (slot.owner == 0) return &slot;
    }
    AnimatedSlot* oldest = nullptr;
    for (AnimatedSlot& slot : g_animated) {
        if (slot.seen == g_frame) continue;
        if (oldest == nullptr || slot.seen < oldest->seen) oldest = &slot;
    }
    if (oldest == nullptr) {
        ++g_denied_this_frame;
        return nullptr;
    }
    release(*oldest);
    return oldest;
}

bool upload_frame(AnimatedSlot& slot, const std::uint32_t* pixels) {
    SDL_Renderer* renderer = d::renderer();
    if (renderer == nullptr || pixels == nullptr) return false;
    if (slot.texture == nullptr) {
        slot.texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888,
                                         SDL_TEXTUREACCESS_STATIC, kTgsSide,
                                         kTgsSide);
        if (slot.texture == nullptr) return false;
        SDL_SetTextureBlendMode(slot.texture, SDL_BLENDMODE_BLEND);
    }
    return SDL_UpdateTexture(slot.texture, nullptr, pixels, kTgsSide * 4) == 0;
}

bool draw_animated(std::int64_t owner, const std::string& source,
                   AnimKind kind, float x, float y, float side) {
    AnimatedSlot* slot = nullptr;
    for (AnimatedSlot& candidate : g_animated) {
        if (candidate.owner == owner && candidate.source == source) {
            slot = &candidate;
            break;
        }
    }

    if (slot == nullptr) {
        // Parsing the scene means inflating the gzip and building the Lottie
        // document, which is the most expensive single step in this file.
        if (g_loaded_this_frame) {
            ++g_denied_this_frame;
            return false;
        }
        slot = claim_animated();
        if (slot == nullptr) return false;
        slot->owner = owner;
        slot->source = source;

        std::string error;
        g_loaded_this_frame = true;
        slot->video = kind == AnimKind::Webm;

        if (slot->video) {
            // Video is decoded in full, here and once. Every frame goes into
            // the cache, so playback never touches ffmpeg again — which is
            // also what avoids seeking backwards on each loop.
            webm::Info info;
            slot->loaded =
                webm::decode_into(source, kTgsSide, slot->cache, info, error);
            slot->cache_ready = slot->loaded && slot->cache.enabled();
            g_decode_note =
                "webm " + source + " -> " +
                (slot->loaded ? "decoded " + std::to_string(info.width) + "x" +
                                    std::to_string(info.height) + " " +
                                    std::to_string(slot->cache.populated()) +
                                    "/" + std::to_string(slot->cache.count()) +
                                    " frames"
                              : "DECODE FAILED: " + error);
        } else {
            slot->loaded = slot->player.load_file(source, kTgsSide, error);
            g_decode_note = "tgs " + source + " -> " +
                            (slot->loaded ? "loaded" : "LOAD FAILED: " + error);
            // A cache is an optimisation for TGS, not a requirement: it
            // declines animations longer than three seconds, and those simply
            // rasterise every frame under the budget above.
            if (slot->loaded) {
                const tg3ds::ui::TgsMetadata& meta = slot->player.metadata();
                slot->cache_ready = slot->cache.initialize(
                    meta.total_frames, meta.duration_seconds, kTgsSide);
            }
        }
        slot->failed = !slot->loaded;
        if (!slot->loaded) return false;
    }

    slot->seen = g_frame;
    if (slot->failed || !slot->loaded) return false;

    const std::uint64_t now = now_ms();

    // The live state, not the one recorded at load time. `TgsLoopCache::put`
    // **relinquishes the cache** under allocation pressure — it calls its own
    // reset() and `enabled()` goes false — and its comment says the caller is
    // then expected to keep streaming at the same rate. Trusting the snapshot
    // instead froze the sticker for good: with the cache gone, `sample()`
    // always answers 0, `has(0)` is false, and `source_frame(0)` divides by a
    // zero `count_`, so the player was handed NaN every frame.
    if (slot->cache_ready && !slot->cache.enabled()) slot->cache_ready = false;
    const bool cached = slot->cache_ready;
    const unsigned sample = cached ? slot->cache.sample(now) : 0U;

    if (cached && slot->cache.has(sample)) {
        if (slot->shown != sample && upload_frame(*slot, slot->cache.get(sample))) {
            slot->shown = sample;
        }
    } else if (!slot->video && !g_rastered_this_frame &&
               (cached ||
                now - slot->rastered_ms >= kUncachedFrameIntervalMs)) {
        const float frame = cached ? slot->cache.source_frame(sample)
                                   : slot->player.frame_at(now);
        tg3ds::ui::DecodedImage image;
        std::string error;
        g_rastered_this_frame = true;
        slot->rastered_ms = now;
        if (slot->player.render_frame(frame, image, error) &&
            image.pixels.size() ==
                static_cast<std::size_t>(kTgsSide) * kTgsSide) {
            if (cached) slot->cache.put(sample, image.pixels.data());
            if (upload_frame(*slot, image.pixels.data())) slot->shown = sample;
        }
    }

    // Whatever frame the texture holds. A sticker that has not reached this
    // frame's turn to rasterise keeps showing the last one rather than
    // blinking out.
    if (slot->texture == nullptr || slot->shown == kNoSample) return false;
    const SDL_FRect destination{x * d::scale(), y * d::scale(),
                                side * d::scale(), side * d::scale()};
    return SDL_RenderCopyF(d::renderer(), slot->texture, nullptr,
                           &destination) == 0;
}

// The inline thumbnail, if the media carries one.
bool thumbnail_key(const tg3ds::MessageMedia& media, std::int64_t fallback,
                   Key& key) {
    if (media.thumbnail.empty()) return false;
    key.owner = owner_of(media, fallback);
    key.fingerprint = media.thumbnail_fingerprint;
    key.source.clear();
    return true;
}

// The downloaded file, when there is one.
bool file_key(const tg3ds::MessageMedia& media, std::int64_t fallback,
              Key& key) {
    if (media.transfer_state != tg3ds::MediaTransferState::Ready ||
        !file_present(media.local_path)) {
        return false;
    }
    key.owner = owner_of(media, fallback);
    key.fingerprint = 0;   // the path identifies it
    key.source = media.local_path;
    return true;
}

// Fitted and centred inside the box. A photograph cropped to fill would hide
// exactly the part someone is looking at, and stretched would be worse.
bool blit(const Slot& slot, float x, float y, float width, float height) {
    SDL_Renderer* renderer = d::renderer();
    if (renderer == nullptr) return false;
    const float factor = std::min(width / static_cast<float>(slot.width),
                                  height / static_cast<float>(slot.height));
    const float drawn_w = static_cast<float>(slot.width) * factor;
    const float drawn_h = static_cast<float>(slot.height) * factor;
    const float unit = d::scale();
    const SDL_FRect destination{(x + (width - drawn_w) / 2.0f) * unit,
                                (y + (height - drawn_h) / 2.0f) * unit,
                                drawn_w * unit, drawn_h * unit};
    const SDL_Rect crop{0, 0, slot.width, slot.height};
    return SDL_RenderCopyF(renderer, slot.texture, &crop, &destination) == 0;
}

}  // namespace

void set_animation_enabled(bool enabled) { g_animation_enabled = enabled; }

void begin_frame() {
    ++g_frame;
    g_decoded_this_frame = false;
    g_loaded_this_frame = false;
    g_rastered_this_frame = false;
    g_denied_this_frame = 0;
    g_thumbnails.begin_frame();
    g_full.begin_frame();
    // Animated stickers are given longer than the two frames a texture gets:
    // reclaiming one means parsing its Lottie scene again, so a sticker that
    // scrolls off and back should not pay for it twice.
    for (AnimatedSlot& slot : g_animated) {
        if (slot.owner != 0 && slot.seen + 120 < g_frame) release(slot);
    }
}

void shutdown() {
    g_thumbnails.shutdown();
    g_full.shutdown();
    for (AnimatedSlot& slot : g_animated) release(slot);
}

const std::string& last_decode_note() { return g_decode_note; }

std::string animation_note() {
    // The clock is part of the answer, not context: a frame number that
    // advances once per draw instead of once per sample means the clock it is
    // derived from is not keeping wall time.
    std::string note = "t " + std::to_string(now_ms()) + "ms frame " +
                       std::to_string(g_frame);
    // The switch itself is part of the answer. With it off, every slot below
    // is empty and the line reads exactly like a player that cannot start —
    // which is a different fault with a different fix.
    if (!g_animation_enabled) note += " SWITCH OFF";
    if (g_denied_this_frame > 0) {
        note += " DENIED " + std::to_string(g_denied_this_frame) + " of " +
                std::to_string(kAnimatedSlots);
    }
    bool any = false;
    for (const AnimatedSlot& slot : g_animated) {
        if (slot.owner == 0) continue;
        any = true;
        note += " | " + std::to_string(slot.owner);
        note += slot.loaded ? " loaded" : " NOT loaded";
        if (slot.failed) note += " FAILED";
        if (slot.cache_ready) {
            note += " cached " + std::to_string(slot.cache.populated()) + "/" +
                    std::to_string(slot.cache.count()) + " want " +
                    std::to_string(slot.cache.sample(now_ms()));
        } else {
            note += " uncached";
        }
        note += " shown ";
        note += slot.shown == kNoSample ? std::string{"none"}
                                        : std::to_string(slot.shown);
        note += " seen " + std::to_string(slot.seen);
    }
    return any ? note : note + " | no animated slots";
}

std::string sticker_note(const tg3ds::MessageMedia& media) {
    // The three formats by name. "other" for a WebM made the one question
    // this line exists to answer — which of the two animated formats is
    // failing — the one thing it would not say.
    const char* format =
        tg3ds::ui::is_tgs_mime_type(media.mime_type)
            ? "tgs"
            : (webm::is_webm_mime_type(media.mime_type)
                   ? "webm"
                   : (sticker_file_is_image(media) ? "webp" : "other"));
    return std::string(format) + " mime '" + media.mime_type + "' size " +
           std::to_string(media.size) + " state " +
           std::to_string(static_cast<int>(media.transfer_state)) + " thumb " +
           std::to_string(media.thumbnail.size()) + "B file " +
           (file_present(media.local_path) ? "yes" : "no");
}

bool has_photo_media(const tg3ds::MessageMedia& media) {
    if (media.kind != tg3ds::MediaKind::Photo) return false;
    // Self-destructing media never reaches the model with a path or a
    // thumbnail, by design — there is nothing to show and nothing to fetch, and
    // the controller refuses to download it.
    if (media.ttl_seconds != 0) return false;
    return !media.thumbnail.empty() || !media.local_path.empty() ||
           media.size > 0;
}

bool has_photo(const tg3ds::Message& message) {
    return has_photo_media(message.media);
}

bool has_video(const tg3ds::Message& message) {
    const tg3ds::MessageMedia& media = message.media;
    if (media.ttl_seconds != 0) return false;
    return media.kind == tg3ds::MediaKind::Video ||
           media.kind == tg3ds::MediaKind::VideoNote ||
           media.kind == tg3ds::MediaKind::Gif;
}

bool video_ready(const tg3ds::Message& message) {
    return has_video(message) &&
           message.media.transfer_state == tg3ds::MediaTransferState::Ready &&
           file_present(message.media.local_path);
}

float photo_height(const tg3ds::Message& message, float width) {
    const tg3ds::MessageMedia& media = message.media;
    const float source_w =
        media.width > 0 ? static_cast<float>(media.width) : 4.0f;
    const float source_h =
        media.height > 0 ? static_cast<float>(media.height) : 3.0f;
    // A tall photograph must not push the rest of the conversation off screen,
    // and a panorama still needs enough height to be recognisable.
    return std::clamp(width * source_h / source_w, 72.0f, 260.0f);
}

std::string transfer_note(const tg3ds::Message& message) {
    const tg3ds::MessageMedia& media = message.media;
    switch (media.transfer_state) {
        case tg3ds::MediaTransferState::Queued:
        case tg3ds::MediaTransferState::Downloading:
            if (media.transfer_total > 0) {
                const auto percent = static_cast<int>(
                    media.transfer_bytes * 100 / media.transfer_total);
                return "Загрузка " + std::to_string(percent) + "%";
            }
            return "Загрузка…";
        case tg3ds::MediaTransferState::Preparing:
        case tg3ds::MediaTransferState::Uploading:
            return "Отправка…";
        case tg3ds::MediaTransferState::Paused:
            return "Пауза";
        case tg3ds::MediaTransferState::Failed:
            return media.transfer_error.empty() ? "Не удалось загрузить"
                                                : media.transfer_error;
        case tg3ds::MediaTransferState::Ready:
        case tg3ds::MediaTransferState::Remote:
            // Nothing to report either way. Remote means the full file is not
            // on the card — which is the ordinary state of every picture in a
            // conversation, and claiming progress for it would be a lie the
            // moment a thumbnail fetch has quietly given up.
            break;
    }
    return {};
}

bool draw_photo(const tg3ds::Message& message, float x, float y, float width,
                float height) {
    const tg3ds::MessageMedia& media = message.media;
    if (!has_photo_media(media) || width <= 0.0f || height <= 0.0f) return false;

    // The downloaded file first when there is one. Decoding it to 512 costs no
    // more than decoding the 800px thumbnail to 512, and it comes from a source
    // up to 1280 wide — so a picture opened once is sharper in the bubble ever
    // after.
    Key key;
    if (!file_key(media, message.id, key) &&
        !thumbnail_key(media, message.id, key)) {
        return false;
    }
    const Slot* slot = g_thumbnails.acquire(key, media);
    return slot != nullptr && blit(*slot, x, y, width, height);
}

bool draw_video_preview(const tg3ds::Message& message, float x, float y,
                        float width, float height) {
    const tg3ds::MessageMedia& media = message.media;
    if (!has_video(message) || width <= 0.0f || height <= 0.0f) return false;

    // Only the **thumbnail**. The file itself is an H.264 or VP9 stream, and
    // handing it to the image decoder would record a failure that then blocks
    // the thumbnail as well — the same trap a WebM sticker sprang before.
    Key key;
    if (!thumbnail_key(media, message.id, key)) return false;
    const Slot* slot = g_thumbnails.acquire(key, media);
    return slot != nullptr && blit(*slot, x, y, width, height);
}

bool has_sticker_media(const tg3ds::MessageMedia& media) {
    if (media.kind != tg3ds::MediaKind::Sticker) return false;
    if (media.ttl_seconds != 0) return false;
    return !media.thumbnail.empty() || !media.local_path.empty() ||
           media.size > 0;
}

bool has_sticker(const tg3ds::Message& message) {
    return has_sticker_media(message.media);
}

bool has_sticker_picture(const tg3ds::MessageMedia& media) {
    return !media.thumbnail.empty() || file_present(media.local_path);
}

bool needs_sticker_download(const tg3ds::Message& message) {
    const tg3ds::MessageMedia& media = message.media;
    if (!has_sticker_media(media) || message.id <= 0) return false;
    // A file worth fetching is one this platform can turn into pixels: static
    // WebP through the image decoder, WebM through ffmpeg. A TGS is the
    // controller's own business — it downloads those in the viewport unasked.
    //
    // The distinction from `sticker_file_is_image` matters: that one guards the
    // *image* decoder, and handing it a WebM records a failure that blocks the
    // sticker's thumbnail as well. This one guards the download.
    if (!sticker_file_is_image(media) &&
        !webm::is_webm_mime_type(media.mime_type)) {
        return false;
    }
    if (!media.thumbnail.empty()) return false;
    return !file_present(media.local_path);
}

float sticker_side(const tg3ds::Message& message, float limit) {
    (void)message;
    // One size for animated and static alike. Telegram's own clients draw them
    // at a fixed size too: a sticker is a glyph-like thing, not a photograph,
    // and varying it by source resolution just makes a conversation ragged.
    return std::min(limit, 160.0f);
}

bool draw_sticker_media(const tg3ds::MessageMedia& media, std::int64_t fallback,
                        float x, float y, float side) {
    if (!has_sticker_media(media) || side <= 0.0f) return false;

    // Only a static WebP file may reach the image decoder; see
    // sticker_file_is_image. For TGS and WebM the thumbnail is the static
    // source, and for TGS the animation above is the real one.
    const bool file_drawable = sticker_file_is_image(media);

    std::string source;
    const AnimKind kind = animated_source(media, source);
    if (kind != AnimKind::None &&
        draw_animated(owner_of(media, fallback), source, kind, x, y, side)) {
        return true;
    }
    // Otherwise the static preview. An animated sticker usually has a WebP
    // thumbnail too, and showing it while the Lottie scene parses beats a hole.

    // Static stickers are WebP, which image_decode routes through libwebp. The
    // thumbnail comes first for the same reason it does for photographs — it is
    // the one that is already there.
    //
    // For an animated sticker the **thumbnail only**: `local_path` names its
    // .tgs, which is a gzipped Lottie document and not an image at all. Handing
    // it to the image decoder burns a thumbnail slot on a file that can never
    // decode, and the slot remembers the failure.
    Key key;
    if (!thumbnail_key(media, fallback, key) &&
        (!file_drawable || !file_key(media, fallback, key))) {
        return false;
    }
    const Slot* slot = g_thumbnails.acquire(key, media);
    return slot != nullptr && blit(*slot, x, y, side, side);
}

bool draw_sticker(const tg3ds::Message& message, float x, float y, float side) {
    return draw_sticker_media(message.media, message.id, x, y, side);
}

bool draw_photo_full(const tg3ds::Message& message, float x, float y,
                     float width, float height) {
    const tg3ds::MessageMedia& media = message.media;
    if (!has_photo_media(media) || width <= 0.0f || height <= 0.0f) return false;

    Key key;
    if (file_key(media, message.id, key)) {
        const Slot* slot = g_full.acquire(key, media);
        if (slot != nullptr) return blit(*slot, x, y, width, height);
        // Falls through on a refusal as much as on a miss. The downloaded file
        // is one of Telegram's own variants capped at 1280 by the parser, so
        // the decoder's limits are not normally in play — but a truncated or
        // corrupt file is, and then the preview is what there is.
    }
    return draw_photo(message, x, y, width, height);
}

}  // namespace sporegram::ui::media
