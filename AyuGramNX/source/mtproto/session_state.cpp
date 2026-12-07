#include "tg3ds/mtproto/session_state.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <limits>
#include <type_traits>
#include <vector>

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

namespace tg3ds::mtproto {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic = {
    'T', 'G', '3', 'D', 'S', 'S', 'T', '1'};
constexpr std::uint32_t kVersion = 2;
constexpr std::uint32_t kLegacyVersion = 1;
constexpr std::size_t kLegacyPayloadSize = 68;
constexpr std::size_t kPayloadSize = 320;
constexpr std::size_t kDigestSize = 32;
constexpr std::size_t kFileSize = kPayloadSize + kDigestSize;
constexpr std::size_t kLegacyFileSize = kLegacyPayloadSize + kDigestSize;

template <typename T>
void append_le(std::vector<std::uint8_t>& output, T value) {
    using Unsigned = std::make_unsigned_t<T>;
    const Unsigned bits = static_cast<Unsigned>(value);
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        output.push_back(static_cast<std::uint8_t>(bits >> (index * 8)));
    }
}

template <typename T>
bool read_le(const std::vector<std::uint8_t>& input, std::size_t& offset,
             T& value) {
    if (offset + sizeof(T) > input.size()) {
        return false;
    }
    using Unsigned = std::make_unsigned_t<T>;
    Unsigned bits = 0;
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        bits |= static_cast<Unsigned>(input[offset + index]) << (index * 8);
    }
    value = static_cast<T>(bits);
    offset += sizeof(T);
    return true;
}

SessionStateLoadStatus read_state_file(const std::string& path,
                                       std::vector<std::uint8_t>& data,
                                       std::string& error) {
    errno = 0;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        error = errno == ENOENT ? "runtime state not found"
                               : "runtime state cannot be opened";
        return errno == ENOENT ? SessionStateLoadStatus::Missing
                               : SessionStateLoadStatus::Unreadable;
    }
    const std::streamoff length = input.tellg();
    if (length < 0) {
        error = "runtime state cannot be read";
        return SessionStateLoadStatus::Unreadable;
    }
    if (length != static_cast<std::streamoff>(kFileSize) &&
        length != static_cast<std::streamoff>(kLegacyFileSize)) {
        error = "runtime state has an invalid length";
        return SessionStateLoadStatus::Invalid;
    }
    input.seekg(0, std::ios::beg);
    data.resize(static_cast<std::size_t>(length));
    input.read(reinterpret_cast<char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
    if (!input) {
        error = "runtime state cannot be read";
        return SessionStateLoadStatus::Unreadable;
    }
    return SessionStateLoadStatus::Loaded;
}

bool valid_incoming_message_cache(const SessionState& state) {
    if (state.incoming_message_id_count >
        SessionState::kRememberedIncomingMessageIds) {
        return false;
    }
    for (std::size_t index = 0; index < state.incoming_message_id_count;
         ++index) {
        const std::int64_t message_id = state.incoming_message_ids[index];
        if (message_id <= 0 || (message_id & 1) == 0 ||
            std::find(state.incoming_message_ids.begin(),
                      state.incoming_message_ids.begin() + index,
                      message_id) !=
                state.incoming_message_ids.begin() + index) {
            return false;
        }
    }
    return true;
}

}  // namespace

void SessionState::reset(std::int64_t new_session_id) {
    session_id = new_session_id == 0 ? 1 : new_session_id;
    server_salt = 0;
    time_offset_seconds = 0;
    last_outgoing_message_id = 0;
    incoming_message_ids.fill(0);
    incoming_message_id_count = 0;
    content_sequence = 0;
}

void SessionState::restart_preserving_transport_state(
    std::int64_t new_session_id) {
    session_id = new_session_id == 0 ? 1 : new_session_id;
    last_outgoing_message_id = 0;
    incoming_message_ids.fill(0);
    incoming_message_id_count = 0;
    content_sequence = 0;
}

bool SessionState::initialized() const { return session_id != 0; }

std::int64_t SessionState::next_outgoing_message_id(
    std::int64_t local_microseconds) {
    const std::int64_t adjusted_microseconds =
        local_microseconds + time_offset_seconds * 1000000;
    const std::uint64_t seconds = static_cast<std::uint64_t>(
        std::max<std::int64_t>(adjusted_microseconds / 1000000, 0));
    const std::uint64_t remainder = static_cast<std::uint64_t>(
        std::max<std::int64_t>(adjusted_microseconds % 1000000, 0));
    std::int64_t candidate = static_cast<std::int64_t>(
        ((seconds << 32) | ((remainder << 32) / 1000000)) &
        ~std::uint64_t{3});
    if (candidate <= last_outgoing_message_id) {
        candidate = (last_outgoing_message_id + 4) & ~std::int64_t{3};
    }
    last_outgoing_message_id = candidate;
    return candidate;
}

std::int32_t SessionState::next_sequence_number(bool content_related) {
    const std::uint32_t current = content_sequence;
    if (content_related) {
        ++content_sequence;
    }
    return static_cast<std::int32_t>(
        content_related ? current * 2U + 1U : current * 2U);
}

IncomingMessageIdDisposition SessionState::classify_incoming_message_id(
    std::int64_t message_id) const {
    if (message_id <= 0 || (message_id & 1) == 0) {
        return IncomingMessageIdDisposition::Invalid;
    }

    const std::size_t count = incoming_message_id_count;
    const auto begin = incoming_message_ids.begin();
    const auto end = begin + count;
    if (std::find(begin, end, message_id) != end) {
        return IncomingMessageIdDisposition::DuplicateOrStale;
    }
    if (count < incoming_message_ids.size()) {
        return IncomingMessageIdDisposition::Accepted;
    }

    const auto oldest = std::min_element(begin, end);
    if (message_id < *oldest) {
        return IncomingMessageIdDisposition::DuplicateOrStale;
    }
    return IncomingMessageIdDisposition::Accepted;
}

IncomingMessageIdDisposition SessionState::accept_incoming_message_id(
    std::int64_t message_id) {
    const IncomingMessageIdDisposition disposition =
        classify_incoming_message_id(message_id);
    if (disposition != IncomingMessageIdDisposition::Accepted) {
        return disposition;
    }

    const std::size_t count = incoming_message_id_count;
    if (count < incoming_message_ids.size()) {
        incoming_message_ids[count] = message_id;
        ++incoming_message_id_count;
        return disposition;
    }

    const auto oldest = std::min_element(
        incoming_message_ids.begin(), incoming_message_ids.end());
    *oldest = message_id;
    return disposition;
}

void SessionState::update_time_offset_from_server_message_id(
    std::int64_t server_message_id, std::int64_t local_microseconds) {
    if ((server_message_id & 1) == 0) {
        return;
    }
    const std::uint64_t bits = static_cast<std::uint64_t>(server_message_id);
    const std::int64_t server_seconds =
        static_cast<std::int64_t>(bits >> 32);
    const std::int64_t local_seconds = local_microseconds / 1000000;
    time_offset_seconds = server_seconds - local_seconds;
}

SessionStateLoadStatus load_session_state(const std::string& path,
                                          const AuthKeyId& key_id,
                                          SessionState& state,
                                          std::string& error) {
    std::vector<std::uint8_t> data;
    const SessionStateLoadStatus read_status =
        read_state_file(path, data, error);
    if (read_status != SessionStateLoadStatus::Loaded) {
        return read_status;
    }

    const std::size_t payload_size = data.size() - kDigestSize;

    Sha256Digest digest{};
    if (!sha256_digest(data.data(), payload_size, digest) ||
        !std::equal(digest.begin(), digest.end(),
                    data.begin() + payload_size)) {
        error = "runtime state digest mismatch";
        return SessionStateLoadStatus::Invalid;
    }
    if (!std::equal(kMagic.begin(), kMagic.end(), data.begin())) {
        error = "runtime state has bad magic";
        return SessionStateLoadStatus::Invalid;
    }

    std::size_t offset = kMagic.size();
    std::uint32_t version = 0;
    AuthKeyId stored_key_id{};
    std::uint32_t reserved = 0;
    SessionState parsed;
    if (!read_le(data, offset, version) ||
        offset + stored_key_id.size() > data.size()) {
        error = "runtime state is truncated";
        return SessionStateLoadStatus::Invalid;
    }
    std::copy_n(data.begin() + offset, stored_key_id.size(),
                stored_key_id.begin());
    offset += stored_key_id.size();
    if ((version != kVersion && version != kLegacyVersion) ||
        stored_key_id != key_id || !read_le(data, offset, parsed.session_id) ||
        !read_le(data, offset, parsed.server_salt) ||
        !read_le(data, offset, parsed.time_offset_seconds) ||
        !read_le(data, offset, parsed.last_outgoing_message_id)) {
        error = "runtime state is invalid for this Telegram session";
        return SessionStateLoadStatus::Invalid;
    }

    parsed.incoming_message_ids.fill(0);
    parsed.incoming_message_id_count = 0;
    if (version == kLegacyVersion) {
        std::int64_t legacy_last_incoming_message_id = 0;
        if (payload_size != kLegacyPayloadSize ||
            !read_le(data, offset, legacy_last_incoming_message_id) ||
            !read_le(data, offset, parsed.content_sequence) ||
            !read_le(data, offset, reserved) || offset != payload_size ||
            !parsed.initialized() ||
            (legacy_last_incoming_message_id != 0 &&
             (legacy_last_incoming_message_id < 0 ||
              (legacy_last_incoming_message_id & 1) == 0))) {
            error = "runtime state is invalid for this Telegram session";
            return SessionStateLoadStatus::Invalid;
        }
        if (legacy_last_incoming_message_id != 0) {
            parsed.incoming_message_ids[0] = legacy_last_incoming_message_id;
            parsed.incoming_message_id_count = 1;
        }
    } else if (payload_size != kPayloadSize ||
               !read_le(data, offset, parsed.incoming_message_ids[0])) {
        error = "runtime state is invalid for this Telegram session";
        return SessionStateLoadStatus::Invalid;
    } else {
        for (std::size_t index = 1;
             index < parsed.incoming_message_ids.size(); ++index) {
            if (!read_le(data, offset, parsed.incoming_message_ids[index])) {
                error = "runtime state is invalid for this Telegram session";
                return SessionStateLoadStatus::Invalid;
            }
        }
        if (!read_le(data, offset, parsed.incoming_message_id_count) ||
            !read_le(data, offset, parsed.content_sequence) ||
            !read_le(data, offset, reserved) || offset != payload_size ||
            !parsed.initialized() || !valid_incoming_message_cache(parsed)) {
            error = "runtime state is invalid for this Telegram session";
            return SessionStateLoadStatus::Invalid;
        }
    }
    state = parsed;
    error.clear();
    return SessionStateLoadStatus::Loaded;
}

bool save_session_state(const std::string& path, const AuthKeyId& key_id,
                        const SessionState& state, std::string& error) {
    if (!state.initialized()) {
        error = "cannot save an empty runtime state";
        return false;
    }

    std::vector<std::uint8_t> data;
    data.reserve(kFileSize);
    data.insert(data.end(), kMagic.begin(), kMagic.end());
    append_le(data, kVersion);
    data.insert(data.end(), key_id.begin(), key_id.end());
    append_le(data, state.session_id);
    append_le(data, state.server_salt);
    append_le(data, state.time_offset_seconds);
    append_le(data, state.last_outgoing_message_id);
    for (const std::int64_t message_id : state.incoming_message_ids) {
        append_le(data, message_id);
    }
    append_le(data, state.incoming_message_id_count);
    append_le(data, state.content_sequence);
    append_le(data, std::uint32_t{0});
    if (data.size() != kPayloadSize || !valid_incoming_message_cache(state)) {
        error = "runtime state layout error";
        return false;
    }

    Sha256Digest digest{};
    if (!sha256_digest(data.data(), data.size(), digest)) {
        error = "runtime state digest failed";
        return false;
    }
    data.insert(data.end(), digest.begin(), digest.end());

    const std::string temporary = path + ".tmp";
    {
        std::ofstream output(temporary,
                             std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "runtime state cannot be opened";
            return false;
        }
        output.write(reinterpret_cast<const char*>(data.data()),
                     static_cast<std::streamsize>(data.size()));
        output.flush();
        if (!output) {
            error = "runtime state cannot be written";
            std::remove(temporary.c_str());
            return false;
        }
    }
    if (tg3ds_replace_file(temporary.c_str(), path.c_str()) != 0) {
        error = "runtime state cannot be replaced";
        std::remove(temporary.c_str());
        return false;
    }
    error.clear();
    return true;
}

}  // namespace tg3ds::mtproto
