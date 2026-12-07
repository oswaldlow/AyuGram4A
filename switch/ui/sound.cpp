#include "sound.hpp"

#include <SDL2/SDL.h>

#include <cmath>
#include <cstdint>
#include <vector>

namespace sporegram::ui::sound {
namespace {

constexpr int kRate = 48000;
// Stereo, because the video player shares this device and every clip's audio
// resamples to stereo. The tone is written to both channels.
constexpr int kChannels = 2;

// A rising pair: 880 Hz then 1320 Hz, 70 ms each. Short enough not to compete
// with the game the console is running, distinct enough to notice.
constexpr double kFirstHz = 880.0;
constexpr double kSecondHz = 1320.0;
constexpr double kToneSeconds = 0.07;
constexpr double kAmplitude = 0.22;

SDL_AudioDeviceID g_device = 0;
std::vector<std::int16_t> g_samples;
bool g_enabled = true;
bool g_exclusive = false;

// One tone with a raised-cosine envelope on both ends. Without the envelope
// the abrupt start and stop are heard as clicks, which is most of what makes
// a synthesised beep sound cheap.
void append_tone(std::vector<std::int16_t>& out, double hz, double seconds) {
    const auto count = static_cast<std::size_t>(kRate * seconds);
    const auto edge = static_cast<std::size_t>(kRate * 0.008);
    for (std::size_t i = 0; i < count; ++i) {
        const double phase =
            2.0 * M_PI * hz * (static_cast<double>(i) / kRate);
        double gain = kAmplitude;
        if (i < edge) {
            gain *= 0.5 * (1.0 - std::cos(M_PI * static_cast<double>(i) /
                                          static_cast<double>(edge)));
        } else if (i + edge >= count) {
            const std::size_t left = count - i;
            gain *= 0.5 * (1.0 - std::cos(M_PI * static_cast<double>(left) /
                                          static_cast<double>(edge)));
        }
        const double value = std::sin(phase) * gain;
        const auto sample = static_cast<std::int16_t>(value * 32767.0);
        for (int channel = 0; channel < kChannels; ++channel) {
            out.push_back(sample);
        }
    }
}

}  // namespace

bool init() {
    if (g_device != 0) return true;
    // The audio subsystem is not part of SDL_INIT_VIDEO, so it is opened here
    // rather than in the entry point — a sound that fails to start must not
    // take the interface with it.
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return false;

    SDL_AudioSpec want{};
    want.freq = kRate;
    want.format = AUDIO_S16SYS;
    want.channels = kChannels;
    want.samples = 1024;
    want.callback = nullptr;   // queued, not pulled

    g_device = SDL_OpenAudioDevice(nullptr, 0, &want, nullptr, 0);
    if (g_device == 0) return false;

    g_samples.clear();
    append_tone(g_samples, kFirstHz, kToneSeconds);
    append_tone(g_samples, kSecondHz, kToneSeconds);
    SDL_PauseAudioDevice(g_device, 0);
    return true;
}

void shutdown() {
    if (g_device == 0) return;
    SDL_CloseAudioDevice(g_device);
    g_device = 0;
    g_samples.clear();
}

int rate() { return kRate; }
int channels() { return kChannels; }

void queue_pcm(const void* data, std::uint32_t bytes) {
    if (g_device == 0 || data == nullptr || bytes == 0) return;
    SDL_QueueAudio(g_device, data, bytes);
}

std::uint32_t queued_bytes() {
    return g_device == 0 ? 0U : SDL_GetQueuedAudioSize(g_device);
}

void clear_queue() {
    if (g_device != 0) SDL_ClearQueuedAudio(g_device);
}

void pause(bool paused) {
    if (g_device != 0) SDL_PauseAudioDevice(g_device, paused ? 1 : 0);
}

void set_exclusive(bool exclusive) {
    g_exclusive = exclusive;
    // Anything already queued belongs to whoever held it before; a player
    // taking the stream starts from silence.
    if (exclusive) clear_queue();
}

void set_enabled(bool enabled) { g_enabled = enabled; }
bool enabled() { return g_enabled; }

void notify() {
    if (!g_enabled || g_exclusive || g_device == 0 || g_samples.empty()) return;
    // Already sounding: queueing a second copy would stack them into a longer,
    // louder noise rather than repeat the notification.
    if (SDL_GetQueuedAudioSize(g_device) > 0) return;
    SDL_QueueAudio(g_device, g_samples.data(),
                   static_cast<std::uint32_t>(g_samples.size() *
                                              sizeof(std::int16_t)));
}

}  // namespace sporegram::ui::sound
