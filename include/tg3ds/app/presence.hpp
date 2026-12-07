#pragma once
#include "tg3ds/mtproto/api.hpp"
#include <string>
#include <vector>

namespace tg3ds::app {
// Ephemeral presentation state. Never written into the durable dialog cache.
class PresenceTracker {
public:
    void reset();
    void observe_user(const mtproto::ApiUser& user);
    void apply(const mtproto::ApiUpdate& update, std::int64_t now_us,
               std::int64_t self_id);
    std::string describe(mtproto::ApiPeerRef peer, std::int32_t topic,
                         std::int64_t now_us, std::int64_t server_seconds);
private:
    struct User { std::int64_t id; std::string name; mtproto::ApiPresence state;
                  std::int32_t time; };
    struct Activity { mtproto::ApiPeerRef peer,actor; std::int32_t topic;
                      mtproto::ApiActivity action; std::int64_t expiry; };
    std::vector<User> users_;
    std::vector<Activity> activities_;
};
}
