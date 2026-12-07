// Host smoke adapter only: replaces call_device.cpp in probe-call's link.
// The 3DS build and ordinary offline host tests never use this file.
#include <AudioToolbox/AudioToolbox.h>

#include <atomic>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#include "tg3ds/calls/device.hpp"
#include "tg3ds/calls/echo.hpp"
#include "tg3ds/platform/network.hpp"
namespace tg3ds::calls {
struct CallDevice::Impl {
    EchoCanceller echo;
    unsigned input_frames=0, output_frames=0;
    int input_peak=0, output_peak=0;
    AudioQueueRef input = nullptr, output = nullptr;
    std::array<AudioQueueBufferRef, 3> output_buffers{};
    std::array<std::atomic<bool>, 3> free{};
    std::atomic<bool> stopping{false};
    std::mutex mutex;
    std::array<std::int16_t, 3200> captured{};
    std::size_t head = 0, count = 0;
    std::int64_t capture_time = 0;
    ~Impl() {
        stopping.store(true);
        std::fprintf(stderr,"HOST AUDIO frames_in=%u frames_out=%u peak_in=%d peak_out=%d\n",
                     input_frames,output_frames,input_peak,output_peak);
        if (input) {
            AudioQueueStop(input, true);
            AudioQueueDispose(input, true);
        }
        if (output) {
            AudioQueueStop(output, true);
            AudioQueueDispose(output, true);
        }
        erase_secret(captured.data(), captured.size() * sizeof(captured[0]));
    }
    static void capture(void* ctx, AudioQueueRef queue, AudioQueueBufferRef buffer,
                        const AudioTimeStamp*, UInt32, const AudioStreamPacketDescription*) {
        auto& s = *static_cast<Impl*>(ctx);
        if (s.stopping.load()) return;
        {
            std::lock_guard<std::mutex> guard(s.mutex);
            const auto* samples = static_cast<const std::int16_t*>(buffer->mAudioData);
            const std::size_t n = buffer->mAudioDataByteSize / 2;
            if (!s.count) s.capture_time = platform::monotonic_time_microseconds() - n * 1000000 / kCallSampleRate;
            for (std::size_t i = 0; i < n; ++i) {
                if (s.count == s.captured.size()) {
                    s.head = (s.head + 1) % s.captured.size();
                    --s.count;
                    s.capture_time += 1000000 / kCallSampleRate;
                }
                s.captured[(s.head + s.count) % s.captured.size()] = samples[i];
                ++s.count;
            }
        }
        std::memset(buffer->mAudioData, 0, buffer->mAudioDataByteSize);
        if (!s.stopping.load()) AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr);
    }
    static void played(void* ctx, AudioQueueRef, AudioQueueBufferRef buffer) {
        auto& s = *static_cast<Impl*>(ctx);
        for (std::size_t i = 0; i < s.output_buffers.size(); ++i)
            if (s.output_buffers[i] == buffer) s.free[i].store(true, std::memory_order_release);
    }
};
CallDevice::CallDevice() : impl_(std::make_unique<Impl>()) {}
CallDevice::~CallDevice() = default;
bool CallDevice::open(std::string& error) {
    auto& s = *impl_;
    const auto check = [&](const char* stage, OSStatus result) {
        if (!result) return true;
        error = std::string("macOS ") + stage + " failed (" + std::to_string(result) + ")";
        return false;
    };
    if (!s.echo.open()) {
        error = "Host echo init failed";
        return false;
    }
    AudioStreamBasicDescription format{};
    format.mSampleRate = kCallSampleRate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    format.mBytesPerPacket = 2;
    format.mFramesPerPacket = 1;
    format.mBytesPerFrame = 2;
    format.mChannelsPerFrame = 1;
    format.mBitsPerChannel = 16;
    if (!check("microphone",
               AudioQueueNewInput(&format, Impl::capture, &s, nullptr, nullptr, 0, &s.input)) ||
        !check("speaker",
               AudioQueueNewOutput(&format, Impl::played, &s, nullptr, nullptr, 0, &s.output)))
        return false;
    for (std::size_t i = 0; i < 3; ++i) {
        AudioQueueBufferRef in = nullptr;
        if (!check("input buffer", AudioQueueAllocateBuffer(s.input, kCallFrameSamples * 2, &in)) ||
            !check("input enqueue", AudioQueueEnqueueBuffer(s.input, in, 0, nullptr)) ||
            !check("output buffer",
                   AudioQueueAllocateBuffer(s.output, kCallFrameSamples * 2, &s.output_buffers[i])))
            return false;
        auto b = s.output_buffers[i];
        std::memset(b->mAudioData, 0, kCallFrameSamples * 2);
        b->mAudioDataByteSize = kCallFrameSamples * 2;
        s.free[i].store(false);
        if (!check("output enqueue", AudioQueueEnqueueBuffer(s.output, b, 0, nullptr)))
            return false;
    }
    return check("input start", AudioQueueStart(s.input, nullptr)) &&
           check("output start", AudioQueueStart(s.output, nullptr));
}
bool CallDevice::capture_ready() const {
    auto& s = *impl_;
    std::lock_guard<std::mutex> guard(s.mutex);
    return s.count >= kCallFrameSamples;
}
bool CallDevice::capture(AudioFrame& frame) {
    auto& s = *impl_;
    std::int64_t capture_time = 0;
    {
        std::lock_guard<std::mutex> guard(s.mutex);
        if (s.count < frame.size()) return false;
        if (s.count > 1600) {
            s.head = (s.head + s.count) % s.captured.size();
            s.count = 0;
            return false;
        }
        capture_time = s.capture_time;
        s.capture_time += 20000;
        for (auto& sample : frame) {
            sample = s.captured[s.head];
            s.captured[s.head] = 0;
            s.head = (s.head + 1) % s.captured.size();
            --s.count;
        }
    }
    ++s.input_frames;
    for(auto sample:frame)s.input_peak=std::max(s.input_peak,std::abs(int(sample)));
    s.echo.capture(frame, capture_time);
    return true;
}
bool CallDevice::playback_ready() const {
    for (const auto& free : impl_->free)
        if (free.load(std::memory_order_acquire)) return true;
    return false;
}
bool CallDevice::play(const AudioFrame& frame) {
    auto& s = *impl_;
    for (std::size_t i = 0; i < s.free.size(); ++i) {
        if (!s.free[i].exchange(false, std::memory_order_acq_rel)) continue;
        auto b = s.output_buffers[i];
        std::memcpy(b->mAudioData, frame.data(), frame.size() * 2);
        b->mAudioDataByteSize = frame.size() * 2;
        if (AudioQueueEnqueueBuffer(s.output, b, 0, nullptr) != 0) {
            s.free[i].store(true);
            return false;
        }
        ++s.output_frames;
        for(auto sample:frame)s.output_peak=std::max(s.output_peak,std::abs(int(sample)));
        s.echo.playback(frame, platform::monotonic_time_microseconds());
        return true;
    }
    return false;
}
DeviceAudioStats CallDevice::stats() const {
    DeviceAudioStats stats; stats.captured=impl_->input_frames;stats.played=impl_->output_frames;stats.output_peak=impl_->output_peak;return stats;
}
}  // namespace tg3ds::calls
