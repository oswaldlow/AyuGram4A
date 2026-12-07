#include "tg3ds/mtproto/probe.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

#ifndef __3DS__
#include <thread>
#else
#include <3ds.h>
#endif

#include "tg3ds/mtproto/connection.hpp"
#include "tg3ds/mtproto/api.hpp"
#include "tg3ds/mtproto/session_state.hpp"
#include "tg3ds/platform/network.hpp"

namespace tg3ds::mtproto {
namespace {

constexpr auto kProbeTimeout = std::chrono::seconds(8);
constexpr std::size_t kMaxHistoryProbeMessages = 6;

std::int64_t make_probe_session_id() {
    std::array<std::uint8_t, sizeof(std::int64_t)> bytes{};
    if (!platform::secure_random(bytes.data(), bytes.size())) {
        return 0;
    }

    std::uint64_t value = 0;
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8U);
    }
    value &= ~(std::uint64_t{1} << 63U);
    return value == 0 ? 1 : static_cast<std::int64_t>(value);
}

void yield_transport() {
#ifdef __3DS__
    svcSleepThread(2 * 1000 * 1000);
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
#endif
}

ProbeResult failure(std::string status, std::int32_t error_code = 0) {
    ProbeResult result;
    result.error_code = error_code;
    result.status = std::move(status);
    return result;
}

TopPeersProbeResult top_peers_failure(std::string status,
                                      std::int32_t error_code = 0) {
    TopPeersProbeResult result;
    result.error_code = error_code;
    result.status = std::move(status);
    return result;
}

DialogsProbeResult dialogs_failure(std::string status,
                                   std::int32_t error_code = 0) {
    DialogsProbeResult result;
    result.error_code = error_code;
    result.status = std::move(status);
    return result;
}

}  // namespace

ProbeResult probe_telegram(const SessionData& session) {
    std::string error;
    platform::NetworkRuntime network;
    if (!network.initialize(error)) {
        return failure(error.empty() ? "network initialization failed" : error);
    }

    SessionState state;
    const std::int64_t session_id = make_probe_session_id();
    if (session_id == 0) {
        return failure("secure random failed while creating probe session");
    }
    state.reset(session_id);

    Connection connection(session, state);
    if (!connection.start(error)) {
        return failure(error.empty() ? "Telegram connection could not start"
                                     : error);
    }

    const auto started = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - started < kProbeTimeout) {
        connection.pump();

        ConnectionEvent event;
        while (connection.pop_event(event)) {
            switch (event.type) {
                case ConnectionEventType::SocketConnected:
                    if (!connection.send_ping(error)) {
                        return failure(error.empty()
                                           ? "Telegram ping could not be sent"
                                           : error);
                    }
                    break;
                case ConnectionEventType::Pong: {
                    ProbeResult result;
                    result.ok = true;
                    result.server_salt = state.server_salt;
                    result.latency_ms = static_cast<int>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - started)
                            .count());
                    result.status = "Telegram session verified";
                    connection.close();
                    return result;
                }
                case ConnectionEventType::Error:
                    return failure(event.detail.empty()
                                       ? "Telegram transport failed"
                                       : event.detail,
                                   event.error_code);
                case ConnectionEventType::Closed:
                    return failure("Telegram closed the connection");
                case ConnectionEventType::ServerSaltUpdated:
                case ConnectionEventType::OutgoingMessageRetried:
                case ConnectionEventType::IncomingMessage:
                case ConnectionEventType::RpcResult:
                case ConnectionEventType::RpcError:
                    break;
            }
        }
        yield_transport();
    }

    connection.close();
    return failure("Telegram ping timed out");
}

TopPeersProbeResult probe_top_peers(const SessionData& session) {
    std::string error;
    platform::NetworkRuntime network;
    if (!network.initialize(error)) {
        return top_peers_failure(error.empty() ? "network initialization failed"
                                               : error);
    }

    SessionState state;
    const std::int64_t session_id = make_probe_session_id();
    if (session_id == 0) {
        return top_peers_failure(
            "secure random failed while creating top peers probe session");
    }
    state.reset(session_id);

    Connection connection(session, state);
    if (!connection.start(error)) {
        return top_peers_failure(
            error.empty() ? "Telegram connection could not start" : error);
    }

    const auto started = std::chrono::steady_clock::now();
    std::int64_t request_id = 0;
    bool request_sent = false;
    while (std::chrono::steady_clock::now() - started < kProbeTimeout) {
        connection.pump();

        ConnectionEvent event;
        while (connection.pop_event(event)) {
            switch (event.type) {
                case ConnectionEventType::SocketConnected:
                    if (!connection.send_ping(error)) {
                        return top_peers_failure(
                            error.empty() ? "Telegram ping could not be sent" : error);
                    }
                    break;
                case ConnectionEventType::Pong:
                    if (!request_sent) {
                        std::vector<std::uint8_t> request = make_initial_api_query(
                            session.api_id, make_get_top_peers());
                        if (request.empty() ||
                            !connection.send_rpc(request, request_id, error)) {
                            return top_peers_failure(
                                error.empty()
                                    ? "Frequent-contact ordering request could not be sent"
                                    : error);
                        }
                        request_sent = true;
                    }
                    break;
                case ConnectionEventType::RpcResult:
                    if (event.value == request_id) {
                        TopPeersResult top_peers;
                        if (!parse_top_peers_result(event.body, top_peers, error)) {
                            return top_peers_failure(
                                error.empty()
                                    ? "Frequent-contact ordering response could not be decoded"
                                    : error);
                        }
                        TopPeersProbeResult result;
                        result.ok = true;
                        result.latency_ms = static_cast<int>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - started)
                                .count());
                        result.direct_peer_count = top_peers.direct_user_ids.size();
                        result.disabled = top_peers.disabled;
                        result.not_modified = top_peers.not_modified;
                        result.status = top_peers.disabled
                                            ? "Frequent direct-contact ordering verified (disabled)"
                                            : top_peers.not_modified
                                                  ? "Frequent direct-contact ordering verified (unchanged)"
                                                  : "Frequent direct-contact ordering verified";
                        connection.close();
                        return result;
                    }
                    break;
                case ConnectionEventType::RpcError:
                    if (event.value == request_id) {
                        return top_peers_failure(
                            event.detail.empty()
                                ? "Frequent-contact ordering request failed"
                                : event.detail,
                            event.error_code);
                    }
                    break;
                case ConnectionEventType::Error:
                    return top_peers_failure(
                        event.detail.empty() ? "Telegram transport failed" : event.detail,
                        event.error_code);
                case ConnectionEventType::Closed:
                    return top_peers_failure("Telegram closed the connection");
                case ConnectionEventType::OutgoingMessageRetried:
                    if (event.value == request_id) {
                        request_id = event.replacement_message_id;
                    }
                    break;
                case ConnectionEventType::ServerSaltUpdated:
                case ConnectionEventType::IncomingMessage:
                    break;
            }
        }
        yield_transport();
    }

    connection.close();
    return top_peers_failure(
        request_sent ? "Recent-direct-dialog request timed out"
                     : "Telegram ping timed out");
}

DialogsProbeResult probe_dialogs(const SessionData& session) {
    std::string error;
    platform::NetworkRuntime network;
    if (!network.initialize(error)) {
        return dialogs_failure(error.empty() ? "network initialization failed"
                                             : error);
    }

    SessionState state;
    const std::int64_t session_id = make_probe_session_id();
    if (session_id == 0) {
        return dialogs_failure(
            "secure random failed while creating dialogs probe session");
    }
    state.reset(session_id);

    Connection connection(session, state);
    if (!connection.start(error)) {
        return dialogs_failure(
            error.empty() ? "Telegram connection could not start" : error);
    }

    const auto started = std::chrono::steady_clock::now();
    std::int64_t request_id = 0;
    bool request_sent = false;
    while (std::chrono::steady_clock::now() - started < kProbeTimeout) {
        connection.pump();

        ConnectionEvent event;
        while (connection.pop_event(event)) {
            switch (event.type) {
                case ConnectionEventType::SocketConnected:
                    if (!connection.send_ping(error)) {
                        return dialogs_failure(
                            error.empty() ? "Telegram ping could not be sent" : error);
                    }
                    break;
                case ConnectionEventType::Pong:
                    if (!request_sent) {
                        std::vector<std::uint8_t> request = make_initial_api_query(
                            session.api_id, make_get_dialogs());
                        if (request.empty() ||
                            !connection.send_rpc(request, request_id, error)) {
                            return dialogs_failure(
                                error.empty() ? "Recent-dialog request could not be sent"
                                              : error);
                        }
                        request_sent = true;
                    }
                    break;
                case ConnectionEventType::RpcResult:
                    if (event.value == request_id) {
                        DialogsResult dialogs;
                        if (!parse_dialogs_result(event.body, dialogs, error)) {
                            return dialogs_failure(
                                error.empty()
                                    ? "Recent-dialog response could not be decoded"
                                    : error);
                        }
                        DialogsProbeResult result;
                        result.ok = true;
                        result.latency_ms = static_cast<int>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - started)
                                .count());
                        result.direct_peer_count = dialogs.direct_user_ids.size();
                        result.not_modified = dialogs.not_modified;
                        result.status = dialogs.not_modified
                                            ? "Recent direct dialogs verified (unchanged)"
                                            : "Recent direct dialogs verified";
                        connection.close();
                        return result;
                    }
                    break;
                case ConnectionEventType::RpcError:
                    if (event.value == request_id) {
                        return dialogs_failure(
                            event.detail.empty() ? "Recent-dialog request failed"
                                                 : event.detail,
                            event.error_code);
                    }
                    break;
                case ConnectionEventType::Error:
                    return dialogs_failure(
                        event.detail.empty() ? "Telegram transport failed" : event.detail,
                        event.error_code);
                case ConnectionEventType::Closed:
                    return dialogs_failure("Telegram closed the connection");
                case ConnectionEventType::OutgoingMessageRetried:
                    if (event.value == request_id) {
                        request_id = event.replacement_message_id;
                    }
                    break;
                case ConnectionEventType::ServerSaltUpdated:
                case ConnectionEventType::IncomingMessage:
                    break;
            }
        }
        yield_transport();
    }

    connection.close();
    return dialogs_failure("Recent-dialog request timed out");
}

HistoryProbeResult probe_saved_history(const SessionData& session,
                                       std::size_t target_messages) {
    std::string error;
    platform::NetworkRuntime network;
    if (!network.initialize(error)) {
        return {false, 0, 0, 0,
                error.empty() ? "network initialization failed" : error};
    }

    SessionState state;
    const std::int64_t session_id = make_probe_session_id();
    if (session_id == 0) {
        return {false, 0, 0, 0,
                "secure random failed while creating probe session"};
    }
    state.reset(session_id);

    Connection connection(session, state);
    if (!connection.start(error)) {
        return {false, 0, 0, 0,
                error.empty() ? "Telegram connection could not start" : error};
    }

    const auto started = std::chrono::steady_clock::now();
    const std::size_t target = std::max<std::size_t>(
        1, std::min(target_messages, kMaxHistoryProbeMessages));
    std::int64_t history_request_id = 0;
    std::int32_t history_offset_id = 0;
    std::size_t message_count = 0;
    bool api_initialized = false;
    bool history_requires_single_record = false;

    const auto request_page = [&](bool initialize_api) {
        const std::size_t remaining = target - message_count;
        const std::int32_t limit = static_cast<std::int32_t>(
            history_requires_single_record
                ? 1
                : std::min<std::size_t>(kMaxHistoryProbeMessages, remaining));
        std::vector<std::uint8_t> request =
            make_get_history_for_self(limit, history_offset_id);
        if (initialize_api) {
            request = make_initial_api_query(session.api_id, request);
        }
        return connection.send_rpc(request, history_request_id, error);
    };

    while (std::chrono::steady_clock::now() - started < kProbeTimeout) {
        connection.pump();

        ConnectionEvent event;
        while (connection.pop_event(event)) {
            switch (event.type) {
                case ConnectionEventType::SocketConnected:
                    if (!connection.send_ping(error)) {
                        return {false, 0, 0, 0,
                                error.empty() ? "Telegram ping could not be sent" : error};
                    }
                    break;
                case ConnectionEventType::Pong:
                    if (history_request_id == 0) {
                        if (!request_page(!api_initialized)) {
                            return {false, 0, 0, 0,
                                    error.empty() ? "Saved Messages request could not be sent" : error};
                        }
                    }
                    break;
                case ConnectionEventType::RpcResult:
                    if (event.value == history_request_id) {
                        history_request_id = 0;
                        api_initialized = true;
                        HistoryResult history;
                        if (!parse_history_result(event.body, history, error)) {
                            return {false, 0, 0, 0,
                                    error.empty() ? "Saved Messages response could not be decoded" : error};
                        }
                        if (history.requires_single_record) {
                            if (history_requires_single_record) {
                                return {false,
                                        0,
                                        0,
                                        0,
                                        "Saved Messages response still needs a single-record fallback"};
                            }
                            history_requires_single_record = true;
                            if (!request_page(false)) {
                                return {false,
                                        0,
                                        0,
                                        0,
                                        error.empty()
                                            ? "Saved Messages fallback request could not be sent"
                                            : error};
                            }
                            break;
                        }
                        if (history.messages.empty()) {
                            connection.close();
                            return {true,
                                    0,
                                    static_cast<int>(
                                        std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - started)
                                            .count()),
                                    message_count,
                                    history_requires_single_record
                                        ? "Saved Messages history verified (single-record fallback)"
                                        : "Saved Messages history verified (window)"};
                        }

                        std::int32_t previous_id = history_offset_id;
                        for (const ApiMessage& message : history.messages) {
                            if (message.id <= 0 ||
                                (previous_id != 0 && message.id >= previous_id)) {
                                return {false,
                                        0,
                                        0,
                                        0,
                                        "Telegram returned a repeated history item"};
                            }
                            previous_id = message.id;
                        }
                        history_offset_id = previous_id;
                        message_count += history.messages.size();
                        if (message_count >= target) {
                            connection.close();
                            return {true,
                                    0,
                                    static_cast<int>(
                                        std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - started)
                                            .count()),
                                    message_count,
                                    history_requires_single_record
                                        ? "Saved Messages history verified (single-record fallback)"
                                        : "Saved Messages history verified (window)"};
                        }
                        if (!request_page(false)) {
                            return {false, 0, 0, 0,
                                    error.empty() ? "Older history request could not be sent"
                                                  : error};
                        }
                    }
                    break;
                case ConnectionEventType::RpcError:
                    if (event.value == history_request_id) {
                        history_request_id = 0;
                        return {false,
                                event.error_code,
                                0,
                                0,
                                event.detail.empty() ? "Saved Messages request failed"
                                                     : event.detail};
                    }
                    break;
                case ConnectionEventType::Error:
                    return {false,
                            event.error_code,
                            0,
                            0,
                            event.detail.empty() ? "Telegram transport failed" : event.detail};
                case ConnectionEventType::Closed:
                    return {false, 0, 0, 0, "Telegram closed the connection"};
                case ConnectionEventType::OutgoingMessageRetried:
                    if (event.value == history_request_id) {
                        history_request_id = event.replacement_message_id;
                    }
                    break;
                case ConnectionEventType::ServerSaltUpdated:
                case ConnectionEventType::IncomingMessage:
                    break;
            }
        }
        yield_transport();
    }

    connection.close();
    return {false, 0, 0, 0, "Saved Messages request timed out"};
}

ContactsProbeResult probe_contacts(const SessionData& session) {
    std::string error;
    platform::NetworkRuntime network;
    if (!network.initialize(error)) {
        return {false, 0, 0, 0, 0,
                error.empty() ? "network initialization failed" : error};
    }

    SessionState state;
    const std::int64_t session_id = make_probe_session_id();
    if (session_id == 0) {
        return {false, 0, 0, 0, 0,
                "secure random failed while creating probe session"};
    }
    state.reset(session_id);

    Connection connection(session, state);
    if (!connection.start(error)) {
        return {false, 0, 0, 0, 0,
                error.empty() ? "Telegram connection could not start" : error};
    }

    const auto started = std::chrono::steady_clock::now();
    std::int64_t contacts_request_id = 0;
    std::int64_t history_request_id = 0;
    std::size_t contact_count = 0;
    std::size_t unavailable_count = 0;
    bool contacts_loaded = false;
    while (std::chrono::steady_clock::now() - started < kProbeTimeout) {
        connection.pump();

        ConnectionEvent event;
        while (connection.pop_event(event)) {
            switch (event.type) {
                case ConnectionEventType::SocketConnected:
                    if (!connection.send_ping(error)) {
                        return {false, 0, 0, 0, 0,
                                error.empty() ? "Telegram ping could not be sent" : error};
                    }
                    break;
                case ConnectionEventType::Pong:
                    if (!contacts_loaded && contacts_request_id == 0) {
                        std::vector<std::uint8_t> request = make_initial_api_query(
                            session.api_id, make_get_contacts());
                        if (request.empty() ||
                            !connection.send_rpc(request, contacts_request_id, error)) {
                            return {false, 0, 0, 0, 0,
                                    error.empty()
                                        ? "Contacts request could not be sent"
                                        : error};
                        }
                    }
                    break;
                case ConnectionEventType::RpcResult:
                    if (event.value == contacts_request_id) {
                        contacts_request_id = 0;
                        ContactsResult contacts;
                        if (!parse_contacts_result(event.body, contacts, error)) {
                            return {false, 0, 0, 0, 0,
                                    error.empty()
                                        ? "Contacts response could not be decoded"
                                        : error};
                        }
                        contact_count = contacts.contacts.size();
                        unavailable_count = contacts.unavailable_count;
                        contacts_loaded = true;
                        if (contacts.contacts.empty()) {
                            connection.close();
                            return {true,
                                    0,
                                    static_cast<int>(
                                        std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - started)
                                            .count()),
                                    contact_count,
                                    unavailable_count,
                                    contacts.not_modified
                                        ? "Telegram contacts verified (not modified)"
                                        : "Telegram contacts verified"};
                        }

                        const std::vector<std::uint8_t> history_request =
                            make_get_history_for_peer(contacts.contacts.front().peer, 1);
                        if (history_request.empty() ||
                            !connection.send_rpc(history_request, history_request_id, error)) {
                            return {false,
                                    0,
                                    0,
                                    contact_count,
                                    unavailable_count,
                                    error.empty()
                                        ? "Direct contact history request could not be sent"
                                        : error};
                        }
                        break;
                    }
                    if (event.value == history_request_id) {
                        history_request_id = 0;
                        HistoryResult history;
                        if (!parse_history_result(event.body, history, error)) {
                            return {false,
                                    0,
                                    0,
                                    contact_count,
                                    unavailable_count,
                                    error.empty()
                                        ? "Direct contact history could not be decoded"
                                        : error};
                        }
                        connection.close();
                        return {true,
                                0,
                                static_cast<int>(
                                    std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - started)
                                        .count()),
                                contact_count,
                                unavailable_count,
                                "Telegram contacts and direct history verified",
                                true,
                                history.messages.size()};
                    }
                    break;
                case ConnectionEventType::RpcError:
                    if (event.value == contacts_request_id) {
                        return {false,
                                event.error_code,
                                0,
                                0,
                                0,
                                event.detail.empty() ? "Contacts request failed" : event.detail};
                    }
                    if (event.value == history_request_id) {
                        return {false,
                                event.error_code,
                                0,
                                contact_count,
                                unavailable_count,
                                event.detail.empty()
                                    ? "Direct contact history request failed"
                                    : event.detail};
                    }
                    break;
                case ConnectionEventType::Error:
                    return {false,
                            event.error_code,
                            0,
                            0,
                            0,
                            event.detail.empty() ? "Telegram transport failed" : event.detail};
                case ConnectionEventType::Closed:
                    return {false, 0, 0, 0, 0, "Telegram closed the connection"};
                case ConnectionEventType::OutgoingMessageRetried:
                    if (event.value == contacts_request_id) {
                        contacts_request_id = event.replacement_message_id;
                    }
                    break;
                case ConnectionEventType::ServerSaltUpdated:
                case ConnectionEventType::IncomingMessage:
                    break;
            }
        }
        yield_transport();
    }

    connection.close();
    return {false,
            0,
            0,
            contact_count,
            unavailable_count,
            contacts_loaded ? "Direct contact history request timed out"
                            : "Contacts request timed out"};
}

}  // namespace tg3ds::mtproto
