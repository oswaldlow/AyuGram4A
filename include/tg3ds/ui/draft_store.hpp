#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "tg3ds/ui/draft_editor.hpp"

namespace tg3ds::ui {

// Drafts belong to a dialog and must survive leaving the chat, a network
// drop, sleep, and an ordinary restart. They are stored beside the session
// on the SD card in a small versioned record with a checksum; a foreign or
// damaged file is ignored rather than partially trusted.
std::vector<std::uint8_t> serialize_drafts(const DraftMap& drafts, std::int64_t account_id = 0);
bool parse_drafts(const std::vector<std::uint8_t>& data, DraftMap& drafts,
                  std::int64_t account_id = 0, bool allow_legacy = true);

// Returns true when the file is absent or valid. A present but unreadable
// file leaves `drafts` empty and returns false.
bool load_drafts(const std::string& path, DraftMap& drafts, std::int64_t account_id = 0);

// Writes a validated generation through a FAT-compatible recovery rotation.
bool save_drafts(const std::string& path, const DraftMap& drafts, std::int64_t account_id = 0);

}  // namespace tg3ds::ui
