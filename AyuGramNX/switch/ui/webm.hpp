// Sporegram — video stickers.
//
// Telegram has three sticker formats and this is the third: WebM, which is VP9
// (sometimes VP8) video in a Matroska container. Neither libwebp nor thorvg
// reads it — libwebp handles *animated WebP*, a different format — so this is
// the one sticker kind that needs a video decoder, and it is what almost every
// pack people make themselves uses.
//
// The whole file is decoded **once, at load**, straight into the frame cache
// that animated stickers already use. That is deliberate: video is sequential,
// and a looping animation would otherwise have to seek backwards every cycle,
// flushing the decoder each time. Decoding once costs a single hitch and makes
// playback pure cache lookup afterwards — no ffmpeg involvement per frame, and
// the same code path TGS already plays through.
//
// Telegram caps video stickers at three seconds, which is exactly the limit
// TgsLoopCache accepts, so the two fit together without a special case.

#pragma once

#include <cstdint>
#include <string>

#include "tg3ds/ui/tgs_loop_cache.hpp"

namespace sporegram::ui::webm {

struct Info {
    int width = 0;
    int height = 0;
    float duration_seconds = 0.0f;
    float total_frames = 0.0f;
};

// True when this mime type names a video sticker.
bool is_webm_mime_type(const std::string& mime_type);

// Decodes `path` in full, scaled to `side` x `side`, filling `cache` with every
// sample it asks for. `side` must be one of the sizes TgsLoopCache accepts.
//
// Returns false with `error` set when the file is not a video this build can
// decode, when it is outside Telegram's sticker envelope, or when the cache
// declines it — and in every one of those cases the caller still has the
// sticker's static thumbnail to fall back on.
bool decode_into(const std::string& path, int side,
                 tg3ds::ui::TgsLoopCache& cache, Info& info,
                 std::string& error);

}  // namespace sporegram::ui::webm
