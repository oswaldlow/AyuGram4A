#include "tg3ds/mtproto/tl.hpp"

#include <algorithm>
#include <cstring>
#include <type_traits>
#include <utility>

namespace tg3ds::mtproto {
namespace {

template <typename T>
void put_little_endian(std::vector<std::uint8_t>& output, T value) {
    using Unsigned = std::make_unsigned_t<T>;
    Unsigned bits = static_cast<Unsigned>(value);
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        output.push_back(static_cast<std::uint8_t>(bits >> (i * 8)));
    }
}

template <typename T>
bool get_little_endian(TlReader& reader, T& value) {
    std::uint8_t bytes[sizeof(T)]{};
    if (!reader.get_raw(bytes, sizeof(bytes))) {
        return false;
    }
    using Unsigned = std::make_unsigned_t<T>;
    Unsigned bits = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bits |= static_cast<Unsigned>(bytes[i]) << (i * 8);
    }
    value = static_cast<T>(bits);
    return true;
}

}  // namespace

void TlWriter::put_u32(std::uint32_t value) {
    put_little_endian(data_, value);
}

void TlWriter::put_u64(std::uint64_t value) {
    put_little_endian(data_, value);
}

void TlWriter::put_i32(std::int32_t value) {
    put_little_endian(data_, value);
}

void TlWriter::put_i64(std::int64_t value) {
    put_little_endian(data_, value);
}

void TlWriter::put_raw(const std::uint8_t* value, std::size_t size) {
    if (size == 0) {
        return;
    }
    data_.insert(data_.end(), value, value + size);
}

void TlWriter::put_raw(const std::vector<std::uint8_t>& value) {
    put_raw(value.data(), value.size());
}

void TlWriter::put_bytes(const std::vector<std::uint8_t>& value) {
    const std::size_t prefix = value.size() < 254 ? 1 : 4;
    if (prefix == 1) {
        data_.push_back(static_cast<std::uint8_t>(value.size()));
    } else {
        data_.push_back(254);
        const std::uint32_t size = static_cast<std::uint32_t>(value.size());
        data_.push_back(static_cast<std::uint8_t>(size));
        data_.push_back(static_cast<std::uint8_t>(size >> 8));
        data_.push_back(static_cast<std::uint8_t>(size >> 16));
    }
    put_raw(value);
    const std::size_t padding = (4 - ((prefix + value.size()) % 4)) % 4;
    data_.insert(data_.end(), padding, 0);
}

void TlWriter::put_string(const std::string& value) {
    put_bytes(std::vector<std::uint8_t>(value.begin(), value.end()));
}

const std::vector<std::uint8_t>& TlWriter::data() const { return data_; }

std::vector<std::uint8_t> TlWriter::take() { return std::move(data_); }

TlReader::TlReader(const std::vector<std::uint8_t>& data) : data_(data) {}

bool TlReader::get_u32(std::uint32_t& value) {
    return get_little_endian(*this, value);
}

bool TlReader::get_u64(std::uint64_t& value) {
    return get_little_endian(*this, value);
}

bool TlReader::get_i32(std::int32_t& value) {
    return get_little_endian(*this, value);
}

bool TlReader::get_i64(std::int64_t& value) {
    return get_little_endian(*this, value);
}

bool TlReader::get_raw(std::uint8_t* value, std::size_t size) {
    return read(value, size);
}

bool TlReader::get_raw(std::vector<std::uint8_t>& value, std::size_t size) {
    value.resize(size);
    return read(value.data(), size);
}

bool TlReader::get_remaining(std::vector<std::uint8_t>& value) {
    return get_raw(value, remaining());
}

bool TlReader::get_bytes(std::vector<std::uint8_t>& value) {
    std::uint8_t first = 0;
    if (!read(&first, 1)) {
        return false;
    }

    std::size_t length = first;
    std::size_t prefix = 1;
    if (first == 254) {
        std::uint8_t size[3]{};
        if (!read(size, sizeof(size))) {
            return false;
        }
        length = static_cast<std::size_t>(size[0]) |
                 (static_cast<std::size_t>(size[1]) << 8) |
                 (static_cast<std::size_t>(size[2]) << 16);
        prefix = 4;
    } else if (first == 255) {
        ok_ = false;
        return false;
    }

    if (length > remaining()) {
        ok_ = false;
        return false;
    }
    if (!get_raw(value, length)) {
        return false;
    }

    const std::size_t padding = (4 - ((prefix + length) % 4)) % 4;
    std::uint8_t ignored[3]{};
    return read(ignored, padding);
}

bool TlReader::get_f64(double& value) {
    std::uint64_t bits = 0;
    if (!get_u64(bits)) {
        return false;
    }
    static_assert(sizeof(double) == sizeof(std::uint64_t));
    std::memcpy(&value, &bits, sizeof(value));
    return true;
}

bool TlReader::skip(std::size_t size) {
    if (!ok_ || data_.size() - offset_ < size) {
        ok_ = false;
        return false;
    }
    offset_ += size;
    return true;
}

bool TlReader::get_string(std::string& value) {
    std::vector<std::uint8_t> bytes;
    if (!get_bytes(bytes)) {
        return false;
    }
    value.assign(bytes.begin(), bytes.end());
    return true;
}

std::size_t TlReader::remaining() const {
    return offset_ <= data_.size() ? data_.size() - offset_ : 0;
}

bool TlReader::ok() const { return ok_; }

bool TlReader::read(void* out, std::size_t size) {
    if (size > remaining()) {
        ok_ = false;
        return false;
    }
    if (size != 0) {
        std::memcpy(out, data_.data() + offset_, size);
    }
    offset_ += size;
    return true;
}

}  // namespace tg3ds::mtproto
