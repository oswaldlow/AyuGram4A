#pragma once
#include <cstdint>
#include <memory>
#include <vector>

namespace tg3ds {
struct AvatarKey {
    std::int64_t account = 0, dialog = 0, photo = 0;
    bool valid() const { return account > 0 && dialog != 0 && photo != 0; }
};
inline bool operator==(const AvatarKey& a, const AvatarKey& b) {
    return a.account==b.account && a.dialog==b.dialog && a.photo==b.photo;
}
inline bool operator!=(const AvatarKey& a, const AvatarKey& b) { return !(a==b); }
struct ProfilePhoto {
    // Unknown/min omission must not erase a previously resolved photograph.
    bool known = false;
    std::int64_t id = 0;
    std::int32_t dc_id = 0;
    // Immutable ownership keeps model/checkpoint copies cheap. This is a tiny
    // Telegram preview, never decoded pixels or a full downloaded photograph.
    std::shared_ptr<const std::vector<std::uint8_t>> preview;
    static constexpr std::size_t kMaxPreviewBytes = 2048;
};
} // namespace tg3ds
