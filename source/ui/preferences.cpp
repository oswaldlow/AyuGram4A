#include "tg3ds/ui/preferences.hpp"
#include "tg3ds/ui/local_store.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <type_traits>

namespace tg3ds::ui {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic = {
    'T', 'G', '3', 'D', 'S', 'P', 'R', '1'};
constexpr std::uint32_t kVersion = 3;
constexpr std::size_t kFieldCount = 8;
// v1 stored six fields, v2 added pocket mode, v3 added stereoscopic depth.
constexpr std::size_t kOldestFieldCount = 6;
constexpr std::size_t kPayloadSize = kMagic.size() + sizeof(std::uint32_t) +
                                     kFieldCount * sizeof(std::uint32_t);
constexpr std::size_t kFileSize = kPayloadSize + sizeof(std::uint32_t);

template <typename T>
void append_le(std::vector<std::uint8_t>& output, T value) {
    using Unsigned = std::make_unsigned_t<T>;
    const Unsigned bits = static_cast<Unsigned>(value);
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        output.push_back(static_cast<std::uint8_t>(bits >> (index * 8U)));
    }
}

template <typename T>
bool read_le(const std::vector<std::uint8_t>& data, std::size_t& offset,
             T& value) {
    if (offset > data.size() || sizeof(T) > data.size() - offset) return false;
    using Unsigned = std::make_unsigned_t<T>;
    Unsigned bits = 0;
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        bits |= static_cast<Unsigned>(data[offset + index]) << (index * 8U);
    }
    value = static_cast<T>(bits);
    offset += sizeof(T);
    return true;
}

std::uint32_t checksum(const std::uint8_t* data, std::size_t size) {
    std::uint32_t hash = 0x811c9dc5U;
    for (std::size_t index = 0; index < size; ++index) {
        hash ^= data[index];
        hash *= 0x01000193U;
    }
    return hash;
}

bool valid(const UiPreferences& preferences) {
    return static_cast<std::uint32_t>(preferences.theme) <= 1 &&
           static_cast<std::uint32_t>(preferences.text_size) <= 2 &&
           preferences.history_retention <= 3 && preferences.language <= 3;
}

}  // namespace

std::vector<std::uint8_t> serialize_preferences(
    const UiPreferences& preferences) {
    const UiPreferences safe = valid(preferences) ? preferences : UiPreferences{};
    std::vector<std::uint8_t> data;
    data.reserve(kFileSize);
    data.insert(data.end(), kMagic.begin(), kMagic.end());
    append_le(data, kVersion);
    append_le(data, static_cast<std::uint32_t>(safe.theme));
    append_le(data, static_cast<std::uint32_t>(safe.text_size));
    append_le(data, static_cast<std::uint32_t>(safe.notification_sound));
    append_le(data, static_cast<std::uint32_t>(safe.notification_led));
    append_le(data, safe.history_retention);
    append_le(data, safe.language);
    append_le(data, static_cast<std::uint32_t>(safe.pocket_mode));
    append_le(data, static_cast<std::uint32_t>(safe.depth_3d));
    append_le(data, checksum(data.data(), data.size()));
    return data;
}

bool parse_preferences(const std::vector<std::uint8_t>& data,
                       UiPreferences& preferences) {
    preferences = {};
    std::size_t fields = 0;
    for (std::size_t count = kOldestFieldCount; count <= kFieldCount; ++count) {
        if (data.size() == kMagic.size() + sizeof(std::uint32_t) * (count + 2)) fields = count;
    }
    if (fields == 0 || data.size() < kMagic.size() ||
        !std::equal(kMagic.begin(), kMagic.end(), data.begin())) {
        return false;
    }
    const std::size_t payload_size = data.size() - sizeof(std::uint32_t);
    std::size_t checksum_offset = payload_size;
    std::uint32_t stored_checksum = 0;
    if (!read_le(data, checksum_offset, stored_checksum) ||
        stored_checksum != checksum(data.data(), payload_size)) {
        return false;
    }

    std::size_t offset = kMagic.size();
    std::uint32_t version = 0;
    std::uint32_t theme = 0;
    std::uint32_t text_size = 0;
    std::uint32_t sound = 0;
    std::uint32_t led = 0;
    std::uint32_t pocket = 0;
    std::uint32_t depth = 1;
    UiPreferences parsed;
    // Each version appended one field, so an older file still parses and the
    // settings it never stored keep their defaults.
    if (!read_le(data, offset, version) ||
        version != static_cast<std::uint32_t>(fields - (kOldestFieldCount - 1)) ||
        !read_le(data, offset, theme) || !read_le(data, offset, text_size) ||
        !read_le(data, offset, sound) || !read_le(data, offset, led) ||
        !read_le(data, offset, parsed.history_retention) ||
        !read_le(data, offset, parsed.language) ||
        (fields >= 7 && !read_le(data, offset, pocket)) ||
        (fields >= 8 && !read_le(data, offset, depth)) ||
        offset != payload_size || sound > 1 || led > 1 || pocket > 1 || depth > 1) {
        return false;
    }
    parsed.theme = static_cast<ThemePreference>(theme);
    parsed.text_size = static_cast<TextSizePreference>(text_size);
    parsed.notification_sound = sound != 0;
    parsed.notification_led = led != 0;
    parsed.pocket_mode = pocket != 0;
    parsed.depth_3d = depth != 0;
    if (!valid(parsed)) return false;
    preferences = parsed;
    return true;
}

namespace {
bool validate_preference_bytes(const std::vector<std::uint8_t>& bytes) {
    UiPreferences preferences;return parse_preferences(bytes,preferences);
}
}
bool load_preferences(const std::string& path,UiPreferences& preferences) {
    preferences={};std::vector<std::uint8_t> bytes;
    if(!load_local_store(path,1024,validate_preference_bytes,bytes))return false;
    return bytes.empty() || parse_preferences(bytes,preferences);
}
bool save_preferences(const std::string& path,const UiPreferences& preferences) {
    return valid(preferences) && save_local_store(path,1024,validate_preference_bytes,
        serialize_preferences(preferences));
}
} // namespace tg3ds::ui
