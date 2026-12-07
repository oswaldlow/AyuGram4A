#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "tg3ds/model.hpp"
#include "tg3ds/mtproto/api.hpp"

namespace tg3ds::app::outbox {

// The transport sends one RPC at a time, but the product accepts a short
// conversational burst. Every logical message is persisted before it can
// reach the wire and keeps its Telegram random_id through retries/restarts.
struct Record {
    bool active = false;
    std::int64_t account_id = 0;
    // None is a text-only message. Photo/File records keep a private staged
    // copy on SD so deleting the original camera/file-picker entry cannot
    // invalidate a durable queue item. A non-empty source_path means that
    // private copy is still being prepared; it is cleared before any RPC.
    MediaKind media_kind = MediaKind::None;
    // Sticker queue entries point to an existing Telegram document. Only the
    // identity/reference/alt fields are durable; thumbnails stay an in-memory
    // picker cache and never turn a sticker send into a local upload.
    mtproto::ApiMedia remote_media;
    std::string text;
    // Outgoing rich-text metadata is part of the logical message and must
    // survive retries with the same random_id. The current bounded slice
    // accepts only validated custom-emoji entities.
    std::vector<mtproto::ApiTextEntity> entities;
    std::int64_t random_id = 0;
    mtproto::ApiInputPeer peer;
    MessageState state = MessageState::Queued;
    std::string error;
    std::int32_t after_id = 0;
    // The exact Telegram server id this logical message replies to. It must
    // survive restarts/retries alongside random_id, rather than being rebuilt
    // from whatever bounded history happens to be visible later.
    std::int32_t reply_to_message_id = 0;
    // Positive for a forum topic, including General (1). Keeping the route in
    // the durable record prevents a reconnect or UI navigation from draining
    // this message into the parent forum's General timeline.
    std::int32_t topic_id = 0;
    // Forward records use Telegram's messages.forwardMessages rather than
    // copying a body into sendMessage.  The source peer/id and the expected
    // media kind survive a restart with the same destination random_id.
    bool is_forward = false;
    mtproto::ApiInputPeer forward_from_peer;
    std::int32_t forward_message_id = 0;
    mtproto::ApiMediaKind forward_media_kind = mtproto::ApiMediaKind::None;
    // Telegram's "Hide sender name". It has to be durable: a forward that is
    // retried after a restart must arrive the way it was asked for, and a
    // request for anonymity that quietly becomes attribution is the one
    // failure mode this flag must not have.
    bool forward_drop_author = false;
    std::string local_path;
    std::string source_path;
    std::string file_name;
    std::string mime_type;
    std::string md5_checksum;
    std::int64_t file_size = 0;
    std::int64_t file_id = 0;
    std::int32_t uploaded_parts = 0;
    std::int32_t total_parts = 0;
    std::int32_t duration = 0;
    // Canonical Telegram 5-bit packed voice waveform. It is empty for every
    // media kind except Voice.
    std::vector<std::uint8_t> waveform;
};

using Records = std::vector<Record>;

// `Recovered` means the live generation was missing or damaged and a valid
// previous generation was restored before returning. `Unrecoverable` keeps
// every on-disk generation untouched so the controller can pause sending
// instead of silently replacing unsent messages.
enum class LoadStatus {
    Missing,
    Loaded,
    Recovered,
    Unrecoverable,
};

// The single-record overloads retain the v1 codec for migration tests and
// older development tools. Production writes use the queue overloads (v10),
// while queue reads accept every prior staged-media format as well.

std::vector<std::uint8_t> serialize(const Record& record);
bool parse(const std::vector<std::uint8_t>& data,
           std::int64_t expected_account_id, Record& record,
           std::string& error);

std::vector<std::uint8_t> serialize(const Records& records);
bool parse(const std::vector<std::uint8_t>& data,
           std::int64_t expected_account_id, Records& records,
           std::string& error);

// Missing is the canonical empty outbox and returns true. A corrupt or
// foreign-account file returns false and never yields a partial record.
bool load(const std::string& path, std::int64_t expected_account_id,
          Record& record, std::string& error,
          LoadStatus* status = nullptr);
bool load(const std::string& path, std::int64_t expected_account_id,
          Records& records, std::string& error,
          LoadStatus* status = nullptr);

// Writes a flushed temporary generation, retains the previous valid
// generation as `path.bak`, then atomically replaces the live file. A corrupt
// live generation is never overwritten. An inactive record removes all
// generations only after an explicit clear.
bool save(const std::string& path, const Record& record, std::string& error);
bool save(const std::string& path, const Records& records,
          std::string& error);
bool clear(const std::string& path, std::string& error);

#if defined(TG3DS_TESTING)
using FileOperationHook = bool (*)(const char* operation, const char* source,
                                   const char* target);
void set_file_operation_hook(FileOperationHook hook);
#endif

}  // namespace tg3ds::app::outbox
