#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tg3ds::mtproto {

// Unpacks Telegram's gzip_packed payload with a fixed output ceiling.  Server
// replies are untrusted input, so callers never allocate based on a claimed
// decompressed length.
bool unpack_gzip_packed(const std::vector<std::uint8_t>& packed,
                        std::vector<std::uint8_t>& unpacked,
                        std::string& error);

}  // namespace tg3ds::mtproto
