#include "tg3ds/ui/sticker_view.hpp"

#include <algorithm>
#include <cstdint>
#include <string>

#include <citro2d.h>

#include "tg3ds/ui/media_renderer.hpp"
#include "tg3ds/ui/render.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

constexpr std::size_t kColumns = 4;
constexpr std::size_t kRows = 3;
constexpr std::size_t kPageSize = kColumns * kRows;
constexpr float kGridLeft = 10.0f;
constexpr float kGridTop = 54.0f;
constexpr float kGridStepX = 75.0f;
constexpr float kGridStepY = 48.0f;
constexpr float kCardWidth = 66.0f;
constexpr float kCardHeight = 42.0f;

Message preview_message(const MessageMedia& media, std::size_t index) {
    Message message;
    // A stable synthetic id identifies this picker position. The texture
    // content hash/path additionally distinguishes signed document IDs.
    message.id = -1000 - static_cast<std::int64_t>(index);
    message.media = media;
    message.media.kind = MediaKind::Sticker;
    return message;
}

std::string label_for(const MessageMedia& media) {
    return media.alt.empty() ? "Sticker" : media.alt;
}

const char* title_for(StickerPickerTab tab) {
    switch (tab) {
        case StickerPickerTab::Favorites: return "Favorite stickers";
        case StickerPickerTab::Packs: return "Sticker pack";
        case StickerPickerTab::CustomEmoji: return "Custom emoji";
        case StickerPickerTab::Recent: return "Recent stickers";
    }
    return "Stickers";
}

const char* empty_label_for(StickerPickerTab tab) {
    switch (tab) {
        case StickerPickerTab::Favorites: return "No favorite stickers";
        case StickerPickerTab::Packs: return "No stickers in this pack";
        case StickerPickerTab::CustomEmoji:
            return "No custom emoji in this chat yet";
        case StickerPickerTab::Recent: return "No recent stickers";
    }
    return "No stickers";
}

const char* tab_label(StickerPickerTab tab) {
    switch (tab) {
        case StickerPickerTab::Recent: return "Recent";
        case StickerPickerTab::Favorites: return "Favorites";
        case StickerPickerTab::Packs: return "Packs";
        case StickerPickerTab::CustomEmoji: return "Emoji";
    }
    return "Stickers";
}

void draw_tabs(StickerPickerTab selected) {
    constexpr float kTabWidth = 74.0f;
    constexpr float kTabLeft = 4.0f;
    constexpr float kTabGap = 6.0f;
    for (std::size_t index = 0; index < 4; ++index) {
        const StickerPickerTab tab = static_cast<StickerPickerTab>(index);
        const bool active = tab == selected;
        const float x = kTabLeft + static_cast<float>(index) *
                                      (kTabWidth + kTabGap);
        r::rounded(x, 28, kTabWidth, 18, 6,
                   active ? r::color::blue : r::color::panel);
        r::centered(x + kTabWidth / 2.0f, 30, r::type::tiny,
                    active ? r::color::white : r::color::muted,
                    tab_label(tab), kTabWidth - 8);
    }
}

void draw_sticker_fallback(float center_x, float center_y, float size,
                           const MessageMedia& media, u32 ink,
                           u32 background, float label_y,
                           float label_width) {
    r::icon(r::Icon::Sticker, center_x, center_y, size, ink, background);
    if (!media.alt.empty()) {
        r::centered(center_x, label_y, r::type::tiny, ink, media.alt,
                    label_width);
    }
}

void draw_empty_top(StickerPickerTab tab, bool loading) {
    r::begin_top();
    r::line(12, 8, r::type::title, r::color::ink, title_for(tab), 300);
    r::rounded(70, 45, 260, 132, 12, r::color::panel);
    r::icon(r::Icon::Sticker, 200, 88, 31, r::color::blue, r::color::panel);
    r::centered(r::surface_width() / 2, 123, r::type::large, r::color::ink,
                loading ? "Loading stickers" : empty_label_for(tab), 220);
    const char* detail = "Send one in Telegram, then open this again";
    if (loading) {
        detail = tab == StickerPickerTab::Packs
                     ? "Getting stickers from this pack"
                     : "Your stickers will appear here";
    } else if (tab == StickerPickerTab::Favorites) {
        detail = "Save one from Recent or Packs, then open this again";
    } else if (tab == StickerPickerTab::Packs) {
        detail = "Refresh this pack or choose another one";
    } else if (tab == StickerPickerTab::CustomEmoji) {
        detail = "Custom emoji used in this open chat appear here";
    }
    r::centered(r::surface_width() / 2, 149, r::type::body, r::color::muted, detail, 230);
}

void draw_grid_card(const MessageMedia& media, std::size_t index, float x,
                    float y, bool selected) {
    const u32 fill = selected ? r::color::blue : r::color::panel_high;
    const u32 ink = selected ? r::color::white : r::color::ink;
    r::rounded(x, y, kCardWidth, kCardHeight, 7, fill);
    const Message message = preview_message(media, index);
    if (!draw_media_thumbnail(message, x + 4, y + 3, kCardWidth - 8,
                              kCardHeight - 7, false)) {
        draw_sticker_fallback(x + kCardWidth / 2.0f, y + 16.0f, 12.0f, media,
                              ink, fill, y + 26.0f, kCardWidth - 8);
    }
}

}  // namespace

void draw_sticker_picker_top(const std::vector<MessageMedia>& stickers,
                             StickerPickerTab tab, std::size_t selected,
                             bool loading, const std::string& pack_title) {
    if (stickers.empty() || selected >= stickers.size()) {
        draw_empty_top(tab, loading);
        return;
    }

    const MessageMedia& sticker = stickers[selected];
    r::begin_top();
    const std::string title =
        tab == StickerPickerTab::Packs && !pack_title.empty()
            ? pack_title
            : std::string(title_for(tab));
    r::line(12, 8, r::type::title, r::color::ink, title, 260);
    r::line((r::surface_width() - 12), 10, r::type::meta,
            loading ? r::color::blue : r::color::dim,
            loading ? "Refreshing" : std::to_string(stickers.size()), 90,
            C2D_AlignRight);
    r::rounded(94, 31, 212, 158, 14, r::color::panel);
    const Message message = preview_message(sticker, selected);
    if (!draw_media_thumbnail(message, 102, 39, 196, 142)) {
        draw_sticker_fallback(200, 102, 38, sticker, r::color::blue,
                              r::color::panel, 139, 174);
    }
    // The footer below names A and SELECT for this exact tab; spelling them
    // out again up here, in prose, was the same keys in a third style.
    r::centered(r::surface_width() / 2, 200, r::type::body, r::color::ink, label_for(sticker),
                300);
}

void draw_sticker_picker_bottom(const std::vector<MessageMedia>& stickers,
                                StickerPickerTab tab, std::size_t selected,
                                bool loading) {
    r::begin_bottom();
    r::line(12, 10, r::type::title, r::color::ink,
            tab == StickerPickerTab::CustomEmoji ? "Custom emoji"
                                                  : "Stickers",
            200);
    if (loading) {
        r::line(308, 12, r::type::meta, r::color::blue, "Refreshing", 100,
                C2D_AlignRight);
    } else if (!stickers.empty()) {
        r::line(308, 12, r::type::meta, r::color::dim,
                std::to_string(selected + 1) + " / " +
                    std::to_string(stickers.size()),
                100, C2D_AlignRight);
    }

    draw_tabs(tab);

    if (stickers.empty()) {
        r::rounded(10, 57, 300, 126, 10, r::color::panel);
        r::icon(r::Icon::Sticker, 160, 99, 23, r::color::blue,
                r::color::panel);
        r::centered(r::surface_width() / 2, 129, r::type::body, r::color::muted,
                    loading ? "Getting stickers" : "Nothing to choose yet",
                    250);
        r::footer();
        float x = r::key_hint(8, "B", "Back");
        x = r::key_hint(x, "L/R", "Tabs");
        r::key_hint(x, "X", "Media");
        return;
    }

    const std::size_t first = r::page_first(selected, stickers.size(), kPageSize);
    for (std::size_t row = 0; row < kRows; ++row) {
        for (std::size_t column = 0; column < kColumns; ++column) {
            const std::size_t index = first + row * kColumns + column;
            if (index >= stickers.size()) break;
            draw_grid_card(stickers[index], index,
                           kGridLeft + static_cast<float>(column) * kGridStepX,
                           kGridTop + static_cast<float>(row) * kGridStepY,
                           index == selected);
        }
    }
    r::footer();
    float x = r::key_hint(8, "A",
                          tab == StickerPickerTab::CustomEmoji ? "Insert"
                                                               : "Send");
    x = r::key_hint(x, "B", "Back");
    x = r::key_hint(x, "L/R", "Tabs");
    if (tab != StickerPickerTab::CustomEmoji) {
        x = r::key_hint(x, "SELECT",
                        tab == StickerPickerTab::Favorites ? "Remove"
                                                           : "Save");
    }
    r::key_hint(x, "Pad", "Move");
}

void draw_sticker_pack_browser_top(const std::vector<StickerPack>& packs,
                                   std::size_t selected, bool loading,
                                   StickerPickerTab tab,
                                   std::size_t chat_custom_emoji) {
    const bool custom = tab == StickerPickerTab::CustomEmoji;
    const bool chat_row = custom && chat_custom_emoji != 0;
    const std::size_t total = packs.size() + (chat_row ? 1U : 0U);
    r::begin_top();
    r::line(12, 8, r::type::title, r::color::ink,
            custom ? "Emoji packs" : "Sticker packs", 300);
    if (total == 0 || selected >= total) {
        r::rounded(70, 45, 260, 132, 12, r::color::panel);
        r::icon(r::Icon::Sticker, 200, 88, 31, r::color::blue,
                r::color::panel);
        r::centered(r::surface_width() / 2, 123, r::type::large, r::color::ink,
                    loading ? "Loading packs"
                            : (custom ? "No emoji packs"
                                      : "No sticker packs"),
                    220);
        r::centered(r::surface_width() / 2, 149, r::type::body, r::color::muted,
                    loading ? "Getting your installed packs"
                            : (custom ? "Use or install custom emoji first"
                                      : "Install a pack in Telegram first"),
                    230);
        return;
    }

    const bool selected_chat = chat_row && selected == 0;
    const StickerPack* pack = selected_chat
                                  ? nullptr
                                  : &packs[selected - (chat_row ? 1U : 0U)];
    r::line((r::surface_width() - 12), 10, r::type::meta,
            loading ? r::color::blue : r::color::dim,
            loading ? "Refreshing" : std::to_string(total), 90,
            C2D_AlignRight);
    r::rounded(54, 42, 292, 132, 14, r::color::panel);
    r::icon(r::Icon::Sticker, 104, 104, 33, r::color::blue,
            r::color::panel);
    r::line(148, 71, r::type::large, r::color::ink,
            selected_chat
                ? "Used in this chat"
                : (pack->title.empty()
                       ? (custom ? "Emoji pack" : "Sticker pack")
                       : pack->title),
            170);
    std::string detail = selected_chat
                             ? std::to_string(chat_custom_emoji) + " emoji"
                             : std::to_string(
                                   std::max<std::int32_t>(0, pack->count)) +
                                   (custom ? " emoji" : " stickers");
    // Keep this ASCII-only: the 3DS fallback font has intentionally limited
    // punctuation coverage, and this status must never turn into tofu.
    if (!selected_chat && !custom && pack->emojis) detail += " / Emoji pack";
    else if (!selected_chat && pack->masks) detail += " / Masks";
    else if (!selected_chat && pack->archived) detail += " / Archived";
    r::line(148, 103, r::type::body, r::color::muted, detail, 170);
    if (!selected_chat && !pack->short_name.empty()) {
        r::line(148, 130, r::type::meta, r::color::dim,
                "t.me/addstickers/" + pack->short_name, 170);
    } else if (selected_chat) {
        r::line(148, 130, r::type::meta, r::color::dim,
                "Cached from visible messages", 170);
    }
}

void draw_sticker_pack_browser_bottom(const std::vector<StickerPack>& packs,
                                      std::size_t selected, bool loading,
                                      StickerPickerTab tab,
                                      std::size_t chat_custom_emoji) {
    const bool custom = tab == StickerPickerTab::CustomEmoji;
    const bool chat_row = custom && chat_custom_emoji != 0;
    const std::size_t total = packs.size() + (chat_row ? 1U : 0U);
    r::begin_bottom();
    r::line(12, 10, r::type::title, r::color::ink,
            custom ? "Emoji packs" : "Sticker packs", 200);
    if (loading) {
        r::line(308, 12, r::type::meta, r::color::blue, "Refreshing", 100,
                C2D_AlignRight);
    } else if (total != 0) {
        r::line(308, 12, r::type::meta, r::color::dim,
                std::to_string(selected + 1) + " / " +
                    std::to_string(total),
                100, C2D_AlignRight);
    }
    draw_tabs(tab);

    if (total == 0) {
        r::rounded(10, 57, 300, 126, 10, r::color::panel);
        r::icon(r::Icon::Sticker, 160, 99, 23, r::color::blue,
                r::color::panel);
        r::centered(r::surface_width() / 2, 129, r::type::body, r::color::muted,
                    loading ? "Getting installed packs"
                            : "Nothing to open yet",
                    250);
        r::footer();
        float x = r::key_hint(8, "B", "Back");
        x = r::key_hint(x, "L/R", "Tabs");
        r::key_hint(x, "X", "Media");
        return;
    }

    constexpr std::size_t kRows = 4;
    const std::size_t first = r::page_first(selected, total, kRows);
    for (std::size_t row = 0; row < kRows; ++row) {
        const std::size_t index = first + row;
        if (index >= total) break;
        const bool current_chat = chat_row && index == 0;
        const StickerPack* pack = current_chat
                                      ? nullptr
                                      : &packs[index - (chat_row ? 1U : 0U)];
        const float y = 55.0f + static_cast<float>(row) * 34.0f;
        const bool active = index == selected;
        const u32 fill = active ? r::color::blue : r::color::panel_high;
        const u32 ink = active ? r::color::white : r::color::ink;
        r::rounded(10, y, 300, 30, 7, fill);
        r::icon(r::Icon::Sticker, 26, y + 15, 10, ink, fill);
        r::line(43, y + 5, r::type::body, ink,
                current_chat
                    ? "Used in this chat"
                    : (pack->title.empty()
                           ? (custom ? "Emoji pack" : "Sticker pack")
                           : pack->title),
                192);
        std::string detail = current_chat
                                 ? std::to_string(chat_custom_emoji) + " emoji"
                                 : std::to_string(
                                       std::max<std::int32_t>(0, pack->count));
        if (!current_chat && (custom || pack->emojis)) detail += " emoji";
        else if (!current_chat && pack->masks) detail += " masks";
        r::line(43, y + 18, r::type::meta,
                active ? r::color::white : r::color::muted, detail, 192);
        r::line(298, y + 10, r::type::meta,
                active ? r::color::white : r::color::dim, "Open", 52,
                C2D_AlignRight);
    }
    r::footer();
    float x = r::key_hint(8, "A", "Open");
    x = r::key_hint(x, "B", "Back");
    x = r::key_hint(x, "L/R", "Tabs");
    r::key_hint(x, "Pad", "Move");
}

}  // namespace tg3ds::ui
