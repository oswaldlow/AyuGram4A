#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tg3ds/mtproto/api.hpp"

namespace tg3ds::app::cache {

// Runtime budgets deliberately leave room for the UI model, a snapshot and
// its previous durable generation on the 3DS. The codec's larger limits stay
// strict corruption checks, rather than being used as an eviction policy.
constexpr std::size_t kHistoryMessageBudget = 8192;
constexpr std::size_t kHistoryWindowByteBudget = 4U * 1024U * 1024U;
constexpr std::size_t kAllHistoryByteBudget = 8U * 1024U * 1024U;

std::size_t message_memory_bytes(const mtproto::ApiMessage& message);
// Keeps a contiguous window containing anchor_id; zero follows the latest.
// Returns true when any records were evicted. A pruned prefix is not the
// beginning of Telegram history, so complete is cleared in that case.
bool bound_history_window(std::vector<mtproto::ApiMessage>& messages,
                          bool& complete, std::int32_t anchor_id = 0);

struct PeerNotifyCache {
    mtproto::ApiInputPeer peer;
    mtproto::ApiNotifySettings settings;
    std::int32_t topic_id = 0;
    std::uint64_t revision = 0;  // runtime causal ordering, not serialized
};

struct ForumTopicsCache {
    mtproto::ApiInputPeer peer;
    std::vector<mtproto::ApiForumTopic> topics;
    std::int32_t total_count = 0;
    bool complete = false;
};

struct ForumTopicHistoryCache {
    mtproto::ApiInputPeer peer;
    std::int32_t topic_id = 0;
    std::vector<mtproto::ApiMessage> messages;
    bool loaded = false;
    bool complete = false;
    std::int32_t local_read_inbox_max_id = 0;
    std::int32_t server_read_inbox_max_id = 0;
    std::int32_t read_outbox_max_id = 0;
    // Runtime scheduling only; a pending durable local watermark requeues on load.
    std::int64_t read_report_due_us = 0;
};

// The cache contains only Telegram-derived conversation data. Authentication
// material and MTProto sequencing remain in their own files. Keeping this
// boundary explicit makes cache invalidation safe when a different account is
// paired with the same SD card.
struct DialogCacheSnapshot {
    // v1..16 discarded TTL and media spoiler metadata. The controller must
    // remove their cached content before displaying it, preserving peers and
    // read state plus separately stored drafts/outbox/session credentials.
    bool privacy_metadata_missing = false;
    std::vector<mtproto::ApiContact> contacts;
    std::vector<mtproto::ApiInputPeer> recent_dialog_peers;
    // Telegram folder 1 has its own server ordering and pagination cursor.
    // Persisting the known order makes opening Archive instant while its
    // first live page refreshes in the background.
    std::vector<mtproto::ApiInputPeer> archived_dialog_peers;
    // Telegram keeps an independent pinned prefix for each built-in folder.
    // Persisting both prefixes preserves the exact cache-first order offline.
    std::vector<mtproto::ApiInputPeer> recent_pinned_peers;
    std::vector<mtproto::ApiInputPeer> archived_pinned_peers;
    // Retained while reading the v1 cache format; v2 derives this convenience
    // list from recent_dialog_peers.
    std::vector<std::int64_t> recent_dialog_user_ids;
    std::vector<std::int64_t> top_peer_user_ids;
    std::vector<std::vector<mtproto::ApiMessage>> histories;
    std::vector<bool> history_loaded;
    std::vector<bool> history_complete;
    std::vector<int> unread_counts;
    std::vector<mtproto::ApiMessage> dialog_previews;
    // Account-wide Telegram update cursor. Versioned with the same
    // account-bound, checksummed snapshot so cached rows and their cursor
    // can never be committed out of order.
    bool has_update_state = false;
    mtproto::UpdateState update_state;
    // Independent cursors for channels and supergroups. They are committed
    // atomically with messages for the same reason as the account cursor.
    std::vector<mtproto::ChannelUpdateState> channel_update_states;
    // Effective local inbox position, last server-confirmed inbox position,
    // and the other side's outbox receipt. Keeping both inbox values makes a
    // read action durable: after a crash the client can resend local > server
    // instead of resurrecting unread badges or pretending the RPC landed.
    std::vector<std::int32_t> read_inbox_max_ids;
    std::vector<std::int32_t> server_read_inbox_max_ids;
    std::vector<std::int32_t> read_outbox_max_ids;
    // Only forums the user has opened are retained. Lists and opened thread
    // histories are bounded by the codec and shown before any network refresh.
    std::vector<ForumTopicsCache> forum_topics;
    std::vector<ForumTopicHistoryCache> forum_topic_histories;
    std::vector<PeerNotifyCache> peer_notify_settings;
    mtproto::ApiNotifySettings users_notify_settings;
    mtproto::ApiNotifySettings chats_notify_settings;
    mtproto::ApiNotifySettings broadcasts_notify_settings;
};

// A missing cache is a normal first-run/offline condition. If the live
// generation is damaged, the loader recovers the previous complete,
// account-bound generation from `path.bak`. It reports failure only when no
// valid generation exists; the controller then starts with an empty snapshot
// without making the Telegram session unavailable.
bool load_dialog_cache(const std::string& path, std::int64_t user_id,
                       DialogCacheSnapshot& snapshot, std::string& error);
bool save_dialog_cache(const std::string& path, std::int64_t user_id,
                       const DialogCacheSnapshot& snapshot,
                       std::string& error);

#if defined(TG3DS_TESTING)
// Process-local filesystem fault injection; absent from production builds.
// Returning false simulates an I/O error before the named operation.
using FileOperationHook = bool (*)(const char* operation, const char* source,
                                   const char* target);
void set_file_operation_hook(FileOperationHook hook);
#endif

}  // namespace tg3ds::app::cache
