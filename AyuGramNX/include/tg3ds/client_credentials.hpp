#pragma once

#include <cstdint>
#include <string>

#include "tg3ds/client_config.hpp"

// Telegram's api_id/api_hash, supplied at run time rather than at build time.
//
// `client_config.hpp` turns -DTG3DS_API_ID / -DTG3DS_API_HASH into constants,
// which is right for a private build and wrong for a public one: a compiled-in
// api_hash is a plain 32-character string in the binary, and `strings` finds it
// in one pass. Obfuscating it would change nothing — whatever the program can
// decode, so can a person holding the program.
//
// So a released build carries no credentials at all, and the platform layer
// hands them over at startup from a file the user owns. The constants remain
// underneath: a build that does define them still works exactly as before, and
// the host tests that assert `kApiId == 0` at compile time keep compiling.
//
// Not a secret store. The file these come from sits on the user's own SD card
// and belongs to them; this exists so that **our** key is not in **their**
// download, not to hide theirs from themselves.
//
// The 3DS never calls any of this — its release bakes the credentials in, as
// it always has — so leaving the override unset is what keeps that branch
// byte-for-byte in behaviour.

namespace tg3ds::client_config {

// Called once at startup, before the controller is constructed. An id of zero
// or a hash that is not 32 hex characters is rejected and leaves the
// compile-time values in place, so a malformed file behaves exactly like a
// missing one. Returns whether the values were taken.
bool set_runtime_credentials(std::int32_t id, const std::string& hash);

// For the tests, which drive a controller after exercising this.
void clear_runtime_credentials();

// The runtime values when they were accepted, the compile-time constants
// otherwise. Never null.
std::int32_t api_id();
const char* api_hash();

// The one test every caller was making by hand, in one place: a usable pair.
bool credentials_configured();

// Reads `api_id` and `api_hash` out of the whole text of a credentials file.
// Pure, so the host suite can cover the shapes a hand-written file arrives in;
// the platform layer only has to read the bytes.
//
// The format is two lines, because this file gets typed on a phone:
//
//     api_id=123456
//     api_hash=0123456789abcdef0123456789abcdef
//
// Order is free. A leading UTF-8 BOM, CRLF endings, spaces around either side
// of the separator, surrounding quotes, blank lines and `#` or `;` comments are
// all tolerated. `:` works as well as `=`. Both outputs are left untouched when
// their key is absent, so a partial file yields a partial result and the caller
// decides — which it does by handing the pair to `set_runtime_credentials`.
void parse_credentials(const std::string& text, std::int32_t& id,
                       std::string& hash);

}  // namespace tg3ds::client_config
