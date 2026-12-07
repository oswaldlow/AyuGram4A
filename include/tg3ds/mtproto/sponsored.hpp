#pragma once
#include "tg3ds/mtproto/api.hpp"

namespace tg3ds::mtproto {
struct ApiSponsoredMessage {
    std::vector<std::uint8_t> random_id;
    std::string url, title, text, button_text, sponsor_info, additional_info;
    std::vector<ApiTextEntity> entities;
    ApiMedia photo, media;
    bool recommended = false, can_report = false;
    std::int32_t color = -1, min_display_duration = 0, max_display_duration = 0;
};
struct SponsoredResult {
    std::vector<ApiSponsoredMessage> messages;
    std::vector<ApiUser> users;
    std::vector<ApiChat> chats;
    std::int32_t posts_between = 0, start_delay = 0, between_delay = 0;
};
struct SponsoredReportOption {
    std::string text;
    std::vector<std::uint8_t> option;
};
struct SponsoredReportResult {
    std::string title;
    std::vector<SponsoredReportOption> options;
    bool reported = false, hidden = false;
};
std::vector<std::uint8_t> make_get_sponsored_messages(const ApiInputPeer& peer);
std::vector<std::uint8_t> make_view_sponsored_message(const std::vector<std::uint8_t>& id);
std::vector<std::uint8_t> make_click_sponsored_message(const std::vector<std::uint8_t>& id, std::int32_t flags = 0);
std::vector<std::uint8_t> make_report_sponsored_message(const std::vector<std::uint8_t>& id, const std::vector<std::uint8_t>& option);
bool parse_sponsored_messages(const std::vector<std::uint8_t>& body, SponsoredResult& out, std::string& error);
bool parse_sponsored_report(const std::vector<std::uint8_t>& body, SponsoredReportResult& out, std::string& error);
bool unwrap_sponsored_rpc_body(const std::vector<std::uint8_t>& body, std::vector<std::uint8_t>& out, std::string& error);
}  // namespace tg3ds::mtproto
