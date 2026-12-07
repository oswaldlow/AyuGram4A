#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tg3ds::ui {

// CPU-side texture payload in the native PICA200 8x8 Morton-tiled RGBA8
// layout. Keeping decode and tiling independent from Citro2D makes this path
// testable on the host before a texture ever reaches the GPU.
struct DecodedImage {
    std::vector<std::uint32_t> pixels;
    int width = 0;
    int height = 0;
    int texture_width = 0;
    int texture_height = 0;
};

// What `decode_image` and `decode_image_file` decode to, and — through
// kMaxScaledDimension below — the ceiling on what the scaled entry points will
// accept. 320 is a 400x240 screen's preview budget, not a safety limit: the
// bound that actually protects the allocation is inside tile_rgba, and
// decode_photo_file already goes past this one with 1024.
constexpr int kMaxDecodedDimension = 320;

// The largest `maximum_dimension` the scaled entry points accept. **A request
// above it is refused before the bytes are even read**, and a refused decode
// looks exactly like one that has not happened yet — no error, no log, just a
// picture that never appears. So callers state their size next to a
// static_assert against this rather than hoping.
#ifdef __SWITCH__
// A 1280x720 screen draws bubble thumbnails around 780 physical pixels wide and
// the viewer fills the screen, so the 3DS preview budget blanks both.
constexpr int kMaxScaledDimension = 1024;
#else
constexpr int kMaxScaledDimension = kMaxDecodedDimension;
#endif

bool decode_avatar_image(const std::vector<std::uint8_t>& bytes, DecodedImage& result);
bool decode_image(const std::vector<std::uint8_t>& bytes,
                  DecodedImage& result);
// Decode to a bounded logical size before creating the power-of-two texture.
// Used by tiny UI assets such as Twemoji so a 72px source consumes a 32x32
// texture rather than a wasteful 128x128 allocation.
bool decode_image_scaled(const std::vector<std::uint8_t>& bytes,
                         int maximum_dimension, DecodedImage& result);
bool decode_photo_file(const std::string& path, DecodedImage& result);

bool decode_image_file(const std::string& path, DecodedImage& result);
bool decode_image_file_scaled(const std::string& path, int maximum_dimension,
                              DecodedImage& result);

// Where one pixel goes in a texture of this width. The single place the memory
// layout is decided for the whole tree: photographs, thumbnails, emoji, sticker
// frames, GIF frames and avatars all arrive through here, so one branch
// converts all of them at once.
//
// Defined here rather than in image_decode.cpp so that a caller which only
// needs an address — avatar_pixels.hpp, and the test that covers it — does not
// have to link the decoder and everything it pulls in: stb_image and libwebp
// for the sake of arithmetic on three integers.
inline std::size_t tiled_rgba8_index(int x, int y, int texture_width) {
    if (x < 0 || y < 0 || texture_width < 8 ||
        (texture_width & (texture_width - 1)) != 0) {
        return 0;
    }
#ifdef __SWITCH__
    // Plain rows. The PICA200 wants 8x8 Morton-swizzled texture memory; every
    // other GPU, and SDL's upload path, wants a pitch and a row.
    //
    // The channel packing is deliberately left alone: (R<<24)|(G<<16)|(B<<8)|A
    // already *is* SDL_PIXELFORMAT_RGBA8888 on a little-endian machine, so only
    // the address changes.
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(texture_width) +
           static_cast<std::size_t>(x);
#else
    // PICA200 GPU_RGBA8: 8x8 tiles, Morton order within a tile.
    static constexpr std::uint8_t kMorton[64] = {
        0,  1,  4,  5,  16, 17, 20, 21, 2,  3,  6,  7,  18, 19, 22, 23,
        8,  9,  12, 13, 24, 25, 28, 29, 10, 11, 14, 15, 26, 27, 30, 31,
        32, 33, 36, 37, 48, 49, 52, 53, 34, 35, 38, 39, 50, 51, 54, 55,
        40, 41, 44, 45, 56, 57, 60, 61, 42, 43, 46, 47, 58, 59, 62, 63};
    const std::size_t tiles_per_row =
        static_cast<std::size_t>(texture_width >> 3);
    return (static_cast<std::size_t>(y >> 3) * tiles_per_row +
            static_cast<std::size_t>(x >> 3)) *
               64U +
           kMorton[((y & 7) << 3) + (x & 7)];
#endif
}

}  // namespace tg3ds::ui
