#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "tg3ds/mtproto/crypto.hpp"

namespace tg3ds::mtproto {

enum class IncomingMessageIdDisposition {
    Accepted,
    DuplicateOrStale,
    Invalid,
};

enum class SessionStateLoadStatus {
    Loaded,
    Missing,
    Unreadable,
    Invalid,
};

struct SessionState {
    static constexpr std::size_t kRememberedIncomingMessageIds = 32;

    std::int64_t session_id = 0;
    std::int64_t server_salt = 0;
    std::int64_t time_offset_seconds = 0;
    std::int64_t last_outgoing_message_id = 0;
    std::array<std::int64_t, kRememberedIncomingMessageIds>
        incoming_message_ids{};
    std::uint32_t incoming_message_id_count = 0;
    std::uint32_t content_sequence = 0;

    void reset(std::int64_t new_session_id);
    // Starts a fresh MTProto session after the server rejects a message id as
    // too far in the future. The auth key lives outside this struct; keep the
    // server-issued salt and the freshly learned clock correction, but discard
    // every value that is meaningful only inside the old session.
    void restart_preserving_transport_state(std::int64_t new_session_id);
    bool initialized() const;
    std::int64_t next_outgoing_message_id(std::int64_t local_microseconds);
    std::int32_t next_sequence_number(bool content_related);
    IncomingMessageIdDisposition classify_incoming_message_id(
        std::int64_t message_id) const;
    IncomingMessageIdDisposition accept_incoming_message_id(
        std::int64_t message_id);
    void update_time_offset_from_server_message_id(
        std::int64_t server_message_id, std::int64_t local_microseconds);
};

SessionStateLoadStatus load_session_state(const std::string& path,
                                          const AuthKeyId& key_id,
                                          SessionState& state,
                                          std::string& error);
bool save_session_state(const std::string& path, const AuthKeyId& key_id,
                        const SessionState& state, std::string& error);

}  // namespace tg3ds::mtproto
