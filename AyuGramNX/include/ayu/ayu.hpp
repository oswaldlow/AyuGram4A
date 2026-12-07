// AyuGram NX — AyuGram's own features, ported from AyuGram4A.
//
// AyuGram4A (com.radolyn.ayugram) adds three things to its Telegram client,
// and this is the same three for the Switch:
//
//   Ghost mode        AyuConfig.sendReadPackets / sendOnlinePackets /
//                     sendUploadProgress / markReadAfterSend. Read receipts,
//                     "online" and "typing…" are simply not sent; the
//                     account always reports offline. markReadAfterSend
//                     reads a chat for real the moment you write in it,
//                     since replying without reading would give you away.
//
//   Message history   AyuConfig.saveDeletedMessages / saveMessagesHistory.
//                     A message deleted by anyone stays on this console,
//                     marked as deleted; every edit keeps the text it
//                     replaced. Stored per account on the SD card, so
//                     clearing the cache does not lose it — the difference
//                     AyuGram's README draws between "saves" and "caches".
//
//   Message filters   AyuConfig.regexFiltersEnabled / regexFiltersInChats /
//                     regexFiltersCaseInsensitive. Messages whose text
//                     matches any filter are hidden (ads, spam) in groups
//                     and channels, and in private chats too when
//                     regexFiltersInChats is on.
//
// Settings live in sdmc:/switch/ayugram-nx/ayugram.ini. The interface reads
// and writes them through config(); the controller asks the predicates below.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ayu {

struct Config {
    // Ghost mode. "send_*" true is ordinary Telegram behaviour.
    bool send_read_packets = true;
    bool send_online_packets = true;
    bool send_typing_packets = true;   // sendUploadProgress: typing/uploading
    bool mark_read_after_send = true;

    // Message history.
    bool save_deleted_messages = true;
    bool save_messages_history = true;

    // Filters.
    bool regex_filters_enabled = false;
    bool regex_filters_in_chats = false;
    bool regex_filters_case_insensitive = true;
    std::vector<std::string> regex_filters;

    // The marks drawn beside a message's time. AyuGram4A's defaults are an
    // emoji; these are words, because the console's shared fonts have no
    // emoji and the emoji pack is for message text.
    std::string deleted_mark = "deleted";
    std::string edited_mark = "edited";
};

Config& config();
void load_config(const std::string& path);
bool save_config();

// AyuConfig.isGhostModeActive / setGhostMode: all three senders off.
bool ghost_mode_active();
void set_ghost_mode(bool enabled);

// ── Filters ─────────────────────────────────────────────────────────────────

// True when `text` matches an enabled filter. Private chats are filtered
// only with regexFiltersInChats on.
bool filtered(const std::string& text, bool private_chat);
// Validates a pattern before it is saved; returns an error or "".
std::string check_pattern(const std::string& pattern);

// ── Message history ─────────────────────────────────────────────────────────

// A message as it was kept: enough to draw it again, nothing more. Media is
// recorded by its label ("Photo", "Voice message"), not by its bytes.
struct SavedMessage {
    std::int32_t peer_type = 0;   // mtproto::ApiPeerType as an integer
    std::int64_t peer_id = 0;
    std::int32_t id = 0;
    std::int32_t date = 0;        // when it was sent
    std::int32_t recorded = 0;    // when it was deleted / replaced
    bool outgoing = false;
    std::string author;
    std::string text;
    std::string media;
};

class History {
   public:
    // Per account; the directory is created when missing.
    void open(const std::string& directory, std::int64_t account_id);
    bool is_open() const { return account_id_ != 0; }

    void record_deleted(const SavedMessage& message);
    // The version an edit replaced.
    void record_edit(const SavedMessage& previous);

    // Deleted messages of one chat, oldest first.
    std::vector<SavedMessage> deleted_in(std::int32_t peer_type,
                                         std::int64_t peer_id) const;
    // Earlier versions of one message, oldest first.
    std::vector<SavedMessage> edits_of(std::int32_t peer_type, std::int64_t peer_id,
                                       std::int32_t id) const;
    std::size_t edit_count(std::int32_t peer_type, std::int64_t peer_id,
                           std::int32_t id) const;
    bool was_deleted(std::int32_t peer_type, std::int64_t peer_id,
                     std::int32_t id) const;

    // Settings → AyuGram → "Clear saved history".
    void clear();
    std::size_t deleted_total() const { return deleted_.size(); }
    std::size_t edits_total() const { return edits_.size(); }

   private:
    void append(const std::string& file, const SavedMessage& message);
    void load(const std::string& file, std::vector<SavedMessage>& into);

    std::string directory_;
    std::int64_t account_id_ = 0;
    std::vector<SavedMessage> deleted_;
    std::vector<SavedMessage> edits_;
};

History& history();

}  // namespace ayu
