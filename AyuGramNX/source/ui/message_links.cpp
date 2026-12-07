#include "tg3ds/ui/message_links.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <cstdio>

namespace tg3ds::ui {
namespace {

constexpr std::size_t kMaxLinksPerMessage = 8;
constexpr std::size_t kMaxLinkBytes = 4096;

bool next_utf8_scalar(const std::string& value, std::size_t& offset,
                      std::uint32_t& scalar) {
    if (offset >= value.size()) return false;
    const unsigned char first =
        static_cast<unsigned char>(value[offset++]);
    if (first < 0x80U) {
        scalar = first;
        return true;
    }
    std::size_t continuation = 0;
    std::uint32_t minimum = 0;
    if ((first & 0xe0U) == 0xc0U) {
        scalar = first & 0x1fU;
        continuation = 1;
        minimum = 0x80U;
    } else if ((first & 0xf0U) == 0xe0U) {
        scalar = first & 0x0fU;
        continuation = 2;
        minimum = 0x800U;
    } else if ((first & 0xf8U) == 0xf0U) {
        scalar = first & 0x07U;
        continuation = 3;
        minimum = 0x10000U;
    } else {
        return false;
    }
    if (continuation > value.size() - offset) return false;
    for (std::size_t index = 0; index < continuation; ++index) {
        const unsigned char next =
            static_cast<unsigned char>(value[offset++]);
        if ((next & 0xc0U) != 0x80U) return false;
        scalar = (scalar << 6U) | (next & 0x3fU);
    }
    return scalar >= minimum && scalar <= 0x10ffffU &&
           !(scalar >= 0xd800U && scalar <= 0xdfffU);
}

bool utf16_slice(const std::string& text, std::int32_t offset,
                 std::int32_t length, std::string& result) {
    result.clear();
    if (offset < 0 || length <= 0) return false;
    const std::int64_t end = static_cast<std::int64_t>(offset) + length;
    if (end > std::numeric_limits<std::int32_t>::max()) return false;
    std::int64_t units = 0;
    std::size_t bytes = 0;
    std::size_t start_bytes = 0;
    std::size_t end_bytes = 0;
    bool found_start = offset == 0;
    bool found_end = end == 0;
    while (bytes < text.size()) {
        if (units == offset) {
            found_start = true;
            start_bytes = bytes;
        }
        std::uint32_t scalar = 0;
        if (!next_utf8_scalar(text, bytes, scalar)) return false;
        units += scalar > 0xffffU ? 2 : 1;
        if (units == end) {
            found_end = true;
            end_bytes = bytes;
        }
    }
    if (!found_start || !found_end || end > units || start_bytes > end_bytes) {
        return false;
    }
    result.assign(text.data() + start_bytes, end_bytes - start_bytes);
    return !result.empty();
}

bool has_uri_scheme(const std::string& value) {
    if (value.empty() || !std::isalpha(static_cast<unsigned char>(value[0]))) {
        return false;
    }
    for (std::size_t index = 1; index < value.size(); ++index) {
        const unsigned char character =
            static_cast<unsigned char>(value[index]);
        if (character == ':') return true;
        if (!std::isalnum(character) && character != '+' && character != '-' &&
            character != '.') {
            return false;
        }
    }
    return false;
}

std::string direct_url_target(const std::string& visible) {
    if (has_uri_scheme(visible)) return visible;
    return "https://" + visible;
}

bool entity_is_link(MessageEntityKind kind) {
    return kind == MessageEntityKind::Url ||
           kind == MessageEntityKind::TextUrl ||
           kind == MessageEntityKind::Email || kind == MessageEntityKind::Phone;
}

}  // namespace

std::vector<MessageLink> message_links(const Message& message, bool spoilers_revealed) {
    std::vector<MessageLink> result;
    result.reserve(std::min(message.entities.size(), kMaxLinksPerMessage));
    for (const MessageEntity& entity : message.entities) {
        if (!entity_is_link(entity.kind) || result.size() >= kMaxLinksPerMessage) {
            continue;
        }
        if (!spoilers_revealed) {
            bool hidden = false;
            for (const auto& spoiler : message.entities) {
                if (spoiler.kind != MessageEntityKind::Spoiler) continue;
                std::string ignored;
                if (!utf16_slice(message.text, spoiler.offset, spoiler.length, ignored) ||
                    (static_cast<std::int64_t>(spoiler.offset) < static_cast<std::int64_t>(entity.offset) + entity.length &&
                     static_cast<std::int64_t>(entity.offset) < static_cast<std::int64_t>(spoiler.offset) + spoiler.length)) hidden = true;
            }
            if (hidden) continue;
        }
        std::string visible;
        if (!utf16_slice(message.text, entity.offset, entity.length, visible)) {
            continue;
        }
        std::string target;
        switch (entity.kind) {
            case MessageEntityKind::Url:
                target = direct_url_target(visible);
                break;
            case MessageEntityKind::TextUrl:
                target = entity.data;
                break;
            case MessageEntityKind::Email:
                target = "mailto:" + visible;
                break;
            case MessageEntityKind::Phone:
                target = "tel:" + visible;
                break;
            default:
                break;
        }
        if (target.empty() || target.size() > kMaxLinkBytes) continue;
        const auto duplicate = std::find_if(
            result.begin(), result.end(), [&target](const MessageLink& link) {
                return link.target == target;
            });
        if (duplicate == result.end()) {
            result.push_back({std::move(visible), std::move(target)});
        }
    }
    if(message.contact.present && !message.contact.phone_number.empty())
        result.push_back({message.contact.phone_number,"tel:"+message.contact.phone_number});
    if(message.location.present) {
        char coordinates[96];std::snprintf(coordinates,sizeof(coordinates),"https://maps.google.com/?q=%.6f,%.6f",
            message.location.latitude,message.location.longitude);
        result.push_back({message.location.title.empty()?"Location":message.location.title,coordinates});
    }
    return result;
}

}  // namespace tg3ds::ui
