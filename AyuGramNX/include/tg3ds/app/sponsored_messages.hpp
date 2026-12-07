#pragma once
#include <map>
#include "tg3ds/mtproto/sponsored.hpp"
#include "tg3ds/model.hpp"

namespace tg3ds::app {
struct SponsoredLink {
    std::string username, start;
    std::int32_t post = 0;
};
bool parse_sponsored_telegram_link(const std::string& url, SponsoredLink& out);
bool can_open_telegram_link(const std::string& url);

struct SponsoredState {
    struct Ad {
        mtproto::ApiSponsoredMessage data;
        std::int64_t ui_id = 0;
        bool viewed = false, view_pending = false;
        bool media_requested[2] = {false, false};
        std::int64_t view_retry_at = 0;
    };
    struct Channel {
        std::uint64_t generation = 0;
        mtproto::ApiInputPeer peer;
        std::vector<Ad> ads;
        std::int64_t fetched_at = 0, retry_at = 0;
        bool loaded = false, pending = false;
    };
    enum class Kind { Query, View, Click, Report, Resolve };
    struct Request {
        std::uint64_t generation = 0;
        Kind kind = Kind::Query;
        std::int64_t channel = 0, sent_at = 0;
        std::vector<std::uint8_t> random_id;
        SponsoredLink link;
        std::int64_t source_dialog = 0;
    };
    std::int64_t account = 0;
    std::uint64_t serial = 0;
    std::map<std::int64_t, Channel> channels;
    std::map<std::int64_t, Request> requests;
};
}  // namespace tg3ds::app
