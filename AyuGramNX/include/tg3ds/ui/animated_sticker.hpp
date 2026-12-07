#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tg3ds/ui/image_decode.hpp"

namespace tg3ds::ui {

// Telegram TGS is a gzip-compressed Lottie document. These limits are wider
// than Telegram's normal sticker envelope but still prevent a malformed file
// from turning into an unbounded JSON or raster allocation on the 3DS.
constexpr std::size_t kMaxTgsCompressedBytes = 512U * 1024U;
constexpr std::size_t kMaxTgsJsonBytes = 2U * 1024U * 1024U;
constexpr int kMaxTgsRenderDimension = 128;

struct TgsMetadata {
    int source_width = 0;
    int source_height = 0;
    float total_frames = 0.0f;
    float duration_seconds = 0.0f;
    std::size_t json_bytes = 0;
};

bool is_tgs_mime_type(const std::string& mime_type);

// Keeps the parsed Lottie scene and one small software-raster target alive
// between frames. The GPU texture remains owned by media_renderer; this class
// only emits the next bounded PICA200-ready CPU payload when requested.
class TgsPlayer {
public:
    TgsPlayer();
    ~TgsPlayer();

    TgsPlayer(const TgsPlayer&) = delete;
    TgsPlayer& operator=(const TgsPlayer&) = delete;

    bool load(const std::vector<std::uint8_t>& tgs, int render_dimension,
              std::string& error);
    bool load_file(const std::string& path, int render_dimension,
                   std::string& error);
    bool render_frame(float frame, DecodedImage& result,
                      std::string& error);

    bool ready() const;
    float frame_at(std::uint64_t elapsed_ms) const;
    const TgsMetadata& metadata() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

// Download completion uses the same parser as playback, so a corrupt gzip or
// unsupported Lottie document never becomes a durable Ready cache entry.
bool validate_tgs_file(const std::string& path, std::string& error);

}  // namespace tg3ds::ui

