// Sporegram — video stickers.

#include "webm.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace sporegram::ui::webm {
namespace {

// Telegram's own envelope for a video sticker, with a little room. Checked
// before anything is allocated: a malformed header must not be able to ask for
// an unbounded decode.
constexpr int kMaxSourceSide = 1024;
// Telegram caps a video sticker at three seconds, which is also the longest
// loop TgsLoopCache will hold — so a file reporting 3.0 or a hair over it
// would be refused **twice** for being exactly what it is meant to be. The
// loop is therefore clamped rather than rejected: playing the first three
// seconds of a slightly longer sticker is right, and refusing it is not. The
// ceiling below only throws out files that are not stickers at all.
constexpr double kLoopSeconds = 3.0;
constexpr double kMaxDurationSeconds = 10.0;
constexpr float kMaxFrames = 300.0f;

// A sticker is one short loop; this bounds the work if a file lies about its
// own length.
constexpr int kMaxDecodedFrames = 400;

// Everything owned by one decode, released in reverse. A decode has six
// resources and five ways to fail partway, so they are freed here rather than
// at each `return`.
struct Session {
    AVFormatContext* format = nullptr;
    AVCodecContext* codec = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* rgba = nullptr;
    AVPacket* packet = nullptr;
    SwsContext* scaler = nullptr;
    std::vector<std::uint8_t> rgba_buffer;

    ~Session() {
        if (scaler != nullptr) sws_freeContext(scaler);
        if (packet != nullptr) av_packet_free(&packet);
        if (rgba != nullptr) av_frame_free(&rgba);
        if (frame != nullptr) av_frame_free(&frame);
        if (codec != nullptr) avcodec_free_context(&codec);
        if (format != nullptr) avformat_close_input(&format);
    }
};

// ffmpeg's own words for a failure, so the log names the real cause instead of
// our guess at it.
std::string ffmpeg_error(int code) {
    char buffer[AV_ERROR_MAX_STRING_SIZE] = {};
    if (av_strerror(code, buffer, sizeof(buffer)) < 0) {
        return "ffmpeg error " + std::to_string(code);
    }
    return buffer;
}

}  // namespace

bool is_webm_mime_type(const std::string& mime_type) {
    return mime_type == "video/webm";
}

bool decode_into(const std::string& path, int side,
                 tg3ds::ui::TgsLoopCache& cache, Info& info,
                 std::string& error) {
    error.clear();
    info = {};
    if (path.empty() || side <= 0) {
        error = "video sticker request is invalid";
        return false;
    }

    // **`file:` matters.** ffmpeg reads this argument as a URL and takes
    // everything before the first colon as a protocol name — so a Horizon path
    // like `sdmc:/switch/...` is understood as a protocol called "sdmc", which
    // does not exist, and the open fails before any file is touched. Naming the
    // file protocol explicitly makes ffmpeg hand the rest through verbatim, and
    // its own file backend then opens `sdmc:/...` the way newlib expects.
    const std::string url = "file:" + path;

    Session session;
    int code = avformat_open_input(&session.format, url.c_str(), nullptr, nullptr);
    if (code < 0) {
        error = "could not open video sticker: " + ffmpeg_error(code);
        return false;
    }
    code = avformat_find_stream_info(session.format, nullptr);
    if (code < 0) {
        error = "video sticker stream info unreadable: " + ffmpeg_error(code);
        return false;
    }

    const AVCodec* decoder = nullptr;
    const int stream_index = av_find_best_stream(
        session.format, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
    if (stream_index < 0 || decoder == nullptr) {
        error = "video sticker has no video stream this build can decode";
        return false;
    }
    AVStream* stream = session.format->streams[stream_index];

    session.codec = avcodec_alloc_context3(decoder);
    if (session.codec == nullptr) {
        error = "video decoder could not be allocated";
        return false;
    }
    if (avcodec_parameters_to_context(session.codec, stream->codecpar) < 0) {
        error = "video decoder parameters could not be applied";
        return false;
    }
    code = avcodec_open2(session.codec, decoder, nullptr);
    if (code < 0) {
        error = "video decoder could not be opened: " + ffmpeg_error(code);
        return false;
    }

    const int source_w = session.codec->width;
    const int source_h = session.codec->height;
    if (source_w <= 0 || source_h <= 0 || source_w > kMaxSourceSide ||
        source_h > kMaxSourceSide) {
        error = "video sticker dimensions are outside the sticker envelope";
        return false;
    }

    // Duration comes from the container. A sticker that does not declare one is
    // not something to guess about: the cache needs a real length to sample.
    const double seconds =
        stream->duration > 0 && stream->time_base.den > 0
            ? static_cast<double>(stream->duration) * stream->time_base.num /
                  stream->time_base.den
            : (session.format->duration > 0
                   ? static_cast<double>(session.format->duration) / AV_TIME_BASE
                   : 0.0);
    if (!std::isfinite(seconds) || seconds <= 0.0 ||
        seconds > kMaxDurationSeconds) {
        error = "video sticker length is outside the sticker envelope (" +
                std::to_string(seconds) + "s)";
        return false;
    }
    const double loop_seconds = std::min(seconds, kLoopSeconds);

    double frames = stream->nb_frames > 0
                        ? static_cast<double>(stream->nb_frames)
                        : 0.0;
    if (frames <= 0.0) {
        const AVRational rate = stream->avg_frame_rate;
        if (rate.den > 0 && rate.num > 0) {
            frames = loop_seconds * rate.num / rate.den;
        }
    }
    if (!std::isfinite(frames) || frames <= 0.0 || frames > kMaxFrames) {
        // Not fatal in itself: the cache only needs a frame count to map
        // samples onto, and a sane default beats refusing to play.
        frames = loop_seconds * 30.0;
    }

    info.width = source_w;
    info.height = source_h;
    info.duration_seconds = static_cast<float>(loop_seconds);
    info.total_frames = static_cast<float>(frames);

    if (!cache.initialize(info.total_frames, info.duration_seconds, side)) {
        error = "frame cache declined this video sticker (" +
                std::to_string(info.total_frames) + " frames, " +
                std::to_string(info.duration_seconds) + "s, side " +
                std::to_string(side) + ")";
        return false;
    }

    session.frame = av_frame_alloc();
    session.rgba = av_frame_alloc();
    session.packet = av_packet_alloc();
    if (session.frame == nullptr || session.rgba == nullptr ||
        session.packet == nullptr) {
        error = "video decode buffers could not be allocated";
        return false;
    }

    // ABGR, not RGBA. ffmpeg names these by **byte order**, so its
    // AV_PIX_FMT_RGBA is 0xAABBGGRR once read back as a little-endian word —
    // while the texture path here wants 0xRRGGBBAA, which is bytes A,B,G,R.
    // Getting this backwards produces a picture with the colours swapped and
    // nothing that looks like an error.
    constexpr AVPixelFormat kTarget = AV_PIX_FMT_ABGR;
    const int buffer_size = av_image_get_buffer_size(kTarget, side, side, 1);
    if (buffer_size <= 0) {
        error = "video frame buffer size is invalid";
        return false;
    }
    session.rgba_buffer.assign(static_cast<std::size_t>(buffer_size), 0);
    if (av_image_fill_arrays(session.rgba->data, session.rgba->linesize,
                             session.rgba_buffer.data(), kTarget, side, side,
                             1) < 0) {
        error = "video frame buffer could not be bound";
        return false;
    }

    session.scaler =
        sws_getContext(source_w, source_h, session.codec->pix_fmt, side, side,
                       kTarget, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (session.scaler == nullptr) {
        error = "video scaler could not be created";
        return false;
    }

    // One pass, front to back, putting each decoded frame into whichever sample
    // of the loop it lands on. Samples the pass never reaches simply stay
    // empty, and the cache reports itself incomplete rather than wrong.
    int decoded = 0;
    bool sent_eof = false;
    while (decoded < kMaxDecodedFrames && !cache.complete()) {
        if (!sent_eof) {
            const int read = av_read_frame(session.format, session.packet);
            if (read < 0) {
                // Flush: frames can still be waiting inside the decoder.
                avcodec_send_packet(session.codec, nullptr);
                sent_eof = true;
            } else {
                if (session.packet->stream_index != stream_index) {
                    av_packet_unref(session.packet);
                    continue;
                }
                const int sent =
                    avcodec_send_packet(session.codec, session.packet);
                av_packet_unref(session.packet);
                if (sent < 0 && sent != AVERROR(EAGAIN)) break;
            }
        }

        bool drained = false;
        while (!drained) {
            const int got = avcodec_receive_frame(session.codec, session.frame);
            if (got == AVERROR(EAGAIN)) break;
            if (got < 0) {   // AVERROR_EOF, or a real failure
                drained = true;
                break;
            }
            ++decoded;

            // Where this frame sits in the loop, by its own timestamp rather
            // than by counting: a video sticker need not have a constant frame
            // rate, and counting would drift.
            const std::int64_t stamp = session.frame->best_effort_timestamp !=
                                               AV_NOPTS_VALUE
                                           ? session.frame->best_effort_timestamp
                                           : session.frame->pts;
            double position = 0.0;
            if (stamp != AV_NOPTS_VALUE && stream->time_base.den > 0) {
                position = static_cast<double>(stamp) * stream->time_base.num /
                           stream->time_base.den;
            }
            const auto elapsed_ms = static_cast<std::uint64_t>(
                std::max(0.0, position) * 1000.0);
            const unsigned sample = cache.sample(elapsed_ms);

            if (!cache.has(sample)) {
                sws_scale(session.scaler, session.frame->data,
                          session.frame->linesize, 0, source_h,
                          session.rgba->data, session.rgba->linesize);
                cache.put(sample, reinterpret_cast<const std::uint32_t*>(
                                      session.rgba_buffer.data()));
                // The cache hands itself back under allocation pressure, and
                // there is no point decoding the rest into nothing.
                if (!cache.enabled()) {
                    error = "frame cache ran out of memory";
                    return false;
                }
            }
            av_frame_unref(session.frame);
        }
        if (sent_eof && drained) break;
    }

    if (cache.populated() == 0) {
        error = "video sticker produced no frames";
        return false;
    }
    return true;
}

}  // namespace sporegram::ui::webm
