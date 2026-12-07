// Three lookups the client had no way to make: who a @username is, which
// reactions a chat allows, and what folders the account keeps.
//
// All three are ordinary requests with schema-driven parses, in the shape
// peer_profile.cpp established: a `TlVisitor` compares the constructor and
// field indexes the generated table gives against what it is looking for, and
// the generic walker does the reading. Nothing here decodes TL by hand.

#include "tg3ds/mtproto/api.hpp"
#include "tg3ds/mtproto/compression.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"

#include <algorithm>

namespace tg3ds::mtproto {
namespace {

namespace c = tl_schema::ctor;
namespace f = tl_schema::field;

constexpr std::uint32_t kContactsResolveUsername = 0x725afbbcU;
constexpr std::uint32_t kMessagesGetAvailableReactions = 0x18dea0acU;
constexpr std::uint32_t kMessagesGetDialogFilters = 0xefd48c89U;
constexpr std::uint32_t kGzipPacked = 0x3072cfa1U;

// Unwraps a gzip-packed reply once, the way every other parser here does.
bool unwrap(const std::vector<std::uint8_t>& body,
            std::vector<std::uint8_t>& out, std::string& error, bool& packed) {
    packed = false;
    TlReader probe(body);
    std::uint32_t ctor = 0;
    if (!probe.get_u32(ctor)) {
        error = "empty response";
        return false;
    }
    if (ctor != kGzipPacked) return true;
    std::vector<std::uint8_t> compressed;
    if (!probe.get_bytes(compressed) || probe.remaining()) {
        error = "malformed packed response";
        return false;
    }
    if (!unpack_gzip_packed(compressed, out, error)) return false;
    packed = true;
    return true;
}

// ── contacts.resolveUsername ────────────────────────────────────────────────

class ResolveVisitor final : public TlVisitor {
public:
    ApiResolvedPeer out;
    bool valid = true;

    bool begin_object(std::uint32_t ctor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t field) override {
        (void)depth;
        if (parent == c::contacts_resolvedPeer &&
            field == f::contacts_resolvedPeer_peer) {
            // Which of the three peer shapes came back decides the kind; the
            // id arrives as the object's own field.
            peer_kind_ = ctor == c::peerUser      ? ApiPeerKind::User
                         : ctor == c::peerChat    ? ApiPeerKind::Chat
                         : ctor == c::peerChannel ? ApiPeerKind::Channel
                                                  : ApiPeerKind::Self;
            in_peer_ = true;
        }
        // The access hash lives on the user/chat/channel record in the reply's
        // own vectors, never on the bare `Peer`. Without it the peer cannot be
        // addressed at all, so both halves have to be collected.
        record_ = ctor == c::user || ctor == c::channel;
        return true;
    }

    void on_integer(std::uint32_t ctor, std::uint16_t field,
                    std::int64_t value) override {
        if (in_peer_) {
            if ((ctor == c::peerUser && field == f::peerUser_user_id) ||
                (ctor == c::peerChat && field == f::peerChat_chat_id) ||
                (ctor == c::peerChannel && field == f::peerChannel_channel_id)) {
                out.peer.user_id = value;
                out.peer.kind = peer_kind_;
                in_peer_ = false;
            }
            return;
        }
        if (!record_) return;
        if ((ctor == c::user && field == f::user_id) ||
            (ctor == c::channel && field == f::channel_id)) {
            last_id_ = value;
        }
        if ((ctor == c::user && field == f::user_access_hash) ||
            (ctor == c::channel && field == f::channel_access_hash)) {
            if (last_id_ != 0 && last_id_ == out.peer.user_id) {
                out.peer.access_hash = value;
            }
        }
    }

    void on_string(std::uint32_t ctor, std::uint16_t field,
                   const std::string& value) override {
        if (value.size() > 256) {
            valid = false;
            return;
        }
        if ((ctor == c::user && field == f::user_first_name) ||
            (ctor == c::channel && field == f::channel_title)) {
            if (last_id_ == out.peer.user_id) out.title = value;
        }
    }

private:
    ApiPeerKind peer_kind_ = ApiPeerKind::Self;
    bool in_peer_ = false;
    bool record_ = false;
    std::int64_t last_id_ = 0;
};

// ── messages.getAvailableReactions ──────────────────────────────────────────

class ReactionsVisitor final : public TlVisitor {
public:
    std::vector<ApiAvailableReaction> out;

    bool begin_object(std::uint32_t ctor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t field) override {
        (void)depth;
        (void)parent;
        (void)field;
        if (ctor == c::availableReaction) {
            current_ = {};
            in_reaction_ = true;
        }
        return true;
    }

    void end_object(std::uint32_t ctor, std::size_t depth) override {
        (void)depth;
        if (ctor != c::availableReaction || !in_reaction_) return;
        in_reaction_ = false;
        // An inactive reaction is one Telegram has retired; offering it would
        // be offering something the server refuses.
        if (!current_.emoji.empty() && !current_.inactive &&
            out.size() < 64) {
            out.push_back(current_);
        }
    }

    void on_integer(std::uint32_t ctor, std::uint16_t field,
                    std::int64_t value) override {
        if (!in_reaction_ || ctor != c::availableReaction) return;
        if (field == f::availableReaction_flags) {
            current_.inactive = (value & 1) != 0;
            current_.premium = (value & 4) != 0;
        }
    }

    void on_string(std::uint32_t ctor, std::uint16_t field,
                   const std::string& value) override {
        if (!in_reaction_ || ctor != c::availableReaction) return;
        if (value.size() > 64) return;
        if (field == f::availableReaction_reaction) current_.emoji = value;
        if (field == f::availableReaction_title) current_.title = value;
    }

private:
    ApiAvailableReaction current_;
    bool in_reaction_ = false;
};

// ── messages.getDialogFilters ───────────────────────────────────────────────

class FiltersVisitor final : public TlVisitor {
public:
    std::vector<ApiDialogFilter> out;

    bool begin_object(std::uint32_t ctor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t field) override {
        if (ctor == c::dialogFilter || ctor == c::dialogFilterChatlist) {
            current_ = {};
            in_filter_ = true;
            filter_depth_ = depth;
            chatlist_ = ctor == c::dialogFilterChatlist;
            return true;
        }
        if (!in_filter_) return true;
        // Which vector a peer came from decides what it means. Only the
        // included and pinned ones name chats the folder shows; the excluded
        // ones are a different list entirely and must not be mixed in.
        const bool included =
            (parent == c::dialogFilter &&
             (field == f::dialogFilter_include_peers ||
              field == f::dialogFilter_pinned_peers)) ||
            (parent == c::dialogFilterChatlist &&
             (field == f::dialogFilterChatlist_include_peers ||
              field == f::dialogFilterChatlist_pinned_peers));
        const bool excluded = parent == c::dialogFilter &&
                              field == f::dialogFilter_exclude_peers;
        if (included || excluded) {
            peer_ = {};
            peer_excluded_ = excluded;
            in_peer_ = true;
            peer_kind_ = ctor == c::inputPeerUser       ? ApiPeerKind::User
                         : ctor == c::inputPeerChat     ? ApiPeerKind::Chat
                         : ctor == c::inputPeerChannel  ? ApiPeerKind::Channel
                                                        : ApiPeerKind::Self;
        }
        return true;
    }

    void end_object(std::uint32_t ctor, std::size_t depth) override {
        if (in_peer_ && (ctor == c::inputPeerUser || ctor == c::inputPeerChat ||
                         ctor == c::inputPeerChannel ||
                         ctor == c::inputPeerSelf)) {
            in_peer_ = false;
            peer_.kind = peer_kind_;
            if (peer_kind_ == ApiPeerKind::Self || peer_.user_id != 0) {
                auto& list = peer_excluded_ ? current_.exclude : current_.include;
                if (list.size() < 256) list.push_back(peer_);
            }
        }
        if ((ctor == c::dialogFilter || ctor == c::dialogFilterChatlist) &&
            in_filter_ && depth == filter_depth_) {
            in_filter_ = false;
            if (current_.id != 0 && out.size() < 32) out.push_back(current_);
        }
    }

    void on_integer(std::uint32_t ctor, std::uint16_t field,
                    std::int64_t value) override {
        if (in_peer_) {
            if ((ctor == c::inputPeerUser && field == f::inputPeerUser_user_id) ||
                (ctor == c::inputPeerChat && field == f::inputPeerChat_chat_id) ||
                (ctor == c::inputPeerChannel &&
                 field == f::inputPeerChannel_channel_id)) {
                peer_.user_id = value;
            }
            if ((ctor == c::inputPeerUser &&
                 field == f::inputPeerUser_access_hash) ||
                (ctor == c::inputPeerChannel &&
                 field == f::inputPeerChannel_access_hash)) {
                peer_.access_hash = value;
            }
            return;
        }
        if (!in_filter_) return;
        if (ctor == c::dialogFilter && field == f::dialogFilter_id) {
            current_.id = static_cast<std::int32_t>(value);
        }
        if (ctor == c::dialogFilterChatlist &&
            field == f::dialogFilterChatlist_id) {
            current_.id = static_cast<std::int32_t>(value);
        }
        if (ctor == c::dialogFilter && field == f::dialogFilter_flags) {
            current_.exclude_muted = (value & (1 << 11)) != 0;
            current_.exclude_read = (value & (1 << 12)) != 0;
            current_.exclude_archived = (value & (1 << 13)) != 0;
            current_.contacts = (value & 1) != 0;
            current_.non_contacts = (value & 2) != 0;
            current_.groups = (value & 4) != 0;
            current_.broadcasts = (value & 8) != 0;
            current_.bots = (value & 16) != 0;
        }
    }

    void on_string(std::uint32_t ctor, std::uint16_t field,
                   const std::string& value) override {
        if (!in_filter_ || value.size() > 256) return;
        // The title is a `TextWithEntities`, so its text arrives as that
        // object's own string rather than as a field of the filter.
        if (ctor == c::textWithEntities &&
            field == f::textWithEntities_text) {
            current_.title = value;
        }
        if ((ctor == c::dialogFilter && field == f::dialogFilter_emoticon) ||
            (ctor == c::dialogFilterChatlist &&
             field == f::dialogFilterChatlist_emoticon)) {
            current_.emoticon = value;
        }
    }

private:
    ApiDialogFilter current_;
    ApiInputPeer peer_;
    ApiPeerKind peer_kind_ = ApiPeerKind::Self;
    bool in_filter_ = false;
    bool in_peer_ = false;
    bool peer_excluded_ = false;
    bool chatlist_ = false;
    std::size_t filter_depth_ = 0;
};

template <typename Visitor, typename Out>
bool run(const std::vector<std::uint8_t>& body, Out& out, std::string& error,
         bool (*accept)(std::uint32_t)) {
    if (body.size() > 4U * 1024U * 1024U) {
        error = "response is too large";
        return false;
    }
    std::vector<std::uint8_t> unpacked;
    bool packed = false;
    if (!unwrap(body, unpacked, error, packed)) return false;
    const std::vector<std::uint8_t>& source = packed ? unpacked : body;

    TlReader probe(source);
    std::uint32_t ctor = 0;
    if (!probe.get_u32(ctor) || !accept(ctor)) {
        error = "unexpected response";
        return false;
    }
    TlReader reader(source);
    Visitor visitor;
    if (!walk_object(reader, tl_schema::kAnyType, &visitor, error) ||
        reader.remaining() != 0) {
        if (error.empty()) error = "invalid response";
        return false;
    }
    out = std::move(visitor.out);
    return true;
}

}  // namespace

std::vector<std::uint8_t> make_resolve_username(const std::string& username) {
    // Telegram's own bounds: 5 to 32 characters, letters, digits and
    // underscore. Anything else is not a username and asking wastes a round
    // trip that counts against the flood limit.
    if (username.size() < 4 || username.size() > 32) return {};
    for (const char ch : username) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_';
        if (!ok) return {};
    }
    TlWriter w;
    w.put_u32(kContactsResolveUsername);
    w.put_u32(0);   // flags: no referer
    w.put_string(username);
    return w.take();
}

bool parse_resolved_peer(const std::vector<std::uint8_t>& body,
                         ApiResolvedPeer& result, std::string& error) {
    result = {};
    error.clear();
    ApiResolvedPeer parsed;
    if (!run<ResolveVisitor>(body, parsed, error, [](std::uint32_t ctor) {
            return ctor == c::contacts_resolvedPeer;
        })) {
        return false;
    }
    if (parsed.peer.user_id == 0 && parsed.peer.kind != ApiPeerKind::Self) {
        error = "username did not resolve to a peer";
        return false;
    }
    result = std::move(parsed);
    return true;
}

std::vector<std::uint8_t> make_get_available_reactions(std::int32_t hash) {
    TlWriter w;
    w.put_u32(kMessagesGetAvailableReactions);
    w.put_i32(hash);
    return w.take();
}

bool parse_available_reactions(const std::vector<std::uint8_t>& body,
                               std::vector<ApiAvailableReaction>& result,
                               std::string& error) {
    result.clear();
    error.clear();
    std::vector<ApiAvailableReaction> parsed;
    // `availableReactionsNotModified` is a valid answer meaning "you already
    // have the list"; it carries nothing, and an empty result says so.
    if (!run<ReactionsVisitor>(body, parsed, error, [](std::uint32_t ctor) {
            return ctor == c::messages_availableReactions ||
                   ctor == c::messages_availableReactionsNotModified;
        })) {
        return false;
    }
    result = std::move(parsed);
    return true;
}

std::vector<std::uint8_t> make_get_dialog_filters() {
    TlWriter w;
    w.put_u32(kMessagesGetDialogFilters);
    return w.take();
}

bool parse_dialog_filters(const std::vector<std::uint8_t>& body,
                          std::vector<ApiDialogFilter>& result,
                          std::string& error) {
    result.clear();
    error.clear();
    std::vector<ApiDialogFilter> parsed;
    if (!run<FiltersVisitor>(body, parsed, error, [](std::uint32_t ctor) {
            return ctor == c::messages_dialogFilters;
        })) {
        return false;
    }
    result = std::move(parsed);
    return true;
}

// ── messages.transcribeAudio ────────────────────────────────────────────────
//
// The request is built in `api.cpp`, where the input-peer writer lives. This is
// the answer: a transcription id, the text, and a "pending" flag meaning the
// server is still working and will send the rest in an `updateTranscribedAudio`
// — so an empty text with `pending` set is a wait, not a failure.

bool parse_transcribed_audio(const std::vector<std::uint8_t>& body,
                             ApiTranscribedAudio& result, std::string& error) {
    result = {};
    error.clear();

    std::vector<std::uint8_t> unpacked;
    bool packed = false;
    if (!unwrap(body, unpacked, error, packed)) return false;
    const std::vector<std::uint8_t>& payload = packed ? unpacked : body;

    TlReader reader(payload);
    std::uint32_t ctor = 0;
    if (!reader.get_u32(ctor) || ctor != c::messages_transcribedAudio) {
        error = "unexpected transcription response";
        return false;
    }
    std::uint32_t flags = 0;
    std::int64_t transcription_id = 0;
    std::string text;
    if (!reader.get_u32(flags) || !reader.get_i64(transcription_id) ||
        !reader.get_string(text)) {
        error = "malformed transcription response";
        return false;
    }
    // Telegram caps a voice message at an hour; a transcription of one is
    // still text, and a megabyte of it is not something that arrived honestly.
    if (text.size() > 64 * 1024) {
        error = "transcription too long";
        return false;
    }
    result.transcription_id = transcription_id;
    result.text = std::move(text);
    result.pending = (flags & 1U) != 0;
    return true;
}

}  // namespace tg3ds::mtproto
