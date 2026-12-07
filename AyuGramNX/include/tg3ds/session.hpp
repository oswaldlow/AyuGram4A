#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "tg3ds/mtproto/crypto.hpp"

namespace tg3ds {

struct SessionData {
    std::int32_t dc_id = 0;
    std::uint16_t port = 0;
    std::int32_t api_id = 0;
    std::int64_t user_id = 0;
    std::string server_address;
    mtproto::AuthKey auth_key{};
};

enum class SessionLoadStatus {
    Loaded,
    RecoveredBackup,
};

// Encryption at rest.
//
// `session.tgs` holds the account's authorisation key: whoever reads it *is*
// the account, on any machine. It sits on a FAT32 card that every homebrew
// program, and every computer the card is plugged into, can read. That is the
// threat this closes.
//
// The key is supplied by the platform rather than derived here, because what
// binds a file to a machine is machine-specific — on the Switch it is the
// console's own serial. Set it before the controller is constructed; leave it
// unset and both functions behave exactly as they always did, which is what
// keeps the 3DS branch byte-identical.
//
// Deliberately **not** derived from the user's passcode: a forgotten passcode
// would then destroy the session rather than merely bar the door. The passcode
// guards the application; this guards the file.
void set_session_at_rest_key(const std::array<std::uint8_t, 32>* key);

// A file written before this existed still loads: the wrapper is recognised by
// its own magic, and anything else is read as plain. The next save encrypts it.
bool load_session(const std::string& path, SessionData& session,
                  std::string& error,
                  SessionLoadStatus* status = nullptr);
bool save_session(const std::string& path, const SessionData& session,
                  std::string& error);
bool clear_session_files(const std::string& path, std::string& error);

}  // namespace tg3ds
