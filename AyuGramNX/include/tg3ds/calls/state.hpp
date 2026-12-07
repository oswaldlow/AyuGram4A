#pragma once
#include <array>
#include <cstdint>
#include <string>
namespace tg3ds::calls {
enum class CallPhase {
    Idle,
    Incoming,
    Preparing,
    Dialing,
    Ringing,
    Exchanging,
    Connecting,
    Active,
    Ended,
    Failed
};
struct CallView {
    CallPhase phase = CallPhase::Idle;
    std::int64_t peer_id = 0;
    std::string title, detail;
    std::array<std::string, 4> verification;
    bool outgoing = false, muted = false, remote_muted = false;
    std::uint32_t duration_seconds = 0;
    std::uint64_t revision = 0;
    bool visible() const { return phase != CallPhase::Idle; }
    bool active() const {
        return phase != CallPhase::Idle && phase != CallPhase::Ended && phase != CallPhase::Failed;
    }
};
const char* call_phase_label(CallPhase phase);
}  // namespace tg3ds::calls
