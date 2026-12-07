#include "tg3ds/ui/link_view.hpp"

#include <citro2d.h>

#include <algorithm>
#include <string>

#include "tg3ds/ui/qr_code.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/text_layout.hpp"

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
constexpr std::size_t kTargetVisibleLines = 8;

struct QrCache {
    std::string payload;
    QrCode qr;
    std::string error;
    bool valid = false;
};

const QrCache& cached_qr(const std::string& payload) {
    static QrCache cache;
    if (cache.payload != payload) {
        cache.payload = payload;
        cache.valid = encode_qr_payload(payload, cache.qr, cache.error);
    }
    return cache;
}

float target_width(void*, float size, const std::string& text) {
    return r::text_width(size, text);
}

const std::vector<std::string>& target_lines(const std::string& target) {
    static std::string previous;
    static std::vector<std::string> rows;
    static float previous_font_width = 0;
    const float font_width = r::text_width(r::type::secondary, "M");
    if (previous != target || rows.empty() || font_width != previous_font_width) {
        previous = target;
        previous_font_width = font_width;
        rows = wrap_verbatim_lines({nullptr, target_width}, target,
                                   r::type::secondary, 272);
    }
    return rows;
}

void draw_qr(const QrCode& qr) {
    for (int y = 0; y < QrCode::kSize; ++y) {
        for (int x = 0; x < QrCode::kSize; ++x) {
            if (qr.dark(x, y)) {
                r::rect(kQrX + x * kModule, kQrY + y * kModule, kModule,
                        kModule, C2D_Color32(34, 36, 42, 255), 0.5f);
            }
        }
    }
}

}  // namespace

void draw_link_top(const MessageLink& link, std::size_t index,
                   std::size_t count) {
    r::begin_top();
    r::rounded(kCardX, kCardY, kCardSize, kCardSize, 8, r::color::white);
    const QrCache& cache = cached_qr(link.target);
    if (cache.valid) {
        draw_qr(cache.qr);
    } else {
        // A red paper plane meant "send" and read as a failure; neither is
        // true. The address simply did not fit in a code.
        r::circle(200, 80, 25, r::color::panel_high);
        r::icon(r::Icon::File, 200, 80, 20, r::color::dim,
                r::color::panel_high);
    }
    r::centered(r::surface_width() / 2, 164, r::type::title, r::color::ink,
                cache.valid ? "Open on your phone" : "QR code unavailable",
                340);
    const std::string page = count > 1
                                 ? "Link " + std::to_string(index + 1) +
                                       " of " + std::to_string(count)
                                 : "Message link";
    r::centered(r::surface_width() / 2, 188, r::type::secondary, r::color::dim, page, 340);
    const auto label = r::wrap(link.label, r::type::meta, 340, 2);
    for (std::size_t line = 0; line < label.size(); ++line) {
        r::centered(r::surface_width() / 2, 208 + line * 13.0f, r::type::meta, r::color::muted,
                    label[line], 340);
    }
}

void draw_link_bottom(const MessageLink& link, std::size_t index,
                      std::size_t count, std::size_t first_line) {
    r::begin_bottom();
    const QrCache& cache = cached_qr(link.target);
    r::line(14, 12, r::type::title, r::color::ink, "Open link", 292);
    const auto& lines = target_lines(link.target);
    const std::size_t maximum = lines.size() > kTargetVisibleLines
                                    ? lines.size() - kTargetVisibleLines : 0;
    const std::size_t first = std::min(first_line, maximum);
    r::rounded(12, 40, 296, 140, 14, r::color::panel_high);
    for (std::size_t line = 0; line < kTargetVisibleLines && first + line < lines.size(); ++line) {
        r::line(20, 51 + line * 15.0f, r::type::secondary, r::color::ink,
                lines[first + line], 272);
    }
    if (maximum > 0) {
        const float thumb = std::max(10.0f, 120.0f * kTargetVisibleLines / lines.size());
        r::rounded(300, 50, 2, 120, 1, r::color::faint);
        r::rounded(300, 50 + (120 - thumb) * first / maximum,
                   2, thumb, 1, r::color::blue);
    }
    // Nothing failed when a link is too long for a QR code: the address is
    // right there to read. Red is for errors and destructive actions.
    const std::string instruction =
        cache.valid ? "Scan the QR code with your phone."
                    : (maximum > 0 ? "Too long for a QR code. Scroll to read it all."
                                   : "Too long for a QR code. Full address above.");
    r::line(14, 185, r::type::secondary, r::color::muted, instruction, 292);
    if (maximum > 0)
        r::line(14, 202, r::type::meta, r::color::dim,
                "Lines " + std::to_string(first + 1) + "-" +
                    std::to_string(std::min(first + kTargetVisibleLines, lines.size())) +
                    " of " + std::to_string(lines.size()), 292);
    r::footer();
    // B returns to the actions sheet this was opened from - which is what
    // "Back" means on the twenty other screens that bind it.
    float x = r::key_hint(8, "B", "Back");
    if (count > 1) x = r::key_hint(x, "L/R", "Next link");
    if (maximum > 0) r::key_hint(x, "U/D", "Scroll");
    (void)index;
}

std::size_t link_target_line_count(const MessageLink& link) {
    return target_lines(link.target).size();
}

}  // namespace tg3ds::ui
