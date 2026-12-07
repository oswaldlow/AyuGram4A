#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tg3ds/session.hpp"

namespace tg3ds::mtproto {

using RandomBytes = bool (*)(std::uint8_t* output, std::size_t size);

struct OutgoingEnvelope {
    std::int64_t server_salt = 0;
    std::int64_t session_id = 0;
    std::int64_t message_id = 0;
    std::int32_t sequence_number = 0;
    std::vector<std::uint8_t> body;
};

struct IncomingEnvelope {
    std::int64_t server_salt = 0;
    std::int64_t session_id = 0;
    std::int64_t message_id = 0;
    std::int32_t sequence_number = 0;
    std::vector<std::uint8_t> body;
};

bool encrypt_envelope(const SessionData& session,
                      const OutgoingEnvelope& envelope,
                      RandomBytes random_bytes,
                      std::vector<std::uint8_t>& packet, std::string& error);
bool decrypt_envelope(const SessionData& session,
                      std::int64_t expected_session_id,
                      const std::vector<std::uint8_t>& packet,
                      IncomingEnvelope& envelope, std::string& error);

}  // namespace tg3ds::mtproto
