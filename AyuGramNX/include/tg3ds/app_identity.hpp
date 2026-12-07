#pragma once

// Published identity of the application.
//
// Telegram's API terms allow the word "Telegram" in a third-party app title
// only when the word "Unofficial" comes directly before it, and forbid using
// their logo. The name below satisfies the first rule; the boot screen shows
// the Sporegram wordmark instead of any Telegram mark, and kUnofficialNotice is
// the disclosure the terms require so a user always knows whose client this
// is. Anything shown to Telegram itself (initConnection) uses kAppVersion.
//
// The Switch port is Sporegram. **Keep "Unofficial" immediately before
// "Telegram" in kAppName and kAppVersion** — that adjacency is the rule, not a
// stylistic choice, and reordering the words would breach the API terms.
namespace tg3ds::app {

inline constexpr const char* kAppName = "Sporegram Unofficial Telegram";
inline constexpr const char* kBrand = "Sporegram";
inline constexpr const char* kProduct = "Unofficial Telegram";
inline constexpr const char* kVendor = "Sporegram";
// The one place the version lives. scripts/build-sporegram.sh reads
// kVersionNumber for the NRO's own metadata, so hbmenu, Telegram's device list
// and the About page always agree.
inline constexpr const char* kVersionNumber = "2.0";
inline constexpr const char* kAppVersion = "Sporegram Unofficial Telegram 2.0";
inline constexpr const char* kUnofficialNotice =
    "Not made by Telegram. Uses the Telegram API.";

}  // namespace tg3ds::app
