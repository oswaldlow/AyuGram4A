#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "tg3ds/model.hpp"

namespace tg3ds::ui {

// A compact sticker surface. Recent/favorite documents and a lazily opened
// installed pack use Telegram's inline preview; downloading every sticker is
// never a prerequisite for sending its original document back to Telegram.
void draw_sticker_picker_top(const std::vector<MessageMedia>& stickers,
                             StickerPickerTab tab, std::size_t selected,
                             bool loading,
                             const std::string& pack_title = {});
void draw_sticker_picker_bottom(const std::vector<MessageMedia>& stickers,
                                StickerPickerTab tab, std::size_t selected,
                                bool loading);
void draw_sticker_pack_browser_top(const std::vector<StickerPack>& packs,
                                   std::size_t selected, bool loading,
                                   StickerPickerTab tab =
                                       StickerPickerTab::Packs,
                                   std::size_t chat_custom_emoji = 0);
void draw_sticker_pack_browser_bottom(const std::vector<StickerPack>& packs,
                                      std::size_t selected, bool loading,
                                      StickerPickerTab tab =
                                          StickerPickerTab::Packs,
                                      std::size_t chat_custom_emoji = 0);

}  // namespace tg3ds::ui
