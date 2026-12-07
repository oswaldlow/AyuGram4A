#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <webp/decode.h>

#include "tg3ds/ui/image_decode.hpp"
#include "tg3ds/ui/gif_player.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <sys/stat.h>
#include <utility>

namespace tg3ds::ui {
namespace {

constexpr std::size_t kMaxSourcePixels = 7U * 1024U * 1024U;
constexpr int kMaxPhotoDimension = 1024;
// kMaxDecodedDimension and kMaxScaledDimension now live in the header, where a
// caller can see the ceiling it has to stay under. This is the invariant that
// makes the public guards safe to relax that far.
static_assert(kMaxScaledDimension <= kMaxPhotoDimension,
              "the scaled entry points must not admit a dimension tile_rgba "
              "will reject");
constexpr std::size_t kMaxDecodedPixels =
    static_cast<std::size_t>(kMaxPhotoDimension) * kMaxPhotoDimension;
// Telegram's ordinary static stickers are WebP at no more than 512 px on a
// side.  Keep the decoder specifically bounded to that product format: a
// generic WebP photo can otherwise ask the 3DS to allocate tens of megabytes
// before we get a chance to downsample it into a tiny PICA texture.
constexpr int kMaxWebpDimension = 512;
constexpr std::size_t kMaxWebpPixels =
    static_cast<std::size_t>(kMaxWebpDimension) * kMaxWebpDimension;
constexpr std::size_t kMaxWebpBytes = 2U * 1024U * 1024U;

// The Morton table moved to image_decode.hpp with tiled_rgba8_index, which is
// its only user: a caller that needs nothing but the address of a pixel should
// not have to link stb_image and libwebp to get it.

int next_power_of_two(int value) {
    int result = 8;
    while (result < value && result < 1024) result <<= 1;
    return result;
}

bool valid_source_dimensions(int width, int height) {
    return width > 0 && height > 0 && width <= 8192 && height <= 8192 &&
           static_cast<std::size_t>(width) *
                   static_cast<std::size_t>(height) <=
               kMaxSourcePixels;
}

bool valid_webp_dimensions(int width, int height) {
    return width > 0 && height > 0 && width <= kMaxWebpDimension &&
           height <= kMaxWebpDimension &&
           static_cast<std::size_t>(width) *
                   static_cast<std::size_t>(height) <=
               kMaxWebpPixels;
}

void target_dimensions(int source_width, int source_height,
                       int maximum_dimension, int& width, int& height) {
    width = source_width;
    height = source_height;
    if (width <= maximum_dimension && height <= maximum_dimension) {
        return;
    }
    if (source_width >= source_height) {
        width = maximum_dimension;
        height = std::max(
            1, static_cast<int>((static_cast<std::int64_t>(source_height) *
                                 maximum_dimension) /
                                source_width));
    } else {
        height = maximum_dimension;
        width = std::max(
            1, static_cast<int>((static_cast<std::int64_t>(source_width) *
                                 maximum_dimension) /
                                source_height));
    }
}

std::uint32_t sample_axis(int output, int output_size, int source_size) {
    if (output_size <= 1 || source_size <= 1) return 0;
    return static_cast<std::uint32_t>(
        (static_cast<std::uint64_t>(output) *
         static_cast<std::uint64_t>(source_size - 1) * 256U) /
        static_cast<std::uint64_t>(output_size - 1));
}

std::uint8_t bilinear_channel(const stbi_uc* source, int source_width,
                              int source_height, int target_x, int target_y,
                              int target_width, int target_height,
                              int channel) {
    const std::uint32_t fx =
        sample_axis(target_x, target_width, source_width);
    const std::uint32_t fy =
        sample_axis(target_y, target_height, source_height);
    const int x0 = static_cast<int>(fx >> 8U);
    const int y0 = static_cast<int>(fy >> 8U);
    const int x1 = std::min(x0 + 1, source_width - 1);
    const int y1 = std::min(y0 + 1, source_height - 1);
    const std::uint32_t wx = fx & 0xffU;
    const std::uint32_t wy = fy & 0xffU;
    const auto at = [source, source_width, channel](int x, int y) {
        return static_cast<std::uint32_t>(
            source[(static_cast<std::size_t>(y) * source_width + x) * 4U +
                   static_cast<std::size_t>(channel)]);
    };
    const std::uint32_t top = at(x0, y0) * (256U - wx) + at(x1, y0) * wx;
    const std::uint32_t bottom =
        at(x0, y1) * (256U - wx) + at(x1, y1) * wx;
    return static_cast<std::uint8_t>(
        (top * (256U - wy) + bottom * wy + 32768U) >> 16U);
}

bool tile_rgba(const stbi_uc* source, int source_width, int source_height,
               int maximum_dimension, DecodedImage& result) {
    if (source == nullptr ||
        !valid_source_dimensions(source_width, source_height) ||
        maximum_dimension <= 0 || maximum_dimension > kMaxPhotoDimension) {
        return false;
    }

    int width = 0;
    int height = 0;
    target_dimensions(source_width, source_height, maximum_dimension, width,
                      height);
    if (width <= 0 || height <= 0 ||
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) >
            kMaxDecodedPixels) {
        return false;
    }
    const int texture_width = next_power_of_two(width);
    const int texture_height = next_power_of_two(height);
    if (texture_width > 1024 || texture_height > 1024) return false;

    DecodedImage decoded;
    decoded.pixels.assign(static_cast<std::size_t>(texture_width) *
                              static_cast<std::size_t>(texture_height),
                          0);
    decoded.width = width;
    decoded.height = height;
    decoded.texture_width = texture_width;
    decoded.texture_height = texture_height;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::uint8_t red = bilinear_channel(
                source, source_width, source_height, x, y, width, height, 0);
            const std::uint8_t green = bilinear_channel(
                source, source_width, source_height, x, y, width, height, 1);
            const std::uint8_t blue = bilinear_channel(
                source, source_width, source_height, x, y, width, height, 2);
            const std::uint8_t alpha = bilinear_channel(
                source, source_width, source_height, x, y, width, height, 3);
            // 0xRRGGBBAA, which is A,B,G,R in memory on a little-endian
            // machine: PICA200's GPU_RGBA8 and SDL's RGBA8888 agree on this,
            // and only tiled_rgba8_index differs between them.
            decoded.pixels[tiled_rgba8_index(x, y, texture_width)] =
                (static_cast<std::uint32_t>(red) << 24U) |
                (static_cast<std::uint32_t>(green) << 16U) |
                (static_cast<std::uint32_t>(blue) << 8U) |
                static_cast<std::uint32_t>(alpha);
        }
    }
    result = std::move(decoded);
    return true;
}

bool decode_loaded(stbi_uc* source, int width, int height,
                   int maximum_dimension, DecodedImage& result) {
    if (source == nullptr) return false;
    const bool decoded =
        tile_rgba(source, width, height, maximum_dimension, result);
    stbi_image_free(source);
    return decoded;
}

bool decode_webp(const std::uint8_t* bytes, std::size_t size,
                 int maximum_dimension, DecodedImage& result) {
    if (bytes == nullptr || size == 0 || size > kMaxWebpBytes ||
        size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    int width = 0;
    int height = 0;
    if (WebPGetInfo(bytes, size, &width, &height) == 0 ||
        !valid_webp_dimensions(width, height)) {
        return false;
    }
    const std::size_t rgba_size =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
        4U;
    std::vector<stbi_uc> rgba(rgba_size);
    if (WebPDecodeRGBAInto(bytes, size, rgba.data(), rgba_size,
                            width * 4) == nullptr) {
        return false;
    }
    return tile_rgba(rgba.data(), width, height, maximum_dimension, result);
}

bool read_bounded_file(const std::string& path, std::vector<std::uint8_t>& out) {
    out.clear();
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return false;
    const std::streamoff end = input.tellg();
    if (end <= 0 || static_cast<std::uintmax_t>(end) > kMaxWebpBytes) {
        return false;
    }
    out.resize(static_cast<std::size_t>(end));
    input.seekg(0, std::ios::beg);
    input.read(reinterpret_cast<char*>(out.data()),
               static_cast<std::streamsize>(out.size()));
    return static_cast<bool>(input);
}

}  // namespace

bool decode_avatar_image(const std::vector<std::uint8_t>& bytes, DecodedImage& result) {
    result={};
    if(bytes.empty()||bytes.size()>128U*1024U)return false;
    int width=0,height=0,components=0;
    // Telegram's small profile image is square. Reject oversized encoded
    // dimensions before stb can allocate its full source buffer.
    if(!stbi_info_from_memory(bytes.data(),static_cast<int>(bytes.size()),&width,&height,&components)||
       width<32||width>256||height!=width)return false;
    return decode_image_scaled(bytes,32,result);
}

bool decode_image(const std::vector<std::uint8_t>& bytes,
                  DecodedImage& result) {
    return decode_image_scaled(bytes, kMaxDecodedDimension, result);
}

bool decode_image_scaled(const std::vector<std::uint8_t>& bytes,
                         int maximum_dimension, DecodedImage& result) {
    result = {};
    if (maximum_dimension <= 0 || maximum_dimension > kMaxScaledDimension ||
        bytes.empty() ||
        bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    // stb_image deliberately builds here with only JPEG/PNG enabled.  Route
    // WebP through the maintained libwebp decoder, which is what Telegram
    // static stickers actually use.
    int webp_width = 0;
    int webp_height = 0;
    if (WebPGetInfo(bytes.data(), bytes.size(), &webp_width, &webp_height) !=
        0) {
        return decode_webp(bytes.data(), bytes.size(), maximum_dimension,
                           result);
    }
    int width = 0;
    int height = 0;
    int components = 0;
    const int size = static_cast<int>(bytes.size());
    if (!stbi_info_from_memory(bytes.data(), size, &width, &height,
                               &components) ||
        !valid_source_dimensions(width, height)) {
        return false;
    }
    stbi_uc* source =
        stbi_load_from_memory(bytes.data(), size, &width, &height, &components,
                              STBI_rgb_alpha);
    return decode_loaded(source, width, height, maximum_dimension, result);
}

static bool decode_file(const std::string& path, int maximum_dimension, DecodedImage& result) {
    result = {};
    if (path.empty()) return false;
    int width = 0;
    int height = 0;
    int components = 0;
    if (!stbi_info(path.c_str(), &width, &height, &components) ||
        !valid_source_dimensions(width, height)) {
        std::vector<std::uint8_t> webp;
        return read_bounded_file(path, webp) &&
               decode_image_scaled(webp, std::min(maximum_dimension, kMaxScaledDimension), result);
    }
    stbi_uc* source =
        stbi_load(path.c_str(), &width, &height, &components, STBI_rgb_alpha);
    return decode_loaded(source, width, height, maximum_dimension, result);
}

bool decode_image_file(const std::string& path, DecodedImage& result) {
    return decode_file(path, kMaxDecodedDimension, result);
}

bool decode_image_file_scaled(const std::string& path, int maximum_dimension,
                              DecodedImage& result) {
    result = {};
    return maximum_dimension > 0 && maximum_dimension <= kMaxScaledDimension &&
           decode_file(path, maximum_dimension, result);
}

bool decode_photo_file(const std::string& path, DecodedImage& result) {
    return decode_file(path, kMaxPhotoDimension, result);
}

struct GifPlayer::State {
    FILE* file = nullptr;
    stbi__context context{};
    stbi__gif gif{};
    std::vector<stbi_uc> previous;
    std::vector<stbi_uc> two_back;
    bool ended = false;
    ~State() { reset(); if (file) std::fclose(file); }
    void reset() {
        STBI_FREE(gif.out); STBI_FREE(gif.background); STBI_FREE(gif.history);
        gif = {};
        previous.clear(); two_back.clear(); ended = false;
    }
};

GifPlayer::GifPlayer() = default;
GifPlayer::~GifPlayer() { delete state_; }
bool GifPlayer::load_file(const std::string& path, std::string& error) {
    delete state_; state_ = nullptr; error.clear();
    struct stat info{};
    if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0) {
        error = "GIF file is missing"; return false;
    }
    if (info.st_size > 8 * 1024 * 1024) { error = "GIF playback limit is 8 MB"; return false; }
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) { error = "GIF file could not be opened"; return false; }
    unsigned char header[13]{};
    const bool header_ok = std::fread(header, 1, sizeof(header), file) == sizeof(header) &&
        (std::memcmp(header, "GIF87a", 6) == 0 || std::memcmp(header, "GIF89a", 6) == 0);
    const int width = header[6] | header[7] << 8, height = header[8] | header[9] << 8;
    if (!header_ok || width <= 0 || height <= 0 || width > 512 || height > 512) {
        std::fclose(file); error = "GIF needs a canvas of 512 x 512 or smaller"; return false;
    }
    state_ = new (std::nothrow) State();
    if (!state_) { std::fclose(file); error = "Not enough memory for GIF"; return false; }
    state_->file = file;
    return restart();
}
bool GifPlayer::restart() {
    if (!state_ || !state_->file || std::fseek(state_->file, 0, SEEK_SET) != 0) return false;
    state_->reset();
    stbi__start_file(&state_->context, state_->file);
    return true;
}
bool GifPlayer::next_frame(DecodedImage& image, std::string& error) {
    error.clear();
    if (!state_ || state_->ended) return false;
    State& s = *state_;
    int components = 0;
    stbi_uc* frame = stbi__gif_load_next(&s.context, &s.gif, &components, 4,
        s.two_back.empty() ? nullptr : s.two_back.data());
    if (frame == reinterpret_cast<stbi_uc*>(&s.context)) { s.ended = true; return false; }
    if (!frame) { s.ended = true; error = "GIF data is damaged"; return false; }
    s.two_back.swap(s.previous);
    s.previous.assign(frame, frame + static_cast<std::size_t>(s.gif.w) * s.gif.h * 4U);
    if (!tile_rgba(frame, s.gif.w, s.gif.h, 320, image)) {
        error = "GIF frame could not be displayed"; s.ended = true; return false;
    }
    return true;
}
int GifPlayer::delay_ms() const { return state_ ? std::max(20, state_->gif.delay) : 100; }
std::size_t GifPlayer::memory_bytes() const {
    return state_ ? sizeof(State) + static_cast<std::size_t>(state_->gif.w) * state_->gif.h * 9U +
        state_->previous.capacity() + state_->two_back.capacity() : 0;
}

}  // namespace tg3ds::ui
