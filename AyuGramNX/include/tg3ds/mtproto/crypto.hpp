#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tg3ds::mtproto {

using AuthKey = std::array<std::uint8_t, 256>;
using AesKey = std::array<std::uint8_t, 32>;
using AesIv = std::array<std::uint8_t, 32>;
using MsgKey = std::array<std::uint8_t, 16>;
using AuthKeyId = std::array<std::uint8_t, 8>;
using Sha1Digest = std::array<std::uint8_t, 20>;
using Sha256Digest = std::array<std::uint8_t, 32>;

struct AesMaterial {
    AesKey key{};
    AesIv iv{};
};

bool aes_ige_encrypt(const AesKey& key, const AesIv& iv,
                     const std::vector<std::uint8_t>& plain,
                     std::vector<std::uint8_t>& cipher);
bool aes_ige_decrypt(const AesKey& key, const AesIv& iv,
                     const std::vector<std::uint8_t>& cipher,
                     std::vector<std::uint8_t>& plain);

bool sha256_digest(const std::uint8_t* data, std::size_t size,
                   Sha256Digest& digest);
bool sha1_digest(const std::uint8_t* data, std::size_t size,
                 Sha1Digest& digest);

AuthKeyId derive_auth_key_id(const AuthKey& auth_key);

MsgKey derive_msg_key(const AuthKey& auth_key,
                      const std::vector<std::uint8_t>& plaintext,
                      bool client_to_server);
AesMaterial derive_aes_material(const AuthKey& auth_key,
                                const MsgKey& msg_key,
                                bool client_to_server);

}  // namespace tg3ds::mtproto
