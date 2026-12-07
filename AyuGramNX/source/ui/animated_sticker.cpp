#include "tg3ds/ui/animated_sticker.hpp"

#include <thorvg.h>
#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <new>
#include <utility>

namespace tg3ds::ui {
namespace {

constexpr float kMaxTgsSourceDimension = 1024.0f;
constexpr float kMaxTgsFrames = 600.0f;
constexpr float kMaxTgsDurationSeconds = 10.0f;
constexpr std::size_t kInflateStartBytes = 64U * 1024U;

bool valid_render_dimension(int dimension) {
    return dimension >= 32 && dimension <= kMaxTgsRenderDimension &&
           (dimension & (dimension - 1)) == 0;
}

bool read_tgs_file(const std::string& path,
                   std::vector<std::uint8_t>& bytes,
                   std::string& error) {
    bytes.clear();
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        error = "TGS file is unavailable";
        return false;
    }
    const std::streamoff end = input.tellg();
    if (end <= 0 ||
        static_cast<std::uintmax_t>(end) > kMaxTgsCompressedBytes) {
        error = "TGS file exceeds the playback limit";
        return false;
    }
    bytes.resize(static_cast<std::size_t>(end));
    input.seekg(0, std::ios::beg);
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!input) {
        bytes.clear();
        error = "TGS file could not be read";
        return false;
    }
    return true;
}

bool inflate_tgs(const std::vector<std::uint8_t>& compressed,
                 std::vector<char>& json, std::string& error) {
    json.clear();
    if (compressed.size() < 10 ||
        compressed.size() > kMaxTgsCompressedBytes ||
        compressed[0] != 0x1f || compressed[1] != 0x8b ||
        compressed.size() >
            static_cast<std::size_t>(std::numeric_limits<uInt>::max())) {
        error = "TGS gzip header is invalid";
        return false;
    }

    z_stream stream{};
    stream.next_in = const_cast<Bytef*>(
        reinterpret_cast<const Bytef*>(compressed.data()));
    stream.avail_in = static_cast<uInt>(compressed.size());
    if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
        error = "TGS decompressor could not start";
        return false;
    }

    json.resize(kInflateStartBytes);
    int status = Z_OK;
    while (status == Z_OK) {
        const std::size_t produced = static_cast<std::size_t>(stream.total_out);
        if (produced == json.size()) {
            if (json.size() >= kMaxTgsJsonBytes) {
                status = Z_MEM_ERROR;
                break;
            }
            json.resize(std::min(kMaxTgsJsonBytes, json.size() * 2U));
        }
        stream.next_out = reinterpret_cast<Bytef*>(json.data() + produced);
        stream.avail_out = static_cast<uInt>(json.size() - produced);
        status = inflate(&stream, Z_NO_FLUSH);
    }
    const std::size_t produced = static_cast<std::size_t>(stream.total_out);
    inflateEnd(&stream);

    if (status != Z_STREAM_END || produced == 0 ||
        produced > kMaxTgsJsonBytes) {
        json.clear();
        error = status == Z_MEM_ERROR
                    ? "TGS JSON exceeds the playback limit"
                    : "TGS gzip stream is incomplete";
        return false;
    }
    json.resize(produced);
    const auto first = std::find_if(json.begin(), json.end(), [](char byte) {
        return byte != ' ' && byte != '\t' && byte != '\r' && byte != '\n';
    });
    if (first == json.end() || *first != '{') {
        json.clear();
        error = "TGS payload is not Lottie JSON";
        return false;
    }
    return true;
}

std::uint32_t pica_pixel_from_abgr(std::uint32_t pixel) {
    const std::uint8_t red = static_cast<std::uint8_t>(pixel);
    const std::uint8_t green = static_cast<std::uint8_t>(pixel >> 8U);
    const std::uint8_t blue = static_cast<std::uint8_t>(pixel >> 16U);
    const std::uint8_t alpha = static_cast<std::uint8_t>(pixel >> 24U);
    return (static_cast<std::uint32_t>(red) << 24U) |
           (static_cast<std::uint32_t>(green) << 16U) |
           (static_cast<std::uint32_t>(blue) << 8U) |
           static_cast<std::uint32_t>(alpha);
}

}  // namespace

struct TgsPlayer::Impl {
    tvg::Animation* animation = nullptr;
    tvg::SwCanvas* canvas = nullptr;
    std::vector<std::uint32_t> surface;
    TgsMetadata metadata;
    int dimension = 0;
    bool initialized = false;

    ~Impl() { clear(); }

    void clear() {
        // Animation and Canvas each retain the shared Picture. Releasing the
        // animation first mirrors ThorVG's own tests; the canvas drops the
        // final scene reference afterwards.
        delete animation;
        animation = nullptr;
        delete canvas;
        canvas = nullptr;
        surface.clear();
        metadata = {};
        dimension = 0;
        if (initialized) {
            (void)tvg::Initializer::term();
            initialized = false;
        }
    }
};

bool is_tgs_mime_type(const std::string& mime_type) {
    return mime_type == "application/x-tgsticker";
}

TgsPlayer::TgsPlayer() : impl_(new (std::nothrow) Impl) {}

TgsPlayer::~TgsPlayer() { delete impl_; }

bool TgsPlayer::load(const std::vector<std::uint8_t>& tgs,
                     int render_dimension, std::string& error) {
    error.clear();
    if (impl_ == nullptr) {
        error = "TGS player allocation failed";
        return false;
    }
    impl_->clear();
    if (!valid_render_dimension(render_dimension)) {
        error = "TGS render size is invalid";
        return false;
    }

    std::vector<char> json;
    if (!inflate_tgs(tgs, json, error)) return false;
    if (json.size() > static_cast<std::size_t>(
                          std::numeric_limits<std::uint32_t>::max())) {
        error = "TGS JSON size is invalid";
        return false;
    }
    if (tvg::Initializer::init(0) != tvg::Result::Success) {
        error = "TGS renderer could not start";
        return false;
    }
    impl_->initialized = true;
    impl_->animation = tvg::Animation::gen();
    impl_->canvas = tvg::SwCanvas::gen(tvg::EngineOption::Default);
    if (impl_->animation == nullptr || impl_->canvas == nullptr) {
        error = "TGS renderer allocation failed";
        impl_->clear();
        return false;
    }

    tvg::Picture* picture = impl_->animation->picture();
    if (picture == nullptr ||
        picture->load(json.data(), static_cast<std::uint32_t>(json.size()),
                      "lottie+json", nullptr, true) != tvg::Result::Success) {
        error = "TGS Lottie document is unsupported";
        impl_->clear();
        return false;
    }

    float source_width = 0.0f;
    float source_height = 0.0f;
    const float total_frames = impl_->animation->totalFrame();
    const float duration = impl_->animation->duration();
    if (picture->size(&source_width, &source_height) != tvg::Result::Success ||
        !std::isfinite(source_width) || !std::isfinite(source_height) ||
        source_width <= 0.0f || source_height <= 0.0f ||
        source_width > kMaxTgsSourceDimension ||
        source_height > kMaxTgsSourceDimension ||
        !std::isfinite(total_frames) || total_frames <= 0.0f ||
        total_frames > kMaxTgsFrames || !std::isfinite(duration) ||
        duration <= 0.0f || duration > kMaxTgsDurationSeconds) {
        error = "TGS animation metadata is outside Telegram limits";
        impl_->clear();
        return false;
    }
    if (picture->size(static_cast<float>(render_dimension),
                      static_cast<float>(render_dimension)) !=
        tvg::Result::Success) {
        error = "TGS animation could not be resized";
        impl_->clear();
        return false;
    }

    impl_->surface.assign(static_cast<std::size_t>(render_dimension) *
                              static_cast<std::size_t>(render_dimension),
                          0U);
    if (impl_->canvas->target(
            impl_->surface.data(), static_cast<std::uint32_t>(render_dimension),
            static_cast<std::uint32_t>(render_dimension),
            static_cast<std::uint32_t>(render_dimension),
            tvg::ColorSpace::ABGR8888S) != tvg::Result::Success ||
        impl_->canvas->add(picture) != tvg::Result::Success) {
        error = "TGS render target could not be prepared";
        impl_->clear();
        return false;
    }

    impl_->metadata.source_width = static_cast<int>(source_width + 0.5f);
    impl_->metadata.source_height = static_cast<int>(source_height + 0.5f);
    impl_->metadata.total_frames = total_frames;
    impl_->metadata.duration_seconds = duration;
    impl_->metadata.json_bytes = json.size();
    impl_->dimension = render_dimension;
    return true;
}

bool TgsPlayer::load_file(const std::string& path, int render_dimension,
                          std::string& error) {
    std::vector<std::uint8_t> bytes;
    return read_tgs_file(path, bytes, error) &&
           load(bytes, render_dimension, error);
}

bool TgsPlayer::render_frame(float frame, DecodedImage& result,
                             std::string& error) {
    result = {};
    error.clear();
    if (!ready() || !std::isfinite(frame)) {
        error = "TGS player is not ready";
        return false;
    }
    const float total = impl_->metadata.total_frames;
    frame = std::fmod(std::max(0.0f, frame), total);
    const tvg::Result frame_result = impl_->animation->frame(frame);
    if (frame_result != tvg::Result::Success &&
        frame_result != tvg::Result::InsufficientCondition) {
        error = "TGS frame could not be selected";
        return false;
    }
    const tvg::Result update = impl_->canvas->update();
    if (update != tvg::Result::Success &&
        update != tvg::Result::InsufficientCondition) {
        error = "TGS frame could not be prepared";
        return false;
    }
    if (impl_->canvas->draw(true) != tvg::Result::Success ||
        impl_->canvas->sync() != tvg::Result::Success) {
        error = "TGS frame could not be rendered";
        return false;
    }

    DecodedImage decoded;
    decoded.width = impl_->dimension;
    decoded.height = impl_->dimension;
    decoded.texture_width = impl_->dimension;
    decoded.texture_height = impl_->dimension;
    decoded.pixels.assign(impl_->surface.size(), 0U);
    for (int y = 0; y < impl_->dimension; ++y) {
        for (int x = 0; x < impl_->dimension; ++x) {
            decoded.pixels[tiled_rgba8_index(x, y, impl_->dimension)] =
                pica_pixel_from_abgr(
                    impl_->surface[static_cast<std::size_t>(y) *
                                       static_cast<std::size_t>(impl_->dimension) +
                                   static_cast<std::size_t>(x)]);
        }
    }
    result = std::move(decoded);
    return true;
}

bool TgsPlayer::ready() const {
    return impl_ != nullptr && impl_->animation != nullptr &&
           impl_->canvas != nullptr && impl_->dimension > 0 &&
           !impl_->surface.empty() && impl_->metadata.total_frames > 0.0f &&
           impl_->metadata.duration_seconds > 0.0f;
}

float TgsPlayer::frame_at(std::uint64_t elapsed_ms) const {
    if (!ready()) return 0.0f;
    const double duration_ms =
        static_cast<double>(impl_->metadata.duration_seconds) * 1000.0;
    const double phase = std::fmod(static_cast<double>(elapsed_ms),
                                   duration_ms) /
                         duration_ms;
    return static_cast<float>(
        phase * static_cast<double>(impl_->metadata.total_frames));
}

const TgsMetadata& TgsPlayer::metadata() const {
    static const TgsMetadata empty;
    return impl_ == nullptr ? empty : impl_->metadata;
}

bool validate_tgs_file(const std::string& path, std::string& error) {
    TgsPlayer player;
    return player.load_file(path, 32, error);
}

}  // namespace tg3ds::ui

