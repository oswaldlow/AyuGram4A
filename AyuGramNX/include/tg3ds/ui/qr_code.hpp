#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace tg3ds::ui {

// The compact encoder uses a fixed Version 6 / Medium-error-correction QR
// symbol. Keeping it fixed avoids a large general-purpose QR dependency on
// the 3DS while still retaining 106 bytes of byte-mode payload.
struct QrCode {
    static constexpr int kSize = 41;
    std::array<std::uint8_t, kSize * kSize> modules{};

    bool dark(int x, int y) const {
        return x >= 0 && x < kSize && y >= 0 && y < kSize &&
               modules[static_cast<std::size_t>(y * kSize + x)] != 0;
    }
};

// Encodes a local payload for a 3DS screen. This is intentionally generic:
// login and message links share exactly the same bounded, deterministic QR
// implementation. A too-long URL is rejected honestly rather than truncated.
bool encode_qr_payload(const std::string& payload, QrCode& qr,
                       std::string& error);

// Compatibility name for the login surface. New callers should use the
// payload-neutral function above.
bool encode_login_qr(const std::string& payload, QrCode& qr,
                     std::string& error);

}  // namespace tg3ds::ui
