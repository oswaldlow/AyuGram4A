// Sporegram host preview — fictional account, chats and history.
//
// Everything here is invented. Russian and English side by side, because the
// interface is Russian first and both scripts have to fit the same boxes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tg3ds/model.hpp"

namespace preview {

// A signed-in account with a populated chat list and nothing open.
tg3ds::AppModel make_ready_model();

// What the archive holds, for the strip's "Архив" position.
std::vector<tg3ds::Dialog> archived_dialogs();

// The QR login screen, waiting for a phone to scan it.
tg3ds::AppModel make_login_model();

// The history the fake controller loads when a chat is opened. Dialogs
// without a scripted history get a short generic one.
std::vector<tg3ds::Message> history_for(const tg3ds::Dialog& dialog);

// Optional JPEG/PNG used as a photo message's thumbnail; empty if absent.
void set_photo_bytes(std::vector<std::uint8_t> bytes);

}  // namespace preview
