#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tg3ds::mtproto {

class TlWriter {
public:
    void put_u32(std::uint32_t value);
    void put_u64(std::uint64_t value);
    void put_i32(std::int32_t value);
    void put_i64(std::int64_t value);
    void put_raw(const std::uint8_t* value, std::size_t size);
    void put_raw(const std::vector<std::uint8_t>& value);
    void put_bytes(const std::vector<std::uint8_t>& value);
    void put_string(const std::string& value);

    const std::vector<std::uint8_t>& data() const;
    std::vector<std::uint8_t> take();

private:
    std::vector<std::uint8_t> data_;
};

class TlReader {
public:
    explicit TlReader(const std::vector<std::uint8_t>& data);

    bool get_u32(std::uint32_t& value);
    bool get_u64(std::uint64_t& value);
    bool get_i32(std::int32_t& value);
    bool get_i64(std::int64_t& value);
    bool get_raw(std::uint8_t* value, std::size_t size);
    bool get_raw(std::vector<std::uint8_t>& value, std::size_t size);
    bool get_remaining(std::vector<std::uint8_t>& value);
    bool get_bytes(std::vector<std::uint8_t>& value);
    bool get_string(std::string& value);
    bool get_f64(double& value);
    bool skip(std::size_t size);

    std::size_t remaining() const;
    bool ok() const;

private:
    bool read(void* out, std::size_t size);

    const std::vector<std::uint8_t>& data_;
    std::size_t offset_ = 0;
    bool ok_ = true;
};

}  // namespace tg3ds::mtproto
