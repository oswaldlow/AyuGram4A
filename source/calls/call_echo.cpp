#include <speex/speex_echo.h>

#include <algorithm>

#include "tg3ds/calls/echo.hpp"
#include "tg3ds/platform/slow_trace.hpp"
namespace tg3ds::calls {
EchoCanceller::~EchoCanceller() {
    erase_secret(reference_.data(), sizeof(reference_));
    if (state_) {
        speex_echo_state_reset(state_);
        speex_echo_state_destroy(state_);
    }
}
bool EchoCanceller::open(unsigned filter_length) {
    if (state_) return true;
    if (filter_length < kCallFrameSamples || filter_length > 8192) return false;
    state_ = speex_echo_state_init(kCallFrameSamples, static_cast<int>(filter_length));
    if (!state_) return false;
    int rate = kCallSampleRate;
    return speex_echo_ctl(state_, SPEEX_ECHO_SET_SAMPLING_RATE, &rate) == 0;
}
void EchoCanceller::reset() {
    if (state_) speex_echo_state_reset(state_);
    erase_secret(reference_.data(), sizeof(reference_));
    head_ = count_ = 0;
    end_ = 0;
}
EchoCanceller::ImpulseProfile EchoCanceller::impulse_profile() {
    ImpulseProfile profile;
    if (!state_) return profile;
    std::int32_t size = 0;
    if (speex_echo_ctl(state_, SPEEX_ECHO_GET_IMPULSE_RESPONSE_SIZE, &size) != 0 || size <= 0 ||
        size > 16384)
        return profile;
    impulse_.assign(static_cast<std::size_t>(size), 0);
    if (speex_echo_ctl(state_, SPEEX_ECHO_GET_IMPULSE_RESPONSE, impulse_.data()) != 0)
        return profile;
    double total = 0, peak = 0;
    std::size_t peak_at = 0;
    for (std::size_t i = 0; i < impulse_.size(); ++i) {
        const double e = double(impulse_[i]) * impulse_[i];
        total += e;
        if (e > peak) {
            peak = e;
            peak_at = i;
        }
    }
    if (total <= 0) return profile;
    const std::array<std::size_t, 4> bounds{512, 1024, 2048, 4096};
    double running = 0;
    std::size_t bound = 0;
    for (std::size_t i = 0; i < impulse_.size() && bound < bounds.size(); ++i) {
        running += double(impulse_[i]) * impulse_[i];
        while (bound < bounds.size() && i + 1 == std::min(bounds[bound], impulse_.size())) {
            profile.energy_permille[bound] = static_cast<unsigned>(running * 1000 / total);
            ++bound;
        }
    }
    for (; bound < bounds.size(); ++bound) profile.energy_permille[bound] = 1000;
    profile.peak_ms = static_cast<unsigned>(peak_at * 1000 / kCallSampleRate);
    profile.valid = true;
    return profile;
}
void EchoCanceller::playback(const AudioFrame& samples, std::int64_t enqueue_us) {
    if (!state_) return;
    // Enqueued frames form a continuous output timeline, even when the device
    // accepts three buffers in a burst. A real underrun leaves a silence gap.
    const auto first = std::max(end_, enqueue_us * kCallSampleRate / 1000000);
    if (count_ == reference_.size()) {
        head_ = (head_ + 1) % reference_.size();
        --count_;
    }
    auto& ref = reference_[(head_ + count_++) % reference_.size()];
    ref.first = first;
    ref.pcm = samples;
    end_ = first + kCallFrameSamples;
}
void EchoCanceller::capture(AudioFrame& samples, std::int64_t capture_us) {
    platform::ScopedSlowTrace trace("call/echo");
    if (!state_) return;
    AudioFrame cleaned{}, far{};
    // The enqueue timeline precedes actual DAC output and its acoustic echo.
    // Match the original microphone sample time, not when the worker finally
    // drains it. Callback bursts must not duplicate/drop the reference.
    const auto first = capture_us * kCallSampleRate / 1000000;
    for (unsigned i = 0; i < count_; ++i) {
        const auto& ref = reference_[(head_ + i) % reference_.size()];
        const auto begin = std::max(first, ref.first);
        const auto end = std::min(first + kCallFrameSamples, ref.first + kCallFrameSamples);
        if (end > begin)
            std::copy_n(ref.pcm.data() + (begin - ref.first), end - begin,
                        far.data() + (begin - first));
    }
    speex_echo_cancellation(state_, samples.data(), far.data(), cleaned.data());
    samples = cleaned;
    erase_secret(cleaned.data(), sizeof(cleaned));
    erase_secret(far.data(), sizeof(far));
}
}  // namespace tg3ds::calls
