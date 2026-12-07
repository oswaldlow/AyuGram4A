#pragma once

#include <cstdint>

// Telegram's api_id/api_hash identify the application, not the account. They
// are supplied only by the release build environment; keeping the defaults
// empty makes an unconfigured development build fail honestly at login instead
// of silently falling back to a copied session.
#ifndef TG3DS_API_ID
#define TG3DS_API_ID 0
#endif

#ifndef TG3DS_API_HASH
#define TG3DS_API_HASH ""
#endif

namespace tg3ds::client_config {

constexpr std::int32_t kApiId = TG3DS_API_ID;
constexpr const char* kApiHash = TG3DS_API_HASH;
// Telegram runs a separate test environment with its own DC addresses and
// RSA key. Its accounts use numbers of the form 99966XYYYY and a fixed
// confirmation code (the DC number repeated), so a complete first-run login
// can be exercised without touching a real account and without spending the
// application's api_id reputation on failed sign-ins. Build with
// -DTG3DS_TEST_DC=1; a release build must never define it.
#ifndef TG3DS_TEST_DC
#define TG3DS_TEST_DC 0
#endif

constexpr bool kUseTestEnvironment = TG3DS_TEST_DC != 0;
constexpr std::int32_t kDefaultDcId = 2;
constexpr std::uint16_t kDefaultPort = 443;
// DC2's .50 endpoint is the primary IPv4 address used for the first native
// auth exchange. A logged-in session keeps the address it was issued, so
// changing this only affects a new account bootstrap. The static .51 address
// is retained as a connection fallback; both are official DC2 options.
constexpr const char* kDefaultDcAddress =
    kUseTestEnvironment ? "149.154.167.40" : "149.154.167.50";
// The test environment publishes a single DC2 address, so the fallback is the
// same host there; production keeps its second official address.
constexpr const char* kDefaultDcFallbackAddress =
    kUseTestEnvironment ? "149.154.167.40" : "149.154.167.51";

}  // namespace tg3ds::client_config
