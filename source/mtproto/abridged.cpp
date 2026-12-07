#include "tg3ds/mtproto/abridged.hpp"

#include <algorithm>

namespace tg3ds::mtproto {

std::vector<std::uint8_t> abridged_preamble() { return {0xef}; }

std::vector<std::uint8_t> abridged_frame(
    const std::vector<std::uint8_t>& payload) {
    if (payload.empty() || payload.size() % 4 != 0) {
        return {};
    }

    const std::size_t words = payload.size() / 4;
    if (words > 0xFFFFFF) {
        return {};
    }

    std::vector<std::uint8_t> result;
    result.reserve(payload.size() + 4);
    if (words < 127) {
        result.push_back(static_cast<std::uint8_t>(words));
    } else {
        result.push_back(0x7f);
        result.push_back(static_cast<std::uint8_t>(words));
        result.push_back(static_cast<std::uint8_t>(words >> 8));
        result.push_back(static_cast<std::uint8_t>(words >> 16));
    }
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}

AbridgedDecoder::AbridgedDecoder(std::size_t max_frame_size)
    : max_frame_size_(max_frame_size) {}

void AbridgedDecoder::feed(const std::uint8_t* data, std::size_t size) {
    if (size == 0) {
        return;
    }
    if (failed_ || (data == nullptr && size != 0) ||
        size > max_frame_size_ + 4 ||
        buffered() > max_frame_size_ + 4 - size) {
        failed_ = true;
        return;
    }
    buffer_.insert(buffer_.end(), data, data + size);
}

void AbridgedDecoder::feed(const std::vector<std::uint8_t>& data) {
    feed(data.data(), data.size());
}

AbridgedReadResult AbridgedDecoder::next_frame(
    std::vector<std::uint8_t>& payload) {
    if (failed_) {
        return AbridgedReadResult::Invalid;
    }
    if (buffered() == 0) {
        return AbridgedReadResult::NeedMore;
    }

    const std::uint8_t first = buffer_[start_];
    if ((first & 0x80) != 0) {
        failed_ = true;
        return AbridgedReadResult::Invalid;
    }

    std::size_t header = 1;
    std::size_t words = first;
    if (words == 0x7f) {
        if (buffered() < 4) {
            return AbridgedReadResult::NeedMore;
        }
        words = static_cast<std::size_t>(buffer_[start_ + 1]) |
                (static_cast<std::size_t>(buffer_[start_ + 2]) << 8) |
                (static_cast<std::size_t>(buffer_[start_ + 3]) << 16);
        header = 4;
    }

    if (words == 0 || words > max_frame_size_ / 4) {
        failed_ = true;
        return AbridgedReadResult::Invalid;
    }
    const std::size_t size = words * 4;
    if (buffered() < header + size) {
        return AbridgedReadResult::NeedMore;
    }

    const std::size_t payload_start = start_ + header;
    payload.assign(buffer_.begin() + payload_start,
                   buffer_.begin() + payload_start + size);
    start_ += header + size;
    compact();
    return AbridgedReadResult::FrameReady;
}

bool AbridgedDecoder::next(std::vector<std::uint8_t>& payload) {
    return next_frame(payload) == AbridgedReadResult::FrameReady;
}

std::size_t AbridgedDecoder::buffered() const {
    return buffer_.size() - start_;
}

bool AbridgedDecoder::failed() const { return failed_; }

void AbridgedDecoder::compact() {
    if (start_ == buffer_.size()) {
        buffer_.clear();
        start_ = 0;
    } else if (start_ > 4096 && start_ * 2 >= buffer_.size()) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + start_);
        start_ = 0;
    }
}

}  // namespace tg3ds::mtproto
