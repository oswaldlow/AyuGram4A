#include "tg3ds/mtproto/connection.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "tg3ds/client_config.hpp"
#include "tg3ds/platform/proxy.hpp"
#include "tg3ds/mtproto/envelope.hpp"
#include "tg3ds/mtproto/message_container.hpp"
#include "tg3ds/mtproto/tl.hpp"

namespace tg3ds::mtproto {
namespace {

constexpr std::uint32_t kPing = 0x7abe77ec;
constexpr std::uint32_t kPong = 0x347773c5;
constexpr std::uint32_t kBadMsgNotification = 0xa7eff811;
constexpr std::uint32_t kBadServerSalt = 0xedab447b;
constexpr std::uint32_t kNewSessionCreated = 0x9ec20908;
constexpr std::uint32_t kMsgsAck = 0x62d6b459;
constexpr std::uint32_t kVector = 0x1cb5c415;
constexpr std::uint32_t kRpcResult = 0xf35c6d01;
constexpr std::uint32_t kRpcError = 0x2144ca19;
constexpr std::size_t kMaxEvents = 64;
constexpr std::size_t kMaxOutgoingPackets = 64;
constexpr std::size_t kMaxAcksPerPacket = 32;
constexpr std::size_t kMaxRetryableMessages = 32;
constexpr std::uint8_t kMaxRetryAttempts = 2;
constexpr int kMaxContainerDepth = 4;
constexpr int kMaxFramesPerPump = 8;
constexpr int kMaxReceivesPerPump = 4;
constexpr std::int64_t kConnectTimeoutUs = 20LL * 1000000LL;
constexpr std::int64_t kIdlePingAfterUs = 25LL * 1000000LL;
// Public MTProto proxies and middleboxes in front of them cut a connection
// that has been quiet for ~10 s. The QR screen and the two-step password form
// are exactly that quiet, so through a proxy the link is kept warm far more
// often. A ping is ~40 bytes.
constexpr std::int64_t kIdlePingViaProxyUs = 5LL * 1000000LL;
constexpr std::int64_t kPingTimeoutUs = 20LL * 1000000LL;
constexpr std::int64_t kRpcTimeoutUs = 45LL * 1000000LL;

std::vector<std::uint8_t> make_ping_body(std::int64_t ping_id) {
    TlWriter writer;
    writer.put_u32(kPing);
    writer.put_i64(ping_id);
    return writer.take();
}

std::vector<std::uint8_t> make_ack_body(
    const std::vector<std::int64_t>& identifiers) {
    TlWriter writer;
    writer.put_u32(kMsgsAck);
    writer.put_u32(kVector);
    writer.put_i32(static_cast<std::int32_t>(identifiers.size()));
    for (const std::int64_t identifier : identifiers) {
        writer.put_i64(identifier);
    }
    return writer.take();
}

}  // namespace

Connection::Connection(const SessionData& session, SessionState& state)
    : session_(session), state_(state) {}

bool Connection::start(std::string& error) {
    if (phase_ != ConnectionPhase::Idle && phase_ != ConnectionPhase::Closed) {
        error = "Telegram connection is already running";
        return false;
    }
    if (!state_.initialized()) {
        error = "MTProto session state is not initialized";
        return false;
    }

    enqueue_raw(abridged_preamble());
    idle_ping_after_us_ = platform::current_proxy().enabled()
                              ? kIdlePingViaProxyUs
                              : kIdlePingAfterUs;
    connect_started_us_ = platform::monotonic_time_microseconds();
    const platform::IoStatus status = socket_.begin_connect_ipv4(
        session_.server_address, session_.port, error,
        client_config::kUseTestEnvironment ? session_.dc_id + 10000
                                           : session_.dc_id);
    if (status == platform::IoStatus::Error) {
        phase_ = ConnectionPhase::Failed;
        return false;
    }
    if (status == platform::IoStatus::Complete) {
        phase_ = ConnectionPhase::Open;
        last_receive_us_ = connect_started_us_;
        emit({ConnectionEventType::SocketConnected, 0, 0, {}, {}});
    } else {
        phase_ = ConnectionPhase::Connecting;
    }
    return true;
}

void Connection::pump() {
    if (phase_ == ConnectionPhase::Connecting) {
        std::string error;
        const platform::IoStatus status = socket_.poll_connect(error);
        if (status == platform::IoStatus::WouldBlock) {
            const std::int64_t now = platform::monotonic_time_microseconds();
            if (connect_started_us_ > 0 &&
                now - connect_started_us_ >= kConnectTimeoutUs) {
                fail("Telegram connection timed out");
            }
            return;
        }
        if (status != platform::IoStatus::Complete) {
            fail(error.empty() ? "Telegram connection failed" : error);
            return;
        }
        phase_ = ConnectionPhase::Open;
        last_receive_us_ = platform::monotonic_time_microseconds();
        emit({ConnectionEventType::SocketConnected, 0, 0, {}, {}});
    }
    if (phase_ != ConnectionPhase::Open) {
        return;
    }

    flush_pending_acks();
    drain_outgoing();
    if (phase_ != ConnectionPhase::Open) {
        return;
    }
    // Pending events are backpressure: service outgoing/liveness without
    // accumulating another receive burst before the UI consumes this one.
    if (events_.empty()) receive_incoming();
    if (phase_ == ConnectionPhase::Open) check_liveness();
}

bool Connection::send_ping(std::string& error) {
    std::int64_t ping_id = 0;
    if (phase_ != ConnectionPhase::Open ||
        !platform::secure_random(reinterpret_cast<std::uint8_t*>(&ping_id),
                                 sizeof(ping_id))) {
        error = phase_ == ConnectionPhase::Open ? "secure random failed"
                                                : "Telegram socket is not open";
        return false;
    }
    if (ping_id == 0) {
        ping_id = 1;
    }
    return send_ping_with_id(ping_id, error);
}

bool Connection::send_rpc(const std::vector<std::uint8_t>& body,
                          std::int64_t& request_message_id,
                          std::string& error) {
    request_message_id = 0;
    if (phase_ != ConnectionPhase::Open) {
        error = "Telegram socket is not open";
        return false;
    }
    if (body.empty()) {
        error = "Telegram RPC body is empty";
        return false;
    }
    return enqueue_service_body(body, true, error, &request_message_id, true);
}

bool Connection::pop_event(ConnectionEvent& event) {
    if (events_.empty()) {
        return false;
    }
    event = std::move(events_.front());
    events_.pop_front();
    return true;
}

bool Connection::take_state_changed() {
    const bool changed = state_changed_;
    state_changed_ = false;
    return changed;
}

ConnectionPhase Connection::phase() const { return phase_; }

void Connection::close() {
    socket_.close();
    outbound_.clear();
    pending_acks_.clear();
    retryable_outgoing_.clear();
    outbound_offset_ = 0;
    pending_ping_id_ = 0;
    pending_ping_message_id_ = 0;
    connect_started_us_ = 0;
    last_receive_us_ = 0;
    pending_ping_started_us_ = 0;
    if (phase_ != ConnectionPhase::Closed) {
        phase_ = ConnectionPhase::Closed;
        emit({ConnectionEventType::Closed, 0, 0, {}, {}});
    }
}

bool Connection::send_ping_with_id(std::int64_t ping_id, std::string& error) {
    std::int64_t message_id = 0;
    if (!enqueue_service_body(make_ping_body(ping_id), false, error,
                              &message_id, true)) {
        return false;
    }
    pending_ping_id_ = ping_id;
    pending_ping_message_id_ = message_id;
    pending_ping_started_us_ = platform::monotonic_time_microseconds();
    return true;
}

bool Connection::enqueue_service_body(const std::vector<std::uint8_t>& body,
                                      bool content_related,
                                      std::string& error,
                                      std::int64_t* sent_message_id,
                                      bool retryable,
                                      std::uint8_t retry_attempts) {
    if (retryable && retryable_outgoing_.size() >= kMaxRetryableMessages) {
        error = "MTProto retry queue is full";
        return false;
    }

    OutgoingEnvelope envelope;
    envelope.server_salt = state_.server_salt;
    envelope.session_id = state_.session_id;
    envelope.message_id =
        state_.next_outgoing_message_id(platform::unix_time_microseconds());
    envelope.sequence_number = state_.next_sequence_number(content_related);
    envelope.body = body;

    std::vector<std::uint8_t> encrypted;
    if (!encrypt_envelope(session_, envelope, platform::secure_random,
                          encrypted, error)) {
        return false;
    }
    const std::vector<std::uint8_t> frame = abridged_frame(encrypted);
    if (frame.empty()) {
        error = "failed to frame MTProto request";
        return false;
    }
    state_changed_ = true;
    enqueue_raw(frame);
    if (retryable) {
        retryable_outgoing_.push_back(
            {envelope.message_id, body, content_related, retry_attempts,
             platform::monotonic_time_microseconds()});
    }
    if (sent_message_id != nullptr) {
        *sent_message_id = envelope.message_id;
    }
    return true;
}

bool Connection::resend_failed_message(std::int64_t failed_message_id,
                                       std::int64_t& replacement_message_id,
                                       std::string& error) {
    replacement_message_id = 0;
    const auto found = std::find_if(
        retryable_outgoing_.begin(), retryable_outgoing_.end(),
        [failed_message_id](const PendingOutgoingMessage& pending) {
            return pending.message_id == failed_message_id;
        });
    if (found == retryable_outgoing_.end()) {
        return true;
    }
    if (found->retry_attempts >= kMaxRetryAttempts) {
        error = "MTProto message retry limit reached";
        return false;
    }

    PendingOutgoingMessage retry = std::move(*found);
    retryable_outgoing_.erase(found);
    return enqueue_service_body(retry.body, retry.content_related, error,
                                &replacement_message_id, true,
                                static_cast<std::uint8_t>(retry.retry_attempts + 1));
}

void Connection::forget_retryable_message(std::int64_t message_id) {
    const auto found = std::find_if(
        retryable_outgoing_.begin(), retryable_outgoing_.end(),
        [message_id](const PendingOutgoingMessage& pending) {
            return pending.message_id == message_id;
        });
    if (found != retryable_outgoing_.end()) {
        retryable_outgoing_.erase(found);
    }
}

void Connection::enqueue_raw(std::vector<std::uint8_t> packet) {
    if (packet.empty()) {
        fail("attempted to send an empty MTProto packet");
        return;
    }
    if (outbound_.size() >= kMaxOutgoingPackets) {
        fail("MTProto outgoing queue is full");
        return;
    }
    outbound_.push_back(std::move(packet));
}

void Connection::drain_outgoing() {
    while (!outbound_.empty() && phase_ == ConnectionPhase::Open) {
        const std::vector<std::uint8_t>& packet = outbound_.front();
        std::size_t sent = 0;
        std::string error;
        const platform::IoStatus status = socket_.send_some(
            packet.data() + outbound_offset_, packet.size() - outbound_offset_,
            sent, error);
        if (status == platform::IoStatus::WouldBlock) {
            return;
        }
        if (status != platform::IoStatus::Complete) {
            fail(error.empty() ? "Telegram closed the connection" : error);
            return;
        }
        outbound_offset_ += sent;
        if (outbound_offset_ == packet.size()) {
            outbound_.pop_front();
            outbound_offset_ = 0;
        }
    }
}

void Connection::receive_incoming() {
    int receives = 0;
    int frames = 0;
    while (phase_ == ConnectionPhase::Open && frames < kMaxFramesPerPump) {
        // A previous frame budget may have left complete packets in the
        // decoder. Drain them even when the socket has no new bytes today.
        std::vector<std::uint8_t> frame;
        const AbridgedReadResult result = decoder_.next_frame(frame);
        std::string error;
        if (result == AbridgedReadResult::Invalid) {
            fail("MTProto abridged frame is invalid");
            return;
        }
        if (result == AbridgedReadResult::FrameReady) {
            ++frames;
            frame_error_code_ = 0;
            if (!process_encrypted_packet(frame, error)) {
                fail(error.empty() ? "MTProto response is invalid" : error,
                     frame_error_code_);
                return;
            }
            continue;
        }
        if (receives++ >= kMaxReceivesPerPump) return;
        std::vector<std::uint8_t> bytes;
        const platform::IoStatus status = socket_.receive_some(bytes, error);
        if (status == platform::IoStatus::WouldBlock) {
            break;
        }
        if (status != platform::IoStatus::Complete) {
            fail(error.empty() ? "Telegram closed the connection" : error);
            return;
        }
        if (!bytes.empty()) {
            last_receive_us_ = platform::monotonic_time_microseconds();
        }
        decoder_.feed(bytes);
        if (decoder_.failed()) {
            fail("MTProto abridged frame is invalid");
            return;
        }

    }
}

bool Connection::process_encrypted_packet(
    const std::vector<std::uint8_t>& packet, std::string& error) {
    if (packet.size() == sizeof(std::int32_t)) {
        TlReader reader(packet);
        std::int32_t code = 0;
        if (reader.get_i32(code) && code < 0) {
            frame_error_code_ = code;
            error = "Telegram transport error " + std::to_string(code);
            return false;
        }
    }
    IncomingEnvelope envelope;
    if (!decrypt_envelope(session_, state_.session_id, packet, envelope, error)) {
        return false;
    }
    const IncomingMessageIdDisposition incoming_message =
        state_.classify_incoming_message_id(envelope.message_id);
    if (incoming_message == IncomingMessageIdDisposition::Invalid) {
        error = "MTProto replayed or invalid server message id";
        return false;
    }
    if (incoming_message == IncomingMessageIdDisposition::DuplicateOrStale) {
        return true;
    }
    state_.update_time_offset_from_server_message_id(
        envelope.message_id, platform::unix_time_microseconds());
    state_.server_salt = envelope.server_salt;
    state_changed_ = true;

    return process_received_message(envelope.message_id, envelope.sequence_number,
                                    envelope.body, 0, error);
}

bool Connection::process_received_message(
    std::int64_t message_id, std::int32_t sequence_number,
    const std::vector<std::uint8_t>& body, int depth, std::string& error) {
    if (depth > kMaxContainerDepth) {
        error = "MTProto container nesting is invalid";
        return false;
    }

    const IncomingMessageIdDisposition incoming_message =
        state_.classify_incoming_message_id(message_id);
    if (incoming_message == IncomingMessageIdDisposition::Invalid) {
        error = "MTProto replayed or invalid server message id";
        return false;
    }
    if (incoming_message == IncomingMessageIdDisposition::DuplicateOrStale) {
        return true;
    }

    TlReader reader(body);
    std::uint32_t constructor = 0;
    if (!reader.get_u32(constructor)) {
        error = "empty MTProto service message";
        return false;
    }

    if (constructor == kMsgContainerConstructor) {
        std::vector<ContainerMessage> messages;
        if (!parse_message_container(message_id, body, messages, error)) {
            return false;
        }
        // A container id is newer than every inner message. Process its
        // contents first, otherwise replay filtering would discard them.
        for (const ContainerMessage& nested : messages) {
            if (!process_received_message(nested.message_id,
                                          nested.sequence_number, nested.body,
                                          depth + 1, error)) {
                return false;
            }
        }
    } else if (!process_service_body(body, depth, error)) {
        return false;
    }

    return remember_received_message(message_id, sequence_number, error);
}

bool Connection::remember_received_message(std::int64_t message_id,
                                           std::int32_t sequence_number,
                                           std::string& error) {
    const IncomingMessageIdDisposition accepted =
        state_.accept_incoming_message_id(message_id);
    if (accepted != IncomingMessageIdDisposition::Accepted) {
        error = "MTProto message id changed during processing";
        return false;
    }

    if ((sequence_number & 1) != 0) {
        pending_acks_.push_back(message_id);
    }
    state_changed_ = true;
    return true;
}

bool Connection::process_service_body(const std::vector<std::uint8_t>& body,
                                      int depth, std::string& error) {
    if (depth > kMaxContainerDepth) {
        error = "MTProto container nesting is invalid";
        return false;
    }

    TlReader reader(body);
    std::uint32_t constructor = 0;
    if (!reader.get_u32(constructor)) {
        error = "empty MTProto service message";
        return false;
    }

    if (constructor == kPong) {
        std::int64_t request_message_id = 0;
        std::int64_t ping_id = 0;
        if (!reader.get_i64(request_message_id) || !reader.get_i64(ping_id)) {
            error = "malformed pong";
            return false;
        }
        forget_retryable_message(request_message_id);
        if (ping_id == pending_ping_id_ &&
            request_message_id == pending_ping_message_id_) {
            pending_ping_id_ = 0;
            pending_ping_message_id_ = 0;
            pending_ping_started_us_ = 0;
            emit({ConnectionEventType::Pong, 0, request_message_id, {}, {}});
        }
        return true;
    }

    if (constructor == kBadServerSalt) {
        std::int64_t bad_message_id = 0;
        std::int32_t bad_sequence_number = 0;
        std::int32_t error_code = 0;
        std::int64_t new_salt = 0;
        if (!reader.get_i64(bad_message_id) ||
            !reader.get_i32(bad_sequence_number) ||
            !reader.get_i32(error_code) || !reader.get_i64(new_salt)) {
            error = "malformed bad_server_salt";
            return false;
        }
        state_.server_salt = new_salt;
        state_changed_ = true;
        emit({ConnectionEventType::ServerSaltUpdated, error_code, new_salt, {}, {}});
        if (error_code != 48) {
            error = "unexpected bad_server_salt error";
            return false;
        }

        std::int64_t replacement_message_id = 0;
        if (!resend_failed_message(bad_message_id, replacement_message_id,
                                   error)) {
            return false;
        }
        if (replacement_message_id != 0) {
            if (bad_message_id == pending_ping_message_id_) {
                pending_ping_message_id_ = replacement_message_id;
            }
            ConnectionEvent retry_event;
            retry_event.type = ConnectionEventType::OutgoingMessageRetried;
            retry_event.error_code = error_code;
            retry_event.value = bad_message_id;
            retry_event.replacement_message_id = replacement_message_id;
            emit(std::move(retry_event));
        }
        return true;
    }

    if (constructor == kBadMsgNotification) {
        std::int64_t bad_message_id = 0;
        std::int32_t bad_sequence_number = 0;
        std::int32_t error_code = 0;
        if (!reader.get_i64(bad_message_id) ||
            !reader.get_i32(bad_sequence_number) ||
            !reader.get_i32(error_code)) {
            error = "malformed bad_msg_notification";
            return false;
        }
        frame_error_code_ = error_code;
        error = "MTProto error " + std::to_string(error_code);
        return false;
    }

    if (constructor == kMsgsAck) {
        // Acknowledgements for our own messages carry no payload we track.
        return true;
    }

    if (constructor == kNewSessionCreated) {
        std::int64_t first_message_id = 0;
        std::int64_t unique_id = 0;
        std::int64_t new_salt = 0;
        if (!reader.get_i64(first_message_id) || !reader.get_i64(unique_id) ||
            !reader.get_i64(new_salt)) {
            error = "malformed new_session_created";
            return false;
        }
        state_.server_salt = new_salt;
        state_changed_ = true;
        emit({ConnectionEventType::ServerSaltUpdated, 0, new_salt, {}, {}});
        return true;
    }

    if (constructor == kRpcResult) {
        std::int64_t request_message_id = 0;
        std::vector<std::uint8_t> result;
        if (!reader.get_i64(request_message_id) || !reader.get_remaining(result) ||
            result.size() < sizeof(std::uint32_t)) {
            error = "malformed rpc_result";
            return false;
        }
        forget_retryable_message(request_message_id);

        TlReader result_reader(result);
        std::uint32_t result_constructor = 0;
        if (!result_reader.get_u32(result_constructor)) {
            error = "malformed rpc_result body";
            return false;
        }
        if (result_constructor == kRpcError) {
            std::int32_t rpc_error_code = 0;
            std::string rpc_error;
            if (!result_reader.get_i32(rpc_error_code) ||
                !result_reader.get_string(rpc_error)) {
                error = "malformed rpc_error";
                return false;
            }
            emit({ConnectionEventType::RpcError, rpc_error_code,
                  request_message_id, rpc_error, {}});
            return true;
        }

        ConnectionEvent event;
        event.type = ConnectionEventType::RpcResult;
        event.value = request_message_id;
        event.body = std::move(result);
        emit(std::move(event));
        return true;
    }

    ConnectionEvent event;
    event.type = ConnectionEventType::IncomingMessage;
    event.body = body;
    emit(std::move(event));
    return true;
}

void Connection::flush_pending_acks() {
    if (pending_acks_.empty() || phase_ != ConnectionPhase::Open) {
        return;
    }
    const std::size_t count =
        std::min(kMaxAcksPerPacket, pending_acks_.size());
    std::vector<std::int64_t> identifiers(pending_acks_.begin(),
                                          pending_acks_.begin() + count);
    std::string error;
    if (!enqueue_service_body(make_ack_body(identifiers), false, error)) {
        fail(error.empty() ? "failed to acknowledge MTProto message" : error);
        return;
    }
    pending_acks_.erase(pending_acks_.begin(), pending_acks_.begin() + count);
}

void Connection::check_liveness() {
    if (phase_ != ConnectionPhase::Open) return;
    const std::int64_t now = platform::monotonic_time_microseconds();
    if (pending_ping_message_id_ != 0 && pending_ping_started_us_ > 0 &&
        now - pending_ping_started_us_ >= kPingTimeoutUs) {
        fail("Telegram stopped responding");
        return;
    }
    const auto stalled_rpc = std::find_if(
        retryable_outgoing_.begin(), retryable_outgoing_.end(),
        [now](const PendingOutgoingMessage& pending) {
            return pending.content_related && pending.sent_at_us > 0 &&
                   now - pending.sent_at_us >= kRpcTimeoutUs;
        });
    if (stalled_rpc != retryable_outgoing_.end()) {
        fail("Telegram request timed out");
        return;
    }
    if (pending_ping_message_id_ == 0 && last_receive_us_ > 0 &&
        now - last_receive_us_ >= idle_ping_after_us_) {
        std::string error;
        if (!send_ping(error)) {
            fail(error.empty() ? "Telegram keepalive failed" : error);
        }
    }
}

void Connection::emit(ConnectionEvent event) {
    if (events_.size() >= kMaxEvents) {
        // Losing a state-bearing update is worse than reconnecting. Collapse
        // the saturated queue into one explicit transport failure; the
        // controller will run updates.getDifference from its durable cursor.
        socket_.close();
        outbound_.clear();
        pending_acks_.clear();
        retryable_outgoing_.clear();
        outbound_offset_ = 0;
        pending_ping_id_ = 0;
        pending_ping_message_id_ = 0;
        pending_ping_started_us_ = 0;
        phase_ = ConnectionPhase::Failed;
        events_.clear();
        events_.push_back({ConnectionEventType::Error, 0, 0,
                           "Telegram update queue overflow", {}});
        return;
    }
    events_.push_back(std::move(event));
}

void Connection::fail(const std::string& detail, std::int32_t error_code) {
    socket_.close();
    outbound_.clear();
    pending_acks_.clear();
    retryable_outgoing_.clear();
    outbound_offset_ = 0;
    pending_ping_id_ = 0;
    pending_ping_message_id_ = 0;
    connect_started_us_ = 0;
    last_receive_us_ = 0;
    pending_ping_started_us_ = 0;
    phase_ = ConnectionPhase::Failed;
    emit({ConnectionEventType::Error, error_code, 0, detail, {}});
}

}  // namespace tg3ds::mtproto
