#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/platform/slow_trace.hpp"

#include <3ds.h>
#include "tg3ds/ui/audio_decoder.hpp"
#include "tg3ds/ui/media_format.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace tg3ds::ui {
namespace {

constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kSamplesPerBuffer = 4800;  // 100 ms at Opus' native rate
constexpr std::size_t kBufferCount = 3;

struct Player {
    bool initialized = false;
    bool active = false;
    bool eof = false;
    AudioDecoder decoder;
    std::string path;
    std::string error;
    std::string error_path;
    std::uint32_t init_result = 0;
    std::array<ndspWaveBuf, kBufferCount> wave_buffers{};
    std::int16_t* pcm = nullptr;

    void release_stream() {
        decoder.close();
        path.clear();
        active = false;
        eof = false;
    }

    void stop() {
        if (!initialized) {
            release_stream();
            return;
        }
        // A channel reset also discards the sample rate/format configured in
        // init_audio_player().  Clearing the queued buffers is enough here and
        // keeps the channel ready for the next preview or message.
        ndspChnWaveBufClear(0);
        release_stream();
        for (ndspWaveBuf& buffer : wave_buffers) buffer = {};
    }

    bool fill(ndspWaveBuf& buffer) {
        platform::ScopedSlowTrace timing("audio-refill");
        int total_samples = 0;
        while (total_samples < kSamplesPerBuffer) {
            std::int16_t* destination =
                buffer.data_pcm16 + total_samples * kChannels;
            const int capacity = kSamplesPerBuffer - total_samples;
            const int decoded = decoder.read_stereo(destination, capacity, error);
            if (decoded < 0) {
                eof = true;
                return false;
            }
            if (decoded == 0) {
                eof = true;
                break;
            }
            total_samples += decoded;
        }
        if (total_samples == 0) return false;
        buffer.nsamples = static_cast<u32>(total_samples);
        buffer.status = NDSP_WBUF_FREE;
        DSP_FlushDataCache(buffer.data_pcm16,
                           static_cast<u32>(total_samples * kChannels *
                                            static_cast<int>(sizeof(std::int16_t))));
        ndspChnWaveBufAdd(0, &buffer);
        return true;
    }

    void pump() {
        if (!initialized || !active) return;
        for (ndspWaveBuf& buffer : wave_buffers) {
            if (buffer.status != NDSP_WBUF_DONE || eof) continue;
            (void)fill(buffer);
        }
        if (!eof) return;
        for (const ndspWaveBuf& buffer : wave_buffers) {
            if (buffer.status != NDSP_WBUF_DONE) return;
        }
        stop();
    }

    bool play(const std::string& next_path) {
        error.clear();
        error_path = next_path;
        if (!initialized) {
            error = "Audio playback is unavailable";
            return false;
        }
        if (next_path.empty()) {
            error = "Voice message is missing";
            return false;
        }
        if (active && path == next_path) {
            stop();
            return true;
        }
        stop();

        if (!decoder.open(next_path, error)) return false;
        ndspChnSetRate(0, static_cast<float>(decoder.sample_rate()));
        path = next_path;
        active = true;
        eof = false;
        for (std::size_t index = 0; index < kBufferCount; ++index) {
            wave_buffers[index] = {};
            wave_buffers[index].data_pcm16 =
                pcm + index * kSamplesPerBuffer * kChannels;
            wave_buffers[index].status = NDSP_WBUF_DONE;
        }
        ndspChnSetPaused(0, false);
        pump();
        if (!active && error.empty()) {
            error = "Voice message could not be played";
        }
        return active;
    }
};

Player g_player;

s64 hle_emulator_id() {
    // Citra/Azahar expose a dedicated GetSystemInfo value to homebrew. Their
    // HLE audio core ignores the DSP program bytes, so provide a stable byte
    // directly instead of depending on libctru's filesystem loader. This also
    // avoids the malloc(0) edge case in the documented zero-byte marker flow.
    // A real console leaves emulator_id at zero and continues through the
    // normal dspfirm.cdc/hb:ndsp path.
    s64 emulator_id = 0;
    (void)svcGetSystemInfo(&emulator_id, 0x20000, 0);
    return emulator_id;
}

void use_hle_emulator_component(s64 emulator_id) {
    if (emulator_id != 1 && emulator_id != 2) return;
    static const std::uint8_t hle_marker = 0;
    ndspUseComponent(&hle_marker, 1, 0xFF, 0xFF);
}

void log_audio_init(s64 emulator_id, Result result) {
    char line[80] = {};
    const int length = std::snprintf(
        line, sizeof(line), "[Telegram3DS] audio emulator=%lld result=0x%08lx",
        static_cast<long long>(emulator_id),
        static_cast<unsigned long>(static_cast<std::uint32_t>(result)));
    if (length > 0) {
        svcOutputDebugString(line, static_cast<s32>(std::strlen(line)));
        std::ofstream output(
            "sdmc:/3ds/telegram-3ds/audio-init.log",
            std::ios::binary | std::ios::trunc);
        if (output) output.write(line, length);
    }
}

}  // namespace

bool init_audio_player() {
    if (g_player.initialized) return true;
    const s64 emulator_id = hle_emulator_id();
    use_hle_emulator_component(emulator_id);
    const Result result = ndspInit();
    log_audio_init(emulator_id, result);
    g_player.init_result = static_cast<std::uint32_t>(result);
    if (R_FAILED(result)) {
        g_player.error = "Sound setup is missing";
        return false;
    }
    ndspChnReset(0);
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnSetInterp(0, NDSP_INTERP_POLYPHASE);
    ndspChnSetRate(0, static_cast<float>(kSampleRate));
    ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
    float mix[12] = {};
    mix[0] = 1.0f;
    mix[1] = 1.0f;
    ndspChnSetMix(0, mix);
    const std::size_t samples =
        kBufferCount * static_cast<std::size_t>(kSamplesPerBuffer) * kChannels;
    g_player.pcm = static_cast<std::int16_t*>(
        linearAlloc(samples * sizeof(std::int16_t)));
    if (g_player.pcm == nullptr) {
        g_player.error = "Not enough memory for audio playback";
        ndspExit();
        return false;
    }
    g_player.error.clear();
    g_player.initialized = true;
    return true;
}

void pump_audio_player() { g_player.pump(); }

bool audio_file_available(const std::string& path) {
    return inspect_media_file(path).available;
}

bool toggle_audio_player(const std::string& path) { return g_player.play(path); }

const std::string& audio_player_last_error() { return g_player.error; }

const std::string& audio_player_error_for(const std::string& path) {
    static const std::string empty;
    return !path.empty() && path == g_player.error_path ? g_player.error : empty;
}

std::uint32_t audio_player_init_result() { return g_player.init_result; }

bool audio_player_is_playing(const std::string& path) {
    return g_player.active && !path.empty() && g_player.path == path;
}

float audio_player_progress(const std::string& path) {
    return audio_player_is_playing(path) ? g_player.decoder.progress() : 0.0f;
}

void stop_audio_player() { g_player.stop(); }

void shutdown_audio_player() {
    if (!g_player.initialized) return;
    g_player.stop();
    ndspChnReset(0);
    if (g_player.pcm != nullptr) {
        linearFree(g_player.pcm);
        g_player.pcm = nullptr;
    }
    g_player.initialized = false;
    ndspExit();
}

}  // namespace tg3ds::ui
