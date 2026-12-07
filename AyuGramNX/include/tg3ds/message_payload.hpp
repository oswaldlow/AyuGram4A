#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tg3ds {
enum class MessageSearchFilter : std::uint8_t { Text, Photos, Files, Links, Music, Voice };
inline const char* message_search_filter_label(MessageSearchFilter filter) {
    switch(filter) {
        case MessageSearchFilter::Text: return "Text";
        case MessageSearchFilter::Photos: return "Photos";
        case MessageSearchFilter::Files: return "Files";
        case MessageSearchFilter::Links: return "Links";
        case MessageSearchFilter::Music: return "Music";
        case MessageSearchFilter::Voice: return "Voice";
    }
    return "Text";
}

inline constexpr std::size_t kMaxPollOptions = 32;
inline constexpr std::size_t kMaxBotButtons = 64;
inline constexpr std::size_t kMaxBotButtonRows = 16;

struct PollOption {
    std::string text;
    std::vector<std::uint8_t> option;  // opaque Telegram vote token
    std::int32_t voters = 0;
    bool chosen = false;
    bool correct = false;
    bool has_voters = false;
};

struct Poll {
    std::int64_t id = 0;
    std::string question;
    std::vector<PollOption> options;
    std::int32_t total_voters = 0;
    bool closed = false;
    bool multiple_choice = false;
    bool quiz = false;
    bool public_voters = false;
    bool revoting_disabled = false;
    bool results_min = false;
    bool has_results = false;
    bool has_total_voters = false;
    bool truncated = false;
};

struct ContactCard {
    bool present = false;
    std::string phone_number;
    std::string first_name;
    std::string last_name;
    std::int64_t user_id = 0;
};

struct Location {
    bool present = false;
    double latitude = 0;
    double longitude = 0;
    std::string title;
    std::string address;
    bool live = false;
    std::int32_t period = 0;
};

enum class BotButtonKind : std::uint8_t {
    Unsupported, Text, Callback, Url, Copy, RequestPhone, RequestLocation,
    SwitchInline, UserProfile, Game, Buy, WebView,
};

struct BotButton {
    BotButtonKind kind = BotButtonKind::Unsupported;
    std::string text;
    std::string url;
    std::vector<std::uint8_t> data;
    std::string value;  // copy text or switch-inline query
    std::int64_t user_id = 0;
    bool requires_password = false;
};

struct BotButtonRow { std::vector<BotButton> buttons; };
enum class ReplyMarkupKind : std::uint8_t {
    None, Inline, Keyboard, ForceReply, Hide,
};

struct ReplyMarkup {
    ReplyMarkupKind kind = ReplyMarkupKind::None;
    std::vector<BotButtonRow> rows;
    std::string placeholder;
    bool single_use = false;
    bool selective = false;
    bool persistent = false;
    bool truncated = false;
};

} // namespace tg3ds
