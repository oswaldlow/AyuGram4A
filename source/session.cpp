#include "tg3ds/session.hpp"

#include "tg3ds/mtproto/crypto.hpp"
#include "tg3ds/platform/network.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sys/stat.h>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <vector>

namespace tg3ds {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic = {
    'T', 'G', '3', 'D', 'S', 'E', 'S', '1'};
constexpr std::uint32_t kVersion = 1;
constexpr std::size_t kFixedHeader = 36;
constexpr std::size_t kDigestSize = 32;
constexpr std::size_t kMaxAddressLength = 255;
constexpr std::size_t kMaxFileSize =
    kFixedHeader + kMaxAddressLength + 256 + kDigestSize;

enum class FileReadResult {
    Missing,
    Read,
    Error,
};

template <typename T>
void append_le(std::vector<std::uint8_t>& data, T value) {
    using Unsigned = std::make_unsigned_t<T>;
    Unsigned bits = static_cast<Unsigned>(value);
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        data.push_back(static_cast<std::uint8_t>(bits >> (i * 8)));
    }
}

template <typename T>
bool read_le(const std::vector<std::uint8_t>& data, std::size_t& offset,
             T& value) {
    if (offset + sizeof(T) > data.size()) {
        return false;
    }
    using Unsigned = std::make_unsigned_t<T>;
    Unsigned bits = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bits |= static_cast<Unsigned>(data[offset + i]) << (i * 8);
    }
    value = static_cast<T>(bits);
    offset += sizeof(T);
    return true;
}

FileReadResult read_file_limited(const std::string& path,
                                 std::vector<std::uint8_t>& data,
                                 std::string& error) {
    data.clear();
    error.clear();
    struct stat metadata {};
    errno = 0;
    if (stat(path.c_str(), &metadata) != 0) {
        if (errno == ENOENT) return FileReadResult::Missing;
        error = "session.tgs cannot be inspected";
        return FileReadResult::Error;
    }
    if (metadata.st_size < 0 ||
        static_cast<std::uint64_t>(metadata.st_size) > kMaxFileSize) {
        error = "session.tgs is too large";
        return FileReadResult::Error;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "session.tgs cannot be opened";
        return FileReadResult::Error;
    }
    data.assign(std::istreambuf_iterator<char>(input),
                std::istreambuf_iterator<char>());
    if (!input.eof() && input.fail()) {
        data.clear();
        error = "session.tgs cannot be read";
        return FileReadResult::Error;
    }
    return FileReadResult::Read;
}

// ── Encryption at rest ──────────────────────────────────────────────────────
//
// AES-256-IGE with an encrypt-then-MAC HMAC-SHA256, using the primitives this
// project already has — no new dependency, and the same code path the protocol
// itself is built on.
//
//   magic[8] "TGSAR1\0\0"
//   iv[32]   fresh per save
//   body[]   AES-IGE( length[4] || plaintext || random padding )
//   mac[32]  HMAC-SHA256(key, magic || iv || body)
//
// The MAC covers the ciphertext and the header, and is checked before anything
// is decrypted: a tampered or truncated file is rejected rather than parsed.

constexpr std::array<std::uint8_t, 8> kAtRestMagic{
    {'T', 'G', 'S', 'A', 'R', '1', 0, 0}};
constexpr std::size_t kAtRestIvSize = 32;
constexpr std::size_t kAtRestMacSize = 32;

std::array<std::uint8_t, 32> g_at_rest_key{};
bool g_at_rest_key_set = false;

// HMAC-SHA256 over the project's own digest, because there is no HMAC in the
// tree and a keyed hash that is not HMAC is the kind of improvisation that
// looks fine and is not.
bool hmac_sha256(const std::array<std::uint8_t, 32>& key,
                 const std::vector<std::uint8_t>& message,
                 mtproto::Sha256Digest& out) {
    constexpr std::size_t kBlock = 64;
    std::array<std::uint8_t, kBlock> inner_pad{};
    std::array<std::uint8_t, kBlock> outer_pad{};
    for (std::size_t i = 0; i < kBlock; ++i) {
        const std::uint8_t byte = i < key.size() ? key[i] : 0;
        inner_pad[i] = static_cast<std::uint8_t>(byte ^ 0x36);
        outer_pad[i] = static_cast<std::uint8_t>(byte ^ 0x5C);
    }

    std::vector<std::uint8_t> inner;
    inner.reserve(kBlock + message.size());
    inner.insert(inner.end(), inner_pad.begin(), inner_pad.end());
    inner.insert(inner.end(), message.begin(), message.end());
    mtproto::Sha256Digest inner_digest{};
    if (!mtproto::sha256_digest(inner.data(), inner.size(), inner_digest)) {
        return false;
    }

    std::vector<std::uint8_t> outer;
    outer.reserve(kBlock + inner_digest.size());
    outer.insert(outer.end(), outer_pad.begin(), outer_pad.end());
    outer.insert(outer.end(), inner_digest.begin(), inner_digest.end());
    return mtproto::sha256_digest(outer.data(), outer.size(), out);
}

bool looks_encrypted(const std::vector<std::uint8_t>& data) {
    return data.size() > kAtRestMagic.size() + kAtRestIvSize + kAtRestMacSize &&
           std::equal(kAtRestMagic.begin(), kAtRestMagic.end(), data.begin());
}

// Wraps on save. Returns the plaintext unchanged when no key is set, which is
// what keeps every other platform exactly as it was.
bool wrap_at_rest(const std::vector<std::uint8_t>& plain,
                  std::vector<std::uint8_t>& out, std::string& error) {
    if (!g_at_rest_key_set) {
        out = plain;
        return true;
    }

    std::array<std::uint8_t, kAtRestIvSize> iv{};
    if (!platform::secure_random(iv.data(), iv.size())) {
        error = "session.tgs could not be encrypted: no secure random";
        return false;
    }

    // Length first, then the payload, then random padding to the block size.
    // Padding with random rather than zeros leaves nothing to distinguish a
    // short session from a long one beyond the length itself.
    std::vector<std::uint8_t> body;
    const auto length = static_cast<std::uint32_t>(plain.size());
    body.push_back(static_cast<std::uint8_t>(length & 0xFFU));
    body.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFFU));
    body.push_back(static_cast<std::uint8_t>((length >> 16) & 0xFFU));
    body.push_back(static_cast<std::uint8_t>((length >> 24) & 0xFFU));
    body.insert(body.end(), plain.begin(), plain.end());
    const std::size_t remainder = body.size() % 16;
    if (remainder != 0) {
        const std::size_t fill = 16 - remainder;
        const std::size_t at = body.size();
        body.resize(at + fill);
        if (!platform::secure_random(body.data() + at, fill)) {
            error = "session.tgs could not be padded: no secure random";
            return false;
        }
    }

    mtproto::AesKey key{};
    std::copy(g_at_rest_key.begin(), g_at_rest_key.end(), key.begin());
    mtproto::AesIv aes_iv{};
    std::copy(iv.begin(), iv.end(), aes_iv.begin());

    std::vector<std::uint8_t> cipher;
    if (!mtproto::aes_ige_encrypt(key, aes_iv, body, cipher)) {
        error = "session.tgs could not be encrypted";
        return false;
    }

    out.clear();
    out.reserve(kAtRestMagic.size() + iv.size() + cipher.size() +
                kAtRestMacSize);
    out.insert(out.end(), kAtRestMagic.begin(), kAtRestMagic.end());
    out.insert(out.end(), iv.begin(), iv.end());
    out.insert(out.end(), cipher.begin(), cipher.end());

    mtproto::Sha256Digest mac{};
    if (!hmac_sha256(g_at_rest_key, out, mac)) {
        error = "session.tgs could not be authenticated";
        return false;
    }
    out.insert(out.end(), mac.begin(), mac.end());
    return true;
}

// Unwraps on load. A plain file passes straight through, which is how a
// session written before this existed keeps working.
bool unwrap_at_rest(const std::vector<std::uint8_t>& stored,
                    std::vector<std::uint8_t>& out, std::string& error) {
    if (!looks_encrypted(stored)) {
        out = stored;
        return true;
    }
    if (!g_at_rest_key_set) {
        error = "session.tgs is encrypted and no key is available";
        return false;
    }

    const std::size_t header = kAtRestMagic.size() + kAtRestIvSize;
    const std::size_t cipher_size = stored.size() - header - kAtRestMacSize;
    if (cipher_size == 0 || cipher_size % 16 != 0) {
        error = "session.tgs is encrypted and truncated";
        return false;
    }

    // Authenticate before decrypting, never after.
    const std::vector<std::uint8_t> signed_part(
        stored.begin(), stored.end() - static_cast<long>(kAtRestMacSize));
    mtproto::Sha256Digest expected{};
    if (!hmac_sha256(g_at_rest_key, signed_part, expected)) {
        error = "session.tgs could not be authenticated";
        return false;
    }
    if (!std::equal(expected.begin(), expected.end(),
                    stored.end() - static_cast<long>(kAtRestMacSize))) {
        // The usual cause is a card moved to another console: the key is bound
        // to the machine, so the file is genuinely not this console's.
        error = "session.tgs does not belong to this console";
        return false;
    }

    mtproto::AesKey key{};
    std::copy(g_at_rest_key.begin(), g_at_rest_key.end(), key.begin());
    mtproto::AesIv aes_iv{};
    std::copy(stored.begin() + static_cast<long>(kAtRestMagic.size()),
              stored.begin() + static_cast<long>(header), aes_iv.begin());
    const std::vector<std::uint8_t> cipher(
        stored.begin() + static_cast<long>(header),
        stored.begin() + static_cast<long>(header + cipher_size));

    std::vector<std::uint8_t> body;
    if (!mtproto::aes_ige_decrypt(key, aes_iv, cipher, body) || body.size() < 4) {
        error = "session.tgs could not be decrypted";
        return false;
    }
    const std::uint32_t length =
        static_cast<std::uint32_t>(body[0]) |
        (static_cast<std::uint32_t>(body[1]) << 8) |
        (static_cast<std::uint32_t>(body[2]) << 16) |
        (static_cast<std::uint32_t>(body[3]) << 24);
    if (length > body.size() - 4) {
        error = "session.tgs length is out of range";
        return false;
    }
    out.assign(body.begin() + 4, body.begin() + 4 + static_cast<long>(length));
    return true;
}

bool parse_session(const std::vector<std::uint8_t>& data,
                   SessionData& session, std::string& error) {
    session = {};
    if (data.size() < kFixedHeader + 256 + kDigestSize) {
        error = "session.tgs is truncated";
        return false;
    }
    if (!std::equal(kMagic.begin(), kMagic.end(), data.begin())) {
        error = "session.tgs has bad magic";
        return false;
    }

    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), data.size() - kDigestSize,
                                digest) ||
        !std::equal(digest.begin(), digest.end(),
                    data.end() - kDigestSize)) {
        error = "session.tgs digest mismatch";
        return false;
    }

    std::size_t offset = kMagic.size();
    std::uint32_t version = 0;
    std::uint16_t address_length = 0;
    std::uint16_t key_length = 0;
    std::uint16_t flags = 0;
    if (!read_le(data, offset, version) ||
        !read_le(data, offset, session.dc_id) ||
        !read_le(data, offset, session.port) ||
        !read_le(data, offset, address_length) ||
        !read_le(data, offset, session.api_id) ||
        !read_le(data, offset, session.user_id) ||
        !read_le(data, offset, key_length) ||
        !read_le(data, offset, flags)) {
        error = "session.tgs header is truncated";
        return false;
    }
    if (version != kVersion || flags != 0 || key_length != 256 ||
        address_length == 0 || address_length > kMaxAddressLength ||
        session.port == 0 || session.dc_id <= 0 ||
        session.api_id <= 0 || session.user_id <= 0) {
        error = "session.tgs header is invalid";
        return false;
    }
    if (offset + address_length + key_length + kDigestSize != data.size()) {
        error = "session.tgs has an invalid length";
        return false;
    }

    session.server_address.assign(
        reinterpret_cast<const char*>(data.data() + offset), address_length);
    offset += address_length;
    std::copy_n(data.begin() + offset, session.auth_key.size(),
                session.auth_key.begin());
    error.clear();
    return true;
}

bool write_file_durable(const std::string& path,
                        const std::vector<std::uint8_t>& data,
                        std::string& error) {
    FILE* output = std::fopen(path.c_str(), "wb");
    if (output == nullptr) {
        error = "session.tgs cannot be opened for writing";
        return false;
    }
    const bool wrote = data.empty() ||
        std::fwrite(data.data(), 1, data.size(), output) == data.size();
    if (!wrote || std::fflush(output) != 0) {
        (void)std::fclose(output);
        (void)std::remove(path.c_str());
        error = "session.tgs cannot be written";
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
        error = "session.tgs cannot be flushed";
        return false;
    }
    if (std::fclose(output) != 0) {
        (void)std::remove(path.c_str());
        error = "session.tgs cannot be closed";
        return false;
    }
    return true;
}

bool replace_file(const std::string& temporary, const std::string& target,
                  std::string& error) {
    if (std::rename(temporary.c_str(), target.c_str()) == 0) return true;

    // FAT/newlib does not consistently replace an existing destination.
    const std::string previous = target + ".replace-old";
    (void)std::remove(previous.c_str());
    if (std::rename(target.c_str(), previous.c_str()) != 0) {
        (void)std::remove(temporary.c_str());
        error = "session.tgs cannot be replaced";
        return false;
    }
    if (std::rename(temporary.c_str(), target.c_str()) != 0) {
        (void)std::rename(previous.c_str(), target.c_str());
        (void)std::remove(temporary.c_str());
        error = "session.tgs cannot be committed";
        return false;
    }
    (void)std::remove(previous.c_str());
    return true;
}

std::vector<std::uint8_t> serialize_session(const SessionData& session,
                                            std::string& error) {
    std::vector<std::uint8_t> data;
    data.reserve(kFixedHeader + session.server_address.size() +
                 session.auth_key.size() + kDigestSize);
    data.insert(data.end(), kMagic.begin(), kMagic.end());
    append_le(data, kVersion);
    append_le(data, session.dc_id);
    append_le(data, session.port);
    append_le(data, static_cast<std::uint16_t>(session.server_address.size()));
    append_le(data, session.api_id);
    append_le(data, session.user_id);
    append_le(data, static_cast<std::uint16_t>(session.auth_key.size()));
    append_le(data, static_cast<std::uint16_t>(0));
    data.insert(data.end(), session.server_address.begin(),
                session.server_address.end());
    data.insert(data.end(), session.auth_key.begin(), session.auth_key.end());

    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), data.size(), digest)) {
        error = "could not hash session.tgs";
        return {};
    }
    data.insert(data.end(), digest.begin(), digest.end());
    return data;
}

}  // namespace

void set_session_at_rest_key(const std::array<std::uint8_t, 32>* key) {
    if (key == nullptr) {
        g_at_rest_key.fill(0);
        g_at_rest_key_set = false;
        return;
    }
    g_at_rest_key = *key;
    g_at_rest_key_set = true;
}

bool load_session(const std::string& path, SessionData& session,
                  std::string& error, SessionLoadStatus* status) {
    session = {};
    if (status != nullptr) *status = SessionLoadStatus::Loaded;

    std::vector<std::uint8_t> primary_data;
    std::string primary_error;
    const FileReadResult primary =
        read_file_limited(path, primary_data, primary_error);
    std::vector<std::uint8_t> primary_plain;
    if (primary == FileReadResult::Read &&
        unwrap_at_rest(primary_data, primary_plain, primary_error) &&
        parse_session(primary_plain, session, primary_error)) {
        error.clear();
        return true;
    }

    std::vector<std::uint8_t> backup_data;
    std::string backup_error;
    const FileReadResult backup =
        read_file_limited(path + ".bak", backup_data, backup_error);
    SessionData recovered;
    std::vector<std::uint8_t> backup_plain;
    if (backup == FileReadResult::Read &&
        unwrap_at_rest(backup_data, backup_plain, backup_error) &&
        parse_session(backup_plain, recovered, backup_error)) {
        const std::string recovery = path + ".recover.tmp";
        std::string recovery_error;
        if (!write_file_durable(recovery, backup_data, recovery_error) ||
            !replace_file(recovery, path, recovery_error)) {
            error = "session backup is valid but could not be restored: " +
                    recovery_error;
            return false;
        }
        session = std::move(recovered);
        if (status != nullptr) *status = SessionLoadStatus::RecoveredBackup;
        error.clear();
        return true;
    }

    if (primary == FileReadResult::Missing) {
        error = backup == FileReadResult::Missing
            ? "session.tgs not found"
            : "session.tgs backup is invalid: " + backup_error;
    } else {
        error = primary_error.empty() ? "session.tgs is invalid"
                                      : primary_error;
        if (backup == FileReadResult::Error ||
            backup == FileReadResult::Read) {
            error += "; backup: " + backup_error;
        }
    }
    return false;
}

bool save_session(const std::string& path, const SessionData& session,
                  std::string& error) {
    error.clear();
    if (path.empty() || session.server_address.empty() ||
        session.server_address.size() > kMaxAddressLength ||
        session.dc_id <= 0 || session.port == 0 || session.api_id <= 0 ||
        session.user_id <= 0) {
        error = "session.tgs fields are invalid";
        return false;
    }

    const std::vector<std::uint8_t> plain = serialize_session(session, error);
    if (plain.empty()) return false;

    // Wrapped on the way to the card and nowhere else: everything above and
    // below this line works in plaintext, which is what keeps the rotation and
    // backup logic readable.
    std::vector<std::uint8_t> data;
    if (!wrap_at_rest(plain, data, error)) return false;

    const std::string temporary = path + ".tmp";
    if (!write_file_durable(temporary, data, error)) return false;

    std::vector<std::uint8_t> current_data;
    std::string current_error;
    const FileReadResult current =
        read_file_limited(path, current_data, current_error);
    SessionData current_session;
    std::vector<std::uint8_t> current_plain;
    if (current == FileReadResult::Read &&
        unwrap_at_rest(current_data, current_plain, current_error) &&
        parse_session(current_plain, current_session, current_error) &&
        current_session.api_id == session.api_id &&
        current_session.user_id == session.user_id) {
        const std::string backup_temporary = path + ".bak.tmp";
        if (!write_file_durable(backup_temporary, current_data, error) ||
            !replace_file(backup_temporary, path + ".bak", error)) {
            (void)std::remove(temporary.c_str());
            return false;
        }
    } else if (current == FileReadResult::Error) {
        (void)std::remove(temporary.c_str());
        error = current_error;
        return false;
    } else {
        // A backup from another account must never resurrect after this new
        // account's primary generation is damaged. Keep only a validated
        // backup that belongs to the account being saved.
        std::vector<std::uint8_t> backup_data;
        std::string backup_error;
        SessionData backup_session;
        const FileReadResult backup = read_file_limited(
            path + ".bak", backup_data, backup_error);
        std::vector<std::uint8_t> backup_plain;
        const bool matching_backup =
            backup == FileReadResult::Read &&
            unwrap_at_rest(backup_data, backup_plain, backup_error) &&
            parse_session(backup_plain, backup_session, backup_error) &&
            backup_session.api_id == session.api_id &&
            backup_session.user_id == session.user_id;
        if (!matching_backup) {
            (void)std::remove((path + ".bak").c_str());
            (void)std::remove((path + ".bak.tmp").c_str());
            (void)std::remove((path + ".bak.replace-old").c_str());
        }
    }

    return replace_file(temporary, path, error);
}

bool clear_session_files(const std::string& path, std::string& error) {
    error.clear();
    if (path.empty()) return true;
    bool cleared = true;
    const auto remove_generation = [&error, &cleared](
                                       const std::string& generation) {
        errno = 0;
        if (std::remove(generation.c_str()) != 0 && errno != ENOENT) {
            if (error.empty()) error = "session.tgs cannot be removed";
            cleared = false;
        }
    };
    remove_generation(path);
    remove_generation(path + ".tmp");
    remove_generation(path + ".recover.tmp");
    remove_generation(path + ".replace-old");
    remove_generation(path + ".bak");
    remove_generation(path + ".bak.tmp");
    remove_generation(path + ".bak.replace-old");
    return cleared;
}

}  // namespace tg3ds
