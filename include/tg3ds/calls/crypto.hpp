#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "tg3ds/mtproto/crypto.hpp"

namespace tg3ds::calls {
using Bytes = std::vector<std::uint8_t>;
using Key = mtproto::AuthKey;

void erase_secret(void* data, std::size_t size);
bool constant_equal(const void* a, const void* b, std::size_t size);
bool hmac_sha1(const std::uint8_t* key, std::size_t key_size, const std::uint8_t* data,
               std::size_t size, mtproto::Sha1Digest& result);

// Telegram tgcalls V0. Keys are ephemeral; signaling and media use disjoint
// derivation offsets. Authenticated plaintext includes the sequence word.
class PacketCipher {
   public:
    PacketCipher(const Key& key, bool caller, bool signaling);
    ~PacketCipher();
    PacketCipher(const PacketCipher&) = delete;
    PacketCipher& operator=(const PacketCipher&) = delete;
    bool seal(const Bytes& plain, Bytes& cipher) const;
    bool open(const Bytes& cipher, Bytes& plain) const;

   private:
    Key key_{};
    unsigned send_offset_ = 0, receive_offset_ = 0;
};

// A 64-packet receive window. Commit only after authentication AND parsing.
class ReplayWindow {
   public:
    bool contains_or_old(std::uint32_t counter) const;
    bool accept(std::uint32_t counter);

   private:
    std::uint32_t highest_ = 0;
    std::uint64_t bits_ = 0;
};
}  // namespace tg3ds::calls
