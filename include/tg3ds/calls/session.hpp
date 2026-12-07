#pragma once
#include <functional>
#include <map>

#include "tg3ds/calls/state.hpp"
#include "tg3ds/calls/worker.hpp"
namespace tg3ds::calls {
class CallSession {
   public:
    using Sender = std::function<bool(const Bytes&, std::int64_t&)>;
    explicit CallSession(Sender sender);
    ~CallSession();
    bool dial(std::int64_t account, std::int64_t user, std::int64_t access_hash, std::string title,
              std::uint64_t now);
    void report_start_error(std::string title, std::string detail);
    bool accept(std::uint64_t now);
    void hangup(std::uint64_t now);
    void close();
    void toggle_mute();
    void disconnect();
    void pump(std::uint64_t now);
    void updates(const PhoneUpdates& updates, std::int64_t account, std::int64_t unix_seconds,
                 std::uint64_t now);
    bool rpc_result(std::int64_t request, const Bytes& body, const std::string& error,
                    std::uint64_t now);
    void rpc_retried(std::int64_t old_id, std::int64_t new_id);
    const CallView& view() const { return view_; }

   private:
    enum class Rpc { Dh, Request, Accept, Confirm, Received, Discard, Signal };
    bool send(Rpc kind, const Bytes& body, std::uint64_t now);
    bool begin_keys(std::uint64_t now);
    void phone(const PhoneCall& call, std::uint64_t now, bool bind_request = false);
    void end(CallPhase phase, std::string detail, std::uint64_t now, bool notify);
    void state(CallPhase phase, std::string detail = {});
    void reset();
    Sender sender_;
    CallView view_;
    std::unique_ptr<CallWorker> worker_, retiring_worker_;
    struct Pending {
        Rpc kind;
        std::uint64_t sent;
        bool retired = false;
        std::int64_t account = 0, peer = 0;
    };
    std::map<std::int64_t, Pending> pending_;
    std::int64_t account_ = 0, peer_ = 0, peer_hash_ = 0, id_ = 0, hash_ = 0, fingerprint_ = 0;
    Bytes public_, commitment_, peer_public_;
    std::vector<RelayEndpoint> relays_;
    std::vector<PhoneCall> early_calls_;
    std::uint64_t started_ = 0, connected_ = 0;
    bool outgoing_ = false, accepted_ = false, request_sent_ = false, finish_sent_ = false,
         key_ready_ = false, media_started_ = false;
};
}  // namespace tg3ds::calls
