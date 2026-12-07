#include "video.hpp"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include "draw.hpp"
#include "sound.hpp"
#include "tg3ds/platform/network.hpp"

namespace sporegram::ui::video {
namespace {

namespace d = sporegram::draw;

// The console's own clock. `SDL_GetTicks64` advances at about a thirtieth of
// wall time here — the same trap the sticker players hit — so every timing
// decision below goes through this instead.
std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(
        tg3ds::platform::monotonic_time_microseconds() / 1000);
}

// The shared device's format; swresample converts whatever the file carries
// into it. **Not opened here**: `sound` owns the console's one output device,
// and a player that closed it to open its own lost a race with itself — the
// first clip after start-up found it still busy.
const int kAudioRate = sound::rate();
const int kAudioChannels = sound::channels();

// How far ahead of the clock a decoded frame may be before decoding stops for
// this frame. Without a ceiling a fast file decodes itself into memory as fast
// as the disk allows.
constexpr double kMaxLeadSeconds = 0.10;

// How many video frames may be decoded in one call. A file that cannot keep up
// must not take the whole frame trying: a dropped frame is invisible, a
// dropped *frame of the interface* is not.
constexpr int kMaxDecodesPerFrame = 3;

struct State {
    AVFormatContext* format = nullptr;
    AVCodecContext* video = nullptr;
    AVCodecContext* audio = nullptr;
    SwsContext* scaler = nullptr;
    SwrContext* resampler = nullptr;
    int video_stream = -1;
    int audio_stream = -1;

    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    // Video packets the decoder would not take yet. Its input queue fills
    // while the audio is being topped up — sixty-four packets can go in
    // before a single frame is drawn — and a packet dropped there is a
    // reference frame the rest of the group of pictures is built on. That is
    // what the blocks and smears were: not scaling, not dropped frames, but
    // lost packets.
    std::deque<AVPacket*> backlog;
    std::uint32_t lost = 0;

    SDL_Texture* texture = nullptr;
    int width = 0;
    int height = 0;
    // What the scaler produces and the texture holds, which is **not** the
    // frame's own size. Converting 720p to RGBA and uploading 3.7 MB every
    // frame, only for SDL to shrink it to a third of the screen, is where the
    // time went: the decode was never the whole cost.
    int out_width = 0;
    int out_height = 0;

    // Whether this file has an audio track being queued to the shared device.
    bool audio_active = false;

    bool open = false;
    bool paused = false;
    bool ended = false;
    // A clip in a chat repeats, as it does in every other client. A voice
    // message does not: it is speech, and speech that starts again by itself
    // is speech nobody can leave alone.
    bool loop = true;
    // Where playback believes it is, in seconds, and the wall clock that was
    // true at. With audio the position comes from what the device has left to
    // play, which is the only clock the ear checks.
    double position = 0.0;
    double duration = 0.0;
    std::uint64_t started_ms = 0;
    double started_at = 0.0;
    // Bytes handed to SDL, so the audio clock can be derived from what is
    // still queued rather than from when it was queued.
    std::uint64_t audio_written = 0;

    std::string note;
    int dropped = 0;
    // What each shown frame costs, in microseconds, averaged over the last
    // few. Scaling and uploading were guessed at once already; this is so the
    // next answer comes from the console rather than from reasoning.
    std::uint64_t scale_us = 0;
    std::uint64_t decode_us = 0;
    int measured = 0;
    int shown = 0;
    // A decoded frame waiting for its presentation time. Holding it is what
    // keeps the picture in step with the sound.
    bool has_pending = false;
    double pending_pts = 0.0;
};

State g;

std::string ffmpeg_error(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(code, text, sizeof(text));
    return text;
}

void release() {
    if (g.audio_active) {
        // The stream goes back to the notification tone, and anything still
        // queued belongs to a film that is no longer playing.
        sound::clear_queue();
        sound::pause(false);
        sound::set_exclusive(false);
        g.audio_active = false;
    }
    if (g.texture != nullptr) {
        SDL_DestroyTexture(g.texture);
        g.texture = nullptr;
    }
    if (g.scaler != nullptr) {
        sws_freeContext(g.scaler);
        g.scaler = nullptr;
    }
    if (g.resampler != nullptr) {
        swr_free(&g.resampler);
    }
    while (!g.backlog.empty()) {
        AVPacket* packet = g.backlog.front();
        av_packet_free(&packet);
        g.backlog.pop_front();
    }
    g.lost = 0;
    if (g.frame != nullptr) av_frame_free(&g.frame);
    if (g.packet != nullptr) av_packet_free(&g.packet);
    if (g.video != nullptr) avcodec_free_context(&g.video);
    if (g.audio != nullptr) avcodec_free_context(&g.audio);
    if (g.format != nullptr) avformat_close_input(&g.format);
    g.video_stream = -1;
    g.audio_stream = -1;
    g.width = 0;
    g.height = 0;
    g.out_width = 0;
    g.out_height = 0;
    g.open = false;
    g.paused = false;
    g.ended = false;
    g.position = 0.0;
    g.duration = 0.0;
    g.audio_written = 0;
    g.dropped = 0;
    g.audio_active = false;
    g.has_pending = false;
    g.pending_pts = 0.0;
}

// Opens one decoder for a stream. Multi-threaded on purpose: software H.264 at
// 720p on one core of this console does not reach real time, and on three it
// does.
AVCodecContext* open_decoder(AVStream* stream, std::string& error) {
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (codec == nullptr) {
        error = "no decoder for this stream";
        return nullptr;
    }
    AVCodecContext* context = avcodec_alloc_context3(codec);
    if (context == nullptr) {
        error = "out of memory for the decoder";
        return nullptr;
    }
    if (avcodec_parameters_to_context(context, stream->codecpar) < 0) {
        avcodec_free_context(&context);
        error = "stream parameters rejected";
        return nullptr;
    }
    context->thread_count = 3;
    context->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    const int rc = avcodec_open2(context, codec, nullptr);
    if (rc < 0) {
        avcodec_free_context(&context);
        error = ffmpeg_error(rc);
        return nullptr;
    }
    return context;
}

// Seconds of audio still sitting in SDL's queue. The playhead is what has been
// written minus what has not been heard yet.
double queued_audio_seconds() {
    if (!g.audio_active) return 0.0;
    const double bytes = static_cast<double>(sound::queued_bytes());
    return bytes / (kAudioRate * kAudioChannels * 2.0);
}

double clock_seconds() {
    if (g.paused) return g.position;
    if (g.audio_stream >= 0 && g.audio_active) {
        const double written =
            static_cast<double>(g.audio_written) /
            (kAudioRate * kAudioChannels * 2.0);
        return std::max(0.0, g.started_at + written - queued_audio_seconds());
    }
    return g.started_at +
           static_cast<double>(now_ms() - g.started_ms) / 1000.0;
}

// Sets up the scaler, the destination frame and the texture for one output
// size. Called once at open and again only when the box the video is drawn in
// changes size — which is a screen change, not something that happens per
// frame.
bool ensure_output(int width, int height) {
    if (g.video == nullptr) return false;
    // Never larger than the frame itself: enlarging in the scaler costs real
    // time, and SDL enlarges for free on the way to the screen.
    width = std::max(16, std::min(width, g.width));
    height = std::max(16, std::min(height, g.height));
    // In steps of sixteen, so a box that changes by a pixel does not rebuild
    // the whole chain.
    width &= ~15;
    height &= ~15;
    if (width <= 0) width = 16;
    if (height <= 0) height = 16;
    if (width == g.out_width && height == g.out_height && g.scaler != nullptr) {
        return true;
    }

    // Area averaging when shrinking, bilinear when the size is unchanged:
    // sampling two of every five pixels is what makes a downscale look like a
    // photograph of a screen.
    const bool shrinking = width < g.width || height < g.height;
    SwsContext* scaler = sws_getContext(
        g.width, g.height, g.video->pix_fmt, width, height, AV_PIX_FMT_ABGR,
        shrinking ? SWS_AREA : SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (scaler == nullptr) return false;
    if (g.scaler != nullptr) sws_freeContext(g.scaler);
    g.scaler = scaler;
    if (g.texture != nullptr) {
        SDL_DestroyTexture(g.texture);
        g.texture = nullptr;
    }
    g.out_width = width;
    g.out_height = height;
    return true;
}

// Converts the decoded frame **into the texture's own memory**. The frame used
// to be scaled into a buffer of ours and then handed to `SDL_UpdateTexture`,
// which is a second full copy and, on a texture the GPU may still be reading,
// a wait for it to finish — seven to eighteen milliseconds of one, by this
// player's own measurement. Locking writes into the staging buffer directly.
bool present() {
    SDL_Renderer* renderer = d::renderer();
    if (renderer == nullptr || g.scaler == nullptr) return false;
    if (g.texture == nullptr) {
        g.texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888,
                                      SDL_TEXTUREACCESS_STREAMING,
                                      g.out_width, g.out_height);
        if (g.texture == nullptr) return false;
        SDL_SetTextureBlendMode(g.texture, SDL_BLENDMODE_NONE);
    }
    void* pixels = nullptr;
    int pitch = 0;
    if (SDL_LockTexture(g.texture, nullptr, &pixels, &pitch) != 0) return false;
    std::uint8_t* destination[4] = {static_cast<std::uint8_t*>(pixels), nullptr,
                                    nullptr, nullptr};
    int lines[4] = {pitch, 0, 0, 0};
    sws_scale(g.scaler, g.frame->data, g.frame->linesize, 0, g.video->height,
              destination, lines);
    SDL_UnlockTexture(g.texture);
    return true;
}

void play_audio(AVFrame* frame) {
    if (g.resampler == nullptr || !g.audio_active) return;
    // Enough room for the worst case: the output rate over the input rate,
    // plus the resampler's own delay.
    const int max_samples = static_cast<int>(
        av_rescale_rnd(swr_get_delay(g.resampler, g.audio->sample_rate) +
                           frame->nb_samples,
                       kAudioRate, g.audio->sample_rate, AV_ROUND_UP));
    std::vector<std::uint8_t> out(static_cast<std::size_t>(max_samples) *
                                  kAudioChannels * 2);
    std::uint8_t* planes[1] = {out.data()};
    const int converted =
        swr_convert(g.resampler, planes, max_samples,
                    const_cast<const std::uint8_t**>(frame->data),
                    frame->nb_samples);
    if (converted <= 0) return;
    const std::size_t bytes =
        static_cast<std::size_t>(converted) * kAudioChannels * 2;
    sound::queue_pcm(out.data(), static_cast<std::uint32_t>(bytes));
    g.audio_written += bytes;
}

// Reads and decodes until a video frame at or past the clock is on the
// texture, the lead is enough, or the budget runs out.
// Restarts from the beginning without closing anything. The file, the
// decoders and the device stay as they are — only the read position and the
// clocks go back.
void rewind_to_start() {
    if (av_seek_frame(g.format, -1, 0, AVSEEK_FLAG_BACKWARD) < 0) {
        g.ended = true;
        g.note = "playback finished";
        return;
    }
    if (g.video != nullptr) avcodec_flush_buffers(g.video);
    if (g.audio != nullptr) avcodec_flush_buffers(g.audio);
    // Packets from before the jump name reference frames that no longer
    // exist.
    while (!g.backlog.empty()) {
        AVPacket* stale = g.backlog.front();
        av_packet_free(&stale);
        g.backlog.pop_front();
    }
    // The audio clock counts bytes written, so it has to start counting again
    // from zero or the next loop would believe it was already minutes in.
    sound::clear_queue();
    g.audio_written = 0;
    g.started_at = 0.0;
    g.started_ms = now_ms();
    g.position = 0.0;
    g.has_pending = false;
    g.pending_pts = 0.0;
}

// Reads packets and hands them to whichever decoder they belong to. Both the
// waiting path and the decoding path go through this: audio is fed **only**
// from here, and a path that returns without reading starves it — which stalls
// the audio clock, which is what the video is waiting on. That deadlock is
// exactly how held-back frames stopped playback altogether.
//
// Returns false at end of file.
// Hands the decoder as much of the backlog as it will take, oldest first.
// Order matters: a packet sent ahead of one already waiting is a packet the
// decoder cannot use.
void flush_backlog() {
    while (!g.backlog.empty()) {
        AVPacket* packet = g.backlog.front();
        const int rc = avcodec_send_packet(g.video, packet);
        if (rc == AVERROR(EAGAIN)) return;
        av_packet_free(&packet);
        g.backlog.pop_front();
    }
}

bool read_more(int packets) {
    for (int i = 0; i < packets; ++i) {
        const int rc = av_read_frame(g.format, g.packet);
        if (rc < 0) return false;
        if (g.packet->stream_index == g.video_stream) {
            flush_backlog();
            const int sent = g.backlog.empty()
                                 ? avcodec_send_packet(g.video, g.packet)
                                 : AVERROR(EAGAIN);
            if (sent == AVERROR(EAGAIN)) {
                // The decoder is full. Kept, not dropped — this is the whole
                // fix. Sixty-four packets is seconds of video; past that the
                // decoder is not merely busy but stuck, and saying so beats
                // filling memory.
                if (g.backlog.size() < 64) {
                    AVPacket* copy = av_packet_clone(g.packet);
                    if (copy != nullptr) g.backlog.push_back(copy);
                } else {
                    ++g.lost;
                }
            }
        } else if (g.packet->stream_index == g.audio_stream &&
                   g.audio != nullptr) {
            if (avcodec_send_packet(g.audio, g.packet) == 0) {
                AVFrame* audio_frame = av_frame_alloc();
                while (audio_frame != nullptr &&
                       avcodec_receive_frame(g.audio, audio_frame) == 0) {
                    play_audio(audio_frame);
                    av_frame_unref(audio_frame);
                }
                if (audio_frame != nullptr) av_frame_free(&audio_frame);
            }
        }
        av_packet_unref(g.packet);
    }
    return true;
}

// Keeps the device ahead of the ear. A third of a second: short enough that a
// seek is not heard late, long enough that a slow frame does not empty it.
constexpr double kAudioTargetSeconds = 0.35;

std::uint64_t now_us() {
    return static_cast<std::uint64_t>(
        tg3ds::platform::monotonic_time_microseconds());
}

// One shown frame's cost, and the line that reports it. Rewritten every
// half-second or so rather than every frame: the note is read by eye.
void record_scale(std::uint64_t spent) {
    g.scale_us += spent;
    ++g.measured;
    ++g.shown;
    if (g.measured < 15) return;
    const std::uint64_t average = g.scale_us / static_cast<std::uint64_t>(g.measured);
    g.scale_us = 0;
    g.measured = 0;
    char line[128] = {};
    std::snprintf(line, sizeof(line),
                  "%d×%d → %d×%d · пропущено %d · потеряно %u · кадр %llu.%llu мс",
                  g.width, g.height, g.out_width, g.out_height, g.dropped,
                  g.lost,
                  static_cast<unsigned long long>(average / 1000),
                  static_cast<unsigned long long>((average % 1000) / 100));
    g.note = line;
}

// What end of file means depends on what is playing: a clip starts again, a
// voice message stops and lets the device finish what it already has.
void reached_end() {
    if (g.loop) {
        rewind_to_start();
        return;
    }
    g.ended = true;
}

void pump() {
    if (!g.open || g.paused || g.ended) return;

    // Whatever else happens this frame, the sound keeps flowing. Sixteen
    // packets is a bounded amount of work and far more than a frame's worth.
    if (g.video != nullptr) flush_backlog();
    if (g.audio_stream >= 0 && g.audio_active) {
        int guard = 0;
        // …and not past the point where the video decoder has stopped
        // accepting: reading further only grows the backlog.
        while (queued_audio_seconds() < kAudioTargetSeconds && guard++ < 16 &&
               g.backlog.size() < 32) {
            if (!read_more(4)) {
                reached_end();
                return;
            }
        }
    }

    // A file with no picture at all — a voice message, a music file. There is
    // nothing to pace against: the audio above is the whole of playback, and
    // the position is simply where the device has got to.
    if (g.video == nullptr) {
        g.position = clock_seconds();
        return;
    }

    // A frame already decoded and waiting for its moment. **This** is what
    // keeps the picture with the sound: a frame shown the instant it was
    // decoded put the video up to a tenth of a second ahead of the audio,
    // which is heard as the audio lagging.
    if (g.has_pending) {
        if (g.pending_pts > clock_seconds()) return;
        const std::uint64_t before = now_us();
        (void)present();
        record_scale(now_us() - before);
        g.position = g.pending_pts;
        g.has_pending = false;
    }

    for (int decoded = 0; decoded < kMaxDecodesPerFrame;) {
        const double clock = clock_seconds();

        int rc = avcodec_receive_frame(g.video, g.frame);
        if (rc == 0) {
            const double pts =
                g.frame->best_effort_timestamp == AV_NOPTS_VALUE
                    ? clock
                    : g.frame->best_effort_timestamp *
                          av_q2d(g.format->streams[g.video_stream]->time_base);
            // Late by more than half a second: dropped, because catching up is
            // the point. Anything else is held until its own time comes.
            if (pts + 0.5 < clock) {
                ++g.dropped;
                ++decoded;
                continue;
            }
            if (pts > clock) {
                g.has_pending = true;
                g.pending_pts = pts;
                return;
            }
            const std::uint64_t before = now_us();
            (void)present();
            record_scale(now_us() - before);
            g.position = pts;
            ++decoded;
            continue;
        }
        if (rc != AVERROR(EAGAIN) && rc != AVERROR_EOF) {
            g.note = "decode failed: " + ffmpeg_error(rc);
            g.ended = true;
            return;
        }

        if (!read_more(4)) {
            // End of file. Flush what the decoder still holds, then either
            // start again or stop, depending on what this is.
            avcodec_send_packet(g.video, nullptr);
            if (avcodec_receive_frame(g.video, g.frame) == 0) continue;
            reached_end();
            return;
        }
    }
}

}  // namespace

bool open(const std::string& path, std::string& error, bool loop) {
    close();
    g.loop = loop;

    // `sdmc:` reads as a URL scheme to avformat, exactly as it does for the
    // sticker decoder — the `file:` prefix is what stops it being treated as
    // a protocol that does not exist.
    const std::string url = "file:" + path;
    int rc = avformat_open_input(&g.format, url.c_str(), nullptr, nullptr);
    if (rc < 0) {
        error = ffmpeg_error(rc);
        release();
        return false;
    }
    rc = avformat_find_stream_info(g.format, nullptr);
    if (rc < 0) {
        error = ffmpeg_error(rc);
        release();
        return false;
    }

    g.video_stream =
        av_find_best_stream(g.format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    g.audio_stream =
        av_find_best_stream(g.format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    // A voice message has no picture, and refusing it for that was the reason
    // this player could not be used for one. Neither stream is the only case
    // that is actually unplayable.
    if (g.video_stream < 0 && g.audio_stream < 0) {
        error = "no playable stream";
        release();
        return false;
    }

    g.packet = av_packet_alloc();
    g.frame = av_frame_alloc();
    if (g.packet == nullptr || g.frame == nullptr) {
        error = "out of memory";
        release();
        return false;
    }

    if (g.video_stream >= 0) {
        g.video = open_decoder(g.format->streams[g.video_stream], error);
        if (g.video == nullptr) {
            release();
            return false;
        }
        g.width = g.video->width;
        g.height = g.video->height;
        if (g.width <= 0 || g.height <= 0 || g.width > 1920 ||
            g.height > 1920) {
            error = "unsupported frame size";
            release();
            return false;
        }

        // RGBA8888 in SDL's byte order, which is what every other picture in
        // this interface is already in. The size starts at the console's own
        // screen rather than the frame's: a 720p clip drawn into a panel is
        // converted and uploaded at the size it is actually shown, and the
        // first `draw` narrows it further to whatever box it is given.
        const int screen_w = static_cast<int>(d::width() * d::scale());
        const int screen_h = static_cast<int>(d::height() * d::scale());
        if (!ensure_output(std::min(g.width, std::max(160, screen_w)),
                           std::min(g.height, std::max(160, screen_h)))) {
            error = "out of memory";
            release();
            return false;
        }
    }

    // Audio is optional: a clip without it plays, and a clip whose audio this
    // console cannot open plays silently rather than not at all.
    if (g.audio_stream >= 0) {
        std::string audio_error;
        g.audio = open_decoder(g.format->streams[g.audio_stream], audio_error);
        if (g.audio != nullptr) {
            AVChannelLayout out_layout;
            av_channel_layout_default(&out_layout, kAudioChannels);
            if (swr_alloc_set_opts2(&g.resampler, &out_layout,
                                    AV_SAMPLE_FMT_S16, kAudioRate,
                                    &g.audio->ch_layout, g.audio->sample_fmt,
                                    g.audio->sample_rate, 0, nullptr) < 0 ||
                swr_init(g.resampler) < 0) {
                swr_free(&g.resampler);
                avcodec_free_context(&g.audio);
            }
            av_channel_layout_uninit(&out_layout);
        }
        if (g.audio != nullptr) {
            // The stream is taken, not opened: `sound` owns the device, and
            // nothing here can fail for want of it. Exclusive so a
            // notification tone is not appended into the middle of a film.
            sound::set_exclusive(true);
            sound::pause(false);
            g.audio_active = true;
        } else {
            // Silent rather than broken, and the note says so — unless there
            // is no picture either, in which case a silent file is nothing at
            // all and the reason is the whole answer.
            g.audio_stream = -1;
            if (g.video_stream < 0) {
                error = audio_error.empty() ? "this sound cannot be decoded"
                                            : audio_error;
                release();
                return false;
            }
        }
    }

    g.duration = g.format->duration > 0
                     ? static_cast<double>(g.format->duration) / AV_TIME_BASE
                     : 0.0;
    g.open = true;
    g.started_ms = now_ms();
    g.started_at = 0.0;
    g.note = g.video_stream >= 0
                 ? std::to_string(g.width) + "×" + std::to_string(g.height) +
                       (g.audio_stream >= 0 ? "" : " · без звука")
                 : std::string{"звук"};
    error.clear();
    return true;
}

void close() {
    // release() hands the stream back; nothing else here owns anything.
    release();
    g.note.clear();
}

bool active() { return g.open; }
bool has_picture() { return g.open && g.video != nullptr; }
// Played to the end, with the device's own buffer emptied. A caller that
// closes on `ended` alone cuts off the last third of a second.
bool finished() {
    return g.open && g.ended &&
           (!g.audio_active || sound::queued_bytes() == 0);
}
bool paused() { return g.paused; }
double position() { return g.position; }
double duration() { return g.duration; }
const std::string& note() { return g.note; }

void toggle_pause() {
    if (!g.open) return;
    if (!g.paused) {
        // Freeze the clock where it is, and stop the device so the queue is
        // not played out under a paused picture.
        g.position = clock_seconds();
        g.paused = true;
        if (g.audio_active) sound::pause(true);
        return;
    }
    g.paused = false;
    g.started_ms = now_ms();
    g.started_at = g.position;
    if (g.audio_active) sound::pause(false);
}

void seek(double delta_seconds) {
    if (!g.open) return;
    double target = clock_seconds() + delta_seconds;
    if (target < 0.0) target = 0.0;
    if (g.duration > 0.0 && target > g.duration - 0.5) {
        target = std::max(0.0, g.duration - 0.5);
    }
    const auto stamp = static_cast<std::int64_t>(target * AV_TIME_BASE);
    if (av_seek_frame(g.format, -1, stamp, AVSEEK_FLAG_BACKWARD) < 0) {
        g.note = "seek failed";
        return;
    }
    if (g.video != nullptr) avcodec_flush_buffers(g.video);
    if (g.audio != nullptr) avcodec_flush_buffers(g.audio);
    // Packets from before the jump name reference frames that no longer
    // exist.
    while (!g.backlog.empty()) {
        AVPacket* stale = g.backlog.front();
        av_packet_free(&stale);
        g.backlog.pop_front();
    }
    sound::clear_queue();
    // The audio clock is derived from what has been written, so it has to be
    // rebased on the new position rather than carried across the seek.
    g.audio_written = 0;
    g.started_at = target;
    g.started_ms = now_ms();
    g.position = target;
    g.ended = false;
    g.has_pending = false;
    g.pending_pts = 0.0;
}

void advance() {
    if (!g.open) return;
    pump();
}

bool draw(float x, float y, float width, float height) {
    if (!g.open) return false;
    // The box decides how much of the frame is worth converting. Done before
    // `pump` so the frame decoded this call is already the right size.
    if (g.video != nullptr && width > 0.0f && height > 0.0f) {
        const float unit = d::scale();
        const float aspect_source =
            static_cast<float>(g.width) / static_cast<float>(std::max(1, g.height));
        float box_w = width;
        float box_h = width / aspect_source;
        if (box_h > height) {
            box_h = height;
            box_w = height * aspect_source;
        }
        (void)ensure_output(static_cast<int>(box_w * unit),
                            static_cast<int>(box_h * unit));
    }
    pump();
    if (g.texture == nullptr) return false;

    const float unit = d::scale();
    const float aspect =
        static_cast<float>(g.width) / static_cast<float>(std::max(1, g.height));
    float drawn_w = width;
    float drawn_h = width / aspect;
    if (drawn_h > height) {
        drawn_h = height;
        drawn_w = height * aspect;
    }
    const SDL_FRect destination{(x + (width - drawn_w) / 2.0f) * unit,
                                (y + (height - drawn_h) / 2.0f) * unit,
                                drawn_w * unit, drawn_h * unit};
    return SDL_RenderCopyF(d::renderer(), g.texture, nullptr, &destination) == 0;
}

}  // namespace sporegram::ui::video
