#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace tg3ds::mtproto {

std::vector<std::uint8_t> abridged_preamble();
std::vector<std::uint8_t> abridged_frame(const std::vector<std::uint8_t>& payload);

enum class AbridgedReadResult {
    NeedMore,
    FrameReady,
    Invalid,
};

class AbridgedDecoder {
public:
    explicit AbridgedDecoder(std::size_t max_frame_size = 4 * 1024 * 1024);

    void feed(const std::uint8_t* data, std::size_t size);
    void feed(const std::vector<std::uint8_t>& data);
    AbridgedReadResult next_frame(std::vector<std::uint8_t>& payload);
    bool next(std::vector<std::uint8_t>& payload);
    std::size_t buffered() const;
    bool failed() const;

private:
    std::vector<std::uint8_t> buffer_;
    std::size_t start_ = 0;
    std::size_t max_frame_size_;
    bool failed_ = false;

    void compact();
};

}  // namespace tg3ds::mtproto
