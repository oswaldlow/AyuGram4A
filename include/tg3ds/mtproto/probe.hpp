#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "tg3ds/session.hpp"

namespace tg3ds::mtproto {

struct ProbeResult {
    bool ok = false;
    int error_code = 0;
    int latency_ms = 0;
    std::int64_t server_salt = 0;
    std::string status;
};

ProbeResult probe_telegram(const SessionData& session);

// Deliberately exposes no message data: it only proves that an authenticated
// API request can reach Saved Messages and be decoded by the client.
struct HistoryProbeResult {
    bool ok = false;
    int error_code = 0;
    int latency_ms = 0;
    std::size_t message_count = 0;
    std::string status;
};

// Reads a bounded history window and follows `max_id` towards older entries.
// If an unsupported variable message tail appears, the probe retries that
// page as one record instead of guessing where the next TL object starts.
HistoryProbeResult probe_saved_history(const SessionData& session,
                                      std::size_t target_messages = 1);

// Deliberately exposes no contact names or identifiers. It proves that the
// same direct-contact discovery request used by the console can be decoded.
struct ContactsProbeResult {
    bool ok = false;
    int error_code = 0;
    int latency_ms = 0;
    std::size_t contact_count = 0;
    std::size_t unavailable_count = 0;
    std::string status;
    // A contact snapshot alone is not enough to prove that the generic
    // InputPeer path works. When a safe contact exists, the probe decodes one
    // bounded history response without exposing its text or identity.
    bool direct_history_verified = false;
    std::size_t direct_message_count = 0;
};

ContactsProbeResult probe_contacts(const SessionData& session);

// Proves the real direct-dialog ordering request used by the console. The
// result contains only aggregate counts and no names, identifiers, or text.
struct DialogsProbeResult {
    bool ok = false;
    int error_code = 0;
    int latency_ms = 0;
    std::size_t direct_peer_count = 0;
    bool not_modified = false;
    std::string status;
};

DialogsProbeResult probe_dialogs(const SessionData& session);

// Verifies the privacy-safe ordering hint used by the 3DS dialog list. It
// returns only counts and state; no contact name, user ID, or message content
// is exposed by the host tool.
struct TopPeersProbeResult {
    bool ok = false;
    int error_code = 0;
    int latency_ms = 0;
    std::size_t direct_peer_count = 0;
    bool disabled = false;
    bool not_modified = false;
    std::string status;
};

TopPeersProbeResult probe_top_peers(const SessionData& session);

}  // namespace tg3ds::mtproto
