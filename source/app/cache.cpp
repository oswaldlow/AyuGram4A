#include "tg3ds/app/cache.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <array>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <limits>
#include <type_traits>
#include <unistd.h>
#include <utility>

#include "tg3ds/mtproto/crypto.hpp"
#include "tg3ds/platform/slow_trace.hpp"

// Horizon's filesystem does not implement POSIX rename-over-existing: renaming
// onto a path that already exists fails with "already exists" rather than
// replacing it. Every atomic save in this tree is written to a temporary file
// and renamed into place, so all of them fail on this console until the
// destination is unlinked first.
//
// The cost is the atomicity the two-step write existed to provide: a crash in
// the gap between the unlink and the rename leaves neither file. That window is
// narrow and unavoidable here, and losing a cache or runtime-state file is
// recoverable — the client rebuilds it. The 3DS path is untouched.
namespace {
int tg3ds_replace_file(const char* from, const char* to) {
    if (std::rename(from, to) == 0) return 0;
#ifdef __SWITCH__
    std::remove(to);
    return std::rename(from, to);
#else
    return -1;
#endif
}
}  // namespace

namespace tg3ds::app::cache {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic = {
    'T', 'G', '3', 'D', 'S', 'D', 'C', '1'};
constexpr std::uint32_t kLegacyVersion = 1;
constexpr std::uint32_t kSenderTitlesVersion = 2;
constexpr std::uint32_t kAccountUpdateStateVersion = 3;
constexpr std::uint32_t kChannelUpdateStateVersion = 4;
constexpr std::uint32_t kReadStateVersion = 5;
constexpr std::uint32_t kMessageStateVersion = 6;
constexpr std::uint32_t kReplyStateVersion = 7;
constexpr std::uint32_t kForwardStateVersion = 8;
constexpr std::uint32_t kReactionStateVersion = 9;
constexpr std::uint32_t kEntityStateVersion = 10;
constexpr std::uint32_t kArchivePeersVersion = 11;
constexpr std::uint32_t kPinnedPeersVersion = 12;
constexpr std::uint32_t kForumTopicsVersion = 13;
constexpr std::uint32_t kTopicReadStateVersion = 14;
constexpr std::uint32_t kPayloadStateVersion = 15;
constexpr std::uint32_t kAvatarVersion = 16;
constexpr std::uint32_t kPrivacyVersion = 17;
constexpr std::uint32_t kVersion = kPrivacyVersion;
constexpr std::size_t kDigestSize = 32;
constexpr std::size_t kMaxFileSize = 32U * 1024U * 1024U;
constexpr std::size_t kMaxContacts = 4096;
constexpr std::size_t kMaxRecentPeers = 4096;
constexpr std::size_t kMaxHistories = kMaxContacts + 1;
constexpr std::size_t kMaxChannelUpdateStates = 4096;
constexpr std::size_t kMaxMessagesPerHistory = 8192;
constexpr std::size_t kMaxTextBytes = 1024U * 1024U;
constexpr std::size_t kMaxLabelBytes = 128U * 1024U;
constexpr std::size_t kMaxFileReferenceBytes = 4096;
constexpr std::size_t kMaxWaveformBytes = 4096;
constexpr std::size_t kMaxThumbnailBytes = 128U * 1024U;
constexpr std::size_t kMaxReactionsPerMessage = 12;
constexpr std::size_t kMaxReactionEmojiBytes = 64;
constexpr std::int32_t kMaxReactionCount = 1000000;
constexpr std::size_t kMaxTextEntitiesPerMessage = 64;
constexpr std::size_t kMaxEntityDataBytes = 4096;
constexpr std::size_t kMaxForumCaches = 128;
constexpr std::size_t kMaxTopicsPerForum = 4096;
constexpr std::size_t kMaxTopicHistoryCaches = 256;

#if defined(TG3DS_TESTING)
FileOperationHook file_operation_hook = nullptr;
#endif

bool allow_file_operation(const char* operation, const std::string& source,
                           const std::string& target = {}) {
#if defined(TG3DS_TESTING)
    if (file_operation_hook &&
        !file_operation_hook(operation, source.c_str(), target.c_str())) {
        errno = EIO;
        return false;
    }
#else
    (void)operation;
    (void)source;
    (void)target;
#endif
    return true;
}

int rename_cache_file(const std::string& source, const std::string& target) {
    if (!allow_file_operation("rename", source, target)) return -1;
    return tg3ds_replace_file(source.c_str(), target.c_str());
}

// Bound the encoder while it is building the buffer, before any SD mutation.
// Untrusted nested lengths must never allocate an oversized temporary snapshot.
struct CacheBytes : std::vector<std::uint8_t> {
    bool overflow = false;
    bool grow(std::size_t extra) {
        constexpr auto limit = kMaxFileSize - kDigestSize;
        if (overflow || extra > limit - size()) { overflow = true; return false; }
        const auto required = size() + extra;
        if (required > capacity()) reserve(std::min(limit, std::max(required,
            std::max<std::size_t>(4096, capacity() * 2))));
        return true;
    }
};

template <typename T>
void append_le(CacheBytes& output, T value) {
    if (!output.grow(sizeof(T))) return;
    using Unsigned = std::make_unsigned_t<T>;
    const Unsigned bits = static_cast<Unsigned>(value);
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        output.push_back(static_cast<std::uint8_t>(bits >> (index * 8)));
    }
}

void append_string(CacheBytes& output, const std::string& value) {
    if (!output.grow(sizeof(std::uint32_t) + value.size())) return;
    append_le(output, static_cast<std::uint32_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

void append_bytes(CacheBytes& output,
                  const std::vector<std::uint8_t>& value) {
    if (!output.grow(sizeof(std::uint32_t) + value.size())) return;
    append_le(output, static_cast<std::uint32_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

struct Reader {
    const std::vector<std::uint8_t>& data;
    std::size_t offset = 0;
    std::string& error;

    template <typename T>
    bool read(T& value) {
        if (offset > data.size() || sizeof(T) > data.size() - offset) {
            error = "dialog cache is truncated";
            return false;
        }
        using Unsigned = std::make_unsigned_t<T>;
        Unsigned bits = 0;
        for (std::size_t index = 0; index < sizeof(T); ++index) {
            bits |= static_cast<Unsigned>(data[offset + index])
                    << (index * 8);
        }
        value = static_cast<T>(bits);
        offset += sizeof(T);
        return true;
    }

    bool read_string(std::string& value, std::size_t max_size) {
        std::uint32_t length = 0;
        if (!read(length) || length > max_size ||
            offset > data.size() || length > data.size() - offset) {
            if (error.empty()) error = "dialog cache string is invalid";
            return false;
        }
        value.assign(reinterpret_cast<const char*>(data.data() + offset),
                     length);
        offset += length;
        return true;
    }

    bool read_bytes(std::vector<std::uint8_t>& value, std::size_t max_size) {
        std::uint32_t length = 0;
        if (!read(length) || length > max_size ||
            offset > data.size() || length > data.size() - offset) {
            if (error.empty()) error = "dialog cache byte field is invalid";
            return false;
        }
        value.assign(data.begin() + offset, data.begin() + offset + length);
        offset += length;
        return true;
    }

    bool read_magic() {
        if (offset > data.size() || kMagic.size() > data.size() - offset ||
            !std::equal(kMagic.begin(), kMagic.end(), data.begin() + offset)) {
            error = "dialog cache has bad magic";
            return false;
        }
        offset += kMagic.size();
        return true;
    }
};

bool valid_peer_type(std::uint32_t value) {
    return value <= static_cast<std::uint32_t>(mtproto::ApiPeerType::Channel);
}

bool valid_media_kind(std::uint32_t value) {
    return value <= static_cast<std::uint32_t>(mtproto::ApiMediaKind::Gif);
}

void append_peer(CacheBytes& output,
                 const mtproto::ApiPeerRef& peer) {
    append_le(output, static_cast<std::uint32_t>(peer.type));
    append_le(output, peer.id);
}

void append_input_peer(CacheBytes& output,
                       const mtproto::ApiInputPeer& peer) {
    append_le(output, static_cast<std::uint32_t>(peer.kind));
    append_le(output, peer.user_id);
    append_le(output, peer.access_hash);
}

bool read_peer(Reader& reader, mtproto::ApiPeerRef& peer) {
    std::uint32_t type = 0;
    if (!reader.read(type) || !valid_peer_type(type) || !reader.read(peer.id)) {
        if (reader.error.empty()) reader.error = "dialog cache peer is invalid";
        return false;
    }
    peer.type = static_cast<mtproto::ApiPeerType>(type);
    return true;
}

bool read_input_peer(Reader& reader, mtproto::ApiInputPeer& peer) {
    std::uint32_t kind = 0;
    if (!reader.read(kind) ||
        kind > static_cast<std::uint32_t>(mtproto::ApiPeerKind::Channel) ||
        !reader.read(peer.user_id) || !reader.read(peer.access_hash)) {
        if (reader.error.empty()) reader.error = "dialog cache input peer is invalid";
        return false;
    }
    peer.kind = static_cast<mtproto::ApiPeerKind>(kind);
    return true;
}

bool input_peers_equal(const mtproto::ApiInputPeer& left,
                       const mtproto::ApiInputPeer& right) {
    return left.kind == right.kind && left.user_id == right.user_id;
}

bool valid_pinned_prefix(
    const std::vector<mtproto::ApiInputPeer>& order,
    const std::vector<mtproto::ApiInputPeer>& pinned) {
    if (pinned.size() > order.size()) return false;
    for (std::size_t index = 0; index < pinned.size(); ++index) {
        if (!input_peers_equal(order[index], pinned[index]) ||
            std::any_of(pinned.begin(),
                        pinned.begin() + static_cast<std::ptrdiff_t>(index),
                        [&pinned, index](
                            const mtproto::ApiInputPeer& candidate) {
                            return input_peers_equal(candidate,
                                                     pinned[index]);
                        })) {
            return false;
        }
    }
    return true;
}

void append_media(CacheBytes& output,
                  const mtproto::ApiMedia& media) {
    append_le(output, static_cast<std::uint32_t>(media.kind));
    append_le(output, media.id);
    append_le(output, media.ttl_seconds ? std::int64_t{0} : media.access_hash);
    append_le(output, media.dc_id);
    append_le(output, media.size);
    append_le(output, media.width);
    append_le(output, media.height);
    append_le(output, media.duration);
    append_string(output, media.mime_type);
    append_string(output, media.file_name);
    append_string(output, media.sticker_alt);
    append_string(output, media.full_size_type);
    append_string(output, media.thumbnail_type);
    append_le(output, media.thumbnail_width);
    append_le(output, media.thumbnail_height);
    append_le(output, media.thumbnail_size);
    const std::vector<std::uint8_t> empty;
    append_bytes(output, media.ttl_seconds ? empty : media.waveform);
    append_bytes(output, media.ttl_seconds ? empty : media.file_reference);
    append_bytes(output, media.ttl_seconds ? empty : media.thumbnail);
    append_le(output, static_cast<std::uint8_t>(media.spoiler));
    append_le(output, media.ttl_seconds);
}

bool read_media(Reader& reader, mtproto::ApiMedia& media,
                std::uint32_t version) {
    std::uint32_t kind = 0;
    if (!reader.read(kind) || !valid_media_kind(kind) ||
        !reader.read(media.id) || !reader.read(media.access_hash) ||
        !reader.read(media.dc_id) || !reader.read(media.size) ||
        !reader.read(media.width) || !reader.read(media.height) ||
        !reader.read(media.duration) ||
        !reader.read_string(media.mime_type, kMaxLabelBytes) ||
        !reader.read_string(media.file_name, kMaxLabelBytes) ||
        !reader.read_string(media.sticker_alt, kMaxLabelBytes)) {
        if (reader.error.empty()) reader.error = "dialog cache media is invalid";
        return false;
    }
    if (version >= 2 &&
        !reader.read_string(media.full_size_type, 16)) {
        if (reader.error.empty()) reader.error = "dialog cache media is invalid";
        return false;
    }
    if (
        !reader.read_string(media.thumbnail_type, 16) ||
        !reader.read(media.thumbnail_width) ||
        !reader.read(media.thumbnail_height) ||
        !reader.read(media.thumbnail_size) ||
        !reader.read_bytes(media.waveform, kMaxWaveformBytes) ||
        !reader.read_bytes(media.file_reference, kMaxFileReferenceBytes) ||
        !reader.read_bytes(media.thumbnail, kMaxThumbnailBytes)) {
        if (reader.error.empty()) reader.error = "dialog cache media is invalid";
        return false;
    }
    media.kind = static_cast<mtproto::ApiMediaKind>(kind);
    if (version >= kPrivacyVersion) {
        std::uint8_t spoiler = 0;
        if (!reader.read(spoiler) || spoiler > 1 ||
            !reader.read(media.ttl_seconds) || media.ttl_seconds < 0) {
            reader.error = "dialog cache media privacy flags are invalid";
            return false;
        }
        media.spoiler = spoiler != 0;
    }
    if (media.ttl_seconds != 0) {
        media.access_hash = 0;
        media.file_reference.clear();
        media.thumbnail.clear();
        media.waveform.clear();
    }
    return true;
}

bool valid_reaction(const mtproto::ApiReaction& reaction) {
    if (reaction.count <= 0 || reaction.count > kMaxReactionCount ||
        reaction.emoji.size() > kMaxReactionEmojiBytes) {
        return false;
    }
    switch (reaction.kind) {
        case mtproto::ApiReactionKind::Emoji:
            return !reaction.emoji.empty() && reaction.custom_emoji_id == 0;
        case mtproto::ApiReactionKind::CustomEmoji:
            return reaction.emoji.empty() && reaction.custom_emoji_id != 0;
        case mtproto::ApiReactionKind::Paid:
            return reaction.emoji.empty() && reaction.custom_emoji_id == 0;
    }
    return false;
}

bool valid_reactions(const std::vector<mtproto::ApiReaction>& reactions) {
    if (reactions.size() > kMaxReactionsPerMessage) return false;
    for (std::size_t index = 0; index < reactions.size(); ++index) {
        if (!valid_reaction(reactions[index])) return false;
        for (std::size_t earlier = 0; earlier < index; ++earlier) {
            if (reactions[earlier].kind == reactions[index].kind &&
                reactions[earlier].emoji == reactions[index].emoji &&
                reactions[earlier].custom_emoji_id ==
                    reactions[index].custom_emoji_id) {
                return false;
            }
        }
    }
    return true;
}

bool valid_entity_kind(std::uint8_t value) {
    return value <= static_cast<std::uint8_t>(
                        mtproto::ApiTextEntityKind::CustomEmoji);
}

bool next_utf8_scalar(const std::string& value, std::size_t& offset,
                      std::uint32_t& scalar) {
    if (offset >= value.size()) return false;
    const unsigned char first =
        static_cast<unsigned char>(value[offset++]);
    if (first < 0x80U) {
        scalar = first;
        return true;
    }
    std::size_t continuation = 0;
    std::uint32_t minimum = 0;
    if ((first & 0xe0U) == 0xc0U) {
        scalar = first & 0x1fU;
        continuation = 1;
        minimum = 0x80U;
    } else if ((first & 0xf0U) == 0xe0U) {
        scalar = first & 0x0fU;
        continuation = 2;
        minimum = 0x800U;
    } else if ((first & 0xf8U) == 0xf0U) {
        scalar = first & 0x07U;
        continuation = 3;
        minimum = 0x10000U;
    } else {
        return false;
    }
    if (continuation > value.size() - offset) return false;
    for (std::size_t index = 0; index < continuation; ++index) {
        const unsigned char next =
            static_cast<unsigned char>(value[offset++]);
        if ((next & 0xc0U) != 0x80U) return false;
        scalar = (scalar << 6U) | (next & 0x3fU);
    }
    return scalar >= minimum && scalar <= 0x10ffffU &&
           !(scalar >= 0xd800U && scalar <= 0xdfffU);
}

bool valid_utf16_range(const std::string& text, std::int32_t offset,
                       std::int32_t length) {
    if (offset < 0 || length <= 0) return false;
    const std::int64_t end = static_cast<std::int64_t>(offset) + length;
    if (end > std::numeric_limits<std::int32_t>::max()) return false;
    std::int64_t units = 0;
    bool starts_on_boundary = offset == 0;
    bool ends_on_boundary = end == 0;
    std::size_t byte_offset = 0;
    while (byte_offset < text.size()) {
        std::uint32_t scalar = 0;
        if (!next_utf8_scalar(text, byte_offset, scalar)) return false;
        units += scalar > 0xffffU ? 2 : 1;
        if (units == offset) starts_on_boundary = true;
        if (units == end) ends_on_boundary = true;
        if (units > std::numeric_limits<std::int32_t>::max()) return false;
    }
    return end <= units && starts_on_boundary && ends_on_boundary;
}

bool valid_text_entity(const std::string& text,
                       const mtproto::ApiTextEntity& entity) {
    if (entity.collapsed && entity.kind != mtproto::ApiTextEntityKind::Blockquote) return false;
    if (entity.data.size() > kMaxEntityDataBytes ||
        !valid_utf16_range(text, entity.offset, entity.length)) {
        return false;
    }
    const bool needs_id = entity.kind == mtproto::ApiTextEntityKind::MentionName ||
                          entity.kind == mtproto::ApiTextEntityKind::CustomEmoji;
    if (needs_id != (entity.related_id != 0)) return false;
    if (entity.kind == mtproto::ApiTextEntityKind::TextUrl) {
        return !entity.data.empty();
    }
    return entity.kind == mtproto::ApiTextEntityKind::Pre ||
           entity.data.empty();
}

bool valid_text_entities(const std::string& text,
                         const std::vector<mtproto::ApiTextEntity>& entities) {
    if (entities.size() > kMaxTextEntitiesPerMessage) return false;
    return std::all_of(entities.begin(), entities.end(),
                       [&text](const mtproto::ApiTextEntity& entity) {
                           return valid_text_entity(text, entity);
                       });
}

void append_entities(CacheBytes& output,
                     const std::vector<mtproto::ApiTextEntity>& entities) {
    append_le(output, static_cast<std::uint32_t>(entities.size()));
    for (const mtproto::ApiTextEntity& entity : entities) {
        append_le(output, static_cast<std::uint8_t>(entity.kind));
        append_le(output, entity.offset);
        append_le(output, entity.length);
        append_string(output, entity.data);
        append_le(output, entity.related_id);
        append_le(output, static_cast<std::uint8_t>(entity.collapsed));
    }
}

bool read_entities(Reader& reader, const std::string& text,
                   std::vector<mtproto::ApiTextEntity>& entities, std::uint32_t version) {
    entities.clear();
    std::uint32_t count = 0;
    if (!reader.read(count) || count > kMaxTextEntitiesPerMessage) {
        reader.error = "dialog cache entity count is invalid";
        return false;
    }
    entities.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        std::uint8_t kind = 0;
        mtproto::ApiTextEntity entity;
        if (!reader.read(kind) || !valid_entity_kind(kind) ||
            !reader.read(entity.offset) || !reader.read(entity.length) ||
            !reader.read_string(entity.data, kMaxEntityDataBytes) ||
            !reader.read(entity.related_id)) {
            if (reader.error.empty()) reader.error = "dialog cache entity is invalid";
            return false;
        }
        entity.kind = static_cast<mtproto::ApiTextEntityKind>(kind);
        if (version >= kPayloadStateVersion) {
            std::uint8_t collapsed = 0;
            if (!reader.read(collapsed) || collapsed > 1) return false;
            entity.collapsed = collapsed != 0;
        }
        entities.push_back(std::move(entity));
    }
    if (!valid_text_entities(text, entities)) {
        reader.error = "dialog cache entity is invalid";
        return false;
    }
    return true;
}

void append_reactions(CacheBytes& output,
                      const std::vector<mtproto::ApiReaction>& reactions) {
    append_le(output, static_cast<std::uint32_t>(reactions.size()));
    for (const mtproto::ApiReaction& reaction : reactions) {
        append_le(output, static_cast<std::uint8_t>(reaction.kind));
        append_string(output, reaction.emoji);
        append_le(output, reaction.custom_emoji_id);
        append_le(output, reaction.count);
        append_le(output, static_cast<std::uint8_t>(reaction.chosen ? 1 : 0));
    }
}

bool read_reactions(Reader& reader,
                    std::vector<mtproto::ApiReaction>& reactions) {
    reactions.clear();
    std::uint32_t count = 0;
    if (!reader.read(count) || count > kMaxReactionsPerMessage) {
        reader.error = "dialog cache reaction count is invalid";
        return false;
    }
    reactions.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        std::uint8_t kind = 0;
        std::uint8_t chosen = 0;
        mtproto::ApiReaction reaction;
        if (!reader.read(kind) ||
            kind > static_cast<std::uint8_t>(mtproto::ApiReactionKind::Paid) ||
            !reader.read_string(reaction.emoji, kMaxReactionEmojiBytes) ||
            !reader.read(reaction.custom_emoji_id) ||
            !reader.read(reaction.count) || !reader.read(chosen) || chosen > 1) {
            if (reader.error.empty()) {
                reader.error = "dialog cache reaction is invalid";
            }
            return false;
        }
        reaction.kind = static_cast<mtproto::ApiReactionKind>(kind);
        reaction.chosen = chosen != 0;
        reactions.push_back(std::move(reaction));
    }
    if (!valid_reactions(reactions)) {
        reader.error = "dialog cache reaction is invalid";
        return false;
    }
    return true;
}

bool valid_notify_settings(const mtproto::ApiNotifySettings& settings) {
    return settings.mute_until >= 0 &&
        (!settings.has_mute_until || settings.known) &&
        (settings.has_mute_until || settings.mute_until == 0);
}

void append_notify_settings(CacheBytes& output, const mtproto::ApiNotifySettings& settings) {
    append_le(output, static_cast<std::uint8_t>((settings.known ? 1 : 0) |
                                              (settings.has_mute_until ? 2 : 0)));
    append_le(output, settings.mute_until);
}

bool read_notify_settings(Reader& reader, mtproto::ApiNotifySettings& settings) {
    std::uint8_t flags = 0;
    if (!reader.read(flags) || flags > 3 || !reader.read(settings.mute_until)) return false;
    settings.known = (flags & 1) != 0;
    settings.has_mute_until = (flags & 2) != 0;
    if (!valid_notify_settings(settings)) {
        reader.error = "dialog cache notification settings are invalid";
        return false;
    }
    return true;
}

bool valid_payload(const mtproto::ApiMessage& message) {
    const auto& poll = message.poll;
    if (poll.question.size() > 4096 || poll.options.size() > mtproto::kMaxPollOptions ||
        poll.total_voters < 0) return false;
    for (const auto& option : poll.options) {
        if (option.text.size() > 1024 || option.option.empty() ||
            option.option.size() > 100 || option.voters < 0) return false;
    }
    const auto& contact = message.contact;
    if (contact.phone_number.size() > 128 || contact.first_name.size() > 256 ||
        contact.last_name.size() > 256 || contact.user_id < 0) return false;
    const auto& location = message.location;
    if (!std::isfinite(location.latitude) || !std::isfinite(location.longitude) ||
        location.latitude < -90 || location.latitude > 90 ||
        location.longitude < -180 || location.longitude > 180 || location.period < 0 ||
        location.title.size() > 1024 || location.address.size() > 2048) return false;
    const auto& markup = message.reply_markup;
    if (static_cast<unsigned>(markup.kind) > static_cast<unsigned>(mtproto::ApiReplyMarkupKind::Hide) ||
        markup.rows.size() > mtproto::kMaxBotButtonRows || markup.placeholder.size() > 256) return false;
    std::size_t buttons = 0;
    for (const auto& row : markup.rows) {
        if (row.buttons.size() > 8) return false;
        buttons += row.buttons.size();
        if (buttons > mtproto::kMaxBotButtons) return false;
        for (const auto& button : row.buttons) {
            if (static_cast<unsigned>(button.kind) > static_cast<unsigned>(mtproto::ApiBotButtonKind::WebView) ||
                button.text.size() > 256 || button.url.size() > 4096 ||
                button.value.size() > 1024 || button.data.size() > 64 || button.user_id < 0) return false;
        }
    }
    return true;
}

void append_payload(CacheBytes& output, const mtproto::ApiMessage& message) {
    const auto& poll = message.poll;
    append_le(output, poll.id);
    append_string(output, poll.question);
    append_le(output, poll.total_voters);
    const std::uint16_t poll_flags = (poll.closed ? 1 : 0) | (poll.multiple_choice ? 2 : 0) |
        (poll.quiz ? 4 : 0) | (poll.public_voters ? 8 : 0) | (poll.revoting_disabled ? 16 : 0) |
        (poll.results_min ? 32 : 0) | (poll.has_results ? 64 : 0) |
        (poll.has_total_voters ? 128 : 0) | (poll.truncated ? 256 : 0);
    append_le(output, poll_flags);
    append_le(output, static_cast<std::uint32_t>(poll.options.size()));
    for (const auto& option : poll.options) {
        append_string(output, option.text);
        append_bytes(output, option.option);
        append_le(output, option.voters);
        append_le(output, static_cast<std::uint8_t>((option.chosen ? 1 : 0) |
            (option.correct ? 2 : 0) | (option.has_voters ? 4 : 0)));
    }
    const auto& contact = message.contact;
    append_le(output, static_cast<std::uint8_t>(contact.present));
    append_string(output, contact.phone_number);
    append_string(output, contact.first_name);
    append_string(output, contact.last_name);
    append_le(output, contact.user_id);
    const auto& location = message.location;
    append_le(output, static_cast<std::uint8_t>((location.present ? 1 : 0) | (location.live ? 2 : 0)));
    std::uint64_t latitude = 0, longitude = 0;
    static_assert(sizeof(latitude) == sizeof(location.latitude), "cache requires IEEE 64-bit double");
    std::memcpy(&latitude, &location.latitude, sizeof(latitude));
    std::memcpy(&longitude, &location.longitude, sizeof(longitude));
    append_le(output, latitude);
    append_le(output, longitude);
    append_string(output, location.title);
    append_string(output, location.address);
    append_le(output, location.period);
    const auto& markup = message.reply_markup;
    append_le(output, static_cast<std::uint8_t>(markup.kind));
    append_le(output, static_cast<std::uint8_t>((markup.single_use ? 1 : 0) |
        (markup.selective ? 2 : 0) | (markup.persistent ? 4 : 0) | (markup.truncated ? 8 : 0)));
    append_string(output, markup.placeholder);
    append_le(output, static_cast<std::uint32_t>(markup.rows.size()));
    for (const auto& row : markup.rows) {
        append_le(output, static_cast<std::uint32_t>(row.buttons.size()));
        for (const auto& button : row.buttons) {
            append_le(output, static_cast<std::uint8_t>(button.kind));
            append_string(output, button.text);
            append_string(output, button.url);
            append_bytes(output, button.data);
            append_string(output, button.value);
            append_le(output, button.user_id);
            append_le(output, static_cast<std::uint8_t>(button.requires_password));
        }
    }
}

bool read_payload(Reader& reader, mtproto::ApiMessage& message) {
    auto& poll = message.poll;
    std::uint16_t poll_flags = 0;
    std::uint32_t count = 0;
    if (!reader.read(poll.id) || !reader.read_string(poll.question, 4096) ||
        !reader.read(poll.total_voters) || !reader.read(poll_flags) || poll_flags > 511 ||
        !reader.read(count) || count > mtproto::kMaxPollOptions) return false;
    poll.closed = (poll_flags & 1) != 0; poll.multiple_choice = (poll_flags & 2) != 0;
    poll.quiz = (poll_flags & 4) != 0; poll.public_voters = (poll_flags & 8) != 0;
    poll.revoting_disabled = (poll_flags & 16) != 0; poll.results_min = (poll_flags & 32) != 0;
    poll.has_results = (poll_flags & 64) != 0; poll.has_total_voters = (poll_flags & 128) != 0;
    poll.truncated = (poll_flags & 256) != 0;
    poll.options.resize(count);
    for (auto& option : poll.options) {
        std::uint8_t flags = 0;
        if (!reader.read_string(option.text, 1024) || !reader.read_bytes(option.option, 100) ||
            !reader.read(option.voters) || !reader.read(flags) || flags > 7) return false;
        option.chosen = (flags & 1) != 0; option.correct = (flags & 2) != 0;
        option.has_voters = (flags & 4) != 0;
    }
    auto& contact = message.contact;
    std::uint8_t contact_flags = 0, location_flags = 0;
    if (!reader.read(contact_flags) || contact_flags > 1 ||
        !reader.read_string(contact.phone_number, 128) || !reader.read_string(contact.first_name, 256) ||
        !reader.read_string(contact.last_name, 256) || !reader.read(contact.user_id)) return false;
    contact.present = contact_flags != 0;
    auto& location = message.location;
    std::uint64_t latitude = 0, longitude = 0;
    if (!reader.read(location_flags) || location_flags > 3 || !reader.read(latitude) ||
        !reader.read(longitude) || !reader.read_string(location.title, 1024) ||
        !reader.read_string(location.address, 2048) || !reader.read(location.period)) return false;
    location.present = (location_flags & 1) != 0; location.live = (location_flags & 2) != 0;
    std::memcpy(&location.latitude, &latitude, sizeof(latitude));
    std::memcpy(&location.longitude, &longitude, sizeof(longitude));
    auto& markup = message.reply_markup;
    std::uint8_t kind = 0, markup_flags = 0;
    if (!reader.read(kind) || kind > static_cast<std::uint8_t>(mtproto::ApiReplyMarkupKind::Hide) ||
        !reader.read(markup_flags) || markup_flags > 15 || !reader.read_string(markup.placeholder, 256) ||
        !reader.read(count) || count > mtproto::kMaxBotButtonRows) return false;
    markup.kind = static_cast<mtproto::ApiReplyMarkupKind>(kind);
    markup.single_use = (markup_flags & 1) != 0; markup.selective = (markup_flags & 2) != 0;
    markup.persistent = (markup_flags & 4) != 0; markup.truncated = (markup_flags & 8) != 0;
    markup.rows.resize(count);
    std::size_t buttons = 0;
    for (auto& row : markup.rows) {
        if (!reader.read(count) || count > 8 || buttons + count > mtproto::kMaxBotButtons) return false;
        buttons += count;
        row.buttons.resize(count);
        for (auto& button : row.buttons) {
            std::uint8_t button_kind = 0, flags = 0;
            if (!reader.read(button_kind) || button_kind > static_cast<std::uint8_t>(mtproto::ApiBotButtonKind::WebView) ||
                !reader.read_string(button.text, 256) || !reader.read_string(button.url, 4096) ||
                !reader.read_bytes(button.data, 64) || !reader.read_string(button.value, 1024) ||
                !reader.read(button.user_id) || !reader.read(flags) || flags > 1) return false;
            button.kind = static_cast<mtproto::ApiBotButtonKind>(button_kind);
            button.requires_password = flags != 0;
        }
    }
    if (!valid_payload(message)) {
        reader.error = "dialog cache message payload is invalid";
        return false;
    }
    return true;
}

void append_message(CacheBytes& output,
                    const mtproto::ApiMessage& message) {
    append_le(output, message.id);
    append_le(output, message.timestamp);
    std::uint32_t flags = 0;
    if (message.outgoing) flags |= 1U;
    if (message.edited) flags |= 2U;
    if (message.service) flags |= 4U;
    if (message.media_unread) flags |= 8U;
    if (message.pinned) flags |= 16U;
    if (message.no_forwards) flags |= 32U;
    if (message.forwarded) flags |= 64U;
    if (message.silent) flags |= 128U;
    append_le(output, flags);
    append_peer(output, message.peer);
    append_peer(output, message.sender);
    append_string(output, message.media);
    append_string(output, message.text);
    append_string(output, message.sender_title);
    append_media(output, message.media_info);
    append_le(output, message.reply_to_message_id);
    append_reactions(output, message.reactions);
    append_entities(output, message.entities);
    append_le(output, message.topic_id);
    append_payload(output, message);
    append_le(output, message.ttl_period);
}

bool read_message_checked(Reader& reader, mtproto::ApiMessage& message,
                          std::uint32_t version) {
    std::uint32_t flags = 0;
    if (!reader.read(message.id) || !reader.read(message.timestamp) ||
        !reader.read(flags) || !read_peer(reader, message.peer) ||
        !read_peer(reader, message.sender) ||
        !reader.read_string(message.media, kMaxLabelBytes) ||
        !reader.read_string(message.text, kMaxTextBytes)) {
        return false;
    }
    if (version >= 2 &&
        !reader.read_string(message.sender_title, kMaxLabelBytes)) {
        return false;
    }
    if (!read_media(reader, message.media_info, version)) {
        return false;
    }
    if (version >= kReplyStateVersion &&
        !reader.read(message.reply_to_message_id)) {
        return false;
    }
    if (version >= kReactionStateVersion &&
        !read_reactions(reader, message.reactions)) {
        return false;
    }
    if (version >= kEntityStateVersion &&
        !read_entities(reader, message.text, message.entities, version)) {
        return false;
    }
    if (version >= kForumTopicsVersion && !reader.read(message.topic_id)) {
        return false;
    }
    if (version >= kPayloadStateVersion && !read_payload(reader, message)) {
        if (reader.error.empty()) reader.error = "dialog cache payload is invalid";
        return false;
    }
    const std::uint32_t valid_flags =
        version >= kPayloadStateVersion ? 255U : version >= kForwardStateVersion
            ? 127U
            : (version >= kMessageStateVersion ? 31U : 7U);
    if ((flags & ~valid_flags) != 0) {
        reader.error = "dialog cache message flags are invalid";
        return false;
    }
    message.outgoing = (flags & 1U) != 0;
    message.edited = (flags & 2U) != 0;
    message.service = (flags & 4U) != 0;
    message.media_unread = (flags & 8U) != 0;
    message.pinned = (flags & 16U) != 0;
    message.no_forwards = (flags & 32U) != 0;
    message.forwarded = (flags & 64U) != 0;
    message.silent = (flags & 128U) != 0;
    if (message.reply_to_message_id < 0 || message.topic_id < 0) {
        reader.error = "dialog cache reply target is invalid";
        return false;
    }
    if (version >= kPrivacyVersion &&
        (!reader.read(message.ttl_period) || message.ttl_period < 0)) {
        reader.error = "dialog cache message TTL is invalid";
        return false;
    }
    return true;
}

bool valid_forum_peer(const mtproto::ApiInputPeer& peer) {
    return peer.kind == mtproto::ApiPeerKind::Channel && peer.user_id > 0 &&
           peer.access_hash != 0;
}

bool valid_forum_topic(const mtproto::ApiForumTopic& topic) {
    return valid_payload(topic.preview) && valid_notify_settings(topic.notify_settings) &&
           topic.id > 0 && topic.top_message > 0 && topic.date >= 0 &&
           topic.read_inbox_max_id >= 0 && topic.read_outbox_max_id >= 0 &&
           topic.unread_count >= 0 && topic.unread_mentions_count >= 0 &&
           topic.unread_reactions_count >= 0 &&
           topic.title.size() <= kMaxLabelBytes &&
           topic.preview.reply_to_message_id >= 0 &&
           topic.preview.topic_id >= 0 &&
           valid_reactions(topic.preview.reactions) &&
           valid_text_entities(topic.preview.text, topic.preview.entities);
}

void append_forum_topic(CacheBytes& output,
                        const mtproto::ApiForumTopic& topic) {
    append_le(output, topic.id);
    append_le(output, topic.date);
    append_le(output, topic.top_message);
    append_le(output, topic.read_inbox_max_id);
    append_le(output, topic.read_outbox_max_id);
    append_le(output, topic.unread_count);
    append_le(output, topic.unread_mentions_count);
    append_le(output, topic.unread_reactions_count);
    append_le(output, topic.icon_color);
    append_le(output, topic.icon_emoji_id);
    std::uint32_t flags = 0;
    if (topic.my) flags |= 1U;
    if (topic.closed) flags |= 2U;
    if (topic.pinned) flags |= 4U;
    if (topic.hidden) flags |= 8U;
    append_le(output, flags);
    append_string(output, topic.title);
    append_message(output, topic.preview);
    append_notify_settings(output, topic.notify_settings);
}

bool read_forum_topic(Reader& reader, mtproto::ApiForumTopic& topic,
                      std::uint32_t version) {
    std::uint32_t flags = 0;
    if (!reader.read(topic.id) || !reader.read(topic.date) ||
        !reader.read(topic.top_message) ||
        !reader.read(topic.read_inbox_max_id) ||
        !reader.read(topic.read_outbox_max_id) ||
        !reader.read(topic.unread_count) ||
        !reader.read(topic.unread_mentions_count) ||
        !reader.read(topic.unread_reactions_count) ||
        !reader.read(topic.icon_color) || !reader.read(topic.icon_emoji_id) ||
        !reader.read(flags) || (flags & ~15U) != 0 ||
        !reader.read_string(topic.title, kMaxLabelBytes) ||
        !read_message_checked(reader, topic.preview, version)) {
        return false;
    }
    if (version >= kPayloadStateVersion && !read_notify_settings(reader, topic.notify_settings)) return false;
    topic.my = (flags & 1U) != 0;
    topic.closed = (flags & 2U) != 0;
    topic.pinned = (flags & 4U) != 0;
    topic.hidden = (flags & 8U) != 0;
    if (!valid_forum_topic(topic)) {
        reader.error = "dialog cache forum topic is invalid";
        return false;
    }
    return true;
}

bool read_vector_count(Reader& reader, std::size_t max_count,
                       std::uint32_t& count, const char* what) {
    if (!reader.read(count) || count > max_count) {
        reader.error = std::string("dialog cache ") + what + " count is invalid";
        return false;
    }
    return true;
}

bool read_file(const std::string& path, std::vector<std::uint8_t>& data,
               std::string& error) {
    errno = 0;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        error = errno == ENOENT ? "dialog cache not found"
                               : "dialog cache cannot be opened";
        return false;
    }
    const std::streamoff length = input.tellg();
    if (length < static_cast<std::streamoff>(kMagic.size() + sizeof(std::uint32_t) +
                                             sizeof(std::int64_t) + kDigestSize) ||
        length > static_cast<std::streamoff>(kMaxFileSize)) {
        error = "dialog cache has an invalid length";
        return false;
    }
    input.seekg(0, std::ios::beg);
    data.resize(static_cast<std::size_t>(length));
    input.read(reinterpret_cast<char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
    if (!input) {
        error = "dialog cache cannot be read";
        return false;
    }
    return true;
}

bool valid_generation_for_account(const std::vector<std::uint8_t>& data,
                                  std::int64_t user_id,
                                  std::string& error) {
    if (data.size() < kMagic.size() + sizeof(std::uint32_t) +
                              sizeof(std::int64_t) + kDigestSize) {
        error = "dialog cache is truncated";
        return false;
    }
    const std::size_t payload_size = data.size() - kDigestSize;
    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), payload_size, digest) ||
        !std::equal(digest.begin(), digest.end(),
                    data.begin() + static_cast<std::ptrdiff_t>(payload_size))) {
        error = "dialog cache digest mismatch";
        return false;
    }
    Reader reader{data, 0, error};
    std::uint32_t version = 0;
    std::int64_t stored_user_id = 0;
    if (!reader.read_magic() || !reader.read(version) ||
        !reader.read(stored_user_id) ||
        (version != kLegacyVersion && version != kSenderTitlesVersion &&
         version != kAccountUpdateStateVersion &&
         version != kChannelUpdateStateVersion &&
         version != kReadStateVersion && version != kMessageStateVersion &&
         version != kReplyStateVersion && version != kForwardStateVersion &&
         version != kReactionStateVersion &&
         version != kEntityStateVersion &&
         version != kArchivePeersVersion &&
         version != kPinnedPeersVersion && version != kForumTopicsVersion &&
         version != kTopicReadStateVersion && version != kPayloadStateVersion && version != kAvatarVersion && version != kVersion) ||
        stored_user_id != user_id) {
        if (error.empty()) {
            error = "dialog cache belongs to another account or version";
        }
        return false;
    }
    error.clear();
    return true;
}

bool write_file_durable(const std::string& path,
                        const std::vector<std::uint8_t>& data,
                        std::string& error) {
    if (!allow_file_operation("write", path)) {
        error = "dialog cache cannot be opened for writing";
        return false;
    }
    FILE* output = std::fopen(path.c_str(), "wb");
    if (output == nullptr) {
        error = "dialog cache cannot be opened for writing";
        return false;
    }
    const bool wrote = data.empty() ||
        std::fwrite(data.data(), 1, data.size(), output) == data.size();
    if (!wrote || std::fflush(output) != 0) {
        (void)std::fclose(output);
        (void)std::remove(path.c_str());
        error = "dialog cache cannot be written";
        return false;
    }
    const int descriptor = fileno(output);
    if (descriptor >= 0 && fsync(descriptor) != 0 && errno != EINVAL &&
        errno != ENOSYS
#ifdef ENOTSUP
        && errno != ENOTSUP
#endif
    ) {
        (void)std::fclose(output);
        (void)std::remove(path.c_str());
        error = "dialog cache cannot be flushed";
        return false;
    }
    if (std::fclose(output) != 0) {
        (void)std::remove(path.c_str());
        error = "dialog cache cannot be closed";
        return false;
    }
    return true;
}

bool replace_file(const std::string& temporary, const std::string& target,
                  std::string& error, bool preserve_source = false) {
    if (rename_cache_file(temporary, target) == 0) return true;

    // FAT/newlib may reject rename-over-existing. Keep the previous generation
    // recoverable while committing through the two-rename fallback.
    const std::string previous = target + ".replace-old";
    (void)std::remove(previous.c_str());
    if (rename_cache_file(target, previous) != 0) {
        if (!preserve_source) (void)std::remove(temporary.c_str());
        error = "dialog cache cannot be replaced";
        return false;
    }
    if (rename_cache_file(temporary, target) != 0) {
        (void)rename_cache_file(previous, target);
        if (!preserve_source) (void)std::remove(temporary.c_str());
        error = "dialog cache cannot be committed";
        return false;
    }
    (void)std::remove(previous.c_str());
    return true;
}

}  // namespace

std::size_t message_memory_bytes(const mtproto::ApiMessage& message) {
    const mtproto::ApiMedia& media = message.media_info;
    std::size_t bytes = sizeof(message) + message.text.capacity() +
        message.media.capacity() + message.sender_title.capacity() +
        media.mime_type.capacity() + media.file_name.capacity() +
        media.sticker_alt.capacity() + media.full_size_type.capacity() +
        media.thumbnail_type.capacity() + media.waveform.capacity() +
        media.file_reference.capacity() + media.thumbnail.capacity() +
        message.entities.capacity() * sizeof(mtproto::ApiTextEntity) +
        message.reactions.capacity() * sizeof(mtproto::ApiReaction);
    for (const auto& entity : message.entities) bytes += entity.data.capacity();
    for (const auto& reaction : message.reactions) bytes += reaction.emoji.capacity();
    bytes += message.poll.question.capacity() +
        message.poll.options.capacity() * sizeof(mtproto::ApiPollOption);
    for (const auto& option : message.poll.options) {
        bytes += option.text.capacity() + option.option.capacity();
    }
    bytes += message.contact.phone_number.capacity() +
        message.contact.first_name.capacity() + message.contact.last_name.capacity() +
        message.location.title.capacity() + message.location.address.capacity() +
        message.reply_markup.placeholder.capacity() +
        message.reply_markup.rows.capacity() * sizeof(mtproto::ApiBotButtonRow);
    for (const auto& row : message.reply_markup.rows) {
        bytes += row.buttons.capacity() * sizeof(mtproto::ApiBotButton);
        for (const auto& button : row.buttons) {
            bytes += button.text.capacity() + button.url.capacity() +
                     button.value.capacity() + button.data.capacity();
        }
    }
    return bytes;
}

bool bound_history_window(std::vector<mtproto::ApiMessage>& messages,
                          bool& complete, std::int32_t anchor_id) {
    if (messages.empty()) return false;
    std::vector<std::size_t> weights;
    weights.reserve(messages.size());
    std::size_t total = (messages.capacity() - messages.size()) *
                        sizeof(mtproto::ApiMessage);
    for (const auto& message : messages) {
        weights.push_back(message_memory_bytes(message));
        total += weights.back();
    }
    if (messages.size() <= kHistoryMessageBudget &&
        total <= kHistoryWindowByteBudget) return false;
    auto anchor = anchor_id > 0
        ? std::lower_bound(messages.begin(), messages.end(), anchor_id,
            [](const mtproto::ApiMessage& message, std::int32_t id) {
                return message.id < id;
            })
        : messages.end();
    const bool anchored = anchor != messages.end() && anchor->id == anchor_id;
    std::size_t first = anchored
        ? static_cast<std::size_t>(std::distance(messages.begin(), anchor))
        : messages.size() - 1;
    std::size_t last = first + 1;
    std::size_t used = weights[first];
    while (last - first < kHistoryMessageBudget) {
        const bool left = first > 0 && used + weights[first - 1] <=
                                                   kHistoryWindowByteBudget;
        const bool right = anchored && last < messages.size() &&
                          used + weights[last] <= kHistoryWindowByteBudget;
        if (!left && !right) break;
        if (left && (!right || (last - first) % 2 == 0)) {
            used += weights[--first];
        } else {
            used += weights[last++];
        }
    }
    if (first > 0) complete = false;
    std::vector<mtproto::ApiMessage> retained;
    retained.reserve(last - first);
    for (std::size_t index = first; index < last; ++index) {
        retained.push_back(std::move(messages[index]));
    }
    messages.swap(retained);
    return true;
}

#if defined(TG3DS_TESTING)
void set_file_operation_hook(FileOperationHook hook) {
    file_operation_hook = hook;
}
#endif

static bool load_dialog_cache_generation(const std::string& path,
                                         std::int64_t user_id,
                                         DialogCacheSnapshot& snapshot,
                                         std::string& error) {
    snapshot = {};
    error.clear();
    if (user_id <= 0) {
        error = "dialog cache account id is invalid";
        return false;
    }
    std::vector<std::uint8_t> data;
    if (!read_file(path, data, error)) return false;
    if (data.size() < kDigestSize) {
        error = "dialog cache is truncated";
        return false;
    }
    const std::size_t payload_size = data.size() - kDigestSize;
    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), payload_size, digest) ||
        !std::equal(digest.begin(), digest.end(), data.begin() + payload_size)) {
        error = "dialog cache digest mismatch";
        return false;
    }

    Reader reader{data, 0, error};
    if (!reader.read_magic()) return false;
    std::uint32_t version = 0;
    std::int64_t stored_user_id = 0;
    if (!reader.read(version) || !reader.read(stored_user_id) ||
        (version != kLegacyVersion && version != kSenderTitlesVersion &&
         version != kAccountUpdateStateVersion &&
         version != kChannelUpdateStateVersion &&
         version != kReadStateVersion && version != kMessageStateVersion &&
         version != kReplyStateVersion && version != kForwardStateVersion &&
         version != kReactionStateVersion &&
         version != kEntityStateVersion &&
         version != kArchivePeersVersion &&
         version != kPinnedPeersVersion && version != kForumTopicsVersion &&
         version != kTopicReadStateVersion && version != kPayloadStateVersion && version != kAvatarVersion && version != kVersion) ||
        stored_user_id != user_id) {
        error = "dialog cache belongs to another account or version";
        return false;
    }

    snapshot.privacy_metadata_missing = version < kPrivacyVersion;

    std::uint32_t count = 0;
    if (!read_vector_count(reader, kMaxContacts, count, "contact")) return false;
    snapshot.contacts.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        mtproto::ApiContact contact;
        std::uint32_t flags = 0;
        if (!read_input_peer(reader, contact.peer) ||
            !reader.read_string(contact.title, kMaxLabelBytes) ||
            !reader.read(flags) ||
            (flags & (version >= kForumTopicsVersion
                          ? ~31U
                          : (version >= 2 ? ~15U : ~3U))) != 0) {
            if (error.empty()) error = "dialog cache contact is invalid";
            return false;
        }
        contact.mutual = (flags & 1U) != 0;
        contact.from_dialogs = (flags & 2U) != 0;
        contact.writable = (flags & 4U) == 0;
        contact.broadcast = (flags & 8U) != 0;
        contact.forum = version >= kForumTopicsVersion && (flags & 16U) != 0;
        if(version>=kAvatarVersion) {
            std::uint8_t known=0;std::vector<std::uint8_t> preview;
            if(!reader.read(known)||known>1||!reader.read(contact.photo.id)||
               !reader.read(contact.photo.dc_id)||contact.photo.dc_id<0||contact.photo.dc_id>100||
               !reader.read_bytes(preview,ProfilePhoto::kMaxPreviewBytes)) return false;
            contact.photo.known=known!=0;
            if(!preview.empty())contact.photo.preview=std::make_shared<const std::vector<std::uint8_t>>(std::move(preview));
        }
        snapshot.contacts.push_back(std::move(contact));
    }

    if (!read_vector_count(reader, kMaxRecentPeers, count, "recent peer")) {
        return false;
    }
    if (version == kLegacyVersion) {
        snapshot.recent_dialog_user_ids.resize(count);
        for (std::int64_t& id : snapshot.recent_dialog_user_ids) {
            if (!reader.read(id)) return false;
            const auto contact = std::find_if(
                snapshot.contacts.begin(), snapshot.contacts.end(),
                [id](const mtproto::ApiContact& candidate) {
                    return candidate.peer.kind == mtproto::ApiPeerKind::User &&
                           candidate.peer.user_id == id;
                });
            if (contact != snapshot.contacts.end()) {
                snapshot.recent_dialog_peers.push_back(contact->peer);
            }
        }
    } else {
        snapshot.recent_dialog_peers.resize(count);
        for (mtproto::ApiInputPeer& peer : snapshot.recent_dialog_peers) {
            if (!read_input_peer(reader, peer)) return false;
            if (peer.kind == mtproto::ApiPeerKind::User) {
                snapshot.recent_dialog_user_ids.push_back(peer.user_id);
            }
        }
    }
    if (!read_vector_count(reader, kMaxRecentPeers, count, "top peer")) {
        return false;
    }
    snapshot.top_peer_user_ids.resize(count);
    for (std::int64_t& id : snapshot.top_peer_user_ids) {
        if (!reader.read(id)) return false;
    }

    if (!read_vector_count(reader, kMaxHistories, count, "history")) {
        return false;
    }
    if (count != snapshot.contacts.size() + 1) {
        error = "dialog cache history count does not match contacts";
        return false;
    }
    snapshot.histories.resize(count);
    snapshot.history_loaded.resize(count);
    snapshot.history_complete.resize(count);
    snapshot.unread_counts.resize(count);
    snapshot.dialog_previews.resize(count);
    for (std::size_t history_index = 0; history_index < count;
         ++history_index) {
        std::uint32_t message_count = 0;
        std::uint8_t loaded = 0;
        std::uint8_t complete = 0;
        std::uint16_t reserved = 0;
        if (!read_vector_count(reader, kMaxMessagesPerHistory,
                               message_count, "message") ||
            !reader.read(loaded) || !reader.read(complete) ||
            !reader.read(reserved) || loaded > 1 || complete > 1 ||
            reserved != 0 || !reader.read(snapshot.unread_counts[history_index])) {
            if (error.empty()) error = "dialog cache history header is invalid";
            return false;
        }
        snapshot.history_loaded[history_index] = loaded != 0;
        snapshot.history_complete[history_index] = complete != 0;
        snapshot.histories[history_index].reserve(message_count);
        for (std::uint32_t message_index = 0; message_index < message_count;
             ++message_index) {
            mtproto::ApiMessage message;
            if (!read_message_checked(reader, message, version)) return false;
            snapshot.histories[history_index].push_back(std::move(message));
        }
        if (!read_message_checked(reader,
                                  snapshot.dialog_previews[history_index],
                                  version)) {
            return false;
        }
    }
    if (version >= kAccountUpdateStateVersion) {
        std::uint32_t state_flags = 0;
        if (!reader.read(state_flags) || (state_flags & ~1U) != 0 ||
            !reader.read(snapshot.update_state.pts) ||
            !reader.read(snapshot.update_state.qts) ||
            !reader.read(snapshot.update_state.date) ||
            !reader.read(snapshot.update_state.seq) ||
            !reader.read(snapshot.update_state.unread_count)) {
            if (error.empty()) error = "dialog cache update state is invalid";
            return false;
        }
        snapshot.has_update_state = (state_flags & 1U) != 0;
        if (snapshot.has_update_state && !snapshot.update_state.valid()) {
            error = "dialog cache update state is invalid";
            return false;
        }
        if (!snapshot.has_update_state) snapshot.update_state = {};
    }
    if (version >= kChannelUpdateStateVersion) {
        if (!read_vector_count(reader, kMaxChannelUpdateStates, count,
                               "channel update state")) {
            return false;
        }
        snapshot.channel_update_states.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            mtproto::ChannelUpdateState state;
            if (!reader.read(state.channel_id) || !reader.read(state.pts) ||
                !state.valid() ||
                std::any_of(snapshot.channel_update_states.begin(),
                            snapshot.channel_update_states.end(),
                            [&state](const mtproto::ChannelUpdateState& known) {
                                return known.channel_id == state.channel_id;
                            })) {
                if (error.empty()) {
                    error = "dialog cache channel update state is invalid";
                }
                return false;
            }
            snapshot.channel_update_states.push_back(state);
        }
    }
    snapshot.read_inbox_max_ids.assign(snapshot.histories.size(), 0);
    snapshot.server_read_inbox_max_ids.assign(snapshot.histories.size(), 0);
    snapshot.read_outbox_max_ids.assign(snapshot.histories.size(), 0);
    if (version >= kReadStateVersion) {
        if (!read_vector_count(reader, kMaxHistories, count, "read state") ||
            count != snapshot.histories.size()) {
            if (error.empty()) {
                error = "dialog cache read state count is invalid";
            }
            return false;
        }
        for (std::size_t index = 0; index < count; ++index) {
            std::int32_t local_inbox = 0;
            std::int32_t server_inbox = 0;
            std::int32_t outbox = 0;
            if (!reader.read(local_inbox) || !reader.read(server_inbox) ||
                !reader.read(outbox) || local_inbox < 0 || server_inbox < 0 ||
                outbox < 0 || server_inbox > local_inbox) {
                if (error.empty()) error = "dialog cache read state is invalid";
                return false;
            }
            snapshot.read_inbox_max_ids[index] = local_inbox;
            snapshot.server_read_inbox_max_ids[index] = server_inbox;
            snapshot.read_outbox_max_ids[index] = outbox;
        }
    }
    if (version >= kArchivePeersVersion) {
        if (!read_vector_count(reader, kMaxRecentPeers, count,
                               "archived peer")) {
            return false;
        }
        snapshot.archived_dialog_peers.resize(count);
        for (mtproto::ApiInputPeer& peer :
             snapshot.archived_dialog_peers) {
            if (!read_input_peer(reader, peer)) return false;
        }
    }
    if (version >= kPinnedPeersVersion) {
        if (!read_vector_count(reader, kMaxRecentPeers, count,
                               "recent pinned peer")) {
            return false;
        }
        snapshot.recent_pinned_peers.resize(count);
        for (mtproto::ApiInputPeer& peer : snapshot.recent_pinned_peers) {
            if (!read_input_peer(reader, peer)) return false;
        }
        if (!read_vector_count(reader, kMaxRecentPeers, count,
                               "archived pinned peer")) {
            return false;
        }
        snapshot.archived_pinned_peers.resize(count);
        for (mtproto::ApiInputPeer& peer : snapshot.archived_pinned_peers) {
            if (!read_input_peer(reader, peer)) return false;
        }
        if (!valid_pinned_prefix(snapshot.recent_dialog_peers,
                                 snapshot.recent_pinned_peers) ||
            !valid_pinned_prefix(snapshot.archived_dialog_peers,
                                 snapshot.archived_pinned_peers)) {
            error = "dialog cache pinned order is invalid";
            return false;
        }
    }
    if (version >= kForumTopicsVersion) {
        if (!read_vector_count(reader, kMaxForumCaches, count, "forum")) {
            return false;
        }
        snapshot.forum_topics.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            ForumTopicsCache forum;
            std::uint8_t complete = 0;
            std::uint8_t reserved8 = 0;
            std::uint16_t reserved16 = 0;
            std::uint32_t topic_count = 0;
            if (!read_input_peer(reader, forum.peer) ||
                !reader.read(forum.total_count) || !reader.read(complete) ||
                !reader.read(reserved8) || !reader.read(reserved16) ||
                complete > 1 || reserved8 != 0 || reserved16 != 0 ||
                forum.total_count < 0 || !valid_forum_peer(forum.peer) ||
                !read_vector_count(reader, kMaxTopicsPerForum, topic_count,
                                   "forum topic")) {
                if (error.empty()) error = "dialog cache forum is invalid";
                return false;
            }
            forum.complete = complete != 0;
            forum.topics.reserve(topic_count);
            for (std::uint32_t topic_index = 0; topic_index < topic_count;
                 ++topic_index) {
                mtproto::ApiForumTopic topic;
                if (!read_forum_topic(reader, topic, version) ||
                    std::any_of(
                        forum.topics.begin(), forum.topics.end(),
                        [&topic](const mtproto::ApiForumTopic& known) {
                            return known.id == topic.id;
                        })) {
                    if (error.empty()) {
                        error = "dialog cache forum topic is duplicated";
                    }
                    return false;
                }
                forum.topics.push_back(std::move(topic));
            }
            if (std::any_of(
                    snapshot.forum_topics.begin(), snapshot.forum_topics.end(),
                    [&forum](const ForumTopicsCache& known) {
                        return known.peer.kind == forum.peer.kind &&
                               known.peer.user_id == forum.peer.user_id;
                    })) {
                error = "dialog cache forum is duplicated";
                return false;
            }
            snapshot.forum_topics.push_back(std::move(forum));
        }

        if (!read_vector_count(reader, kMaxTopicHistoryCaches, count,
                               "topic history")) {
            return false;
        }
        snapshot.forum_topic_histories.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            ForumTopicHistoryCache history;
            std::uint8_t loaded = 0;
            std::uint8_t complete = 0;
            std::uint16_t reserved = 0;
            std::uint32_t message_count = 0;
            if (!read_input_peer(reader, history.peer) ||
                !reader.read(history.topic_id) || !reader.read(loaded) ||
                !reader.read(complete) || !reader.read(reserved) || loaded > 1 ||
                complete > 1 || reserved != 0 || history.topic_id <= 0 ||
                !valid_forum_peer(history.peer) ||
                !read_vector_count(reader, kMaxMessagesPerHistory,
                                   message_count, "topic message")) {
                if (error.empty()) {
                    error = "dialog cache topic history is invalid";
                }
                return false;
            }
            history.loaded = loaded != 0;
            history.complete = complete != 0;
            history.messages.reserve(message_count);
            for (std::uint32_t message_index = 0;
                 message_index < message_count; ++message_index) {
                mtproto::ApiMessage message;
                if (!read_message_checked(reader, message, version) ||
                    (message.topic_id != 0 &&
                     message.topic_id != history.topic_id)) {
                    if (error.empty()) {
                        error = "dialog cache topic message is invalid";
                    }
                    return false;
                }
                history.messages.push_back(std::move(message));
            }
            if (std::any_of(
                    snapshot.forum_topic_histories.begin(),
                    snapshot.forum_topic_histories.end(),
                    [&history](const ForumTopicHistoryCache& known) {
                        return known.peer.kind == history.peer.kind &&
                               known.peer.user_id == history.peer.user_id &&
                               known.topic_id == history.topic_id;
                    })) {
                error = "dialog cache topic history is duplicated";
                return false;
            }
            if (version >= kTopicReadStateVersion) {
                if (!reader.read(history.local_read_inbox_max_id) ||
                    !reader.read(history.server_read_inbox_max_id) ||
                    !reader.read(history.read_outbox_max_id) ||
                    history.server_read_inbox_max_id < 0 ||
                    history.local_read_inbox_max_id < history.server_read_inbox_max_id ||
                    history.read_outbox_max_id < 0) {
                    error = "dialog cache topic read state is invalid";
                    return false;
                }
            } else {
                for (const auto& forum : snapshot.forum_topics) {
                    if (forum.peer.kind != history.peer.kind ||
                        forum.peer.user_id != history.peer.user_id) continue;
                    for (const auto& topic : forum.topics) {
                        if (topic.id != history.topic_id) continue;
                        history.local_read_inbox_max_id = topic.read_inbox_max_id;
                        history.server_read_inbox_max_id = topic.read_inbox_max_id;
                        history.read_outbox_max_id = topic.read_outbox_max_id;
                    }
                }
            }
            snapshot.forum_topic_histories.push_back(std::move(history));
        }
    }
    if (version >= kPayloadStateVersion) {
        if (!read_notify_settings(reader, snapshot.users_notify_settings) ||
            !read_notify_settings(reader, snapshot.chats_notify_settings) ||
            !read_notify_settings(reader, snapshot.broadcasts_notify_settings) ||
            !read_vector_count(reader, kMaxContacts, count, "notification peer")) return false;
        snapshot.peer_notify_settings.reserve(count);
        for (std::uint32_t index = 0; index < count; ++index) {
            PeerNotifyCache entry;
            if (!read_input_peer(reader, entry.peer) || !reader.read(entry.topic_id) ||
                entry.topic_id < 0 || (entry.topic_id > 0 && entry.peer.kind != mtproto::ApiPeerKind::Channel) ||
                (entry.peer.kind != mtproto::ApiPeerKind::Self && entry.peer.user_id <= 0) ||
                !read_notify_settings(reader, entry.settings) ||
                std::any_of(snapshot.peer_notify_settings.begin(), snapshot.peer_notify_settings.end(),
                    [&entry](const PeerNotifyCache& known) { return entry.topic_id == known.topic_id && input_peers_equal(entry.peer, known.peer); })) {
                error = "dialog cache notification peer is invalid";
                return false;
            }
            snapshot.peer_notify_settings.push_back(std::move(entry));
        }
    }
    if (reader.offset != data.size() - kDigestSize) {
        error = "dialog cache has trailing data";
        return false;
    }
    error.clear();
    return true;
}

bool load_dialog_cache(const std::string& path, std::int64_t user_id,
                       DialogCacheSnapshot& snapshot, std::string& error) {
    DialogCacheSnapshot primary;
    std::string primary_error;
    if (load_dialog_cache_generation(path, user_id, primary, primary_error)) {
        snapshot = std::move(primary);
        error.clear();
        return true;
    }

    DialogCacheSnapshot backup;
    std::string backup_error;
    if (!load_dialog_cache_generation(path + ".bak", user_id, backup,
                                      backup_error)) {
        snapshot = {};
        error = primary_error;
        if (error.empty()) error = "dialog cache is invalid";
        if (!backup_error.empty() &&
            backup_error != "dialog cache not found") {
            error += "; backup: " + backup_error;
        }
        return false;
    }

    // Recovery is best effort: a read-only/full SD card must not hide the
    // valid cached chats we have already decoded from the backup.
    std::vector<std::uint8_t> backup_data;
    std::string recovery_error;
    if (read_file(path + ".bak", backup_data, recovery_error)) {
        const std::string recovery = path + ".recover.tmp";
        if (!write_file_durable(recovery, backup_data, recovery_error) ||
            !replace_file(recovery, path, recovery_error)) {
            (void)std::remove(recovery.c_str());
        }
    }
    snapshot = std::move(backup);
    error.clear();
    return true;
}

bool save_dialog_cache(const std::string& path, std::int64_t user_id,
                       const DialogCacheSnapshot& snapshot,
                       std::string& error) {
    error.clear();
    if (user_id <= 0 || snapshot.histories.size() != snapshot.contacts.size() + 1 ||
        snapshot.history_loaded.size() != snapshot.histories.size() ||
        snapshot.history_complete.size() != snapshot.histories.size() ||
        snapshot.unread_counts.size() != snapshot.histories.size() ||
        snapshot.dialog_previews.size() != snapshot.histories.size() ||
        snapshot.read_inbox_max_ids.size() != snapshot.histories.size() ||
        snapshot.server_read_inbox_max_ids.size() != snapshot.histories.size() ||
        snapshot.read_outbox_max_ids.size() != snapshot.histories.size() ||
        snapshot.contacts.size() > kMaxContacts ||
        snapshot.recent_dialog_peers.size() > kMaxRecentPeers ||
        snapshot.archived_dialog_peers.size() > kMaxRecentPeers ||
        snapshot.recent_pinned_peers.size() > kMaxRecentPeers ||
        snapshot.archived_pinned_peers.size() > kMaxRecentPeers ||
        snapshot.top_peer_user_ids.size() > kMaxRecentPeers ||
        snapshot.histories.size() > kMaxHistories ||
        snapshot.channel_update_states.size() > kMaxChannelUpdateStates ||
        snapshot.forum_topics.size() > kMaxForumCaches ||
        snapshot.forum_topic_histories.size() > kMaxTopicHistoryCaches ||
        snapshot.peer_notify_settings.size() > kMaxContacts) {
        error = "dialog cache snapshot has invalid dimensions";
        return false;
    }
    if (!valid_notify_settings(snapshot.users_notify_settings) ||
        !valid_notify_settings(snapshot.chats_notify_settings) ||
        !valid_notify_settings(snapshot.broadcasts_notify_settings)) {
        error = "dialog cache category notification settings are invalid";
        return false;
    }
    for (std::size_t index = 0; index < snapshot.peer_notify_settings.size(); ++index) {
        const auto& entry = snapshot.peer_notify_settings[index];
        if (entry.topic_id < 0 || (entry.topic_id > 0 && entry.peer.kind != mtproto::ApiPeerKind::Channel) ||
            static_cast<unsigned>(entry.peer.kind) > static_cast<unsigned>(mtproto::ApiPeerKind::Channel) ||
            (entry.peer.kind != mtproto::ApiPeerKind::Self && entry.peer.user_id <= 0) ||
            !valid_notify_settings(entry.settings) ||
            std::any_of(snapshot.peer_notify_settings.begin(), snapshot.peer_notify_settings.begin() + index,
                [&entry](const PeerNotifyCache& known) { return entry.topic_id == known.topic_id && input_peers_equal(entry.peer, known.peer); })) {
            error = "dialog cache notification peer is invalid";
            return false;
        }
    }
    if (!valid_pinned_prefix(snapshot.recent_dialog_peers,
                             snapshot.recent_pinned_peers) ||
        !valid_pinned_prefix(snapshot.archived_dialog_peers,
                             snapshot.archived_pinned_peers)) {
        error = "dialog cache pinned order is invalid";
        return false;
    }
    for (const std::vector<mtproto::ApiMessage>& history : snapshot.histories) {
        if (history.size() > kMaxMessagesPerHistory) {
            error = "dialog cache history is too large";
            return false;
        }
        if (std::any_of(history.begin(), history.end(),
                        [](const mtproto::ApiMessage& message) {
                            return !valid_payload(message) || message.reply_to_message_id < 0 ||
                                   message.topic_id < 0 ||
                                   !valid_reactions(message.reactions) ||
                                   !valid_text_entities(message.text,
                                                        message.entities);
                        })) {
            error = "dialog cache message state is invalid";
            return false;
        }
    }
    for (std::size_t index = 0; index < snapshot.histories.size(); ++index) {
        if (snapshot.read_inbox_max_ids[index] < 0 ||
            snapshot.server_read_inbox_max_ids[index] < 0 ||
            snapshot.read_outbox_max_ids[index] < 0 ||
            snapshot.server_read_inbox_max_ids[index] >
                snapshot.read_inbox_max_ids[index]) {
            error = "dialog cache read state is invalid";
            return false;
        }
        if (!valid_payload(snapshot.dialog_previews[index]) ||
            snapshot.dialog_previews[index].reply_to_message_id < 0 ||
            snapshot.dialog_previews[index].topic_id < 0 ||
            !valid_reactions(snapshot.dialog_previews[index].reactions) ||
            !valid_text_entities(snapshot.dialog_previews[index].text,
                                 snapshot.dialog_previews[index].entities)) {
            error = "dialog cache message state is invalid";
            return false;
        }
    }
    for (std::size_t index = 0; index < snapshot.forum_topics.size(); ++index) {
        const ForumTopicsCache& forum = snapshot.forum_topics[index];
        if (!valid_forum_peer(forum.peer) || forum.total_count < 0 ||
            forum.topics.size() > kMaxTopicsPerForum ||
            std::any_of(forum.topics.begin(), forum.topics.end(),
                        [](const mtproto::ApiForumTopic& topic) {
                            return !valid_forum_topic(topic);
                        }) ||
            std::any_of(
                snapshot.forum_topics.begin(),
                snapshot.forum_topics.begin() +
                    static_cast<std::ptrdiff_t>(index),
                [&forum](const ForumTopicsCache& known) {
                    return known.peer.kind == forum.peer.kind &&
                           known.peer.user_id == forum.peer.user_id;
                })) {
            error = "dialog cache forum state is invalid";
            return false;
        }
        for (std::size_t topic_index = 0; topic_index < forum.topics.size();
             ++topic_index) {
            if (std::any_of(
                    forum.topics.begin(),
                    forum.topics.begin() +
                        static_cast<std::ptrdiff_t>(topic_index),
                    [&forum, topic_index](const mtproto::ApiForumTopic& known) {
                        return known.id == forum.topics[topic_index].id;
                    })) {
                error = "dialog cache forum topic is duplicated";
                return false;
            }
        }
    }
    for (std::size_t index = 0;
         index < snapshot.forum_topic_histories.size(); ++index) {
        const ForumTopicHistoryCache& history =
            snapshot.forum_topic_histories[index];
        if (!valid_forum_peer(history.peer) || history.topic_id <= 0 ||
            history.server_read_inbox_max_id < 0 ||
            history.local_read_inbox_max_id < history.server_read_inbox_max_id ||
            history.read_outbox_max_id < 0 ||
            history.messages.size() > kMaxMessagesPerHistory ||
            std::any_of(
                history.messages.begin(), history.messages.end(),
                [&history](const mtproto::ApiMessage& message) {
                    return !valid_payload(message) || message.id <= 0 || message.topic_id < 0 ||
                           (message.topic_id != 0 &&
                            message.topic_id != history.topic_id) ||
                           message.reply_to_message_id < 0 ||
                           !valid_reactions(message.reactions) ||
                           !valid_text_entities(message.text, message.entities);
                }) ||
            std::any_of(
                snapshot.forum_topic_histories.begin(),
                snapshot.forum_topic_histories.begin() +
                    static_cast<std::ptrdiff_t>(index),
                [&history](const ForumTopicHistoryCache& known) {
                    return known.peer.kind == history.peer.kind &&
                           known.peer.user_id == history.peer.user_id &&
                           known.topic_id == history.topic_id;
                })) {
            error = "dialog cache topic history is invalid";
            return false;
        }
    }

    CacheBytes data;
    data.reserve(4096);
    data.insert(data.end(), kMagic.begin(), kMagic.end());
    append_le(data, kVersion);
    append_le(data, user_id);
    append_le(data, static_cast<std::uint32_t>(snapshot.contacts.size()));
    for (const mtproto::ApiContact& contact : snapshot.contacts) {
        append_input_peer(data, contact.peer);
        append_string(data, contact.title);
        append_le(data, static_cast<std::uint32_t>(
                              (contact.mutual ? 1U : 0U) |
                              (contact.from_dialogs ? 2U : 0U) |
                              (!contact.writable ? 4U : 0U) |
                              (contact.broadcast ? 8U : 0U) |
                              (contact.forum ? 16U : 0U)));
        if(contact.photo.dc_id<0||contact.photo.dc_id>100||
           (contact.photo.preview&&contact.photo.preview->size()>ProfilePhoto::kMaxPreviewBytes)) {
            error="dialog cache avatar is invalid";return false;
        }
        append_le(data,static_cast<std::uint8_t>(contact.photo.known));
        append_le(data,contact.photo.id);append_le(data,contact.photo.dc_id);
        if(contact.photo.preview)append_bytes(data,*contact.photo.preview);
        else append_le(data,static_cast<std::uint32_t>(0));
    }
    append_le(data, static_cast<std::uint32_t>(
                          snapshot.recent_dialog_peers.size()));
    for (const mtproto::ApiInputPeer& peer : snapshot.recent_dialog_peers) {
        append_input_peer(data, peer);
    }
    append_le(data, static_cast<std::uint32_t>(snapshot.top_peer_user_ids.size()));
    for (const std::int64_t id : snapshot.top_peer_user_ids) {
        append_le(data, id);
    }
    append_le(data, static_cast<std::uint32_t>(snapshot.histories.size()));
    for (std::size_t history_index = 0;
         history_index < snapshot.histories.size(); ++history_index) {
        const std::vector<mtproto::ApiMessage>& history =
            snapshot.histories[history_index];
        append_le(data, static_cast<std::uint32_t>(history.size()));
        append_le(data, static_cast<std::uint8_t>(
                              snapshot.history_loaded[history_index] ? 1 : 0));
        append_le(data, static_cast<std::uint8_t>(
                              snapshot.history_complete[history_index] ? 1 : 0));
        append_le(data, static_cast<std::uint16_t>(0));
        append_le(data, static_cast<std::int32_t>(
                              snapshot.unread_counts[history_index]));
        for (const mtproto::ApiMessage& message : history) {
            append_message(data, message);
        }
        append_message(data, snapshot.dialog_previews[history_index]);
        if (data.overflow || data.size() > kMaxFileSize - kDigestSize) {
            error = "dialog cache is too large";
            return false;
        }
    }
    append_le(data, static_cast<std::uint32_t>(
                        snapshot.has_update_state ? 1U : 0U));
    const mtproto::UpdateState state = snapshot.has_update_state
                                          ? snapshot.update_state
                                          : mtproto::UpdateState{};
    if (snapshot.has_update_state && !state.valid()) {
        error = "dialog cache update state is invalid";
        return false;
    }
    append_le(data, state.pts);
    append_le(data, state.qts);
    append_le(data, state.date);
    append_le(data, state.seq);
    append_le(data, state.unread_count);
    append_le(data, static_cast<std::uint32_t>(
                        snapshot.channel_update_states.size()));
    for (std::size_t index = 0;
         index < snapshot.channel_update_states.size(); ++index) {
        const mtproto::ChannelUpdateState& channel_state =
            snapshot.channel_update_states[index];
        if (!channel_state.valid() ||
            std::any_of(snapshot.channel_update_states.begin(),
                        snapshot.channel_update_states.begin() +
                            static_cast<std::ptrdiff_t>(index),
                        [&channel_state](
                            const mtproto::ChannelUpdateState& known) {
                            return known.channel_id ==
                                   channel_state.channel_id;
                        })) {
            error = "dialog cache channel update state is invalid";
            return false;
        }
        append_le(data, channel_state.channel_id);
        append_le(data, channel_state.pts);
    }
    append_le(data,
              static_cast<std::uint32_t>(snapshot.histories.size()));
    for (std::size_t index = 0; index < snapshot.histories.size(); ++index) {
        append_le(data, snapshot.read_inbox_max_ids[index]);
        append_le(data, snapshot.server_read_inbox_max_ids[index]);
        append_le(data, snapshot.read_outbox_max_ids[index]);
    }
    append_le(data, static_cast<std::uint32_t>(
                        snapshot.archived_dialog_peers.size()));
    for (const mtproto::ApiInputPeer& peer :
         snapshot.archived_dialog_peers) {
        append_input_peer(data, peer);
    }
    append_le(data, static_cast<std::uint32_t>(
                        snapshot.recent_pinned_peers.size()));
    for (const mtproto::ApiInputPeer& peer :
         snapshot.recent_pinned_peers) {
        append_input_peer(data, peer);
    }
    append_le(data, static_cast<std::uint32_t>(
                        snapshot.archived_pinned_peers.size()));
    for (const mtproto::ApiInputPeer& peer :
         snapshot.archived_pinned_peers) {
        append_input_peer(data, peer);
    }
    append_le(data,
              static_cast<std::uint32_t>(snapshot.forum_topics.size()));
    for (const ForumTopicsCache& forum : snapshot.forum_topics) {
        append_input_peer(data, forum.peer);
        append_le(data, forum.total_count);
        append_le(data, static_cast<std::uint8_t>(forum.complete ? 1 : 0));
        append_le(data, static_cast<std::uint8_t>(0));
        append_le(data, static_cast<std::uint16_t>(0));
        append_le(data, static_cast<std::uint32_t>(forum.topics.size()));
        for (const mtproto::ApiForumTopic& topic : forum.topics) {
            append_forum_topic(data, topic);
        }
    }
    append_le(data, static_cast<std::uint32_t>(
                        snapshot.forum_topic_histories.size()));
    for (const ForumTopicHistoryCache& history :
         snapshot.forum_topic_histories) {
        append_input_peer(data, history.peer);
        append_le(data, history.topic_id);
        append_le(data, static_cast<std::uint8_t>(history.loaded ? 1 : 0));
        append_le(data, static_cast<std::uint8_t>(history.complete ? 1 : 0));
        append_le(data, static_cast<std::uint16_t>(0));
        append_le(data, static_cast<std::uint32_t>(history.messages.size()));
        for (const mtproto::ApiMessage& message : history.messages) {
            append_message(data, message);
        }
        append_le(data, history.local_read_inbox_max_id);
        append_le(data, history.server_read_inbox_max_id);
        append_le(data, history.read_outbox_max_id);
    }
    append_notify_settings(data, snapshot.users_notify_settings);
    append_notify_settings(data, snapshot.chats_notify_settings);
    append_notify_settings(data, snapshot.broadcasts_notify_settings);
    append_le(data, static_cast<std::uint32_t>(snapshot.peer_notify_settings.size()));
    for (const auto& entry : snapshot.peer_notify_settings) {
        append_input_peer(data, entry.peer);
        append_le(data, entry.topic_id);
        append_notify_settings(data, entry.settings);
    }
    if (data.overflow || data.size() > kMaxFileSize - kDigestSize) {
        error = "dialog cache is too large";
        return false;
    }

    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), data.size(), digest)) {
        error = "dialog cache digest failed";
        return false;
    }
    // Reserve the checksum tail explicitly: vector's geometric growth from a
    // nearly full payload must not double the bounded buffer to 64 MiB.
    if (data.capacity() < data.size() + digest.size()) data.reserve(data.size() + digest.size());
    data.insert(data.end(), digest.begin(), digest.end());

    std::vector<std::uint8_t> current_data;
    std::string current_error;
    bool valid_current = false;
    {
        platform::ScopedSlowTrace trace("cache-read-current");
        if (read_file(path, current_data, current_error)) {
            // Exact equality includes the freshly calculated checksum and
            // account header. The already durable file needs no rewrite;
            // retaining the older backup is more useful than duplicating it.
            if (current_data == data) {
                // A no-op must not leave a missing/corrupt backup unrepaired.
                // Reuse this buffer to avoid a third full-size allocation.
                current_data.clear();
                if (read_file(path + ".bak", current_data, current_error) &&
                    valid_generation_for_account(current_data, user_id,
                                                 current_error)) return true;
                const std::string repair = path + ".bak.tmp";
                return write_file_durable(repair, data, error) &&
                       replace_file(repair, path + ".bak", error);
            }
            valid_current = valid_generation_for_account(
                current_data, user_id, current_error);
        }
    }

    const std::string temporary = path + ".tmp";
    {
        platform::ScopedSlowTrace trace("cache-write-new");
        if (!write_file_durable(temporary, data, error)) return false;
    }

    // The new file is durable before moving any previous generation. Moving
    // the validated primary to .bak retains its already-flushed contents
    // without rewriting the entire history a second time. At every rename
    // boundary either primary or .bak still contains a complete generation.
    // A damaged/foreign primary must never replace a good backup.
    if (valid_current) {
        platform::ScopedSlowTrace trace("cache-rotate");
        if (!replace_file(path, path + ".bak", error, true)) {
            (void)std::remove(temporary.c_str());
            return false;
        }
    }
    platform::ScopedSlowTrace trace("cache-commit");
    return replace_file(temporary, path, error);
}

}  // namespace tg3ds::app::cache
