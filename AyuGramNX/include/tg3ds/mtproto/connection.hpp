#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "tg3ds/mtproto/abridged.hpp"
#include "tg3ds/mtproto/session_state.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/session.hpp"

namespace tg3ds::mtproto {

enum class ConnectionPhase {
    Idle,
    Connecting,
    Open,
    Failed,
    Closed,
};

enum class ConnectionEventType {
    SocketConnected,
    Pong,
    ServerSaltUpdated,
    OutgoingMessageRetried,
    RpcResult,
    RpcError,
    IncomingMessage,
    Error,
    Closed,
};

struct ConnectionEvent {
    ConnectionEventType type = ConnectionEventType::Error;
    std::int32_t error_code = 0;
    std::int64_t value = 0;
    std::string detail;
    std::vector<std::uint8_t> body;
    std::int64_t replacement_message_id = 0;
};

class Connection {
public:
    Connection(const SessionData& session, SessionState& state);

    bool start(std::string& error);
    void pump();
    bool send_ping(std::string& error);
    bool send_rpc(const std::vector<std::uint8_t>& body,
                  std::int64_t& request_message_id, std::string& error);
    bool pop_event(ConnectionEvent& event);
    bool take_state_changed();
    ConnectionPhase phase() const;
    void close();

private:
    struct PendingOutgoingMessage {
        std::int64_t message_id = 0;
        std::vector<std::uint8_t> body;
        bool content_related = false;
        std::uint8_t retry_attempts = 0;
        std::int64_t sent_at_us = 0;
    };

    bool send_ping_with_id(std::int64_t ping_id, std::string& error);
    bool enqueue_service_body(const std::vector<std::uint8_t>& body,
                              bool content_related, std::string& error,
                              std::int64_t* sent_message_id = nullptr,
                              bool retryable = false,
                              std::uint8_t retry_attempts = 0);
    bool resend_failed_message(std::int64_t failed_message_id,
                               std::int64_t& replacement_message_id,
                               std::string& error);
    void forget_retryable_message(std::int64_t message_id);
    void enqueue_raw(std::vector<std::uint8_t> packet);
    void drain_outgoing();
    void receive_incoming();
    void check_liveness();
    bool process_encrypted_packet(const std::vector<std::uint8_t>& packet,
                                  std::string& error);
    bool process_received_message(std::int64_t message_id,
                                  std::int32_t sequence_number,
                                  const std::vector<std::uint8_t>& body,
                                  int depth, std::string& error);
    bool remember_received_message(std::int64_t message_id,
                                   std::int32_t sequence_number,
                                   std::string& error);
    bool process_service_body(const std::vector<std::uint8_t>& body,
                              int depth, std::string& error);
    void flush_pending_acks();
    void emit(ConnectionEvent event);
    void fail(const std::string& detail, std::int32_t error_code = 0);

    const SessionData& session_;
    SessionState& state_;
    platform::TcpSocket socket_;
    AbridgedDecoder decoder_;
    std::deque<std::vector<std::uint8_t>> outbound_;
    std::size_t outbound_offset_ = 0;
    std::deque<ConnectionEvent> events_;
    std::vector<std::int64_t> pending_acks_;
    std::deque<PendingOutgoingMessage> retryable_outgoing_;
    ConnectionPhase phase_ = ConnectionPhase::Idle;
    std::int64_t pending_ping_id_ = 0;
    std::int64_t pending_ping_message_id_ = 0;
    std::int64_t connect_started_us_ = 0;
    std::int64_t last_receive_us_ = 0;
    std::int64_t idle_ping_after_us_ = 25LL * 1000000LL;
    std::int64_t pending_ping_started_us_ = 0;
    // bad_msg_notification is fatal to the current packet, but the outer UI
    // needs its protocol code to decide whether it can safely recover.
    std::int32_t frame_error_code_ = 0;
    bool state_changed_ = false;
};

}  // namespace tg3ds::mtproto
