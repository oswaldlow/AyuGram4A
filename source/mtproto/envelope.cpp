#include "tg3ds/mtproto/envelope.hpp"

#include <algorithm>
#include <cstddef>
#include <vector>

#include "tg3ds/mtproto/crypto.hpp"
#include "tg3ds/mtproto/tl.hpp"

namespace tg3ds::mtproto {
namespace {

constexpr std::size_t kOuterHeaderSize = 24;
constexpr std::size_t kEncryptedHeaderSize = 32;
constexpr std::size_t kMinimumPadding = 12;
constexpr std::size_t kMaximumPadding = 1024;
constexpr std::size_t kMaximumBodySize = 4 * 1024 * 1024;

}  // namespace

bool encrypt_envelope(const SessionData& session,
                      const OutgoingEnvelope& envelope,
                      RandomBytes random_bytes,
                      std::vector<std::uint8_t>& packet, std::string& error) {
    if (random_bytes == nullptr || !envelope.session_id ||
        envelope.message_id <= 0 || (envelope.message_id & 3) != 0 ||
        envelope.sequence_number < 0 || envelope.body.empty() ||
        envelope.body.size() % 4 != 0 ||
        envelope.body.size() > kMaximumBodySize) {
        error = "invalid outgoing MTProto envelope";
        return false;
    }

    TlWriter writer;
    writer.put_i64(envelope.server_salt);
    writer.put_i64(envelope.session_id);
    writer.put_i64(envelope.message_id);
    writer.put_i32(envelope.sequence_number);
    writer.put_i32(static_cast<std::int32_t>(envelope.body.size()));
    writer.put_raw(envelope.body);
    std::vector<std::uint8_t> plaintext = writer.take();
    if (plaintext.size() < kEncryptedHeaderSize) {
        error = "MTProto plaintext is too small";
        return false;
    }

    std::size_t padding = 16 - (plaintext.size() % 16);
    if (padding < kMinimumPadding) {
        padding += 16;
    }
    if (padding > kMaximumPadding) {
        error = "MTProto padding is invalid";
        return false;
    }
    const std::size_t original_size = plaintext.size();
    plaintext.resize(original_size + padding);
    if (!random_bytes(plaintext.data() + original_size, padding)) {
        error = "secure random failed";
        return false;
    }

    const MsgKey msg_key = derive_msg_key(session.auth_key, plaintext, true);
    const AesMaterial material =
        derive_aes_material(session.auth_key, msg_key, true);
    std::vector<std::uint8_t> ciphertext;
    if (!aes_ige_encrypt(material.key, material.iv, plaintext, ciphertext)) {
        error = "AES-IGE encryption failed";
        return false;
    }

    const AuthKeyId key_id = derive_auth_key_id(session.auth_key);
    packet.clear();
    packet.reserve(key_id.size() + msg_key.size() + ciphertext.size());
    packet.insert(packet.end(), key_id.begin(), key_id.end());
    packet.insert(packet.end(), msg_key.begin(), msg_key.end());
    packet.insert(packet.end(), ciphertext.begin(), ciphertext.end());
    error.clear();
    return true;
}

bool decrypt_envelope(const SessionData& session,
                      std::int64_t expected_session_id,
                      const std::vector<std::uint8_t>& packet,
                      IncomingEnvelope& envelope, std::string& error) {
    envelope = {};
    if (expected_session_id == 0 ||
        packet.size() < kOuterHeaderSize + 16 ||
        (packet.size() - kOuterHeaderSize) % 16 != 0) {
        error = "encrypted response has an invalid length";
        return false;
    }

    const AuthKeyId expected_key_id = derive_auth_key_id(session.auth_key);
    if (!std::equal(expected_key_id.begin(), expected_key_id.end(),
                    packet.begin())) {
        error = "response auth key id mismatch";
        return false;
    }

    MsgKey message_key{};
    std::copy_n(packet.begin() + expected_key_id.size(), message_key.size(),
                message_key.begin());
    const AesMaterial material =
        derive_aes_material(session.auth_key, message_key, false);
    const std::vector<std::uint8_t> ciphertext(
        packet.begin() + kOuterHeaderSize, packet.end());
    std::vector<std::uint8_t> plaintext;
    if (!aes_ige_decrypt(material.key, material.iv, ciphertext, plaintext)) {
        error = "AES-IGE decryption failed";
        return false;
    }
    if (derive_msg_key(session.auth_key, plaintext, false) != message_key) {
        error = "response msg_key mismatch";
        return false;
    }

    TlReader reader(plaintext);
    std::int32_t body_length = 0;
    if (!reader.get_i64(envelope.server_salt) ||
        !reader.get_i64(envelope.session_id) ||
        !reader.get_i64(envelope.message_id) ||
        !reader.get_i32(envelope.sequence_number) ||
        !reader.get_i32(body_length) || body_length < 0 ||
        body_length % 4 != 0 ||
        static_cast<std::size_t>(body_length) > reader.remaining() ||
        !reader.get_raw(envelope.body, static_cast<std::size_t>(body_length))) {
        error = "encrypted response body is malformed";
        return false;
    }
    const std::size_t padding = reader.remaining();
    if (envelope.session_id != expected_session_id ||
        envelope.message_id <= 0 || (envelope.message_id & 1) == 0 ||
        envelope.sequence_number < 0 || padding < kMinimumPadding ||
        padding > kMaximumPadding) {
        error = "encrypted response metadata is invalid";
        return false;
    }
    error.clear();
    return true;
}

}  // namespace tg3ds::mtproto
