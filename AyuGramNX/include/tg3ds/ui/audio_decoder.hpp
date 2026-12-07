#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace tg3ds::ui {
// Reads local files incrementally; output is interleaved signed stereo PCM16.
// Owns one decoder and fixed scratch space, never the encoded document.
class AudioDecoder {
public:
    AudioDecoder();
    ~AudioDecoder();
    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;
    bool open(const std::string& path, std::string& error);
    void close();
    int read_stereo(std::int16_t* output, int frame_capacity, std::string& error);
    int sample_rate() const;
    float progress() const;
private:
    struct State;
    State* state_ = nullptr;
};
}  // namespace tg3ds::ui
