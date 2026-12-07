#pragma once
#include <cstddef>
#include <string>
#include "tg3ds/ui/image_decode.hpp"

namespace tg3ds::ui {
// Incremental GIF animation. One file and a fixed set of disposal canvases;
// decoded frames are never accumulated. 512x512, 8 MiB encoded-file ceiling.
class GifPlayer {
public:
    GifPlayer();
    ~GifPlayer();
    GifPlayer(const GifPlayer&) = delete;
    GifPlayer& operator=(const GifPlayer&) = delete;
    bool load_file(const std::string& path, std::string& error);
    bool next_frame(DecodedImage& image, std::string& error);
    bool restart();
    int delay_ms() const;
    std::size_t memory_bytes() const;
private:
    struct State;
    State* state_ = nullptr;
};
}  // namespace tg3ds::ui
