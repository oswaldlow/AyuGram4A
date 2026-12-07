// Sporegram — the microphone and the earpiece of a call.
//
// Everything else about calls came across unchanged and is platform-neutral:
// the signalling, the Diffie-Hellman exchange and its fingerprint, the relay
// socket, the RTP wire, the jitter buffer, Opus. `CallDevice` was the one piece
// written against 3DS hardware — MIC plus NDSP channel 2 — and off that console
// it was a stub that captured silence and threw playback away. This is the real
// one for this machine.
//
// Two facts shape it:
//
//   * A call works in 16 kHz mono frames of 320 samples — 20 ms. `audin` only
//     ever gives 48 kHz stereo, and the console's one output device is fixed at
//     48 kHz stereo as well. Three is an exact ratio in both directions, so
//     capture averages each group of three (a cheap low-pass, rather than
//     dropping two samples in three and aliasing the result) and playback holds
//     each sample for three.
//
//   * There is **one** output device and `sound` owns it. The 3DS could take a
//     channel of its own for a call; here, taking the device would be the race
//     that already cost a session — so a call queues into the same stream,
//     exclusively, exactly as video does.

#include "tg3ds/calls/device.hpp"

#include <switch.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <malloc.h>
#include <vector>

#include "tg3ds/calls/mic_resampler.hpp"
#include "tg3ds/platform/network.hpp"
#include "../ui/sound.hpp"

namespace tg3ds::calls {
namespace {

namespace sound = sporegram::ui::sound;

constexpr int kDeviceRate = 48000;
constexpr int kRatio = kDeviceRate / kCallSampleRate;   // exactly 3
constexpr int kCaptureBuffers = 4;
// 16 KiB is about 85 ms of 48 kHz stereo, and `audin` wants both the address
// and the size aligned to 0x1000.
constexpr std::size_t kCaptureBufferBytes = 0x4000;
// Two frames' worth of slack before the earpiece is considered fed. Less and a
// slow frame is heard as a click; more and the other end sounds late.
constexpr std::uint32_t kPlaybackTargetMs = 60;
// A backlog past this means the worker stopped draining — the console was
// suspended, most likely. Speech from a minute ago is worse than none.
constexpr std::size_t kMaxQueuedSamples = kCallSampleRate * 2;

}  // namespace

struct CallDevice::Impl {
    EchoCanceller echo;
    DeviceAudioStats telemetry;

    bool audin_initialized = false;
    bool audin_started = false;
    std::array<AudioInBuffer, kCaptureBuffers> capture{};
    std::array<void*, kCaptureBuffers> capture_memory{};
    std::uint32_t device_rate = kDeviceRate;
    std::uint32_t device_channels = 2;
    // Mono 16 kHz samples waiting to become frames.
    std::deque<std::int16_t> pcm;
    bool exclusive = false;

    ~Impl() {
        if (audin_started) (void)audinStopAudioIn();
        if (audin_initialized) audinExit();
        for (void*& memory : capture_memory) {
            if (memory == nullptr) continue;
            free(memory);
            memory = nullptr;
        }
        if (exclusive) {
            sound::clear_queue();
            sound::set_exclusive(false);
        }
    }

    // Whatever the service has finished filling, folded to 16 kHz mono.
    void drain() {
        if (!audin_started) return;
        AudioInBuffer* released = nullptr;
        std::uint32_t count = 0;
        // No waiting: this is called from the call worker's own loop, which has
        // a network to service as well.
        if (R_FAILED(audinGetReleasedAudioInBuffer(&released, &count))) return;
        while (released != nullptr && count > 0) {
            absorb(*released);
            (void)audinAppendAudioInBuffer(released);
            released = nullptr;
            count = 0;
            if (R_FAILED(audinGetReleasedAudioInBuffer(&released, &count))) {
                return;
            }
        }
    }

    void absorb(const AudioInBuffer& buffer) {
        const auto* samples = static_cast<const std::int16_t*>(buffer.buffer);
        if (samples == nullptr || device_channels == 0) return;
        const std::size_t frames = static_cast<std::size_t>(buffer.data_size) /
                                   (sizeof(std::int16_t) * device_channels);
        if (frames < static_cast<std::size_t>(kRatio)) return;

        if (pcm.size() > kMaxQueuedSamples) {
            const auto dropped = static_cast<std::uint32_t>(pcm.size());
            pcm.clear();
            ++telemetry.capture_resets;
            telemetry.reset_samples += dropped;
        }

        const auto mono_at = [&](std::size_t frame) {
            std::int32_t sum = 0;
            for (std::uint32_t channel = 0; channel < device_channels;
                 ++channel) {
                sum += samples[frame * device_channels + channel];
            }
            return sum / static_cast<std::int32_t>(device_channels);
        };

        // Three at a time, averaged. Dropping two of every three would fold
        // everything above 8 kHz back into the voice as noise.
        for (std::size_t frame = 0; frame + kRatio <= frames;
             frame += kRatio) {
            std::int32_t sum = 0;
            for (int step = 0; step < kRatio; ++step) {
                sum += mono_at(frame + static_cast<std::size_t>(step));
            }
            pcm.push_back(static_cast<std::int16_t>(sum / kRatio));
        }
        const auto queued_ms = static_cast<std::uint32_t>(
            pcm.size() * 1000U / kCallSampleRate);
        telemetry.max_capture_queue_ms =
            std::max(telemetry.max_capture_queue_ms, queued_ms);
    }
};

CallDevice::CallDevice() : impl_(std::make_unique<Impl>()) {}
CallDevice::~CallDevice() = default;

bool CallDevice::open(std::string& error) {
    Impl& s = *impl_;
    // This console has no microphone of its own. A call with nothing to say
    // into is still a call — the other end can be heard — so this reports the
    // fact and carries on rather than refusing to connect.
    if (R_SUCCEEDED(audinInitialize())) {
        s.audin_initialized = true;
        s.device_rate = audinGetSampleRate();
        s.device_channels = audinGetChannelCount();
        const bool usable = s.device_rate == kDeviceRate &&
                            s.device_channels > 0 && s.device_channels <= 8 &&
                            audinGetPcmFormat() == PcmFormat_Int16;
        if (usable && R_SUCCEEDED(audinStartAudioIn())) {
            s.audin_started = true;
            for (int index = 0; index < kCaptureBuffers; ++index) {
                void* memory = memalign(0x1000, kCaptureBufferBytes);
                if (memory == nullptr) break;
                std::memset(memory, 0, kCaptureBufferBytes);
                s.capture_memory[static_cast<std::size_t>(index)] = memory;
                AudioInBuffer& buffer =
                    s.capture[static_cast<std::size_t>(index)];
                buffer.next = nullptr;
                buffer.buffer = memory;
                buffer.buffer_size = kCaptureBufferBytes;
                buffer.data_size = kCaptureBufferBytes;
                buffer.data_offset = 0;
                (void)audinAppendAudioInBuffer(&buffer);
            }
        } else {
            audinExit();
            s.audin_initialized = false;
        }
    }
    if (!s.audin_started) {
        error = "No microphone — plug a headset in to be heard";
    } else {
        error.clear();
    }

    // The earpiece: the shared stream, taken exclusively so a notification
    // tone cannot be appended into the middle of a conversation.
    sound::set_exclusive(true);
    sound::pause(false);
    sound::clear_queue();
    s.exclusive = true;
    return true;
}

bool CallDevice::capture_ready() const {
    Impl& s = *impl_;
    s.drain();
    return s.pcm.size() >= static_cast<std::size_t>(kCallFrameSamples);
}

bool CallDevice::capture(AudioFrame& frame) {
    Impl& s = *impl_;
    s.drain();
    if (s.pcm.size() < static_cast<std::size_t>(kCallFrameSamples)) {
        return false;
    }
    for (int index = 0; index < kCallFrameSamples; ++index) {
        frame[static_cast<std::size_t>(index)] = s.pcm.front();
        s.pcm.pop_front();
    }
    ++s.telemetry.captured;
    return true;
}

bool CallDevice::playback_ready() const {
    const std::uint32_t queued = sound::queued_bytes();
    // Bytes to milliseconds at 48 kHz stereo 16-bit.
    const std::uint32_t queued_ms = queued / (kDeviceRate / 1000U * 2U * 2U);
    return queued_ms < kPlaybackTargetMs;
}

bool CallDevice::play(const AudioFrame& frame) {
    Impl& s = *impl_;
    // 320 mono samples at 16 kHz become 960 stereo pairs at 48 kHz: each
    // sample held for three, both channels the same. Zero-order hold is what a
    // 20 ms voice frame deserves and costs nothing.
    std::array<std::int16_t, kCallFrameSamples * kRatio * 2> out{};
    std::size_t at = 0;
    std::uint32_t peak = 0;
    for (const std::int16_t sample : frame) {
        const auto magnitude = static_cast<std::uint32_t>(
            sample < 0 ? -static_cast<std::int32_t>(sample) : sample);
        peak = std::max(peak, magnitude);
        for (int step = 0; step < kRatio; ++step) {
            out[at++] = sample;
            out[at++] = sample;
        }
    }
    s.telemetry.output_peak = std::max(s.telemetry.output_peak, peak);
    sound::queue_pcm(out.data(),
                     static_cast<std::uint32_t>(out.size() *
                                                sizeof(std::int16_t)));
    ++s.telemetry.played;
    return true;
}

DeviceAudioStats CallDevice::stats() const { return impl_->telemetry; }

EchoCanceller::ImpulseProfile CallDevice::echo_profile() {
    return impl_->echo.impulse_profile();
}

}  // namespace tg3ds::calls
