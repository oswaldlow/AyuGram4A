#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>

namespace tg3ds::ui {

// Independent lossless frames: arbitrary timeline seeks never require replaying
// a delta chain. Repeated pixels (including transparent tiles) use RLE; noisy
// frames stay raw. Allocate only frames actually visited, plus one workspace.
class TgsLoopCache {
public:
    bool initialize(float frames, float seconds, int dimension) {
        if (!std::isfinite(frames) || !std::isfinite(seconds) || frames <= 0 ||
            seconds <= 0 || seconds > 3 ||
            (dimension != 32 && dimension != 64 && dimension != 128)) return false;
        const unsigned area = dimension * dimension;
        std::unique_ptr<std::uint32_t[]> workspace(new(std::nothrow) std::uint32_t[area]);
        if (!workspace) return false;
        reset();
        workspace_ = std::move(workspace);
        count_ = std::min(45U, static_cast<unsigned>(std::ceil(seconds * 15.0f)));
        area_ = area; frames_ = frames; duration_ms_ = seconds * 1000.0;
        return true;
    }
    bool enabled() const { return bool(workspace_); }
    unsigned sample(std::uint64_t elapsed_ms) const {
        return enabled() ? std::min(count_ - 1, static_cast<unsigned>(
            std::fmod(static_cast<double>(elapsed_ms), duration_ms_) * count_ / duration_ms_)) : 0;
    }
    float source_frame(unsigned sample) const { return frames_ * sample / count_; }
    bool has(unsigned sample) const { return sample < count_ && bool(storage_[sample].data); }
    const std::uint32_t* get(unsigned sample) const {
        if (!has(sample)) return nullptr;
        const auto& frame = storage_[sample];
        if (!frame.packed) return frame.data.get();
        if (decoded_sample_ != static_cast<int>(sample)) {
            unsigned input = 0, output = 0;
            while (output < area_) {
                const auto token = frame.data[input++];
                const unsigned count = token & ~kRepeat;
                if (token & kRepeat) {
                    std::fill_n(workspace_.get() + output, count, frame.data[input++]);
                } else {
                    std::memcpy(workspace_.get() + output, frame.data.get() + input, count * sizeof(std::uint32_t));
                    input += count;
                }
                output += count;
            }
            decoded_sample_ = static_cast<int>(sample);
        }
        return workspace_.get();
    }
    void put(unsigned sample, const std::uint32_t* pixels) {
        if (!enabled() || sample >= count_ || has(sample)) return;
        decoded_sample_ = -1;
        const unsigned packed = encode(pixels);
        const unsigned words = packed ? packed : area_;
        std::unique_ptr<std::uint32_t[]> data(new(std::nothrow) std::uint32_t[words]);
        // Relinquish the cache under allocation pressure. The caller retains
        // its vector player and continues streaming at the same playback rate.
        if (!data) { reset(); return; }
        std::memcpy(data.get(), packed ? workspace_.get() : pixels, words * sizeof(std::uint32_t));
        auto& frame = storage_[sample];
        frame.data = std::move(data); frame.packed = packed != 0;
        stored_words_ += words; ++populated_;
    }
    bool complete() const { return enabled() && populated_ == count_; }
    unsigned count() const { return count_; }
    unsigned populated() const { return populated_; }
    unsigned bytes() const { return enabled() ? (stored_words_ + area_) * sizeof(std::uint32_t) : 0; }
    unsigned raw_frame_bytes() const { return count_ * area_ * sizeof(std::uint32_t); }

    // Hands the frames back. Needed because a cache is owned by a *slot*, not
    // by a sticker: when the slot is given to a different sticker, the old
    // frames are dead weight — and until now there was no way to say so, since
    // `initialize()` returns before resetting when it refuses an animation.
    // Several megabytes per slot, and this cache gives itself up under
    // allocation pressure, so holding dead frames is what stops the next
    // sticker from being cached at all.
    void release() { reset(); }
private:
    static constexpr std::uint32_t kRepeat = 0x80000000U;
    struct Frame { std::unique_ptr<std::uint32_t[]> data; bool packed = false; };
    std::array<Frame,45> storage_{};
    std::unique_ptr<std::uint32_t[]> workspace_;
    unsigned count_ = 0, area_ = 0, populated_ = 0, stored_words_ = 0;
    float frames_ = 0;
    double duration_ms_ = 0;
    mutable int decoded_sample_ = -1;

    void reset() {
        for (auto& frame : storage_) frame = {};
        workspace_.reset(); count_ = area_ = populated_ = stored_words_ = 0;
        frames_ = 0; duration_ms_ = 0; decoded_sample_ = -1;
    }
    unsigned run(const std::uint32_t* pixels, unsigned start) const {
        unsigned end = start + 1;
        while (end < area_ && pixels[end] == pixels[start]) ++end;
        return end - start;
    }
    unsigned encode(const std::uint32_t* pixels) {
        unsigned input = 0, output = 0;
        while (input < area_) {
            const unsigned repeats = run(pixels,input);
            if (repeats >= 3) {
                if (output + 2 >= area_) return 0;
                workspace_[output++] = kRepeat | repeats;
                workspace_[output++] = pixels[input];
                input += repeats;
            } else {
                const unsigned start = input;
                input += repeats;
                while (input < area_) {
                    const unsigned next = run(pixels,input);
                    if (next >= 3) break;
                    input += next;
                }
                const unsigned literals = input - start;
                if (output + 1 + literals >= area_) return 0;
                workspace_[output++] = literals;
                std::memcpy(workspace_.get() + output,pixels + start,literals * sizeof(std::uint32_t));
                output += literals;
            }
        }
        return output;
    }
};

} // namespace tg3ds::ui
