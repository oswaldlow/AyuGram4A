#include "tg3ds/app_identity.hpp"
#include "tg3ds/ui/qr_view.hpp"

#include <citro2d.h>

#include <string>

#include "tg3ds/ui/qr_code.hpp"
#include "tg3ds/ui/render.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

constexpr float kCardX = 124.0f;
constexpr float kCardY = 4.0f;
constexpr float kCardSize = 152.0f;
constexpr float kModule = 3.0f;
constexpr float kQrSize = QrCode::kSize * kModule;
constexpr float kQrX = 200.0f - kQrSize / 2.0f;
constexpr float kQrY = 80.0f - kQrSize / 2.0f;

bool is_expired(const AppModel& model) {
    return model.phase == AppPhase::AuthQrExpired;
}

bool is_waiting(const AppModel& model) {
    return model.phase == AppPhase::AuthQrConfig ||
           model.phase == AppPhase::AuthQrLoading ||
           model.phase == AppPhase::AuthQrImporting;
}

const QrCode* cached_qr(const std::string& payload) {
    struct Cache {
        std::string payload;
        QrCode qr;
        bool valid = false;
    };
    static Cache cache;
    if (cache.payload != payload) {
        cache.payload = payload;
        std::string error;
        cache.valid = encode_login_qr(payload, cache.qr, error);
    }
    return cache.valid ? &cache.qr : nullptr;
}

void action_button(float y, u32 fill, u32 ink, const char* key,
                   const std::string& label) {
    r::rounded(14, y, 292, 36, 18, fill);
    const float key_width = r::text_width(r::type::meta, key) + 8.0f;
    const float label_width = r::text_width(r::type::body, label);
    const float group_width = key_width + 5.0f + label_width;
    const float x = 160.0f - group_width / 2.0f;
    r::rounded(x, y + 10, key_width, 16, 8,
               C2D_Color32(255, 255, 255, 42));
    r::centered(x + key_width / 2.0f, y + 12, r::type::meta, ink, key,
                key_width - 2.0f);
    r::line(x + key_width + 5.0f, y + 9, r::type::body, ink, label,
            label_width + 2.0f);
}

}  // namespace

void draw_login_qr_top(const AppModel& model) {
    r::begin_top();
    // Same quiet corner mark as the other sign-in steps: the code leads,
    // the identity is present without competing with it.
    r::line(14, 12, r::type::meta, r::color::brand, app::kBrand, 140);
    r::rounded(kCardX, kCardY, kCardSize, kCardSize, 8,
               is_expired(model) ? r::color::panel_high : r::color::white);

    const QrCode* qr = model.auth_qr_url.empty()
                           ? nullptr
                           : cached_qr(model.auth_qr_url);
    if (qr != nullptr) {
        const u32 dark = is_expired(model)
                             ? C2D_Color32(143, 146, 156, 72)
                             : C2D_Color32(34, 36, 42, 255);
        for (int y = 0; y < QrCode::kSize; ++y) {
            for (int x = 0; x < QrCode::kSize; ++x) {
                if (qr->dark(x, y)) {
                    r::rect(kQrX + x * kModule, kQrY + y * kModule,
                            kModule, kModule, dark, 0.5f);
                }
            }
        }
    } else {
        // Never a blue disc with a white paper plane here: that is Telegram's
        // own logo and their terms forbid an app using it. The placeholder
        // carries our own wordmark instead.
        r::centered(r::surface_width() / 2, 66, r::type::hero, r::color::brand, app::kBrand, 200);
    }

    // "Preparing sign-in" and "Signing you in" are both real waits: the token
    // request and, after a scan, the poll that finishes the login.
    if (model.phase == AppPhase::AuthQrLoading ||
        model.phase == AppPhase::AuthQrImporting) {
        r::waiting_dots(200, 196, r::color::brand);
    }
    const std::string title = is_expired(model)
                                  ? "Get a new sign-in code"
                                  : (model.phase == AppPhase::AuthQrImporting
                                         ? "Signing you in"
                                         : (is_waiting(model)
                                                ? "Preparing sign-in"
                                                : "Scan with Telegram"));
    r::centered(r::surface_width() / 2, 162, r::type::title, r::color::ink, title, 330);
    const std::string detail = model.detail.empty()
                                   ? "Keep this screen open"
                                   : model.detail;
    const auto lines = r::wrap(detail, r::type::secondary, 330, 2);
    for (std::size_t index = 0; index < lines.size(); ++index) {
        r::centered(r::surface_width() / 2, 186 + index * 15.0f, r::type::secondary,
                    r::color::dim, lines[index], 330);
    }
}

void draw_login_qr_bottom(const AppModel& model) {
    r::begin_bottom();
    r::line(18, 18, r::type::title, r::color::ink,
            "Sign in with QR code", 284);
    r::line(18, 48, r::type::secondary, r::color::muted,
            "1. Open Telegram on your phone", 284);
    r::line(18, 65, r::type::secondary, r::color::muted,
            "2. Settings > Devices", 284);
    r::line(18, 82, r::type::secondary, r::color::muted,
            "3. Link Desktop Device", 284);
    r::line(18, 106, r::type::meta, r::color::faint,
            "The code is used only for this console", 284);

    if (is_expired(model)) {
        action_button(126, r::color::blue, r::color::white, "Y",
                      "New code");
        action_button(168, r::color::panel_high, r::color::ink, "X",
                      "Use phone number instead");
    } else if (!is_waiting(model)) {
        action_button(168, r::color::panel_high, r::color::ink, "X",
                      "Use phone number instead");
    }

    r::footer();
    float x = r::key_hint(8, "B", "Cancel");
    if (!is_waiting(model)) {
        x = r::key_hint(x, "X", "Phone");
    }
    if (is_expired(model)) {
        (void)r::key_hint(x, "Y", "New code");
    }
}

}  // namespace tg3ds::ui
