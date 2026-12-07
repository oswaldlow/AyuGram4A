#pragma once

#include <cstddef>

#include "tg3ds/model.hpp"

namespace tg3ds::ui {

struct VisualFixture {
    const char* name;
    AppModel model;
    bool open_composer = false;
    bool open_settings = false;
    bool open_media_viewer = false;
    bool open_attachment_picker = false;
    bool open_attachment_preview = false;
    bool open_sticker_picker = false;
    bool open_sticker_packs = false;
    bool open_reply_composer = false;
    bool open_message_actions = false;
    bool open_forward_picker = false;
    bool open_reaction_picker = false;
    bool open_link_viewer = false;
    // Kept last so legacy aggregate fixture initializers remain stable.
    bool open_emoji_picker = false;
    bool open_custom_emoji_picker = false;
    bool zoom_photo = false;
};

bool prepare_visual_fixture_media();
std::size_t visual_fixture_count();
VisualFixture make_visual_fixture(std::size_t index);

}  // namespace tg3ds::ui
