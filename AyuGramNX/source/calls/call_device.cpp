#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "tg3ds/calls/device.hpp"
#include "tg3ds/calls/echo.hpp"
#include "tg3ds/calls/mic_resampler.hpp"
#include "tg3ds/platform/network.hpp"
#ifdef __3DS__
#include <3ds.h>
#include <malloc.h>
#endif

namespace tg3ds::calls {
struct CallDevice::Impl {
    EchoCanceller echo;
    DeviceAudioStats telemetry;
#ifdef __3DS__
    static constexpr std::uint32_t kMicBytes = 0x10000;
    static constexpr int kChannel = 2;
    static constexpr unsigned kOutputBuffers = 3;
    std::uint8_t* mic = nullptr;
    std::int16_t* pcm = nullptr;
    bool mic_initialized = false, sampling = false, ndsp_initialized = false;
    std::uint32_t mic_size = 0, read = 0;
    float fraction = 0;
    std::int64_t capture_time = 0;
    bool had_output = false, dry_reported = false;
    std::array<ndspWaveBuf, kOutputBuffers> waves{};
    ~Impl() {
        if (sampling) MICU_StopSampling();
        if (mic_initialized) {
            MICU_SetPower(false);
            micExit();
        }
        if (ndsp_initialized) {
            ndspChnWaveBufClear(kChannel);
            ndspChnReset(kChannel);
            ndspExit();
        }
        if (mic) {
            erase_secret(mic, kMicBytes);
            free(mic);
        }
        if (pcm) {
            erase_secret(pcm, Impl::kOutputBuffers * kCallFrameSamples * sizeof(std::int16_t));
            linearFree(pcm);
        }
    }
#else
    std::int64_t next_capture = 0, next_play = 0;
#endif
};
CallDevice::CallDevice() : impl_(std::make_unique<Impl>()) {}
CallDevice::~CallDevice() = default;
bool CallDevice::open(std::string& error) {
    if (!impl_->echo.open()) {
        error = "Could not start echo cancellation";
        return false;
    }
#ifdef __3DS__
    auto& s = *impl_;
    s.mic = static_cast<std::uint8_t*>(memalign(0x1000, Impl::kMicBytes));
    s.pcm = static_cast<std::int16_t*>(
        linearAlloc(Impl::kOutputBuffers * kCallFrameSamples * sizeof(std::int16_t)));
    if (!s.mic || !s.pcm) {
        error = "Not enough memory for call audio";
        return false;
    }
    std::memset(s.mic, 0, Impl::kMicBytes);
    if (R_FAILED(micInit(s.mic, Impl::kMicBytes))) {
        error = "Microphone is busy";
        return false;
    }
    s.mic_initialized = true;
    s.mic_size = micGetSampleDataSize();
    if (s.mic_size < 1024 || s.mic_size > Impl::kMicBytes || R_FAILED(MICU_SetPower(true)) ||
        R_FAILED(MICU_SetGain(40)) || R_FAILED(MICU_SetClamp(false))) {
        error = "Could not start the microphone";
        return false;
    }
    if (R_FAILED(ndspInit())) {
        error = "Call audio output unavailable";
        return false;
    }
    s.ndsp_initialized = true;
    ndspChnReset(Impl::kChannel);
    ndspChnSetInterp(Impl::kChannel, NDSP_INTERP_LINEAR);
    ndspChnSetRate(Impl::kChannel, kCallSampleRate);
    ndspChnSetFormat(Impl::kChannel, NDSP_FORMAT_MONO_PCM16);
    float mix[12] = {};
    mix[0] = 1;
    mix[1] = 1;
    ndspChnSetMix(Impl::kChannel, mix);
    for (std::size_t i = 0; i < s.waves.size(); ++i) {
        s.waves[i].data_pcm16 = s.pcm + i * kCallFrameSamples;
        s.waves[i].nsamples = kCallFrameSamples;
    }
    // Start capture only after the output is ready. Cold DSP initialization
    // can exceed the stale-input limit; recording through it discards the
    // first microphone buffer before the media loop ever gets to run.
    if (R_FAILED(MICU_StartSampling(MICU_ENCODING_PCM16_SIGNED, MICU_SAMPLE_RATE_16360, 0,
                                    s.mic_size, true))) {
        error = "Could not start the microphone";
        return false;
    }
    s.sampling = true;
#else
    (void)error;
#endif
    return true;
}
bool CallDevice::capture_ready() const {
    const auto& s = *impl_;
#ifdef __3DS__
    if (!s.sampling) return false;
    const auto write = micGetLastSampleOffset();
    if (write >= s.mic_size) return false;
    const auto available = (write >= s.read ? write - s.read : s.mic_size - s.read + write) / 2;
    constexpr auto minimum = static_cast<std::uint32_t>(kCallFrameSamples * kMicResampleStep) + 2;
    return available >= minimum;
#else
    return platform::monotonic_time_microseconds() >= s.next_capture;
#endif
}
bool CallDevice::capture(AudioFrame& frame) {
    auto& s = *impl_;
#ifdef __3DS__
    if (!s.sampling) return false;
    const auto write = micGetLastSampleOffset();
    if (write >= s.mic_size) return false;
    const auto available = (write >= s.read ? write - s.read : s.mic_size - s.read + write) / 2;
    s.telemetry.max_capture_queue_ms =
        std::max(s.telemetry.max_capture_queue_ms, available * 1000 / 16364);
    if (available < static_cast<std::uint32_t>(kCallFrameSamples * kMicResampleStep) + 2)
        return false;
    // Discard stale audio after a scheduler stall; never transmit a growing
    // backlog of someone's speech seconds after they muted/hung up.
    if (available > 1600) {
        ++s.telemetry.capture_resets;
        s.telemetry.reset_samples += available;
        s.read = write;
        s.fraction = 0;
        s.capture_time = 0;
        s.echo.reset();
        return false;
    }
    if (!s.capture_time)
        s.capture_time = platform::monotonic_time_microseconds() -
                         static_cast<std::int64_t>(available) * 1000000 / 16364;
    const auto consumed = resample_mic_frame(s.mic, s.mic_size, s.read, s.fraction, frame);
    s.read += consumed * 2;
    if (s.read >= s.mic_size) s.read -= s.mic_size;
    ++s.telemetry.captured;
    s.echo.capture(frame, s.capture_time);
    s.capture_time += 20000;
    return true;
#else
    const auto now = platform::monotonic_time_microseconds();
    if (now < s.next_capture) return false;
    s.next_capture = now + 20000;
    frame.fill(0);
    ++s.telemetry.captured;
    return true;
#endif
}
bool CallDevice::playback_ready() const {
    auto& s = *impl_;
#ifdef __3DS__
    const bool empty = std::all_of(s.waves.begin(), s.waves.end(), [](const ndspWaveBuf& b) {
        return b.status == NDSP_WBUF_FREE || b.status == NDSP_WBUF_DONE;
    });
    if (s.had_output && empty && !s.dry_reported) {
        ++s.telemetry.underruns;
        s.dry_reported = true;
    }
    return s.ndsp_initialized &&
           std::any_of(s.waves.begin(), s.waves.end(), [](const ndspWaveBuf& b) {
               return b.status == NDSP_WBUF_FREE || b.status == NDSP_WBUF_DONE;
           });
#else
    return platform::monotonic_time_microseconds() >= s.next_play;
#endif
}
bool CallDevice::play(const AudioFrame& frame) {
    auto& s = *impl_;
#ifdef __3DS__
    if (!s.ndsp_initialized) return false;
    for (auto& b : s.waves)
        if (b.status == NDSP_WBUF_FREE || b.status == NDSP_WBUF_DONE) {
            std::copy(frame.begin(), frame.end(), b.data_pcm16);
            DSP_FlushDataCache(b.data_pcm16, frame.size() * sizeof(frame[0]));
            b.status = NDSP_WBUF_FREE;
            ndspChnWaveBufAdd(Impl::kChannel, &b);
            s.had_output = true;
            s.dry_reported = false;
            ++s.telemetry.played;
            for (auto sample : frame)
                s.telemetry.output_peak =
                    std::max<std::uint32_t>(s.telemetry.output_peak, std::abs(int(sample)));
            s.echo.playback(frame, platform::monotonic_time_microseconds());
            return true;
        }
    return false;
#else
    (void)frame;
    s.next_play = platform::monotonic_time_microseconds() + 20000;
    ++s.telemetry.played;
    return true;
#endif
}
DeviceAudioStats CallDevice::stats() const { return impl_->telemetry; }
EchoCanceller::ImpulseProfile CallDevice::echo_profile() { return impl_->echo.impulse_profile(); }
}  // namespace tg3ds::calls
