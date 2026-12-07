#include "tg3ds/ui/hint_diagnostics.hpp"
#include "tg3ds/ui/rich_text.hpp"
#include "tg3ds/app/controller.hpp"
#include "tg3ds/ui/message_tools_view.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <cstdio>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <type_traits>
#include <thread>
#include <utility>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>

#ifndef __3DS__
#include <cstdlib>
#endif

#include "ayu/ayu.hpp"
#include "tg3ds/mtproto/crypto.hpp"
#include "tg3ds/mtproto/message_parser.hpp"
#include "tg3ds/app/cache.hpp"
#include "tg3ds/app/outbox.hpp"
#include "tg3ds/app/upload.hpp"
#include "tg3ds/client_credentials.hpp"
#include "tg3ds/platform/notifications.hpp"
#include "tg3ds/platform/slow_trace.hpp"
#include "tg3ds/ui/animated_sticker.hpp"
#include "tg3ds/ui/image_decode.hpp"
#include "tg3ds/ui/unicode.hpp"

namespace tg3ds::app {
namespace {

// Host-only diagnostics for the live probes. On the console this compiles to
// nothing; set TG3DS_TRACE=1 on the host to see transport decisions.
std::function<void(const std::string&)>& trace_sink() {
    static std::function<void(const std::string&)> sink;
    return sink;
}

void trace(const std::string& line) {
    // The sink first: on a console `stderr` goes nowhere, and these lines are
    // the only account some failures ever give.
    if (trace_sink()) trace_sink()(line);
#ifndef __3DS__
    static const bool enabled = std::getenv("TG3DS_TRACE") != nullptr;
    if (enabled) {
        std::fprintf(stderr, "[trace] %s\n", line.c_str());
    }
#else
    (void)line;
#endif
}

std::string constructor_of(const std::vector<std::uint8_t>& body) {
    if (body.size() < 4) return "empty";
    const std::uint32_t id = static_cast<std::uint32_t>(body[0]) |
                             (static_cast<std::uint32_t>(body[1]) << 8) |
                             (static_cast<std::uint32_t>(body[2]) << 16) |
                             (static_cast<std::uint32_t>(body[3]) << 24);
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(id));
    return buffer;
}

constexpr std::size_t kHistoryWindow = 10;
constexpr std::size_t kContactPageStep = 20;
constexpr std::size_t kDialogPageSize = 100;
// The SD cache format already validates up to 4096 peers. Fetch lazily in
// 100-row pages, but do not impose a much smaller product limit on accounts
// that have years of real Telegram history.
constexpr std::size_t kDialogCacheLimit = 4096;
constexpr std::size_t kDialogPrefetchRows = 12;
constexpr std::size_t kForumTopicPageSize = 30;
constexpr std::size_t kForumTopicCacheLimit = 4096;
constexpr std::size_t kForumCacheLimit = 128;
constexpr std::size_t kForumTopicHistoryCacheLimit = 256;
constexpr std::size_t kForumTopicPrefetchRows = 8;
constexpr std::int64_t kArchiveDialogModelId =
    std::numeric_limits<std::int64_t>::min();
constexpr std::int32_t kMediaChunkSize = 1024 * 1024;
#ifdef __SWITCH__
// A 1280x720 screen draws a bubble picture around 780 physical pixels wide, so
// the preview variant it asks for is the 800px one rather than the 320px one a
// 400x240 screen wants (message_parser.cpp, kPreviewDimension). That JPEG runs
// 60-120 KB, which leaves no headroom in one 128 KB chunk — and a thumbnail
// that arrives longer than the limit is discarded as unusable, not truncated,
// so the picture would simply never appear. 256 KB is still one legal getFile
// request: the limit divides by 4096 and offset 0 keeps it inside one part.
constexpr std::int32_t kMediaThumbnailChunkSize = 256 * 1024;
#else
constexpr std::int32_t kMediaThumbnailChunkSize = 128 * 1024;
#endif
constexpr std::int64_t kMaxAutoVoiceBytes = 8LL * 1024LL * 1024LL;
constexpr std::int32_t kMaxVoiceDurationSeconds = 600;
// Where a recording this client made is allowed to live. The guard exists so
// that a "voice message" cannot be any file on the card the interface chooses
// to name, and it therefore has to know the platform's own folder.
#ifdef __SWITCH__
constexpr const char* kVoiceDraftPrefix = "sdmc:/switch/ayugram-nx/voice/";
#else
constexpr const char* kVoiceDraftPrefix =
    "sdmc:/3ds/telegram-3ds/voice/";
#endif
constexpr std::int64_t kMaxPhotoBytes = 16LL * 1024LL * 1024LL;
constexpr std::int64_t kMaxDocumentBytes = 512LL * 1024LL * 1024LL;
// Telegram caps ordinary WebP stickers much lower, but retain a little room
// for legitimate packs while keeping the image decoder's 512x512 allocation
// bounded on a 3DS.
constexpr std::int64_t kMaxStaticStickerBytes = 2LL * 1024LL * 1024LL;
// Custom emoji are requested by explicit document id only. Keep the request
// and in-memory document cache small enough that a chat with a meme wall does
// not turn into an account-wide sticker crawl on a 3DS.
constexpr std::size_t kMaxCustomEmojiRequest = 32;
constexpr std::size_t kMaxCustomEmojiDocuments = 64;
constexpr std::size_t kMaxCustomEmojiUnavailable = 96;
constexpr std::int64_t kContactSearchDebounceUs = 350000LL;
constexpr std::size_t kMinContactSearchScalars = 2;
constexpr std::size_t kMaxContactSearchQueryBytes = 256;
// Known live messages are applied without polling. Only an undecodable gap
// falls back to a server refresh, and even a burst may trigger that fallback
// at most twice per minute.
constexpr std::int64_t kUpdateCatchupCooldownUs = 30LL * 1000000LL;
// Telegram may reorder adjacent channel updates. Give the missing item half a
// second to arrive before spending an RPC on getChannelDifference.
constexpr std::int64_t kChannelGapGraceUs = 500000LL;
// Telegram recommends coalescing readHistory while the visible maximum keeps
// changing. Three quiet seconds collapses a burst into one monotonic RPC;
// leaving the chat flushes the same durable watermark immediately.
constexpr std::int64_t kReadReceiptDelayUs = 3LL * 1000000LL;
constexpr std::size_t kNoIndex = std::numeric_limits<std::size_t>::max();
constexpr std::size_t kMaxPendingSends = 64;
// One bounded SD-card slice per frame keeps input/audio/network pumping even
// while a 64 MB attachment is copied into the durable outbox.
// Both the private outbox copy and its later integrity passes stay bounded per
// frame so a 64 MiB attachment cannot freeze the UI.
constexpr std::size_t kAttachmentPreparationBytesPerPump = 64U * 1024U;
constexpr std::uint8_t kMaxClockSkewRecoveryAttempts = 1;
constexpr std::array<std::int64_t, 6> kReconnectDelaysUs = {
    1LL * 1000000LL, 2LL * 1000000LL, 4LL * 1000000LL,
    8LL * 1000000LL, 15LL * 1000000LL, 30LL * 1000000LL};
// A title launched from the HOME Menu can reach its first DH handshake before
// the console has finished associating with the access point. That is a normal
// cold start, not a login failure, so it retries on its own; only after the
// ladder runs out does the screen fall back to asking the user to press Y.
constexpr std::array<std::int64_t, 5> kLoginRetryDelaysUs = {
    1500000LL, 3LL * 1000000LL, 5LL * 1000000LL, 8LL * 1000000LL,
    12LL * 1000000LL};
constexpr std::array<std::int64_t, 6> kDialogSyncDelaysUs = {
    2LL * 1000000LL, 5LL * 1000000LL, 10LL * 1000000LL,
    20LL * 1000000LL, 40LL * 1000000LL, 60LL * 1000000LL};
constexpr std::array<std::int64_t, 6> kReadRetryDelaysUs = {
    1LL * 1000000LL, 2LL * 1000000LL, 5LL * 1000000LL,
    10LL * 1000000LL, 30LL * 1000000LL, 60LL * 1000000LL};
constexpr std::array<std::uint8_t, 8> kFloodWaitMagic = {
    'T', 'G', '3', 'D', 'S', 'R', 'L', '1'};
constexpr std::uint32_t kFloodWaitVersion = 1;
constexpr std::size_t kFloodWaitPayloadSize = 8 + 4 + 8;
constexpr std::size_t kFloodWaitFileSize = kFloodWaitPayloadSize + 32;

bool server_search_query_ready(const std::string& query) {
    if (query.empty() || query.size() > kMaxContactSearchQueryBytes) {
        return false;
    }
    std::size_t meaningful = 0;
    for (std::size_t offset = 0; offset < query.size();) {
        const ui::Utf8Codepoint codepoint = ui::utf8_decode(query, offset);
        if (!codepoint.valid || codepoint.width == 0) return false;
        offset += codepoint.width;
        if (codepoint.value != ' ' && codepoint.value != '\t' &&
            codepoint.value != '\r' && codepoint.value != '\n') {
            ++meaningful;
        }
    }
    return meaningful >= kMinContactSearchScalars;
}

bool valid_md5(const std::string& value) {
    return value.size() == 32 &&
           std::all_of(value.begin(), value.end(), [](unsigned char byte) {
               return (byte >= '0' && byte <= '9') ||
                      (byte >= 'a' && byte <= 'f');
           });
}

bool is_qr_auth_phase(AppPhase phase) {
    return phase == AppPhase::AuthQrConfig ||
           phase == AppPhase::AuthQrLoading || phase == AppPhase::AuthQr ||
           phase == AppPhase::AuthQrExpired ||
           phase == AppPhase::AuthQrImporting;
}

std::int64_t local_message_id(std::int64_t random_id) {
    // Telegram server message ids are positive 32-bit values. New local
    // random_ids are normalized negative; the fallback also gives a legacy
    // positive v1 record a stable, non-server id after migration.
    if (random_id < 0) return random_id;
    return random_id > 0 ? -random_id : -1;
}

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
    if (offset > input.size() || sizeof(T) > input.size() - offset) {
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

bool load_flood_wait(const std::string& path, std::int64_t& deadline,
                     std::string& error) {
    deadline = 0;
    error.clear();
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        // The file is optional on first launch and on upgrades from older
        // builds that did not persist rate-limit state.
        return true;
    }
    const std::streamoff length = input.tellg();
    if (length != static_cast<std::streamoff>(kFloodWaitFileSize)) {
        error = "flood-wait state has an invalid length";
        return false;
    }
    input.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> data(static_cast<std::size_t>(length));
    input.read(reinterpret_cast<char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
    if (!input) {
        error = "flood-wait state cannot be read";
        return false;
    }
    if (!std::equal(kFloodWaitMagic.begin(), kFloodWaitMagic.end(),
                    data.begin())) {
        error = "flood-wait state has bad magic";
        return false;
    }
    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), kFloodWaitPayloadSize, digest) ||
        !std::equal(digest.begin(), digest.end(),
                    data.begin() + kFloodWaitPayloadSize)) {
        error = "flood-wait state digest mismatch";
        return false;
    }
    std::size_t offset = kFloodWaitMagic.size();
    std::uint32_t version = 0;
    if (!read_le(data, offset, version) ||
        !read_le(data, offset, deadline) || offset != kFloodWaitPayloadSize ||
        version != kFloodWaitVersion || deadline < 0) {
        error = "flood-wait state is invalid";
        deadline = 0;
        return false;
    }
    return true;
}

bool save_flood_wait(const std::string& path, std::int64_t deadline,
                     std::string& error) {
    error.clear();
    if (deadline <= 0) {
        (void)std::remove(path.c_str());
        (void)std::remove((path + ".tmp").c_str());
        return true;
    }
    std::vector<std::uint8_t> data;
    data.reserve(kFloodWaitFileSize);
    data.insert(data.end(), kFloodWaitMagic.begin(), kFloodWaitMagic.end());
    append_le(data, kFloodWaitVersion);
    append_le(data, deadline);
    if (data.size() != kFloodWaitPayloadSize) {
        error = "flood-wait state layout error";
        return false;
    }
    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), data.size(), digest)) {
        error = "flood-wait state digest failed";
        return false;
    }
    data.insert(data.end(), digest.begin(), digest.end());

    const std::string temporary = path + ".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "flood-wait state cannot be opened";
            return false;
        }
        output.write(reinterpret_cast<const char*>(data.data()),
                     static_cast<std::streamsize>(data.size()));
        output.flush();
        if (!output) {
            error = "flood-wait state cannot be written";
            (void)std::remove(temporary.c_str());
            return false;
        }
    }
    if (std::rename(temporary.c_str(), path.c_str()) != 0) {
        error = "flood-wait state cannot be replaced";
        (void)std::remove(temporary.c_str());
        return false;
    }
    return true;
}

bool peers_equal(const mtproto::ApiInputPeer& left,
                 const mtproto::ApiInputPeer& right) {
    return left.kind == right.kind && left.user_id == right.user_id;
}

bool peer_refs_equal(const mtproto::ApiPeerRef& left,
                     const mtproto::ApiPeerRef& right) {
    return left.type == right.type && left.id == right.id;
}

bool remove_dialog_cache_paths(const std::vector<std::string>& paths,
                               std::string* error = nullptr) {
    bool removed = true;
    for (const std::string& path : paths) {
        errno = 0;
        if (std::remove(path.c_str()) != 0 && errno != ENOENT) {
            removed = false;
            if (error != nullptr && error->empty()) {
                *error = "could not remove old dialog cache generation";
            }
        }
    }
    return removed;
}

bool remove_dialog_cache_generations(const std::string& path,
                                     std::string* error = nullptr) {
    if (path.empty()) return true;
    return remove_dialog_cache_paths(
        {path, path + ".tmp", path + ".bak", path + ".bak.tmp",
         path + ".recover.tmp", path + ".replace-old",
         path + ".bak.replace-old"},
        error);
}

bool remove_dialog_cache_backup_generations(
    const std::string& path, std::string* error = nullptr) {
    if (path.empty()) return true;
    return remove_dialog_cache_paths(
        {path + ".bak", path + ".bak.tmp", path + ".bak.replace-old"},
        error);
}

bool input_peer_usable(const mtproto::ApiInputPeer& peer) {
    switch (peer.kind) {
        case mtproto::ApiPeerKind::Self:
            return true;
        case mtproto::ApiPeerKind::Chat:
            return peer.user_id > 0;
        case mtproto::ApiPeerKind::User:
        case mtproto::ApiPeerKind::Channel:
            return peer.user_id > 0 && peer.access_hash != 0;
    }
    return false;
}

std::int64_t dialog_model_id(const mtproto::ApiInputPeer& peer,
                             std::int64_t self_id) {
    switch (peer.kind) {
        case mtproto::ApiPeerKind::Self: return self_id;
        case mtproto::ApiPeerKind::User: return peer.user_id;
        case mtproto::ApiPeerKind::Chat: return -(peer.user_id * 2);
        case mtproto::ApiPeerKind::Channel: return -(peer.user_id * 2 + 1);
    }
    return 0;
}

const char* media_file_token(mtproto::ApiMediaKind kind) {
    switch (kind) {
        case mtproto::ApiMediaKind::Photo: return "photo";
        case mtproto::ApiMediaKind::File: return "file";
        case mtproto::ApiMediaKind::Sticker: return "sticker";
        case mtproto::ApiMediaKind::Voice: return "voice";
        case mtproto::ApiMediaKind::Audio: return "audio";
        case mtproto::ApiMediaKind::VideoNote: return "video-note";
        case mtproto::ApiMediaKind::Video: return "video";
        case mtproto::ApiMediaKind::Gif: return "gif";
        case mtproto::ApiMediaKind::None: break;
    }
    return "media";
}

bool is_generic_document(mtproto::ApiMediaKind kind) {
    return kind == mtproto::ApiMediaKind::File || kind == mtproto::ApiMediaKind::Audio ||
        kind == mtproto::ApiMediaKind::Video || kind == mtproto::ApiMediaKind::VideoNote ||
        kind == mtproto::ApiMediaKind::Gif;
}

const char* document_extension(const mtproto::ApiMedia& media) {
    if (!is_generic_document(media.kind)) return ".bin";
    const auto& mime = media.mime_type;
    if (mime == "audio/mpeg" || mime == "audio/mp3") return ".mp3";
    if (mime == "audio/ogg" || mime == "application/ogg" || mime == "audio/opus") return ".ogg";
    if (mime == "audio/wav" || mime == "audio/x-wav") return ".wav";
    if (mime == "audio/mp4") return ".m4a";
    if (mime == "video/mp4") return ".mp4";
    if (mime == "video/webm") return ".webm";
    if (mime == "video/ogg") return ".ogv";
    if (mime == "image/gif") return ".gif";
    if (mime == "image/jpeg") return ".jpg";
    if (mime == "image/png") return ".png";
    if (mime == "image/webp") return ".webp";
    if (mime == "application/pdf") return ".pdf";
    if (mime == "text/plain") return ".txt";
    if (mime == "application/zip") return ".zip";
    return ".bin";
}

bool is_static_webp_sticker(const mtproto::ApiMedia& media) {
    return media.kind == mtproto::ApiMediaKind::Sticker &&
           media.mime_type == "image/webp";
}

bool is_tgs_sticker(const mtproto::ApiMedia& media) {
    return media.kind == mtproto::ApiMediaKind::Sticker &&
           tg3ds::ui::is_tgs_mime_type(media.mime_type);
}

bool is_supported_sticker(const mtproto::ApiMedia& media) {
    return is_static_webp_sticker(media) || is_tgs_sticker(media);
}

std::int64_t sticker_download_limit(const mtproto::ApiMedia& media) {
    return is_tgs_sticker(media)
               ? static_cast<std::int64_t>(
                     tg3ds::ui::kMaxTgsCompressedBytes)
               : kMaxStaticStickerBytes;
}

std::int32_t media_download_chunk_size(const mtproto::ApiMedia& media) {
    return is_tgs_sticker(media)
               ? static_cast<std::int32_t>(
                     tg3ds::ui::kMaxTgsCompressedBytes)
               : kMediaChunkSize;
}

void remember_custom_emoji_thumbnail_unavailable(
    std::vector<std::int64_t>& document_ids, std::int64_t document_id) {
    if (document_id == 0 ||
        std::find(document_ids.begin(), document_ids.end(), document_id) !=
            document_ids.end()) {
        return;
    }
    document_ids.push_back(document_id);
    if (document_ids.size() > kMaxCustomEmojiUnavailable) {
        document_ids.erase(
            document_ids.begin(),
            document_ids.begin() +
                (document_ids.size() - kMaxCustomEmojiUnavailable));
    }
}

std::string media_file_path(const std::string& state_path,
                            const mtproto::ApiMedia& media) {
    // Telegram document ids are signed TL longs. A negative representation
    // can be a perfectly valid opaque id with the high bit set; only zero is
    // the absence sentinel.
    if (media.id == 0 || media.kind == mtproto::ApiMediaKind::None) {
        return {};
    }
    return state_path + ".media-" + media_file_token(media.kind) + "-" +
           std::to_string(media.id) + document_extension(media);
}

std::string media_part_path(const std::string& final_path) {
    return final_path + ".part";
}

bool remove_cached_media_paths(const std::vector<std::string>& paths,
                               std::string* error = nullptr) {
    bool removed = true;
    std::vector<std::string> visited;
    visited.reserve(paths.size());
    for (const std::string& path : paths) {
        if (path.empty() ||
            std::find(visited.begin(), visited.end(), path) != visited.end()) {
            continue;
        }
        visited.push_back(path);
        for (const std::string& candidate : {path, media_part_path(path)}) {
            errno = 0;
            if (std::remove(candidate.c_str()) != 0 && errno != ENOENT) {
                removed = false;
                if (error != nullptr && error->empty()) {
                    *error = "could not remove every cached media file";
                }
            }
        }
    }
    return removed;
}

bool collect_cached_media_paths(const std::string& state_path,
                                std::vector<std::string>& paths,
                                std::string* error = nullptr) {
    const std::size_t separator = state_path.find_last_of('/');
    const std::string directory = separator == std::string::npos
                                      ? "."
                                      : state_path.substr(0, separator);
    const std::string prefix =
        (separator == std::string::npos
             ? state_path
             : state_path.substr(separator + 1)) +
        ".media-";
    errno = 0;
    DIR* handle = opendir(directory.c_str());
    if (handle == nullptr) {
        if (errno == ENOENT) return true;
        if (error != nullptr && error->empty()) {
            *error = "could not inspect cached media";
        }
        return false;
    }
    while (dirent* entry = readdir(handle)) {
        std::string name = entry->d_name;
        if (name.compare(0, prefix.size(), prefix) != 0) continue;
        constexpr const char* part_suffix = ".part";
        if (name.size() >= std::char_traits<char>::length(part_suffix) &&
            name.compare(name.size() -
                             std::char_traits<char>::length(part_suffix),
                         std::char_traits<char>::length(part_suffix),
                         part_suffix) == 0) {
            name.resize(name.size() - 5);  // strip only the trailing `.part`
        }
        const auto dot = name.find_last_of('.');
        const std::string extension = dot == std::string::npos ? "" : name.substr(dot);
        const std::array<const char*, 15> supported = {".bin", ".mp3", ".ogg", ".wav", ".m4a", ".mp4", ".webm", ".ogv", ".gif", ".jpg", ".png", ".webp", ".pdf", ".txt", ".zip"};
        if (std::none_of(supported.begin(), supported.end(), [&extension](const char* value) { return extension == value; })) continue;
        paths.push_back(directory + "/" + name);
    }
    if (closedir(handle) != 0) {
        if (error != nullptr && error->empty()) {
            *error = "could not finish inspecting cached media";
        }
        return false;
    }
    return true;
}

#if defined(TG3DS_READ_LEDGER_TRACE)
std::int64_t file_stat_time_us = 0;
struct FileStatTimer {
    std::int64_t start = platform::monotonic_time_microseconds();
    ~FileStatTimer() {
        file_stat_time_us += platform::monotonic_time_microseconds() - start;
    }
};
#endif

std::int64_t existing_file_size(const std::string& path) {
#if defined(TG3DS_READ_LEDGER_TRACE)
    FileStatTimer timer;
#endif
    // Metadata queries must not open/seek/close every cached attachment on
    // each model refresh: those become synchronous SD service calls on 3DS.
    struct stat info{};
    if (path.empty() || ::stat(path.c_str(), &info) != 0 ||
        !S_ISREG(info.st_mode) || info.st_size < 0) return -1;
    return static_cast<std::int64_t>(info.st_size);
}

bool append_media_chunk(const std::string& path, std::int64_t offset,
                        const std::vector<std::uint8_t>& bytes) {
    const std::int64_t current_size = existing_file_size(path);
    if (offset < 0 ||
        (offset == 0 ? current_size > 0 : current_size != offset)) {
        return false;
    }
    const std::ios::openmode mode =
        std::ios::binary | (offset == 0 ? std::ios::trunc : std::ios::app);
    std::ofstream output(path, mode);
    if (!output) return false;
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    output.flush();
    return static_cast<bool>(output);
}

bool valid_ogg_opus_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::array<std::uint8_t, 4096> header{};
    input.read(reinterpret_cast<char*>(header.data()), header.size());
    const std::size_t read = static_cast<std::size_t>(input.gcount());
    constexpr std::array<std::uint8_t, 4> ogg = {'O', 'g', 'g', 'S'};
    constexpr std::array<std::uint8_t, 8> opus = {
        'O', 'p', 'u', 's', 'H', 'e', 'a', 'd'};
    return read >= opus.size() &&
           std::equal(ogg.begin(), ogg.end(), header.begin()) &&
           std::search(header.begin(), header.begin() + read,
                       opus.begin(), opus.end()) != header.begin() + read;
}

MessageMedia to_model_media(const mtproto::ApiMedia& media,
                            const std::string& state_path,
                            bool inspect_local_file = true,
                            MediaFileIndex* file_index = nullptr) {
    MessageMedia result;
    result.kind = static_cast<MediaKind>(media.kind);
    result.id = media.id;
    result.spoiler = media.spoiler;
    result.ttl_seconds = media.ttl_seconds;
    // Viewing timed media requires Telegram's view/read timer protocol. Until
    // supported, neither old local files nor embedded thumbnails are exposed.
    if (media.ttl_seconds != 0) return result;
    result.access_hash = media.access_hash;
    result.dc_id = media.dc_id;
    result.size = media.size;
    result.width = media.width;
    result.height = media.height;
    result.duration = media.duration;
    result.mime_type = media.mime_type;
    result.file_name = media.file_name;
    result.alt = media.sticker_alt;
    result.thumbnail_type = media.thumbnail_type;
    result.waveform = media.waveform;
    result.thumbnail = media.thumbnail;
    std::uint64_t fingerprint = 1469598103934665603ULL;
    for (const auto byte : media.thumbnail) {
        fingerprint ^= byte;
        fingerprint *= 1099511628211ULL;
    }
    result.thumbnail_fingerprint = fingerprint;
    if (inspect_local_file && media.kind != mtproto::ApiMediaKind::None) {
        result.local_path = media_file_path(state_path, media);
        const std::int64_t local_size = file_index
            ? file_index->size(result.local_path, existing_file_size)
            : existing_file_size(result.local_path);
        // The downloader writes to `.part` and renames only after EOF, so the
        // final path itself is the durable completion marker. Cached Telegram
        // size metadata may legitimately lag the returned file length.
        if (local_size > 0) {
            result.transfer_state = MediaTransferState::Ready;
            result.transfer_bytes = local_size;
        }
    }
    result.transfer_total = std::max<std::int64_t>(0, media.size);
    return result;
}

bool make_session_id(std::int64_t& session_id) {
    if (!platform::secure_random(
            reinterpret_cast<std::uint8_t*>(&session_id),
            sizeof(session_id))) {
        return false;
    }
    if (session_id == 0) {
        session_id = 1;
    }
    return true;
}

std::string message_preview(const mtproto::ApiMessage& message) {
    std::vector<MessageEntity> spoilers;
    for (const auto& entity : message.entities) {
        if (entity.kind == mtproto::ApiTextEntityKind::Spoiler)
            spoilers.push_back({MessageEntityKind::Spoiler, entity.offset, entity.length, {}, 0});
    }
    std::string text = ui::spoiler_safe_text(message.text, spoilers);
    for (char& character : text) {
        if (character == '\n') character = ' ';
    }
    if (!message.media.empty()) {
        text = text.empty() ? message.media : message.media + ": " + text;
    }
    if (text.empty()) {
        text = "Message";
    }
    if (message.forwarded) {
        text = "Forwarded: " + text;
    }
    return text;
}

bool reactions_equal(const std::vector<mtproto::ApiReaction>& left,
                     const std::vector<mtproto::ApiReaction>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        const mtproto::ApiReaction& a = left[index];
        const mtproto::ApiReaction& b = right[index];
        if (a.kind != b.kind || a.emoji != b.emoji ||
            a.custom_emoji_id != b.custom_emoji_id || a.count != b.count ||
            a.chosen != b.chosen) {
            return false;
        }
    }
    return true;
}

MessageReaction to_model_reaction(const mtproto::ApiReaction& reaction) {
    MessageReaction result;
    switch (reaction.kind) {
        case mtproto::ApiReactionKind::Emoji:
            result.kind = MessageReactionKind::Emoji;
            break;
        case mtproto::ApiReactionKind::CustomEmoji:
            result.kind = MessageReactionKind::CustomEmoji;
            break;
        case mtproto::ApiReactionKind::Paid:
            result.kind = MessageReactionKind::Paid;
            break;
    }
    result.emoji = reaction.emoji;
    result.custom_emoji_id = reaction.custom_emoji_id;
    result.count = reaction.count;
    result.chosen = reaction.chosen;
    return result;
}

MessageEntity to_model_entity(const mtproto::ApiTextEntity& entity) {
    MessageEntity result;
    switch (entity.kind) {
        case mtproto::ApiTextEntityKind::Url:
            result.kind = MessageEntityKind::Url;
            break;
        case mtproto::ApiTextEntityKind::TextUrl:
            result.kind = MessageEntityKind::TextUrl;
            break;
        case mtproto::ApiTextEntityKind::Email:
            result.kind = MessageEntityKind::Email;
            break;
        case mtproto::ApiTextEntityKind::Phone:
            result.kind = MessageEntityKind::Phone;
            break;
        case mtproto::ApiTextEntityKind::Mention:
            result.kind = MessageEntityKind::Mention;
            break;
        case mtproto::ApiTextEntityKind::MentionName:
            result.kind = MessageEntityKind::MentionName;
            break;
        case mtproto::ApiTextEntityKind::Hashtag:
            result.kind = MessageEntityKind::Hashtag;
            break;
        case mtproto::ApiTextEntityKind::BotCommand:
            result.kind = MessageEntityKind::BotCommand;
            break;
        case mtproto::ApiTextEntityKind::Cashtag:
            result.kind = MessageEntityKind::Cashtag;
            break;
        case mtproto::ApiTextEntityKind::Bold:
            result.kind = MessageEntityKind::Bold;
            break;
        case mtproto::ApiTextEntityKind::Italic:
            result.kind = MessageEntityKind::Italic;
            break;
        case mtproto::ApiTextEntityKind::Underline:
            result.kind = MessageEntityKind::Underline;
            break;
        case mtproto::ApiTextEntityKind::Strike:
            result.kind = MessageEntityKind::Strike;
            break;
        case mtproto::ApiTextEntityKind::Code:
            result.kind = MessageEntityKind::Code;
            break;
        case mtproto::ApiTextEntityKind::Pre:
            result.kind = MessageEntityKind::Pre;
            break;
        case mtproto::ApiTextEntityKind::Spoiler:
            result.kind = MessageEntityKind::Spoiler;
            break;
        case mtproto::ApiTextEntityKind::Blockquote:
            result.kind = MessageEntityKind::Blockquote;
            break;
        case mtproto::ApiTextEntityKind::CustomEmoji:
            result.kind = MessageEntityKind::CustomEmoji;
            break;
    }
    result.offset = entity.offset;
    result.length = entity.length;
    result.data = entity.data;
    result.related_id = entity.related_id;
    result.collapsed = entity.collapsed;
    return result;
}

std::vector<mtproto::ApiTextEntity> to_api_entities(
    const std::vector<ui::DraftEntity>& draft_entities) {
    std::vector<mtproto::ApiTextEntity> entities;
    entities.reserve(draft_entities.size());
    for (const ui::DraftEntity& source : draft_entities) {
        mtproto::ApiTextEntity entity;
        entity.kind = static_cast<mtproto::ApiTextEntityKind>(source.kind);
        entity.collapsed = source.collapsed;
        entity.offset = source.offset;
        entity.length = source.length;
        entity.related_id = source.document_id;
        entity.data = source.alt;
        entities.push_back(std::move(entity));
    }
    return entities;
}

const char* forwarded_media_label(mtproto::ApiMediaKind kind) {
    switch (kind) {
        case mtproto::ApiMediaKind::Photo: return "Forwarded photo";
        case mtproto::ApiMediaKind::File: return "Forwarded file";
        case mtproto::ApiMediaKind::Sticker: return "Forwarded sticker";
        case mtproto::ApiMediaKind::Voice: return "Forwarded voice message";
        case mtproto::ApiMediaKind::Audio: return "Forwarded audio";
        case mtproto::ApiMediaKind::VideoNote:
            return "Forwarded video message";
        case mtproto::ApiMediaKind::Video: return "Forwarded video";
        case mtproto::ApiMediaKind::Gif: return "Forwarded GIF";
        case mtproto::ApiMediaKind::None: return "Forwarded message";
    }
    return "Forwarded message";
}

std::string reply_preview(const mtproto::ApiMessage& message) {
    constexpr std::size_t kMaximumBytes = 160;
    std::string text = message_preview(message);
    if (text.size() <= kMaximumBytes) return text;
    std::size_t end = kMaximumBytes;
    while (end > 0 &&
           (static_cast<unsigned char>(text[end]) & 0xc0U) == 0x80U) {
        --end;
    }
    return text.substr(0, end) + "...";
}

std::int32_t parse_flood_wait_seconds(const std::string& detail) {
    constexpr const char* kPrefix = "FLOOD_WAIT_";
    constexpr std::size_t kPrefixLength = 11;
    if (detail.compare(0, kPrefixLength, kPrefix) != 0) {
        return 0;
    }
    std::int32_t seconds = 0;
    for (std::size_t index = kPrefixLength; index < detail.size(); ++index) {
        if (detail[index] < '0' || detail[index] > '9') {
            break;
        }
        seconds = std::min<std::int32_t>(seconds * 10 + (detail[index] - '0'),
                                         24 * 60 * 60);
    }
    return seconds;
}

bool is_rejected_session(const std::string& detail) {
    // These errors describe the stored device authorization, not a transient
    // request failure. Keep the account-bound cache intact and move to the
    // explicit re-pair/read-only surface instead of retrying the dead key.
    constexpr std::array<const char*, 3> rejected = {
        "AUTH_KEY_UNREGISTERED", "SESSION_REVOKED", "SESSION_EXPIRED"};
    for (const char* name : rejected) {
        if (detail.find(name) != std::string::npos) return true;
    }
    return false;
}

std::string normalize_phone(const std::string& input) {
    std::string digits;
    bool saw_plus = false;
    for (const char character : input) {
        if (character >= '0' && character <= '9') {
            digits.push_back(character);
        } else if (character == '+' && digits.empty() && !saw_plus) {
            saw_plus = true;
        } else if (character == ' ' || character == '-' || character == '(' ||
                   character == ')' || character == '.') {
            continue;
        } else {
            return {};
        }
    }
    if (digits.rfind("00", 0) == 0) digits.erase(0, 2);
    if (digits.size() < 7 || digits.size() > 15) return {};
    return "+" + digits;
}

std::string normalize_code(const std::string& input) {
    std::string code;
    for (const char character : input) {
        if (character >= '0' && character <= '9') {
            code.push_back(character);
        } else if (character == ' ') {
            continue;
        } else {
            return {};
        }
    }
    return code.size() >= 3 && code.size() <= 8 ? code : std::string{};
}

std::string friendly_auth_connection_detail(const std::string& error) {
    if (error.find("wifi") != std::string::npos ||
        error.find("Wi-Fi") != std::string::npos) {
        return "Wi-Fi is not ready. Press Y to try again";
    }
    if (error.find("timed out") != std::string::npos ||
        error.find("timeout") != std::string::npos) {
        return "Telegram did not answer. Press Y to try again";
    }
    if (error.find("connect:") != std::string::npos ||
        error.find("socket:") != std::string::npos ||
        error.find("Network is unreachable") != std::string::npos ||
        error.find("No route") != std::string::npos ||
        error.find("Host is down") != std::string::npos) {
        return "Telegram is unavailable on this connection. Press Y to try again";
    }
    return "Could not connect. Press Y to try again";
}

bool can_retry_auth_endpoint(const std::string& error) {
    return error.rfind("socket:", 0) == 0 ||
           error.rfind("connect:", 0) == 0 ||
           error.rfind("select:", 0) == 0 ||
           error == "Telegram auth connection timed out" ||
           error == "Telegram closed the auth socket";
}

bool usable_dc_endpoint(const mtproto::AuthDcOption& endpoint,
                        std::int32_t dc_id) {
    return endpoint.dc_id == dc_id && !endpoint.address.empty() &&
           endpoint.port != 0 && !endpoint.ipv6 && !endpoint.tcpo_only &&
           !endpoint.cdn && !endpoint.has_secret;
}

std::vector<mtproto::AuthDcOption> auth_key_candidates(
    std::int32_t dc_id,
    const std::vector<mtproto::AuthDcOption>& endpoints) {
    std::vector<mtproto::AuthDcOption> candidates;
    for (const mtproto::AuthDcOption& endpoint : endpoints) {
        // Authorization transfer has to happen on a normal endpoint. Once
        // the key belongs to the account, the file-only endpoint can reuse
        // it with a separate MTProto session.
        if (!usable_dc_endpoint(endpoint, dc_id) || endpoint.media_only) {
            continue;
        }
        const auto duplicate = std::find_if(
            candidates.begin(), candidates.end(),
            [&endpoint](const mtproto::AuthDcOption& existing) {
                return existing.address == endpoint.address &&
                       existing.port == endpoint.port;
            });
        if (duplicate == candidates.end()) candidates.push_back(endpoint);
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const mtproto::AuthDcOption& left,
                        const mtproto::AuthDcOption& right) {
                         return left.port == client_config::kDefaultPort &&
                                right.port != client_config::kDefaultPort;
                     });
    if (candidates.size() > 4) candidates.resize(4);
    return candidates;
}

bool select_media_endpoint(
    std::int32_t dc_id,
    const std::vector<mtproto::AuthDcOption>& endpoints,
    mtproto::AuthDcOption& selected) {
    selected = {};
    for (const bool media_only : {true, false}) {
        for (const mtproto::AuthDcOption& endpoint : endpoints) {
            if (!usable_dc_endpoint(endpoint, dc_id) ||
                endpoint.media_only != media_only) {
                continue;
            }
            if (selected.address.empty() ||
                (endpoint.port == client_config::kDefaultPort &&
                 selected.port != client_config::kDefaultPort)) {
                selected = endpoint;
            }
        }
        if (!selected.address.empty()) return true;
    }
    return false;
}

std::string media_session_path(const std::string& state_path,
                               std::int64_t user_id,
                               std::int32_t dc_id) {
    return state_path + ".media-u" + std::to_string(user_id) + "-dc" +
           std::to_string(dc_id) + ".tgs";
}

std::int32_t parse_migrate_dc(const std::string& detail) {
    constexpr const char* kPrefix = "FILE_MIGRATE_";
    constexpr std::size_t kPrefixLength = 13;
    if (detail.compare(0, kPrefixLength, kPrefix) != 0) return 0;
    std::int32_t dc_id = 0;
    for (std::size_t index = kPrefixLength; index < detail.size(); ++index) {
        const char digit = detail[index];
        if (digit < '0' || digit > '9') return 0;
        dc_id = dc_id * 10 + (digit - '0');
        if (dc_id > 100) return 0;
    }
    return dc_id;
}

void append_auth_debug(std::string& output, const std::string& value) {
    if (value.empty()) return;
    if (!output.empty()) output += " | ";
    output += value;
}

std::string message_time(const mtproto::ApiMessage& message) {
    if (message.timestamp == 0) {
        return "";
    }
    const std::time_t timestamp =
        static_cast<std::time_t>(message.timestamp);
    const std::tm* local_time = std::localtime(&timestamp);
    if (local_time == nullptr) {
        return "";
    }
    char value[6] = {};
    return std::strftime(value, sizeof(value), "%H:%M", local_time) == 0
               ? ""
               : std::string(value);
}

// Chat-list recency the way Telegram shows it: time today, weekday within
// the last week, day and month this year, otherwise a short date.
std::string dialog_time(std::int64_t timestamp, std::time_t now) {
    if (timestamp <= 0) return "";
    const std::time_t stamp = static_cast<std::time_t>(timestamp);
    const std::tm* local = std::localtime(&stamp);
    if (local == nullptr) return "";
    const std::tm when = *local;
    const std::tm* today_ptr = std::localtime(&now);
    if (today_ptr == nullptr) return "";
    const std::tm today = *today_ptr;
    char value[16] = {};
    const char* format = "%H:%M";
    const bool same_day = when.tm_year == today.tm_year && when.tm_yday == today.tm_yday;
    if (!same_day && stamp < now) {
        if (now - stamp < 6 * 86400)
            format = "%a";
        else if (when.tm_year == today.tm_year)
            format = "%d %b";
        else
            format = "%d.%m.%y";
    }
    if (std::strftime(value, sizeof(value), format, &when) == 0) return "";
    std::string text(value);
    if (format[1] == 'd' && format[2] == ' ' && text.size() > 1 && text[0] == '0') text.erase(0, 1);
    return text;
}
std::string dialog_time(const mtproto::ApiMessage& message) {
    return dialog_time(message.timestamp, std::time(nullptr));
}

std::string current_sync_label() {
    const std::time_t now = std::time(nullptr);
    const std::tm* local_time = std::localtime(&now);
    if (local_time == nullptr) return {};
    char value[24] = {};
    return std::strftime(value, sizeof(value), "%d %b %H:%M", local_time) == 0
               ? std::string{}
               : std::string(value);
}

}  // namespace

AppController::AppController(std::string session_path, std::string state_path)
    : session_path_(std::move(session_path)), state_path_(std::move(state_path)),
      flood_wait_path_(state_path_ + ".flood"),
      diagnostics_path_(state_path_ + ".errors.log"),
      cache_path_(state_path_ + ".dialogs"),
      outbox_path_(state_path_ + ".outbox"),
      model_(make_initial_model()) {}

AppController::~AppController() {
    drain_runtime_checkpoints();
    cancel_media_completion(true);
    drain_cache_writer();
    cancel_attachment_preparation();
    stop_native_login_thread();
    stop_media_key_thread();
}

void AppController::initialize() {
    suspended_ = false;
    reset_sponsored();
    next_privacy_check_us_ = 0;
    privacy_cache_retry_ = false;
    privacy_scan_all_media_ = false;
    privacy_media_cleanup_paths_.clear();
    privacy_expired_messages_.clear();
    cancel_cache_continuations();
    drain_runtime_checkpoints();
    cancel_media_completion(true);
    drain_cache_writer();
    cancel_attachment_preparation();
    cancel_attachment_verification();
    stop_native_login_thread();
    stop_media_key_thread();
    if (media_connection_) {
        media_connection_->close();
        media_connection_.reset();
    }
    media_viewport_account_ = 0; media_viewport_dialog_ = 0; media_viewport_topic_ = 0;
    media_viewport_ids_.clear(); ++media_work_revision_;
    storage_stats_requested_ = false;
    model_ = make_initial_model();
    reset_notifications(true);
    storage_stat_files_.clear();
    storage_stat_cursor_ = 0;
    for (auto& bytes : storage_stat_bytes_) bytes = 0;
    storage_stats_dirty_ = false;
    drain_cache_writer();
    durable_update_state_ = {}; durable_channel_states_.clear(); durable_has_update_state_ = false;
    durable_cache_account_ = 0; durable_read_watermarks_.clear();
    session_ = {};
    media_session_ = {};
    media_runtime_state_ = {};
    auth_previous_session_ = {};
    contacts_.clear();
    recent_dialog_peers_.clear();
    archived_dialog_peers_.clear();
    recent_pinned_peers_.clear();
    archived_pinned_peers_.clear();
    recent_dialog_user_ids_.clear();
    top_peer_user_ids_.clear();
    recent_stickers_.clear();
    recent_stickers_hash_ = 0;
    faved_stickers_.clear();
    faved_stickers_hash_ = 0;
    installed_sticker_packs_.clear();
    installed_sticker_packs_hash_ = 0;
    installed_custom_emoji_packs_.clear();
    installed_custom_emoji_packs_hash_ = 0;
    opened_sticker_pack_ = {};
    opened_sticker_pack_stickers_.clear();
    opened_sticker_pack_custom_emoji_ = false;
    queued_sticker_pack_ = {};
    queued_sticker_pack_custom_emoji_ = false;
    custom_emoji_documents_.clear();
    custom_emoji_unavailable_ids_.clear();
    custom_emoji_thumbnail_unavailable_ids_.clear();
    custom_emoji_animation_unavailable_ids_.clear();
    pending_custom_emoji_ids_.clear();
    contact_search_peers_.clear();
    histories_.assign(1, {});
    history_loaded_.assign(1, false);
    history_complete_.assign(1, false);
    unread_counts_.assign(1, 0);
    dialog_previews_.assign(1, {});
    read_inbox_max_ids_.assign(1, 0);
    server_read_inbox_max_ids_.assign(1, 0);
    read_outbox_max_ids_.assign(1, 0);
    read_report_due_us_.assign(1, 0);
    visible_history_indices_.clear();
    pending_history_.clear();
    history_live_changes_ = {};
    forum_topics_.clear();
    forum_topic_histories_.clear();
    pending_topic_history_.clear();
    topic_history_live_changes_ = {};
    history_view_peer_ = {};
    history_view_topic_id_ = 0;
    history_view_anchor_id_ = 0;
    history_replace_window_ = false;
    topic_history_replace_window_ = false;
    pending_send_ = {};
    pending_send_commit_pending_ = false;
    pending_send_commit_retry_us_ = 0;
    queued_sends_.clear();
    preparing_random_id_ = 0;
    preparation_reported_percent_ = -1;
    verifying_random_id_ = 0;
    verification_reported_percent_ = -1;
    cancel_media_completion(true);
    pending_media_ = {};
    media_transport_phase_ = MediaTransportPhase::Idle;
    media_target_dc_id_ = 0;
    media_transfer_address_.clear();
    media_transfer_port_ = 0;
    media_exported_authorization_ = {};
    media_request_body_.clear();
    media_api_initialized_ = false;
    media_reauth_attempted_ = false;
    media_migrate_attempted_ = false;
    requested_media_ = {};
    media_failures_.clear();
    contacts_request_id_ = 0;
    contact_search_request_id_ = 0;
    contact_search_due_us_ = 0;
    contact_search_pending_query_.clear();
    contact_search_in_flight_query_.clear();
    dialogs_request_id_ = 0;
    dialog_pin_request_id_ = 0;
    pending_dialog_pin_ = {};
    top_peers_request_id_ = 0;
    recent_stickers_request_id_ = 0;
    faved_stickers_request_id_ = 0;
    sticker_packs_request_id_ = 0;
    custom_emoji_packs_request_id_ = 0;
    sticker_pack_request_id_ = 0;
    queued_sticker_pack_ = {};
    queued_sticker_pack_custom_emoji_ = false;
    sticker_favorite_request_id_ = 0;
    custom_emoji_request_id_ = 0;
    pending_custom_emoji_ids_.clear();
    history_request_id_ = 0;
    forum_topics_request_id_ = 0;
    topic_history_request_id_ = 0;
    forum_topics_loading_ = false;
    forum_topics_loading_more_ = false;
    topic_history_loading_ = false;
    forum_topics_loading_peer_ = {};
    topic_history_loading_peer_ = {};
    topic_history_loading_id_ = 0;
    pending_topic_history_.clear();
    send_request_id_ = 0;
    upload_request_id_ = 0;
    read_request_id_ = 0;
    active_read_peer_ = {};
    active_read_max_id_ = 0;
    active_read_topic_id_ = 0;
    read_retry_attempt_ = 0;
    updates_request_id_ = 0;
    channel_updates_request_id_ = 0;
    media_request_id_ = 0;
    media_config_request_id_ = 0;
    media_export_request_id_ = 0;
    media_import_request_id_ = 0;
    auth_request_id_ = 0;
    logout_request_id_ = 0;
    account_name_.clear();
    account_phone_.clear();
    last_sync_.clear();
    auth_phone_.clear();
    auth_phone_code_hash_.clear();
    auth_password_ = {};
    auth_dc_options_.clear();
    media_dc_options_.clear();
    auth_qr_import_token_.clear();
    auth_password_retry_notice_ = false;
    auth_mode_ = false;
    auth_from_revoked_ = false;
    auth_phone_submit_pending_ = false;
    auth_wait_until_us_ = 0;
    next_reconnect_us_ = 0;
    next_dialog_sync_us_ = 0;
    next_update_sync_us_ = 0;
    next_channel_update_sync_us_ = 0;
    reconnect_attempt_ = 0;
    dialog_sync_retry_attempt_ = 0;
    update_sync_retry_attempt_ = 0;
    channel_update_sync_retry_attempt_ = 0;
    loading_peer_ = {};
    active_forum_peer_ = {};
    forum_topics_loading_peer_ = {};
    topic_history_loading_peer_ = {};
    active_topic_id_ = 0;
    topic_history_loading_id_ = 0;
    forum_topics_offset_date_ = 0;
    forum_topics_offset_id_ = 0;
    forum_topics_offset_topic_ = 0;
    forum_topics_confirmed_ = 0;
    topic_history_offset_id_ = 0;
    topic_history_anchor_id_ = 0;
    history_offset_id_ = 0;
    history_anchor_id_ = 0;
    dialogs_offset_date_ = 0;
    dialogs_offset_id_ = 0;
    dialogs_offset_peer_ = {};
    dialogs_server_items_seen_ = 0;
    dialogs_confirmed_peers_ = 0;
    archive_offset_date_ = 0;
    archive_offset_id_ = 0;
    archive_offset_peer_ = {};
    archive_server_items_seen_ = 0;
    archive_confirmed_peers_ = 0;
    dialogs_live_promotions_.clear();
    dialogs_live_pin_updates_.clear();
    dialogs_live_deletions_.clear();
    dialogs_live_message_flags_.clear();
    dialogs_live_hidden_peers_.clear();
    history_prepend_ = false;
    topic_history_prepend_ = false;
    topic_history_requires_single_record_ = false;
    forum_topics_loading_ = false;
    forum_topics_loading_more_ = false;
    topic_history_loading_ = false;
    history_refresh_wanted_ = false;
    refresh_after_updates_ = false;
    force_dialog_refresh_after_updates_ = false;
    refresh_open_history_after_dialogs_ = false;
    difference_waiting_for_dialogs_ = false;
    difference_dialogs_reconciled_ = false;
    channel_difference_waiting_for_dialogs_ = 0;
    channel_difference_dialogs_reconciled_ = 0;
    last_update_refresh_us_ = 0;
    update_state_ = {};
    channel_update_states_.clear();
    channel_available_ranges_.clear();
    pending_channel_update_sync_.clear();
    active_channel_update_sync_id_ = 0;
    update_sync_phase_ = UpdateSyncPhase::Idle;
    has_update_state_ = false;
    update_sync_again_ = false;
    flood_wait_until_us_ = 0;
    unavailable_contacts_ = 0;
    history_requires_single_record_ = false;
    api_initialized_ = false;
    contacts_loading_ = false;
    dialogs_loading_ = false;
    dialogs_loading_more_ = false;
    dialogs_loading_folder_id_ = 0;
    dialogs_reconciliation_request_ = false;
    dialogs_more_available_ = false;
    archive_more_available_ = false;
    archive_refresh_wanted_ = false;
    top_peers_loading_ = false;
    recent_stickers_loading_ = false;
    faved_stickers_loading_ = false;
    sticker_packs_loading_ = false;
    custom_emoji_packs_loading_ = false;
    opened_sticker_pack_loading_ = false;
    custom_emoji_loading_ = false;
    custom_emoji_revision_ = 0;
    history_loading_ = false;
    contacts_synced_ = false;
    clock_skew_recovery_attempts_ = 0;
    exit_requested_ = false;
    std::string flood_error;
    if (!load_flood_wait(flood_wait_path_, flood_wait_until_us_, flood_error)) {
        // A damaged advisory file must not make the account unusable. The
        // next real FLOOD_WAIT rewrites it atomically with the current value.
        trace("ignored flood-wait state: " + flood_error);
        flood_wait_until_us_ = 0;
    }
    rebuild_model();

    std::string error;
    SessionLoadStatus session_load_status = SessionLoadStatus::Loaded;
    if (!load_session(session_path_, session_, error,
                      &session_load_status)) {
        // A missing account is a first-run state, not a transport error. The
        // UI enters native QR login with phone/code as its fallback; it must
        // never instruct the user to copy a desktop session as a substitute.
        model_.connected = false;
        model_.can_compose = false;
        const bool native_login_configured =
            client_config::credentials_configured();
        if (native_login_configured) {
            // First run immediately begins the normal client login. Network
            // bootstrap is asynchronous, so the frame loop remains live.
            (void)begin_native_login();
        } else {
            model_.phase = AppPhase::SessionUnavailable;
            model_.status = "Login unavailable";
            model_.detail = "This build has no Telegram API configuration";
        }
        return;
    }
    if (session_load_status == SessionLoadStatus::RecoveredBackup) {
        trace("restored Telegram account from the previous complete save");
    }
    if (!load_pending_send(error)) {
        // Keep the account and cached history readable, but fail closed for
        // sending. The damaged generations remain on SD for recovery and a
        // new message cannot overwrite them.
        trace("preserved unreadable pending outbox: " + error);
    }
    // Read the authenticated clock hint before any offline TTL projection.
    mtproto::SessionState clock_state;
    if (mtproto::load_session_state(state_path_,
            mtproto::derive_auth_key_id(session_.auth_key), clock_state, error) ==
        mtproto::SessionStateLoadStatus::Loaded)
        runtime_state_.time_offset_seconds = clock_state.time_offset_seconds;
    else runtime_state_.time_offset_seconds = 0;
    if (!load_dialog_cache(error)) {
        trace("ignored dialog cache: " + error);
    }
    // Retry orphan cleanup even if an earlier privacy checkpoint lost every
    // cache generation while SD unlink was temporarily unavailable.
    privacy_scan_all_media_ = true;
    rebuild_model();
    // On 3DS `make_session_id` uses PS_GenerateRandomBytes. The PS service
    // must be live before a first-launch runtime-state file can be created;
    // otherwise the zero-initialized SessionState reaches Connection::start.
    std::string network_error;
    if (!network_.initialize(network_error)) {
        set_error("Network offline", network_error);
        schedule_reconnect("network runtime initialization failed");
        return;
    }
    if (!initialize_session_state(error)) {
        set_error("Session unavailable", error);
        return;
    }
    if (!start_connection()) {
        schedule_reconnect("initial transport start failed");
    }
}

void AppController::reconcile_presence_context() {
    if(presence_account_!=session_.user_id||presence_generation_!=connection_generation_) {
        presence_.reset(); model_.active_presence.clear();
        presence_account_=session_.user_id;presence_generation_=connection_generation_;
        next_presence_refresh_us_=0;
    }
}
void AppController::refresh_presence(bool force) {
    reconcile_presence_context();
    if(!connection_||connection_->phase()!=mtproto::ConnectionPhase::Open||
       model_.cached_read_only||model_.phase==AppPhase::NetworkUnavailable||
       model_.phase==AppPhase::Error||model_.phase==AppPhase::SessionRevoked) {
        presence_.reset();model_.active_presence.clear();return;
    }
    if(!model_.chat_open||model_.selected_dialog>=model_.dialogs.size()) {
        model_.active_presence.clear();return;
    }
    const auto now = platform::monotonic_time_microseconds();
    if (!force && now < next_presence_refresh_us_) return;
    next_presence_refresh_us_ = now + 250000;
    const auto peer=peer_ref_for(peer_for_dialog(model_.selected_dialog));
    model_.active_presence=peer.type==mtproto::ApiPeerType::User&&peer.id==session_.user_id?std::string{}:
        presence_.describe(peer,model_.active_topic_id,platform::monotonic_time_microseconds(),
                           platform::unix_time_microseconds()/1000000+runtime_state_.time_offset_seconds);
}

void AppController::pump() {
    if (purge_message_privacy()) rebuild_model();
    // A hint that did not fit is dropped silently by design; a dropped hint
    // nobody can see is invisible loss. render records them, this copies each
    // new one into the on-card log so it can be read without a console in
    // hand - the debug screen needs an L+R chord and a pair of eyes.
    {
        const auto& dropped = ui::hint_diagnostics::entries();
        while (logged_dropped_hints_ < dropped.size()) {
            log_diagnostic("hint-dropped", dropped[logged_dropped_hints_]);
            ++logged_dropped_hints_;
        }
    }
    if (suspended_) return;
    pump_calls();
    reconcile_outgoing_context();
    reconcile_cloud_context();
    refresh_presence(false);
    platform::ScopedSlowTrace pump_trace("controller");
    pump_storage_stats();
    poll_native_login();
    poll_media_key_exchange();
    pump_attachment_preparation();
    pump_attachment_verification();
    if (pending_send_commit_pending_) continue_pending_queue();
    poll_cache_writer();
    pump_runtime_checkpoints();
    pump_media_completion();
    retry_read_cache();
    if (model_.phase == AppPhase::AuthQr && model_.auth_qr_expires > 0 &&
        platform::unix_time_microseconds() / 1000000LL >=
            model_.auth_qr_expires) {
        // A code lives ~30 s; asking for the next one is what every desktop
        // client does, and leaving it to a button press made the screen look
        // frozen.
        model_.phase = AppPhase::AuthQrExpired;
        model_.status = "Code expired";
        model_.detail = "Getting a new code";
        auth_qr_auto_refresh_us_ = platform::monotonic_time_microseconds();
    }
    pump_auth_watchdog();
    maybe_retry_login();
    if (!connection_) {
        maybe_reconnect();
    }
    if (!connection_) {
        pump_media_connection();
        return;
    }

    const std::uint64_t connection_generation = connection_generation_;
    {
        platform::ScopedSlowTrace trace("transport");
        connection_->pump();
    }
    const bool state_changed = connection_->take_state_changed();

    const auto event_deadline = platform::monotonic_time_microseconds() + 2000;
    mtproto::ConnectionEvent event;
    for (unsigned processed = 0; processed < 4 && connection_->pop_event(event); ++processed) {
        platform::ScopedSlowTrace trace("connection-event");
        const char* event_stage = "event/service";
        if (event.type == mtproto::ConnectionEventType::RpcResult) {
            event_stage = event.value == updates_request_id_ ? "event/updates" :
                event.value == channel_updates_request_id_ ? "event/channel-updates" :
                event.value == dialogs_request_id_ ? "event/dialogs" :
                event.value == history_request_id_ ? "event/history" : "event/rpc-other";
        } else if (event.type == mtproto::ConnectionEventType::IncomingMessage) event_stage = "event/push";
        else if (event.type == mtproto::ConnectionEventType::RpcError) event_stage = "event/rpc-error";
        else if (event.type == mtproto::ConnectionEventType::Error ||
                 event.type == mtproto::ConnectionEventType::Closed) event_stage = "event/transport-error";
        platform::ScopedSlowTrace event_trace(event_stage);
        handle_connection_event(event);
        if (connection_generation_ != connection_generation) return;
        if (platform::monotonic_time_microseconds() >= event_deadline) break;
    }
    model_batching_ = true;
    pump_media_connection();
    model_batching_ = false;
    if (model_rebuild_pending_) rebuild_model();
    maybe_retry_dialog_sync();
    maybe_retry_update_sync();
    maybe_retry_channel_update_sync();
    maybe_send_read_report();
    maybe_send_notify_query();
    pump_cloud_drafts();
    pump_sponsored();
    pump_outgoing_status(platform::monotonic_time_microseconds());
    maybe_refresh_after_updates();
    if (model_.archive_open && archive_refresh_wanted_ &&
        !dialogs_loading_) {
        (void)begin_dialogs_load(false, 1);
    }
    maybe_begin_contact_search();
    maybe_load_visible_custom_emojis();
    // Finish establishing a new DC session before preempting its download.
    // Resetting during DH exchange strands the still-running key worker and
    // makes the next media request fail or repeat the expensive handshake.
    if(pending_media_.active && pending_media_.kind==MediaRequestKind::Avatar &&
       media_transport_phase_==MediaTransportPhase::Ready &&
       (requested_media_.active || !current_avatar_request(pending_media_.avatar)))
        reset_media_transport(true);
    maybe_request_media();
    continue_pending_queue();
    maybe_request_avatar();

    if (state_changed) {
        std::string error;
        if (!request_runtime_checkpoint(error)) {
            model_.detail = error;
        }
    }
}


void AppController::dispatch(const ui::UiAction& action) {
    switch (action.type) {
        case ui::UiActionType::ViewSponsoredMessage:
        case ui::UiActionType::ClickSponsoredMessage:
        case ui::UiActionType::ReportSponsoredMessage:
        case ui::UiActionType::OpenSponsoredLink:
        case ui::UiActionType::LoadSponsoredMedia:
            dispatch_sponsored(action);
            return;
        case ui::UiActionType::StartCall:
        case ui::UiActionType::AcceptCall:
        case ui::UiActionType::HangupCall:
        case ui::UiActionType::MuteCall:
        case ui::UiActionType::CloseCall:
            dispatch_call(action); return;
        case ui::UiActionType::LoadAvatar: {
            const ui::AvatarDownloadRequest request{{action.account_id,action.dialog_id,action.document_id},action.avatar_ticket};
            if(action.account_id==session_.user_id&&ui::avatar_download_requested(request))requested_avatar_=request;
            else ui::complete_avatar_download(request,{});
            return;
        }
        case ui::UiActionType::SetMediaViewport:
            set_media_viewport(action); return;
        case ui::UiActionType::RequestStorageStats:
            if (action.account_id == session_.user_id) {
                storage_stats_requested_ = true; storage_stats_dirty_ = true;
            }
            return;
        case ui::UiActionType::UserActivity:
            dispatch_activity(action); return;
        case ui::UiActionType::ReadMediaContents:
            dispatch_content_receipt(action); return;
        case ui::UiActionType::BeginDraft:
        case ui::UiActionType::UpdateDraft:
        case ui::UiActionType::EndDraft:
        case ui::UiActionType::ResolveDraft:
            dispatch_cloud_draft(action); return;
        case ui::UiActionType::None:
            return;
        case ui::UiActionType::PreviewSticker:
            if(action.account_id==session_.user_id) {
                preview_sticker_account_=action.account_id;
                preview_sticker_id_=action.document_id;
                ++media_work_revision_;
            }
            return;
        case ui::UiActionType::Exit:
            // A content-related RPC advances the MTProto sequence and message
            // id before the next pump cycle. Persist that state before the
            // user can close the socket, otherwise an immediate exit after a
            // send can resurrect a stale transport cache on the next launch.
            exit_requested_ = true;
            shutdown();
            return;
        case ui::UiActionType::Reconnect:
            retry_connection();
            return;
        case ui::UiActionType::StartLogin:
            login_retry_attempt_ = 0;
            next_login_retry_us_ = 0;
            (void)begin_native_login();
            return;
        case ui::UiActionType::RefreshLoginQr:
            login_retry_attempt_ = 0;
            next_login_retry_us_ = 0;
            if (!auth_mode_ || !connection_ ||
                connection_->phase() != mtproto::ConnectionPhase::Open) {
                (void)begin_native_login();
            } else {
                (void)request_login_qr();
            }
            return;
        case ui::UiActionType::UsePhoneLogin:
            use_phone_login();
            return;
        case ui::UiActionType::ReadCachedChats:
            if (model_.phase == AppPhase::SessionRevoked &&
                !model_.dialogs.empty()) {
                model_.cached_read_only = true;
                model_.status = "Saved chats";
                model_.detail = "Read-only until you sign in again";
            }
            return;
        case ui::UiActionType::SubmitLogin:
            (void)submit_login_input(action.draft);
            return;
        case ui::UiActionType::CancelLogin:
            cancel_native_login();
            return;
        case ui::UiActionType::ClearCachedHistory:
            (void)clear_cached_history();
            return;
        case ui::UiActionType::SetHistoryRetention:
            apply_history_retention(action.value);
            return;
        case ui::UiActionType::ResolveUsername:
            // The name travels in `draft`; it is not a message and has no
            // dialog, so none of the history contract applies.
            (void)begin_resolve_username(action.draft);
            return;
        case ui::UiActionType::LoadAvailableReactions:
            (void)begin_available_reactions_load();
            return;
        case ui::UiActionType::LoadDialogFilters:
            (void)begin_dialog_filters_load();
            return;
        case ui::UiActionType::DeleteChat:
            // Named by index **and** id, because the list reorders as messages
            // arrive and deleting the wrong conversation cannot be undone.
            if (action.dialog_index >= model_.dialogs.size() ||
                model_.dialogs[action.dialog_index].id != action.dialog_id) {
                return;
            }
            (void)begin_delete_chat(action.dialog_index, action.value != 0);
            return;
        case ui::UiActionType::TranscribeAudio:
            // Names a message in the open conversation, so the whole history
            // contract applies — an unfilled field here is a silent discard.
            if (!history_action_matches(action)) return;
            (void)begin_transcribe_audio(action.value);
            return;
        case ui::UiActionType::Logout:
            (void)begin_logout();
            return;
        case ui::UiActionType::SetDialogSection:
            if (model_.chat_open || model_.forum_open || action.value < 0 ||
                action.value > static_cast<int>(DialogSection::Channels)) return;
            model_.dialog_section = static_cast<DialogSection>(action.value);
            rebuild_model();
            maybe_load_more_dialogs();
            return;
        case ui::UiActionType::SelectPrevious:
            if (!model_.dialogs.empty()) {
                model_.selected_dialog = model_.selected_dialog == 0
                                             ? 0
                                             : model_.selected_dialog - 1;
            }
            return;
        case ui::UiActionType::SelectNext:
            if (!model_.dialogs.empty()) {
                model_.selected_dialog = std::min(
                    model_.selected_dialog + 1, model_.dialogs.size() - 1);
                maybe_load_more_dialogs();
            }
            return;
        case ui::UiActionType::SelectPagePrevious:
            if (!model_.dialogs.empty()) {
                model_.selected_dialog =
                    model_.selected_dialog > kContactPageStep
                        ? model_.selected_dialog - kContactPageStep
                        : 0;
            }
            return;
        case ui::UiActionType::SelectPageNext:
            if (!model_.dialogs.empty()) {
                const std::size_t last = model_.dialogs.size() - 1;
                model_.selected_dialog = std::min(
                    model_.selected_dialog + kContactPageStep, last);
                maybe_load_more_dialogs();
            }
            return;
        case ui::UiActionType::OpenDialog:
            reset_message_tools();
            if (!model_.dialogs.empty()) {
                if (model_.dialogs[model_.selected_dialog].kind ==
                    DialogKind::Folder) {
                    open_archive();
                    return;
                }
                if (model_.dialogs[model_.selected_dialog].forum) {
                    promote_search_result(model_.selected_dialog);
                    open_forum(model_.selected_dialog);
                    return;
                }
                if (model_.phase == AppPhase::SessionRevoked &&
                    model_.cached_read_only) {
                    model_.chat_open = true;
                    rebuild_model();
                    model_.phase = AppPhase::SessionRevoked;
                    model_.status = "Saved chat";
                    model_.detail = "Read-only until you sign in again";
                } else {
                    promote_search_result(model_.selected_dialog);
                    (void)begin_history_load(model_.selected_dialog, false);
                    const mtproto::ApiInputPeer peer =
                        peer_for_dialog(model_.selected_dialog);
                    if (peer.kind == mtproto::ApiPeerKind::Channel &&
                        channel_update_state(peer.user_id)) {
                        schedule_channel_update_sync(
                            peer.user_id, "opened channel", true);
                    }
                }
            }
            return;
        case ui::UiActionType::OpenDialogAt:
            reset_message_tools();
            if (action.dialog_index < model_.dialogs.size()) {
                model_.selected_dialog = action.dialog_index;
                if (model_.dialogs[action.dialog_index].kind ==
                    DialogKind::Folder) {
                    open_archive();
                    return;
                }
                if (model_.dialogs[action.dialog_index].forum) {
                    promote_search_result(action.dialog_index);
                    open_forum(action.dialog_index);
                    return;
                }
                if (model_.phase == AppPhase::SessionRevoked &&
                    model_.cached_read_only) {
                    model_.chat_open = true;
                    rebuild_model();
                    model_.phase = AppPhase::SessionRevoked;
                    model_.status = "Saved chat";
                    model_.detail = "Read-only until you sign in again";
                } else {
                    promote_search_result(action.dialog_index);
                    (void)begin_history_load(action.dialog_index, false);
                    const mtproto::ApiInputPeer peer =
                        peer_for_dialog(model_.selected_dialog);
                    if (peer.kind == mtproto::ApiPeerKind::Channel &&
                        channel_update_state(peer.user_id)) {
                        schedule_channel_update_sync(
                            peer.user_id, "opened channel", true);
                    }
                }
            }
            return;
        case ui::UiActionType::SelectForumTopicPrevious:
            if (model_.forum_open && !model_.forum_topics.empty()) {
                model_.selected_forum_topic =
                    model_.selected_forum_topic == 0
                        ? 0
                        : model_.selected_forum_topic - 1;
            }
            return;
        case ui::UiActionType::SelectForumTopicNext:
            if (model_.forum_open && !model_.forum_topics.empty()) {
                model_.selected_forum_topic = std::min(
                    model_.selected_forum_topic + 1,
                    model_.forum_topics.size() - 1);
                if (model_.forum_more_available && !forum_topics_loading_ &&
                    model_.forum_topics.size() -
                            model_.selected_forum_topic <=
                        kForumTopicPrefetchRows) {
                    (void)begin_forum_topics_load(true);
                }
            }
            return;
        case ui::UiActionType::SelectForumTopicPagePrevious:
            if (model_.forum_open && !model_.forum_topics.empty()) {
                model_.selected_forum_topic =
                    model_.selected_forum_topic > kContactPageStep
                        ? model_.selected_forum_topic - kContactPageStep
                        : 0;
            }
            return;
        case ui::UiActionType::SelectForumTopicPageNext:
            if (model_.forum_open && !model_.forum_topics.empty()) {
                model_.selected_forum_topic = std::min(
                    model_.selected_forum_topic + kContactPageStep,
                    model_.forum_topics.size() - 1);
                if (model_.forum_more_available && !forum_topics_loading_) {
                    (void)begin_forum_topics_load(true);
                }
            }
            return;
        case ui::UiActionType::OpenForumTopic:
            (void)begin_forum_topic_history_load(
                model_.selected_forum_topic);
            return;
        case ui::UiActionType::BackToForumTopics:
            reset_message_tools();
            model_.chat_open = false;
            active_topic_id_ = 0;
            model_.active_topic_id = 0;
            model_.active_topic_title.clear();
            rebuild_model();
            return;
        case ui::UiActionType::LoadMoreForumTopics:
            (void)begin_forum_topics_load(true);
            return;
        case ui::UiActionType::ToggleDialogPin:
            (void)toggle_dialog_pin(action.dialog_index);
            return;
        case ui::UiActionType::BackToDialogs:
            reset_message_tools();
            if (model_.forum_open) {
                close_forum();
                return;
            }
            queue_read_report(
                history_index_for_dialog(model_.selected_dialog), true);
            maybe_send_read_report();
            model_.chat_open = false;
            rebuild_model();
            return;
        case ui::UiActionType::BackToInbox:
            reset_message_tools();
            close_archive();
            return;
        case ui::UiActionType::OpenArchive:
            // Same work `OpenDialogAt` does when it lands on the archive's
            // row, without requiring that row to be in the list — it is there
            // only while the section is "All".
            if (model_.archive_open) return;
            reset_message_tools();
            // The section goes back to everything **here**, as part of opening
            // the archive, rather than as a separate action queued before it.
            // Queued first it ran `maybe_load_more_dialogs`, which can send a
            // page request for the inbox — and a page is fetched with
            // `exclude_pinned`, because pinned dialogs arrive only on the
            // first page. That request then held the one dialogs slot, the
            // archive's own load was refused, and the inbox ordering was left
            // rebuilt from a page that had no pinned chats in it.
            model_.dialog_section = DialogSection::All;
            open_archive();
            return;
        case ui::UiActionType::LoadOlderMessages:
            if (model_.phase == AppPhase::SessionRevoked) {
                model_.status = "Saved history only";
                model_.detail = "Sign in again to load earlier messages";
            } else {
                if (model_.forum_open && active_topic_id_ > 0) {
                    (void)begin_older_forum_topic_history_load();
                } else {
                    (void)begin_older_history_load();
                }
            }
            return;
        case ui::UiActionType::SetHistoryAnchor: {
            if (!history_action_matches(action) || action.value < 0) return;
            mtproto::ApiInputPeer peer;
            const std::vector<mtproto::ApiMessage>* history = nullptr;
            if (!selected_compose_context(action.topic_id, peer, history)) {
                // Read-only channels still have a normal history context.
                peer = model_.forum_open ? active_forum_peer_
                                        : peer_for_dialog(model_.selected_dialog);
                const auto* topic = model_.forum_open
                    ? forum_topic_history(peer, active_topic_id_, false) : nullptr;
                const std::size_t index = history_index_for_dialog(model_.selected_dialog);
                history = topic ? &topic->messages
                    : (!model_.forum_open && index < histories_.size() ? &histories_[index] : nullptr);
            }
            if (!history || (action.value > 0 && std::none_of(history->begin(), history->end(),
                [&action](const mtproto::ApiMessage& message) { return message.id == action.value; }))) return;
            history_view_peer_ = peer;
            history_view_topic_id_ = action.topic_id;
            history_view_anchor_id_ = action.value;
            return;
        }
        case ui::UiActionType::LoadLatestMessages:
            if (!history_action_matches(action)) return;
            history_view_anchor_id_ = 0;
            if (model_.forum_open) {
                topic_history_request_id_ = 0;
                topic_history_loading_ = false;
                pending_topic_history_.clear();
                topic_history_live_changes_ = {};
                (void)begin_forum_topic_history_load(model_.selected_forum_topic);
                topic_history_replace_window_ = true;
            } else {
                invalidate_history_load();
                (void)begin_history_load(model_.selected_dialog, false);
                history_replace_window_ = true;
            }
            return;
        case ui::UiActionType::MarkVisibleRead:
            mark_visible_read(action);
            return;
        case ui::UiActionType::LoadPeerProfile:
        case ui::UiActionType::ClearPeerProfile:
        case ui::UiActionType::SearchMessages:
        case ui::UiActionType::LoadMoreMessageSearch:
        case ui::UiActionType::ClearMessageSearch:
        case ui::UiActionType::JumpToMessage:
        case ui::UiActionType::VoteInPoll:
        case ui::UiActionType::ActivateBotButton:
            dispatch_message_tool(action);
            return;
        case ui::UiActionType::Compose:
            (void)send_message_to_selected(action.draft, action.entities,
                                           action.reply_to_message_id,
                                           action.topic_id);
            return;
        case ui::UiActionType::ComposeAttachment:
            (void)send_attachment_to_selected(
                action.path, static_cast<MediaKind>(action.value),
                action.draft, action.entities, action.reply_to_message_id,
                action.topic_id);
            return;
        case ui::UiActionType::ComposeVoice:
            (void)send_voice_to_selected(
                action.path, action.media_duration, action.media_waveform,
                action.media_checksum, action.reply_to_message_id,
                action.topic_id);
            return;
        case ui::UiActionType::LoadRecentStickers:
            (void)begin_recent_stickers_load(false);
            return;
        case ui::UiActionType::LoadFavedStickers:
            (void)begin_faved_stickers_load(false);
            return;
        case ui::UiActionType::LoadStickerPacks:
            (void)begin_all_stickers_load(false);
            return;
        case ui::UiActionType::LoadCustomEmojiPacks:
            (void)begin_custom_emoji_packs_load(false);
            return;
        case ui::UiActionType::OpenStickerPack:
            (void)begin_sticker_pack_load(
                action.dialog_index,
                action.value == static_cast<std::int32_t>(
                                    StickerPickerTab::CustomEmoji)
                    ? StickerPickerTab::CustomEmoji
                    : StickerPickerTab::Packs,
                false);
            return;
        case ui::UiActionType::ComposeSticker:
            (void)send_sticker_to_selected(
                action.dialog_index,
                action.value == static_cast<std::int32_t>(
                                    StickerPickerTab::Favorites)
                    ? StickerPickerTab::Favorites
                    : (action.value == static_cast<std::int32_t>(
                                          StickerPickerTab::Packs)
                           ? StickerPickerTab::Packs
                           : StickerPickerTab::Recent),
                action.reply_to_message_id, action.topic_id);
            return;
        case ui::UiActionType::ToggleStickerFavorite:
            (void)toggle_sticker_favorite(
                action.dialog_index,
                action.value == static_cast<std::int32_t>(
                                    StickerPickerTab::Favorites)
                    ? StickerPickerTab::Favorites
                    : (action.value == static_cast<std::int32_t>(
                                          StickerPickerTab::Packs)
                           ? StickerPickerTab::Packs
                           : StickerPickerTab::Recent));
            return;
        case ui::UiActionType::DownloadMedia:
            (void)request_media_download(action.dialog_index,
                                         action.value != 0);
            return;
        case ui::UiActionType::RetryMessage: {
            PendingSend* pending =
                pending_send_for_message(action.dialog_index);
            if (pending == &pending_send_ &&
                pending->state != MessageState::Sending) {
                if (pending_send_commit_pending_) {
                    pending_send_commit_retry_us_ = 0;
                    continue_pending_queue();
                    return;
                }
                if (pending->has_attachment()) {
                    pending->state = MessageState::Queued;
                    pending->error.clear();
                    pending->integrity_verified = false;
                    std::string persist_error;
                    if (!persist_pending_send(persist_error)) {
                        pending->state = MessageState::Failed;
                        pending->error =
                            "Could not save the attachment queue on the SD card";
                        rebuild_model();
                        return;
                    }
                }
                (void)submit_pending_send();
            } else if (pending != nullptr) {
                model_.status = "Message queued";
                model_.detail = "Waiting for the earlier message";
            }
            return;
        }
        case ui::UiActionType::EditMessage:
        case ui::UiActionType::DeleteMessage: {
            // Edit moves the text back into TelegramUi's editor within the
            // same input transaction; delete discards it. Either way the
            // local copy leaves the history, so only a new send can reach
            // Telegram.
            PendingSend* pending =
                pending_send_for_message(action.dialog_index);
            if (pending != nullptr &&
                (pending->state != MessageState::Sending ||
                 (pending->has_attachment() &&
                  pending->uploaded_parts < pending->total_parts))) {
                if (pending == &pending_send_) {
                    upload_request_id_ = 0;
                    if (pending->random_id == preparing_random_id_) {
                        cancel_attachment_preparation();
                    }
                    if (pending->random_id == verifying_random_id_) {
                        cancel_attachment_verification();
                    }
                }
                const std::int64_t random_id = pending->random_id;
                (void)remove_pending_send(random_id);
                rebuild_model();
                continue_pending_queue();
            }
            return;
        }
        case ui::UiActionType::EditConfirmedMessage:
            if (!history_action_matches(action)) return;
            (void)edit_confirmed_message(action.dialog_index, action.value,
                                         action.draft, action.message_entities);
            return;
        case ui::UiActionType::DeleteConfirmedMessage:
            if (!history_action_matches(action)) return;
            (void)delete_confirmed_message(action.dialog_index, action.value);
            return;
        case ui::UiActionType::ForwardConfirmedMessage:
            if (!history_action_matches(action)) return;
            if (action.target_dialog_index >= model_.dialogs.size() ||
                action.target_dialog_id != model_.dialogs[action.target_dialog_index].id) return;
            // `choices` carries the one bit this action has beyond its
            // addresses: a non-empty first element means "hide the sender",
            // which is Telegram's drop_author.
            (void)forward_confirmed_message(
                action.dialog_index, action.value, action.target_dialog_index,
                !action.choices.empty() && action.choices[0] != 0);
            return;
        case ui::UiActionType::ReactToMessage:
            if (!history_action_matches(action)) return;
            (void)react_to_confirmed_message(action.dialog_index, action.value,
                                             action.draft);
            return;
        case ui::UiActionType::FilterContacts:
            reset_message_tools();
            if (model_.contact_filter != action.draft) {
                discard_search_only_contacts();
                model_.contact_filter = action.draft;
                schedule_contact_search(model_.contact_filter);
            }
            model_.chat_open = false;
            model_.selected_dialog = 0;
            rebuild_model();
            // Saved Messages always remains available. Land on the first
            // matching direct contact when a search actually found one.
            if (!model_.contact_filter.empty() && model_.dialogs.size() > 1) {
                model_.selected_dialog = 1;
            }
            return;
        case ui::UiActionType::ClearContactFilter:
            if (!model_.contact_filter.empty()) {
                contact_search_pending_query_.clear();
                contact_search_due_us_ = 0;
                model_.contact_search_loading = false;
                discard_search_only_contacts();
                model_.contact_filter.clear();
                model_.selected_dialog = 0;
                model_.chat_open = false;
                rebuild_model();
            }
            return;
        case ui::UiActionType::AyuSettingsChanged:
            rebuild_model();
            return;
        case ui::UiActionType::Refresh:
            if (suspended_) return;
            if (!auth_mode_ && session_.user_id > 0 &&
                model_.phase != AppPhase::SessionRevoked &&
                (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open)) {
                // Y is one intent, even if presentation still says Ready or
                // Connecting. Do not spend its first press reporting offline.
                retry_connection();
                return;
            }
            if (model_.phase == AppPhase::SessionRevoked) {
                (void)begin_native_login();
                return;
            }
            if (model_.forum_open && model_.chat_open &&
                active_topic_id_ > 0) {
                (void)begin_forum_topic_history_load(
                    model_.selected_forum_topic);
            } else if (model_.forum_open) {
                (void)begin_forum_topics_load(false);
            } else if (model_.chat_open) {
                (void)begin_history_load(model_.selected_dialog, false);
            } else {
                const std::int32_t folder_id = model_.archive_open ? 1 : 0;
                if (folder_id == 0) {
                    next_dialog_sync_us_ = 0;
                    dialog_sync_retry_attempt_ = 0;
                }
                if (!begin_dialogs_load(false, folder_id)) {
                    if (folder_id == 0) {
                        schedule_dialog_sync_retry(
                            "manual dialog refresh did not start");
                    } else {
                        archive_refresh_wanted_ = true;
                        model_.status = "Archive not updated";
                        model_.detail = "Saved archived chats stay available";
                    }
                }
            }
            return;
    }
}

const AppModel& AppController::model() const { return model_; }

bool AppController::should_exit() const { return exit_requested_; }

void AppController::shutdown() {
    stop_calls(true);
    calls_.reset();
    cancel_media_completion(true);
    stop_outgoing_status();
    if (content_dirty_) persist_content_receipts();
    if (attachment_preparation_ && attachment_preparation_->active() &&
        pending_send_.active &&
        pending_send_.random_id == preparing_random_id_) {
        pending_send_.state = MessageState::Queued;
        pending_send_.error = "Attachment preparation paused when the app closed";
        pending_send_.prepared_bytes = 0;
    }
    cancel_attachment_preparation();
    if (pending_send_.active && pending_send_.has_attachment()) {
        pending_send_.integrity_verified = false;
    }
    cancel_attachment_verification();
    stop_native_login_thread();
    stop_media_key_thread();
    for (std::size_t index = 0; index < read_inbox_max_ids_.size(); ++index) {
        if (index < server_read_inbox_max_ids_.size() &&
            read_inbox_max_ids_[index] > server_read_inbox_max_ids_[index]) {
            queue_read_report(index, true);
        }
    }
    for (auto& history : forum_topic_histories_) queue_topic_read_report(history, true);
    maybe_send_read_report(true);
    if (connection_ &&
        connection_->phase() == mtproto::ConnectionPhase::Open) {
        // send_rpc queues bytes; one final non-blocking pump gives a pending
        // receipt a chance to leave the console. It remains unconfirmed in
        // the cache and is safely repeated after restart either way.
        connection_->pump();
    }
    if (upload_request_id_ != 0 && pending_send_.active &&
        pending_send_.state == MessageState::Sending) {
        // saveFilePart is idempotent for the same file_id and part index.
        // Keep the last acknowledged index and repeat only the uncertain part.
        pending_send_.state = MessageState::Queued;
        pending_send_.error = "Upload paused when the app closed";
    } else if (send_request_id_ != 0 && pending_send_.active &&
        pending_send_.state == MessageState::Sending) {
        // A process exit destroys the request/response association. Preserve
        // the logical send and force an explicit history check or retry with
        // the same random_id on the next launch.
        pending_send_.state = MessageState::Unknown;
        pending_send_.error = "Delivery not confirmed after closing";
    }
    if (pending_send_.active) {
        std::string outbox_error;
        if (!persist_pending_send(outbox_error)) {
            trace("could not checkpoint pending outbox: " + outbox_error);
        }
    }
    std::string cache_error;
    if (!save_dialog_cache(cache_error)) {
        trace("could not persist dialog cache: " + cache_error);
    }
    if (media_connection_) {
        if (media_session_.user_id > 0 && media_session_.dc_id > 0 &&
            media_session_.dc_id != session_.dc_id) {
            std::string media_state_error;
            const std::string path = media_session_path(
                state_path_, media_session_.user_id, media_session_.dc_id);
            drain_runtime_checkpoint(media_runtime_checkpoint_);
            if (!mtproto::save_session_state(
                    path + ".state",
                    mtproto::derive_auth_key_id(media_session_.auth_key),
                    media_runtime_state_, media_state_error)) {
                trace("could not persist media runtime state: " +
                      media_state_error);
            }
        }
        media_connection_->close();
        media_connection_.reset();
    }
    drain_runtime_checkpoints();
    if (!connection_) {
        return;
    }

    // The 3DS can terminate the app through the system lifecycle rather than
    // an in-app action. Flush the MTProto counters before releasing the
    // socket in either case, then discard the closed transport explicitly.
    std::string error;
    (void)save_runtime_state(error);
    connection_->close();
    connection_.reset();
    ++connection_generation_;
}

bool AppController::initialize_session_state(std::string& error) {
    const mtproto::AuthKeyId key_id =
        mtproto::derive_auth_key_id(session_.auth_key);
    const mtproto::SessionStateLoadStatus state_status =
        mtproto::load_session_state(state_path_, key_id, runtime_state_, error);
    if (state_status == mtproto::SessionStateLoadStatus::Unreadable) {
        return false;
    }

    // The auth key is stored independently in session.tgs. A missing or
    // malformed runtime cache contains only replay/message sequencing data,
    // so create a fresh one instead of making the account unavailable.

    std::int64_t session_id = 0;
    if (!make_session_id(session_id)) {
        error = "secure random failed while creating the MTProto session";
        return false;
    }
    // Counters in an asynchronous checkpoint may lag the previous process.
    // A fresh session isolates replay/sequence state while retaining auth,
    // server salt and clock hints. Ordinary reconnects keep the live session.
    if (state_status == mtproto::SessionStateLoadStatus::Loaded)
        runtime_state_.restart_preserving_transport_state(session_id);
    else
        runtime_state_.reset(session_id);
    if (!save_runtime_state(error)) {
        return false;
    }
    return true;
}

bool AppController::save_runtime_state(std::string& error) {
    // Strict lifecycle boundary: an older worker must not overwrite this write.
    if (runtime_checkpoint_.job) runtime_checkpoint_.job->wait();
    runtime_checkpoint_ = {};
    platform::ScopedSlowTrace trace("runtime-save");
    return mtproto::save_session_state(
        state_path_, mtproto::derive_auth_key_id(session_.auth_key),
        runtime_state_, error);
}

bool AppController::request_runtime_checkpoint(std::string& error, bool media) {
    platform::ScopedSlowTrace timing("runtime-checkpoint");
    RuntimeCheckpoint& checkpoint = media ? media_runtime_checkpoint_ : runtime_checkpoint_;
    if (media && (media_session_.user_id <= 0 || media_session_.dc_id <= 0 ||
                  media_session_.dc_id == session_.dc_id)) return true;
    checkpoint.path = media ? media_session_path(state_path_, media_session_.user_id,
                                                 media_session_.dc_id) + ".state" : state_path_;
    checkpoint.key = mtproto::derive_auth_key_id(media ? media_session_.auth_key : session_.auth_key);
    checkpoint.latest = media ? media_runtime_state_ : runtime_state_;
    if (!background_work_enabled_) {
        return mtproto::save_session_state(checkpoint.path, checkpoint.key, checkpoint.latest, error);
    }
    checkpoint.dirty = true;
    pump_runtime_checkpoint(checkpoint);
    return true; // Accepted, not a durability acknowledgement.
}

void AppController::pump_runtime_checkpoint(RuntimeCheckpoint& checkpoint) {
    const auto now = platform::monotonic_time_microseconds();
    if (checkpoint.job) {
        const auto* result = checkpoint.job->result();
        if (!result) return;
        if (!result->saved) {
            // Never roll back live sequence/replay counters after an I/O error.
            checkpoint.dirty = true;
            checkpoint.next_write_us = now + 1000000;
            trace("could not checkpoint transport state: " + result->error);
        }
        checkpoint.job.reset();
    }
    if (!checkpoint.dirty || now < checkpoint.next_write_us) return;
    checkpoint.job = std::make_unique<RuntimeWriteJob>(checkpoint.path, checkpoint.key, checkpoint.latest);
    checkpoint.dirty = false;
    checkpoint.next_write_us = now + 1000000;
}

void AppController::pump_runtime_checkpoints() {
    pump_runtime_checkpoint(runtime_checkpoint_);
    pump_runtime_checkpoint(media_runtime_checkpoint_);
}

void AppController::drain_runtime_checkpoint(RuntimeCheckpoint& checkpoint) {
    platform::ScopedSlowTrace timing("runtime-drain");
    if (checkpoint.job) {
        checkpoint.job->wait();
        if (!checkpoint.job->result()->saved) checkpoint.dirty = true;
        checkpoint.job.reset();
    }
    if (checkpoint.dirty) {
        std::string error;
        if (!mtproto::save_session_state(checkpoint.path, checkpoint.key, checkpoint.latest, error))
            trace("could not flush transport checkpoint: " + error);
    }
    checkpoint = {};
}

void AppController::drain_runtime_checkpoints() {
    drain_runtime_checkpoint(runtime_checkpoint_);
    drain_runtime_checkpoint(media_runtime_checkpoint_);
}

std::string AppController::private_media_path(const mtproto::ApiMedia& media) const {
    return media_file_path(state_path_, media);
}

bool AppController::clean_private_media(bool all) {
    if (all && !collect_cached_media_paths(state_path_, privacy_media_cleanup_paths_)) return false;
    std::set<std::string> retained;
    if (all) {
        const auto retain = [&](const mtproto::ApiMessage& message) {
            if (message.media_info.ttl_seconds == 0 && !message_expired(message))
                retained.insert(media_file_path(state_path_, message.media_info));
        };
        for (const auto& history : histories_) for (const auto& message : history) retain(message);
        for (const auto& message : dialog_previews_) retain(message);
        for (const auto& history : forum_topic_histories_) for (const auto& message : history.messages) retain(message);
        for (const auto& topics : forum_topics_) for (const auto& topic : topics.topics) retain(topic.preview);
        for (const auto& message : pending_history_) retain(message);
        for (const auto& message : pending_topic_history_) retain(message);
    }
    // The outbox is loaded before privacy migration. A chosen source can be
    // a cached download until its private upload copy finishes.
    const auto protected_path = [this, &retained](const std::string& path) {
        const auto uses = [&](const PendingSend& pending) {
            return pending.active && (pending.local_path == path || pending.source_path == path);
        };
        return retained.count(path) || uses(pending_send_) ||
            std::any_of(queued_sends_.begin(), queued_sends_.end(), uses);
    };
    auto& paths = privacy_media_cleanup_paths_;
    paths.erase(std::remove_if(paths.begin(), paths.end(), protected_path), paths.end());
    // Unreadable outbox generations may name an unprepared source. Keep that
    // recovery material while retrying cleanup, never invent an empty queue.
    if (outbox_recovery_required_ && !paths.empty()) return false;
    for (const auto& path : paths) invalidate_media_files(path);
    const bool clean = remove_cached_media_paths(paths);
    if (clean) paths.clear();
    return clean;
}

bool AppController::checkpoint_private_cache() {
    std::string error;
    const bool saved = save_dialog_cache(error);
    if (!saved) {
        invalidate_durable_cache();
        remove_dialog_cache_generations(cache_path_);
        return false;
    }
    // Atomic save normally preserves the previous complete snapshot. Privacy
    // deletion must also remove every recovery/staging copy of the old body.
    return remove_dialog_cache_paths({cache_path_ + ".bak", cache_path_ + ".tmp",
        cache_path_ + ".bak.tmp", cache_path_ + ".recover.tmp",
        cache_path_ + ".replace-old", cache_path_ + ".bak.replace-old"});
}

bool AppController::load_dialog_cache(std::string& error) {
    cache::DialogCacheSnapshot snapshot;
    if (!cache::load_dialog_cache(cache_path_, session_.user_id, snapshot,
                                  error)) {
        return false;
    }
    durable_cache_account_ = session_.user_id;
    durable_read_watermarks_ = cache_read_watermarks(snapshot);
    contacts_ = std::move(snapshot.contacts);
    recent_dialog_peers_ = std::move(snapshot.recent_dialog_peers);
    archived_dialog_peers_ =
        std::move(snapshot.archived_dialog_peers);
    recent_pinned_peers_ = std::move(snapshot.recent_pinned_peers);
    archived_pinned_peers_ = std::move(snapshot.archived_pinned_peers);
    recent_dialog_user_ids_ = std::move(snapshot.recent_dialog_user_ids);
    top_peer_user_ids_ = std::move(snapshot.top_peer_user_ids);
    histories_ = std::move(snapshot.histories);
    history_loaded_ = std::move(snapshot.history_loaded);
    history_complete_ = std::move(snapshot.history_complete);
    unread_counts_ = std::move(snapshot.unread_counts);
    dialog_previews_ = std::move(snapshot.dialog_previews);
    read_inbox_max_ids_ = std::move(snapshot.read_inbox_max_ids);
    server_read_inbox_max_ids_ =
        std::move(snapshot.server_read_inbox_max_ids);
    read_outbox_max_ids_ = std::move(snapshot.read_outbox_max_ids);
    for (std::size_t index = 0; index < histories_.size(); ++index) {
        if (!histories_[index].empty() && index < dialog_previews_.size() &&
            dialog_previews_[index].id < histories_[index].back().id) {
            dialog_previews_[index] = histories_[index].back();
        }
        trace_read_ledger("cache-load", index);
    }
    read_report_due_us_.assign(histories_.size(), 0);
    for (std::size_t index = 0; index < histories_.size(); ++index) {
        if (read_inbox_max_ids_[index] >
            server_read_inbox_max_ids_[index]) {
            // A locally viewed range was not acknowledged before shutdown.
            // Retry it as soon as the authenticated API connection is ready.
            read_report_due_us_[index] = 1;
        }
    }
    update_state_ = snapshot.update_state;
    has_update_state_ = snapshot.has_update_state && update_state_.valid();
    channel_update_states_ = std::move(snapshot.channel_update_states);
    durable_update_state_ = update_state_;
    durable_has_update_state_ = has_update_state_;
    durable_channel_states_ = channel_update_states_;
    forum_topics_ = std::move(snapshot.forum_topics);
    forum_topic_histories_ = std::move(snapshot.forum_topic_histories);
    peer_notify_settings_ = std::move(snapshot.peer_notify_settings);
    category_notify_settings_ = {snapshot.users_notify_settings, snapshot.chats_notify_settings,
                                 snapshot.broadcasts_notify_settings};
    for (auto& history : forum_topic_histories_) queue_topic_read_report(history, true);
    bound_history_cache();
    // Legacy formats discarded privacy metadata. Purge before the first v17
    // save can erase that migration signal, and before offline projection.
    // Scan orphaned files too: an earlier process may have sanitized its
    // snapshot while SD removal was temporarily unavailable.
    privacy_scan_all_media_ = true;
    purge_message_privacy(true, snapshot.privacy_metadata_missing);
    model_.phase = AppPhase::NetworkUnavailable;
    model_.status = contacts_.empty() ? "Offline" : "Cached chats";
    model_.detail = contacts_.empty()
                        ? "No saved conversations on this console"
                        : "Showing saved messages while Telegram connects";
    return true;
}

AppController::ReadWatermarks AppController::cache_read_watermarks(const cache::DialogCacheSnapshot& snapshot) const {
    ReadWatermarks limits;
    for (std::size_t i = 0; i < snapshot.read_inbox_max_ids.size(); ++i) {
        const auto peer = i == 0 ? mtproto::ApiInputPeer{} : snapshot.contacts[i - 1].peer;
        limits[{static_cast<int>(peer.kind), peer.user_id, 0}] = snapshot.read_inbox_max_ids[i];
    }
    for (const auto& history : snapshot.forum_topic_histories)
        limits[{static_cast<int>(history.peer.kind), history.peer.user_id, history.topic_id}] = history.local_read_inbox_max_id;
    return limits;
}

std::int32_t AppController::durable_read_limit(const mtproto::ApiInputPeer& peer, std::int32_t topic) const {
    if (!background_work_enabled_) return std::numeric_limits<std::int32_t>::max();
    if (durable_cache_account_ != session_.user_id) return 0;
    const auto found = durable_read_watermarks_.find({static_cast<int>(peer.kind), peer.user_id, topic});
    return found == durable_read_watermarks_.end() ? 0 : found->second;
}

bool AppController::cache_continuation_pending() const {
    return std::any_of(cache_continuations_.begin(), cache_continuations_.end(),
        [](const auto& item) { return item.kind != CacheContinuationKind::None; });
}

void AppController::cancel_cache_continuations() {
    cache_continuations_ = {};
    ++cache_continuation_epoch_;
    ++reconciliation_generation_;
}

void AppController::require_dialog_reconciliation() {
    // Even a second gap while the first page is saving needs a new receipt.
    // A commit certifies only the reconciliation that requested that page.
    ++reconciliation_generation_;
    refresh_after_updates_ = true;
    force_dialog_refresh_after_updates_ = true;
}

bool AppController::checkpoint_then(CacheContinuation continuation, std::string& error) {
    continuation.account = session_.user_id;
    continuation.epoch = cache_continuation_epoch_;
    continuation.connection = connection_generation_;
    // Dialog pages carry the generation captured when their RPC started.
    if (continuation.kind != CacheContinuationKind::Dialogs)
        continuation.reconciliation = reconciliation_generation_;
    if (!request_cache_checkpoint(error)) return false;
    continuation.revision = cache_revision_;
    if (!background_work_enabled_) {
        apply_cache_continuation(continuation);
        return true;
    }
    const std::size_t slot = continuation.kind == CacheContinuationKind::Dialogs ? 2 :
        continuation.kind == CacheContinuationKind::ChannelDifference ? 1 : 0;
    auto& previous = cache_continuations_[slot];
    // Several dialog pages can share one pending snapshot. Keep a valid
    // reconciliation certificate when an ordinary later page joins it.
    if (slot == 2 && previous.kind == CacheContinuationKind::Dialogs &&
        previous.epoch == continuation.epoch && previous.connection == continuation.connection &&
        previous.reconciliation == continuation.reconciliation) {
        continuation.reconcile_account = continuation.reconcile_account || previous.reconcile_account;
        if (!continuation.channel) continuation.channel = previous.channel;
    }
    previous = continuation;
    return true;
}

void AppController::complete_cache_continuations() {
    for (auto& slot : cache_continuations_) {
        if (slot.kind == CacheContinuationKind::None) continue;
        if (slot.epoch != cache_continuation_epoch_ || slot.account != session_.user_id ||
            slot.connection != connection_generation_) { slot = {}; continue; }
        if (slot.revision > cache_committed_revision_) continue;
        const auto ready = slot;
        slot = {}; // Deliver exactly once; effects may schedule another checkpoint.
        apply_cache_continuation(ready);
    }
}

void AppController::fail_cache_continuations() {
    const auto abandoned = cache_continuations_;
    cancel_cache_continuations();
    // An already-sent reconciliation page belongs to the abandoned epoch as
    // well. Re-arm refresh before its late response can arrive and stall the
    // waiting flags with a certificate that can no longer be accepted.
    if (dialogs_reconciliation_request_ || difference_waiting_for_dialogs_ ||
        difference_dialogs_reconciled_ || channel_difference_waiting_for_dialogs_ > 0 ||
        channel_difference_dialogs_reconciled_ > 0) {
        if (difference_dialogs_reconciled_) {
            difference_waiting_for_dialogs_ = true;
            difference_dialogs_reconciled_ = false;
        }
        if (channel_difference_dialogs_reconciled_ > 0) {
            channel_difference_waiting_for_dialogs_ = channel_difference_dialogs_reconciled_;
            channel_difference_dialogs_reconciled_ = 0;
        }
        require_dialog_reconciliation();
    }
    for (const auto& item : abandoned) {
        if (item.account != session_.user_id) continue;
        if (item.channel > 0)
            schedule_channel_update_sync(item.channel, "checkpoint continuation failed", false);
        if (item.kind == CacheContinuationKind::Dialogs &&
            (item.reconcile_account || item.channel > 0)) {
            if (item.reconcile_account) {
                difference_waiting_for_dialogs_ = true;
                difference_dialogs_reconciled_ = false;
            }
            if (item.channel > 0) {
                channel_difference_waiting_for_dialogs_ = item.channel;
                channel_difference_dialogs_reconciled_ = 0;
            }
            require_dialog_reconciliation();
        }
    }
}

void AppController::apply_cache_continuation(const CacheContinuation& item) {
    const bool same_reconciliation = item.reconciliation == reconciliation_generation_;
    if (item.kind == CacheContinuationKind::Dialogs) {
        if (!same_reconciliation) return;
        if (item.reconcile_account && difference_waiting_for_dialogs_) {
            difference_waiting_for_dialogs_ = false;
            difference_dialogs_reconciled_ = true;
            update_sync_again_ = true;
            next_update_sync_us_ = 0;
        }
        if (item.channel > 0 && channel_difference_waiting_for_dialogs_ == item.channel) {
            channel_difference_waiting_for_dialogs_ = 0;
            channel_difference_dialogs_reconciled_ = item.channel;
            pending_channel_update_sync_.erase(std::remove(pending_channel_update_sync_.begin(),
                pending_channel_update_sync_.end(), item.channel), pending_channel_update_sync_.end());
            pending_channel_update_sync_.insert(pending_channel_update_sync_.begin(), item.channel);
            next_channel_update_sync_us_ = 0;
        }
        return;
    }
    if (item.kind == CacheContinuationKind::AccountState || item.kind == CacheContinuationKind::AccountDifference) {
        update_sync_retry_attempt_ = 0;
        if (same_reconciliation && !force_dialog_refresh_after_updates_) {
            difference_waiting_for_dialogs_ = false;
            difference_dialogs_reconciled_ = false;
        }
        if (item.kind == CacheContinuationKind::AccountState || item.more || update_sync_again_ ||
            !same_reconciliation || force_dialog_refresh_after_updates_) {
            update_sync_again_ = true;
            next_update_sync_us_ = 0;
        } else {
            if (!notifications_caught_up_) notification_started_at_ = static_cast<std::int32_t>(
                platform::unix_time_microseconds() / 1000000LL + runtime_state_.time_offset_seconds);
            notifications_caught_up_ = true;
        }
        return;
    }
    if (item.kind != CacheContinuationKind::ChannelDifference) return;
    channel_update_sync_retry_attempt_ = 0;
    if (same_reconciliation) {
        if (channel_difference_dialogs_reconciled_ == item.channel) channel_difference_dialogs_reconciled_ = 0;
        if (channel_difference_waiting_for_dialogs_ == item.channel) channel_difference_waiting_for_dialogs_ = 0;
    }
    if (item.more) { schedule_channel_update_sync(item.channel, "channel difference has another page", true); return; }
    const auto selected = model_.chat_open ? peer_for_dialog(model_.selected_dialog) : mtproto::ApiInputPeer{};
    if (selected.kind == mtproto::ApiPeerKind::Channel && selected.user_id == item.channel) {
        const bool queued = std::find(pending_channel_update_sync_.begin(), pending_channel_update_sync_.end(), item.channel) != pending_channel_update_sync_.end();
        if (!queued) pending_channel_update_sync_.push_back(item.channel);
        if (queued || (pending_channel_update_sync_.size() > 1 && pending_channel_update_sync_.front() != item.channel)) next_channel_update_sync_us_ = 0;
        else next_channel_update_sync_us_ = platform::unix_time_microseconds() +
            static_cast<std::int64_t>(std::max<std::int32_t>(5, std::min<std::int32_t>(60, item.timeout > 0 ? item.timeout : 30))) * 1000000LL;
    } else if (!pending_channel_update_sync_.empty()) next_channel_update_sync_us_ = 0;
}

void AppController::invalidate_durable_cache() {
    cancel_cache_continuations();
    // The caller has joined the writer and is removing recoverable
    // generations. Even a partial unlink failure can remove the primary;
    // only a fresh load or successful save can establish a durable baseline.
    durable_cache_account_ = 0;
    durable_update_state_ = {};
    durable_channel_states_.clear();
    durable_has_update_state_ = false;
    durable_read_watermarks_.clear();
    read_cache_dirty_ = true;
    read_cache_retry_us_ = 0;
    model_.dialog_cache_bytes = 0;
}

void AppController::drain_cache_writer() {
    if (cache_write_) {
        platform::ScopedSlowTrace wait_trace("cache-wait");
        cache_write_->wait(); poll_cache_writer();
    }
}

void AppController::poll_cache_writer() {
    if (!cache_write_ || !cache_write_->done()) return;
    const auto result = *cache_write_->result();
    cache_write_.reset();
    if (cache_write_account_ != session_.user_id) return;
    if (result.saved) {
        durable_cache_account_ = cache_write_account_;
        durable_read_watermarks_ = std::move(writing_read_watermarks_);
        durable_update_state_ = writing_update_state_;
        durable_channel_states_ = std::move(writing_channel_states_);
        durable_has_update_state_ = writing_has_update_state_;
        model_.dialog_cache_bytes = std::max<std::int64_t>(0, result.file_bytes);
        read_cache_dirty_ = cache_write_revision_ != cache_revision_;
        read_cache_retry_us_ = 0;
        cache_committed_revision_ = cache_write_revision_;
        complete_cache_continuations();
    } else {
        // Memory may contain later idempotent messages, but a failed write
        // must never advance the recoverable update cursor.
        update_state_ = durable_update_state_;
        has_update_state_ = durable_has_update_state_;
        channel_update_states_ = durable_channel_states_;
        fail_cache_continuations();
        read_cache_dirty_ = true;
        read_cache_retry_us_ = platform::unix_time_microseconds() + 1000000;
        schedule_update_sync("background cache checkpoint failed");
        for (const auto& state : writing_channel_states_)
            schedule_channel_update_sync(state.channel_id, "cache checkpoint failed", false);
        model_.detail = "Cache save will retry: " + result.error;
    }
}

bool AppController::request_cache_checkpoint(std::string& error) {
    if (!background_work_enabled_) return save_dialog_cache(error);
    if (session_.user_id <= 0) { error = "Telegram account is not loaded"; return false; }
    if (durable_cache_account_ != session_.user_id) {
        durable_cache_account_ = session_.user_id;
        durable_read_watermarks_.clear(); durable_update_state_ = {};
        durable_channel_states_.clear(); durable_has_update_state_ = false;
        cache::DialogCacheSnapshot previous;
        std::string ignored;
        if (cache::load_dialog_cache(cache_path_, session_.user_id, previous, ignored)) {
            durable_update_state_ = previous.update_state;
            durable_has_update_state_ = previous.has_update_state;
            durable_channel_states_ = previous.channel_update_states;
            durable_read_watermarks_ = cache_read_watermarks(previous);
        }
    }
    ++cache_revision_;
    read_cache_dirty_ = true;
    if (cache_write_ || platform::unix_time_microseconds() < read_cache_retry_us_) { error.clear(); return true; }
    return write_dialog_cache(error, true);
}

bool AppController::save_dialog_cache(std::string& error) {
    drain_cache_writer();
    ++cache_revision_;
    return write_dialog_cache(error, false);
}

bool AppController::write_dialog_cache(std::string& error, bool background) {
    purge_message_privacy(true);
    platform::ScopedSlowTrace trace("dialog-cache-save");
    if (session_.user_id <= 0) {
        error = "Telegram account is not loaded";
        return false;
    }
    cache::DialogCacheSnapshot snapshot;
    {
    platform::ScopedSlowTrace snapshot_trace("cache-snapshot");
    bound_history_cache();
    const auto copy_slot = [&](std::size_t index) {
        snapshot.histories.push_back(histories_[index]);
        snapshot.history_loaded.push_back(history_loaded_[index]);
        snapshot.history_complete.push_back(history_complete_[index]);
        snapshot.unread_counts.push_back(unread_counts_[index]);
        snapshot.dialog_previews.push_back(dialog_previews_[index]);
        snapshot.read_inbox_max_ids.push_back(read_inbox_max_ids_[index]);
        snapshot.server_read_inbox_max_ids.push_back(
            server_read_inbox_max_ids_[index]);
        snapshot.read_outbox_max_ids.push_back(read_outbox_max_ids_[index]);
    };
    // A search preview is not account history. Persist Saved Messages and
    // normal conversations only; opening a result promotes it first.
    copy_slot(0);
    for (std::size_t index = 0; index < contacts_.size(); ++index) {
        if (contacts_[index].search_only) continue;
        snapshot.contacts.push_back(contacts_[index]);
        copy_slot(index + 1);
    }
    for (const mtproto::ApiInputPeer& peer : recent_dialog_peers_) {
        if (std::any_of(snapshot.contacts.begin(), snapshot.contacts.end(),
                        [&peer](const mtproto::ApiContact& contact) {
                            return peers_equal(contact.peer, peer);
                        })) {
            snapshot.recent_dialog_peers.push_back(peer);
            if (peer.kind == mtproto::ApiPeerKind::User) {
                snapshot.recent_dialog_user_ids.push_back(peer.user_id);
            }
        }
    }
    for (const mtproto::ApiInputPeer& peer : archived_dialog_peers_) {
        if (std::any_of(snapshot.contacts.begin(), snapshot.contacts.end(),
                        [&peer](const mtproto::ApiContact& contact) {
                            return peers_equal(contact.peer, peer);
                        })) {
            snapshot.archived_dialog_peers.push_back(peer);
        }
    }
    const auto copy_pinned = [](
                                 const std::vector<mtproto::ApiInputPeer>& pins,
                                 const std::vector<mtproto::ApiInputPeer>& order,
                                 std::vector<mtproto::ApiInputPeer>& output) {
        for (const mtproto::ApiInputPeer& pin : pins) {
            const auto found = std::find_if(
                order.begin(), order.end(),
                [&pin](const mtproto::ApiInputPeer& candidate) {
                    return peers_equal(candidate, pin);
                });
            if (found != order.end()) output.push_back(*found);
        }
    };
    copy_pinned(recent_pinned_peers_, snapshot.recent_dialog_peers,
                snapshot.recent_pinned_peers);
    copy_pinned(archived_pinned_peers_, snapshot.archived_dialog_peers,
                snapshot.archived_pinned_peers);
    for (const std::int64_t user_id : top_peer_user_ids_) {
        if (std::any_of(snapshot.contacts.begin(), snapshot.contacts.end(),
                        [user_id](const mtproto::ApiContact& contact) {
                            return contact.peer.kind ==
                                       mtproto::ApiPeerKind::User &&
                                   contact.peer.user_id == user_id;
                        })) {
            snapshot.top_peer_user_ids.push_back(user_id);
        }
    }
    snapshot.has_update_state = has_update_state_;
    snapshot.update_state = update_state_;
    snapshot.channel_update_states = channel_update_states_;
    snapshot.forum_topics = forum_topics_;
    snapshot.forum_topic_histories = forum_topic_histories_;
    snapshot.peer_notify_settings = peer_notify_settings_;
    snapshot.users_notify_settings = category_notify_settings_[0];
    snapshot.chats_notify_settings = category_notify_settings_[1];
    snapshot.broadcasts_notify_settings = category_notify_settings_[2];
    }
    if (background) {
        cache_write_revision_ = cache_revision_;
        cache_write_account_ = session_.user_id;
        writing_read_watermarks_ = cache_read_watermarks(snapshot);
        writing_update_state_ = snapshot.update_state;
        writing_has_update_state_ = snapshot.has_update_state;
        writing_channel_states_ = snapshot.channel_update_states;
        cache_write_ = std::make_unique<cache::WriteJob>(cache_path_, session_.user_id, std::move(snapshot));
        error.clear();
        return true; // Accepted; read receipts remain gated until completion.
    }
    const bool saved = cache::save_dialog_cache(
        cache_path_, session_.user_id, snapshot, error);
    if (saved) {
        cache_committed_revision_ = cache_revision_;
        durable_cache_account_ = session_.user_id;
        durable_read_watermarks_ = cache_read_watermarks(snapshot);
        durable_update_state_ = update_state_;
        durable_channel_states_ = channel_update_states_;
        durable_has_update_state_ = has_update_state_;
        read_cache_dirty_ = false;
        read_cache_retry_us_ = 0;
        model_.dialog_cache_bytes =
            std::max<std::int64_t>(0, existing_file_size(cache_path_));
        complete_cache_continuations();
#if defined(TG3DS_READ_LEDGER_TRACE)
        for (std::size_t index = 0; index < histories_.size(); ++index) {
            trace_read_ledger("cache-save", index);
        }
#endif
    }
    return saved;
}

void AppController::bound_history_cache() {
    struct Window {
        std::vector<mtproto::ApiMessage>* messages;
        std::size_t canonical;
        cache::ForumTopicHistoryCache* topic;
        std::size_t bytes;
        bool active;
    };
    std::vector<Window> windows;
    std::size_t total = 0;
    const mtproto::ApiInputPeer active_peer = model_.forum_open
        ? active_forum_peer_ : peer_for_dialog(model_.selected_dialog);
    const auto add = [&](std::vector<mtproto::ApiMessage>& messages,
                         bool& complete, const mtproto::ApiInputPeer& peer,
                         std::int32_t topic_id, std::size_t canonical,
                         cache::ForumTopicHistoryCache* topic) {
        const bool active = model_.chat_open && peers_equal(peer, active_peer) &&
            topic_id == (model_.forum_open ? active_topic_id_ : 0);
        const std::int32_t anchor = active &&
            peers_equal(peer, history_view_peer_) &&
            topic_id == history_view_topic_id_ ? history_view_anchor_id_ : 0;
        (void)cache::bound_history_window(messages, complete, anchor);
        std::size_t bytes = (messages.capacity() - messages.size()) *
                            sizeof(mtproto::ApiMessage);
        for (const auto& message : messages) {
            bytes += cache::message_memory_bytes(message);
        }
        total += bytes;
        windows.push_back({&messages, canonical, topic, bytes, active});
    };
    for (std::size_t index = 0; index < histories_.size(); ++index) {
        if (!histories_[index].empty() && index < dialog_previews_.size() &&
            dialog_previews_[index].id < histories_[index].back().id) {
            dialog_previews_[index] = histories_[index].back();
        }
        bool complete = index < history_complete_.size() && history_complete_[index];
        const mtproto::ApiInputPeer peer = index == 0 || index - 1 >= contacts_.size()
            ? mtproto::ApiInputPeer{} : contacts_[index - 1].peer;
        add(histories_[index], complete, peer, 0, index, nullptr);
        if (index < history_complete_.size()) history_complete_[index] = complete;
    }
    for (auto& topic : forum_topic_histories_) {
        add(topic.messages, topic.complete, topic.peer, topic.topic_id,
            kNoIndex, &topic);
    }
    // Evict complete inactive windows, never an invisible middle section.
    // Their dialog/topic previews and read/update ledgers remain intact.
    std::stable_sort(windows.begin(), windows.end(), [](const Window& a, const Window& b) {
        if (a.active != b.active) return !a.active;
        const auto date = [](const Window& window) {
            return window.messages->empty() ? 0 : window.messages->back().timestamp;
        };
        return date(a) < date(b);
    });
    for (Window& window : windows) {
        if (total <= cache::kAllHistoryByteBudget) break;
        if (window.active || window.bytes == 0) continue;
        std::vector<mtproto::ApiMessage>().swap(*window.messages);
        total -= window.bytes;
        if (window.topic) {
            window.topic->loaded = false;
            window.topic->complete = false;
        } else if (window.canonical < history_loaded_.size()) {
            history_loaded_[window.canonical] = false;
            history_complete_[window.canonical] = false;
        }
    }
}

bool AppController::history_action_matches(const ui::UiAction& action) const {
    return model_.chat_open && action.dialog_index == model_.selected_dialog &&
        action.dialog_index < model_.dialogs.size() &&
        action.dialog_id == model_.dialogs[action.dialog_index].id &&
        action.topic_id == (model_.forum_open ? active_topic_id_ : 0);
}

bool AppController::load_pending_send(std::string& error) {
    pending_send_commit_pending_ = false;
    pending_send_commit_retry_us_ = 0;
    outbox::Records records;
    outbox::LoadStatus load_status = outbox::LoadStatus::Unrecoverable;
    if (!outbox::load(outbox_path_, session_.user_id, records, error,
                      &load_status)) {
        pending_send_ = {};
        queued_sends_.clear();
        outbox_recovery_required_ = true;
        return false;
    }
    outbox_recovery_required_ = false;
    if (load_status == outbox::LoadStatus::Recovered) {
        trace("restored pending outbox from previous generation");
    }
    if (records.empty()) {
        pending_send_ = {};
        queued_sends_.clear();
        return true;
    }
    const auto from_record = [](outbox::Record&& record) {
        PendingSend pending;
        pending.active = true;
        pending.text = std::move(record.text);
        pending.entities = std::move(record.entities);
        pending.random_id = record.random_id;
        pending.peer = record.peer;
        pending.after_id = record.after_id;
        pending.reply_to_message_id = record.reply_to_message_id;
        pending.topic_id = record.topic_id;
        pending.is_forward = record.is_forward;
        pending.forward_drop_author = record.forward_drop_author;
        pending.forward_from_peer = record.forward_from_peer;
        pending.forward_message_id = record.forward_message_id;
        pending.forward_media_kind = record.forward_media_kind;
        pending.media_kind = record.media_kind;
        pending.remote_media = std::move(record.remote_media);
        pending.local_path = std::move(record.local_path);
        pending.source_path = std::move(record.source_path);
        pending.file_name = std::move(record.file_name);
        pending.mime_type = std::move(record.mime_type);
        pending.md5_checksum = std::move(record.md5_checksum);
        pending.file_size = record.file_size;
        pending.file_id = record.file_id;
        pending.uploaded_parts = record.uploaded_parts;
        pending.total_parts = record.total_parts;
        pending.duration = record.duration;
        pending.waveform = std::move(record.waveform);
        const bool interrupted_upload =
            pending.has_attachment() &&
            pending.uploaded_parts < pending.total_parts &&
            record.state == MessageState::Sending;
        pending.state = interrupted_upload
                            ? MessageState::Queued
                            : (record.state == MessageState::Sending
                                   ? MessageState::Unknown
                                   : record.state);
        pending.error = interrupted_upload
                            ? "Upload will continue after reconnecting"
                            : (record.state == MessageState::Sending
                                   ? "Delivery not confirmed after restart"
                                   : std::move(record.error));
        if (pending.needs_preparation()) {
            upload::SourceFile source;
            std::string inspect_error;
            if (!upload::inspect(pending.source_path, source, inspect_error) ||
                source.size != pending.file_size) {
                pending.state = MessageState::Failed;
                pending.error = "The original attachment is no longer available";
            }
        } else if (pending.has_attachment()) {
            if (existing_file_size(pending.local_path) != pending.file_size) {
                pending.state = MessageState::Failed;
                pending.error = "Queued attachment is missing from the SD card";
            }
            // Full checksums are intentionally incremental in the frame pump;
            // hashing a 64 MB file synchronously here would freeze startup.
            pending.integrity_verified = false;
        }
        return pending;
    };
    bool rewrote_sending = false;
    for (const outbox::Record& record : records) {
        rewrote_sending = rewrote_sending ||
                          record.state == MessageState::Sending;
    }
    pending_send_ = from_record(std::move(records.front()));
    queued_sends_.clear();
    queued_sends_.reserve(records.size() - 1);
    for (std::size_t index = 1; index < records.size(); ++index) {
        queued_sends_.push_back(from_record(std::move(records[index])));
    }
    // Rewriting here also migrates a valid one-record v1 file to the v2 queue
    // without changing its peer/text/random_id tuple.
    std::string persist_error;
    if (!persist_pending_send(persist_error)) {
        trace(std::string(rewrote_sending
                              ? "could not checkpoint restarted outbox: "
                              : "could not migrate outbox queue: ") +
              persist_error);
    }
    return true;
}

bool AppController::persist_pending_send(std::string& error) {
    if (outbox_recovery_required_) {
        error = "unreadable outbox generations were preserved";
        return false;
    }
    outbox::Records records;
    records.reserve((pending_send_.active ? 1U : 0U) + queued_sends_.size());
    const auto append = [this, &records](const PendingSend& pending) {
        if (!pending.active) return;
        outbox::Record record;
        record.active = true;
        record.account_id = session_.user_id;
        record.text = pending.text;
        record.entities = pending.entities;
        record.random_id = pending.random_id;
        record.peer = pending.peer;
        record.state = pending.state;
        record.error = pending.error;
        record.after_id = pending.after_id;
        record.reply_to_message_id = pending.reply_to_message_id;
        record.topic_id = pending.topic_id;
        record.is_forward = pending.is_forward;
        record.forward_drop_author = pending.forward_drop_author;
        record.forward_from_peer = pending.forward_from_peer;
        record.forward_message_id = pending.forward_message_id;
        record.forward_media_kind = pending.forward_media_kind;
        record.media_kind = pending.media_kind;
        record.remote_media = pending.remote_media;
        record.local_path = pending.local_path;
        record.source_path = pending.source_path;
        record.file_name = pending.file_name;
        record.mime_type = pending.mime_type;
        record.md5_checksum = pending.md5_checksum;
        record.file_size = pending.file_size;
        record.file_id = pending.file_id;
        record.uploaded_parts = pending.uploaded_parts;
        record.total_parts = pending.total_parts;
        record.duration = pending.duration;
        record.waveform = pending.waveform;
        records.push_back(std::move(record));
    };
    append(pending_send_);
    for (const PendingSend& pending : queued_sends_) append(pending);
    return outbox::save(outbox_path_, records, error);
}

bool AppController::clear_pending_send(bool confirmed) {
    pending_send_commit_pending_ = pending_send_commit_pending_ || confirmed;
    const PendingSend completed = pending_send_;
    if (completed.active && completed.random_id == preparing_random_id_) {
        cancel_attachment_preparation();
    }
    if (completed.active && completed.random_id == verifying_random_id_) {
        cancel_attachment_verification();
    }
    if (!queued_sends_.empty()) {
        pending_send_ = std::move(queued_sends_.front());
        queued_sends_.erase(queued_sends_.begin());
    } else {
        pending_send_ = {};
    }
    std::string error;
    if (!persist_pending_send(error)) {
        trace("could not advance pending outbox: " + error);
        if (pending_send_.active) {
            queued_sends_.insert(queued_sends_.begin(),
                                 std::move(pending_send_));
        }
        pending_send_ = completed;
        if (pending_send_commit_pending_) {
            // Delivery is known in this process; only the SD commit failed.
            // Unknown is a codec-compatible fallback if another checkpoint
            // happens before the local advance. Never send it again here.
            pending_send_.state = MessageState::Unknown;
            pending_send_.error = "Delivered; waiting to save the local queue";
            pending_send_commit_retry_us_ =
                platform::monotonic_time_microseconds() + 1000000LL;
        }
        return false;
    } else {
        pending_send_commit_pending_ = false;
        pending_send_commit_retry_us_ = 0;
        discard_staged_attachment(completed);
    }
    return true;
}

void AppController::clear_all_pending_sends() {
    cancel_attachment_preparation();
    cancel_attachment_verification();
    std::vector<PendingSend> discarded;
    if (pending_send_.active) discarded.push_back(pending_send_);
    discarded.insert(discarded.end(), queued_sends_.begin(),
                     queued_sends_.end());
    pending_send_ = {};
    queued_sends_.clear();
    std::string error;
    if (!outbox::clear(outbox_path_, error)) {
        trace("could not clear pending outbox queue: " + error);
        if (!discarded.empty()) {
            pending_send_ = discarded.front();
            queued_sends_.assign(discarded.begin() + 1, discarded.end());
        }
    } else {
        outbox_recovery_required_ = false;
        pending_send_commit_pending_ = false;
        pending_send_commit_retry_us_ = 0;
        for (const PendingSend& pending : discarded) {
            discard_staged_attachment(pending);
        }
    }
}

bool AppController::remove_pending_send(std::int64_t random_id) {
    if (pending_send_.active && pending_send_.random_id == random_id) {
        return clear_pending_send();
    }
    const auto found = std::find_if(
        queued_sends_.begin(), queued_sends_.end(),
        [random_id](const PendingSend& pending) {
            return pending.random_id == random_id;
        });
    if (found == queued_sends_.end()) return false;
    const std::size_t index = static_cast<std::size_t>(
        std::distance(queued_sends_.begin(), found));
    PendingSend discarded = *found;
    queued_sends_.erase(found);
    std::string error;
    if (!persist_pending_send(error)) {
        trace("could not remove queued outbox message: " + error);
        queued_sends_.insert(queued_sends_.begin() + index,
                             std::move(discarded));
        return false;
    }
    discard_staged_attachment(discarded);
    return true;
}

bool AppController::start_connection() {
    if (suspended_) return false;
    cancel_cache_continuations();
    reset_message_tools();
    edit_request_id_ = delete_request_id_ = reaction_request_id_ = 0;
    pending_confirmed_edit_ = {};
    pending_confirmed_delete_ = {};
    pending_confirmed_reaction_ = {};
    model_.confirmed_edit_pending = false;
    std::string error;
    if (!network_.initialize(error)) {
        set_error("Network offline", error);
        return false;
    }
    if (!runtime_state_.initialized() && !initialize_session_state(error)) {
        set_error("Session unavailable", error);
        return false;
    }

    if (!network_.link_ready()) {
        if (connection_) { connection_->close(); connection_.reset(); ++connection_generation_; }
        next_reconnect_us_ = platform::monotonic_time_microseconds() + 250000;
        model_.phase = AppPhase::Connecting;
        model_.status = "Waiting for Wi-Fi";
        model_.detail = "Telegram will reconnect automatically";
        refresh_capabilities();
        return true; // Accepted, wait without blocking or consuming retries.
    }

    stop_media_key_thread();
    reset_media_transport(true);

    if (pending_dialog_pin_.active) {
        if (pending_dialog_pin_.folder_id == 1) {
            archive_refresh_wanted_ = true;
        } else {
            refresh_after_updates_ = true;
            force_dialog_refresh_after_updates_ = true;
        }
    }
    dialog_pin_request_id_ = 0;
    pending_dialog_pin_ = {};

    if (pending_send_.active && pending_send_.has_attachment()) {
        // Every replacement connection is an upload-resume boundary. Re-read
        // the complete private file before sending another part.
        pending_send_.integrity_verified = false;
    }
    cancel_attachment_verification();

    if (refresh_open_history_after_dialogs_) {
        // The transport died during the mandatory unknown-peer reconciliation.
        // Re-arm the dialog refresh on the replacement connection.
        refresh_open_history_after_dialogs_ = false;
        refresh_after_updates_ = true;
        force_dialog_refresh_after_updates_ = true;
    }
    if (difference_waiting_for_dialogs_ ||
        difference_dialogs_reconciled_) {
        // No reconciliation marker is durable. If the transport is replaced
        // before the follow-up difference commits, repeat getDialogs while the
        // old cursor is still safely persisted.
        difference_waiting_for_dialogs_ = true;
        difference_dialogs_reconciled_ = false;
        refresh_after_updates_ = true;
        force_dialog_refresh_after_updates_ = true;
    }
    if (channel_difference_waiting_for_dialogs_ > 0 ||
        channel_difference_dialogs_reconciled_ > 0) {
        // The dialog-save acknowledgement is process-local. Reconcile again
        // after replacing the socket while the old channel pts is durable.
        const std::int64_t channel_id =
            channel_difference_waiting_for_dialogs_ > 0
                ? channel_difference_waiting_for_dialogs_
                : channel_difference_dialogs_reconciled_;
        channel_difference_waiting_for_dialogs_ = channel_id;
        channel_difference_dialogs_reconciled_ = 0;
        if (std::find(pending_channel_update_sync_.begin(),
                      pending_channel_update_sync_.end(), channel_id) ==
            pending_channel_update_sync_.end()) {
            pending_channel_update_sync_.insert(
                pending_channel_update_sync_.begin(), channel_id);
        }
        refresh_after_updates_ = true;
        force_dialog_refresh_after_updates_ = true;
    }

    if (upload_request_id_ != 0 && pending_send_.active &&
        pending_send_.state == MessageState::Sending) {
        pending_send_.state = MessageState::Queued;
        pending_send_.error = "Upload will continue after reconnecting";
        std::string persist_error;
        if (!persist_pending_send(persist_error)) {
            trace("could not checkpoint interrupted upload: " +
                  persist_error);
        }
    } else if (send_request_id_ != 0 && pending_send_.active &&
        pending_send_.state == MessageState::Sending) {
        // The answer to an in-flight send cannot arrive on a new socket.
        pending_send_.state = MessageState::Unknown;
        pending_send_.error = "Delivery not confirmed";
        std::string persist_error;
        if (!persist_pending_send(persist_error)) {
            trace("could not checkpoint disconnected outbox: " +
                  persist_error);
        }
    }
    if (active_channel_update_sync_id_ > 0 &&
        std::find(pending_channel_update_sync_.begin(),
                  pending_channel_update_sync_.end(),
                  active_channel_update_sync_id_) ==
            pending_channel_update_sync_.end()) {
        pending_channel_update_sync_.insert(
            pending_channel_update_sync_.begin(),
            active_channel_update_sync_id_);
    }
    requeue_active_read_report(true);
    contacts_request_id_ = 0;
    contact_search_request_id_ = 0;
    contact_search_in_flight_query_.clear();
    contact_search_pending_query_.clear();
    contact_search_due_us_ = 0;
    if (server_search_query_ready(model_.contact_filter)) {
        contact_search_pending_query_ = model_.contact_filter;
        contact_search_due_us_ = platform::unix_time_microseconds() +
                                 kContactSearchDebounceUs;
    }
    dialogs_request_id_ = 0;
    dialog_pin_request_id_ = 0;
    pending_dialog_pin_ = {};
    top_peers_request_id_ = 0;
    recent_stickers_request_id_ = 0;
    faved_stickers_request_id_ = 0;
    sticker_packs_request_id_ = 0;
    custom_emoji_packs_request_id_ = 0;
    sticker_pack_request_id_ = 0;
    queued_sticker_pack_ = {};
    queued_sticker_pack_custom_emoji_ = false;
    sticker_favorite_request_id_ = 0;
    custom_emoji_request_id_ = 0;
    pending_custom_emoji_ids_.clear();
    history_request_id_ = 0;
    forum_topics_request_id_ = 0;
    topic_history_request_id_ = 0;
    forum_topics_loading_ = false;
    forum_topics_loading_more_ = false;
    forum_topics_loading_peer_ = {};
    topic_history_loading_ = false;
    topic_history_loading_peer_ = {};
    topic_history_loading_id_ = 0;
    topic_history_prepend_ = false;
    topic_history_requires_single_record_ = false;
    pending_topic_history_.clear();
    send_request_id_ = 0;
    upload_request_id_ = 0;
    read_request_id_ = 0;
    updates_request_id_ = 0;
    channel_updates_request_id_ = 0;
    active_channel_update_sync_id_ = 0;
    media_request_id_ = 0;
    logout_request_id_ = 0;
    contacts_loading_ = false;
    dialogs_loading_ = false;
    dialogs_loading_more_ = false;
    dialogs_loading_folder_id_ = 0;
    dialogs_reconciliation_request_ = false;
    dialogs_more_available_ = false;
    dialogs_offset_date_ = 0;
    dialogs_offset_id_ = 0;
    dialogs_offset_peer_ = {};
    dialogs_server_items_seen_ = 0;
    dialogs_confirmed_peers_ = 0;
    archive_more_available_ = false;
    archive_offset_date_ = 0;
    archive_offset_id_ = 0;
    archive_offset_peer_ = {};
    archive_server_items_seen_ = 0;
    archive_confirmed_peers_ = 0;
    archive_refresh_wanted_ = model_.archive_open;
    model_.archive_loading = false;
    dialogs_live_promotions_.clear();
    dialogs_live_pin_updates_.clear();
    dialogs_live_deletions_.clear();
    dialogs_live_message_flags_.clear();
    dialogs_live_hidden_peers_.clear();
    top_peers_loading_ = false;
    recent_stickers_loading_ = false;
    faved_stickers_loading_ = false;
    sticker_packs_loading_ = false;
    custom_emoji_packs_loading_ = false;
    opened_sticker_pack_loading_ = false;
    custom_emoji_loading_ = false;
    history_loading_ = false;
    history_prepend_ = false;
    contacts_synced_ = false;
    pending_history_.clear();
    cancel_media_completion(true);
    pending_media_ = {};
    media_transport_phase_ = MediaTransportPhase::Idle;
    media_target_dc_id_ = 0;
    media_transfer_address_.clear();
    media_transfer_port_ = 0;
    media_exported_authorization_ = {};
    media_request_body_.clear();
    // Config endpoints have an expiry and are cheap to fetch once per chat
    // connection. Never carry a stale media route across a reconnect.
    media_dc_options_.clear();
    media_api_initialized_ = false;
    media_reauth_attempted_ = false;
    media_migrate_attempted_ = false;
    media_failures_.clear();
    history_requires_single_record_ = false;
    update_sync_phase_ = UpdateSyncPhase::Idle;
    update_sync_again_ = true;
    next_update_sync_us_ = 0;
    update_sync_retry_attempt_ = 0;
    next_channel_update_sync_us_ = 0;
    channel_update_sync_retry_attempt_ = 0;
    // Opening the new socket is not enough: restore the visible conversation
    // once the fresh dialog page has arrived, including a forum topic.
    refresh_open_history_after_dialogs_ = model_.chat_open || model_.forum_open;
    api_initialized_ = false;
    connection_ = std::make_unique<mtproto::Connection>(session_, runtime_state_);
    ++connection_generation_;
    if (!connection_->start(error)) {
        connection_.reset();
        set_error("Connection failed", error);
        return false;
    }
    model_.phase = AppPhase::Connecting;
    model_.status = "Connecting to Telegram";
    model_.detail = "Checking for new messages";
    refresh_capabilities();
    return true;
}

void AppController::enter_session_revoked() {
    stop_calls(false);
    reset_notifications(false);
    reset_message_tools();
    edit_request_id_ = delete_request_id_ = reaction_request_id_ = 0;
    pending_confirmed_edit_ = {};
    pending_confirmed_delete_ = {};
    pending_confirmed_reaction_ = {};
    model_.confirmed_edit_pending = false;
    stop_media_key_thread();
    reset_media_transport(true);
    if (upload_request_id_ != 0 && pending_send_.active &&
        pending_send_.state == MessageState::Sending) {
        pending_send_.state = MessageState::Queued;
        pending_send_.error = "Upload paused until you sign in again";
        std::string persist_error;
        if (!persist_pending_send(persist_error)) {
            trace("could not checkpoint revoked-session upload: " +
                  persist_error);
        }
    } else if (send_request_id_ != 0 && pending_send_.active &&
        pending_send_.state == MessageState::Sending) {
        pending_send_.state = MessageState::Unknown;
        pending_send_.error = "Delivery not confirmed";
        std::string persist_error;
        if (!persist_pending_send(persist_error)) {
            trace("could not checkpoint revoked-session outbox: " +
                  persist_error);
        }
    }
    if (connection_) {
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    next_reconnect_us_ = 0;
    next_dialog_sync_us_ = 0;
    next_update_sync_us_ = 0;
    next_channel_update_sync_us_ = 0;
    reconnect_attempt_ = 0;
    dialog_sync_retry_attempt_ = 0;
    update_sync_retry_attempt_ = 0;
    channel_update_sync_retry_attempt_ = 0;
    contacts_request_id_ = 0;
    contact_search_request_id_ = 0;
    contact_search_due_us_ = 0;
    contact_search_pending_query_.clear();
    contact_search_in_flight_query_.clear();
    contact_search_peers_.clear();
    model_.contact_search_loading = false;
    dialogs_request_id_ = 0;
    dialog_pin_request_id_ = 0;
    pending_dialog_pin_ = {};
    top_peers_request_id_ = 0;
    recent_stickers_request_id_ = 0;
    faved_stickers_request_id_ = 0;
    sticker_packs_request_id_ = 0;
    custom_emoji_packs_request_id_ = 0;
    sticker_pack_request_id_ = 0;
    sticker_favorite_request_id_ = 0;
    custom_emoji_request_id_ = 0;
    pending_custom_emoji_ids_.clear();
    history_request_id_ = 0;
    forum_topics_request_id_ = 0;
    topic_history_request_id_ = 0;
    forum_topics_loading_ = false;
    forum_topics_loading_more_ = false;
    forum_topics_loading_peer_ = {};
    topic_history_loading_ = false;
    topic_history_loading_peer_ = {};
    topic_history_loading_id_ = 0;
    topic_history_prepend_ = false;
    topic_history_requires_single_record_ = false;
    pending_topic_history_.clear();
    send_request_id_ = 0;
    upload_request_id_ = 0;
    requeue_active_read_report(true);
    updates_request_id_ = 0;
    channel_updates_request_id_ = 0;
    active_channel_update_sync_id_ = 0;
    pending_channel_update_sync_.clear();
    media_request_id_ = 0;
    logout_request_id_ = 0;
    update_sync_phase_ = UpdateSyncPhase::Idle;
    update_sync_again_ = false;
    contacts_loading_ = false;
    dialogs_loading_ = false;
    dialogs_loading_more_ = false;
    dialogs_loading_folder_id_ = 0;
    dialogs_reconciliation_request_ = false;
    dialogs_more_available_ = false;
    dialogs_offset_date_ = 0;
    dialogs_offset_id_ = 0;
    dialogs_offset_peer_ = {};
    dialogs_server_items_seen_ = 0;
    dialogs_confirmed_peers_ = 0;
    archive_more_available_ = false;
    archive_offset_date_ = 0;
    archive_offset_id_ = 0;
    archive_offset_peer_ = {};
    archive_server_items_seen_ = 0;
    archive_confirmed_peers_ = 0;
    archive_refresh_wanted_ = false;
    model_.archive_loading = false;
    dialogs_live_promotions_.clear();
    dialogs_live_pin_updates_.clear();
    dialogs_live_deletions_.clear();
    dialogs_live_message_flags_.clear();
    dialogs_live_hidden_peers_.clear();
    top_peers_loading_ = false;
    recent_stickers_loading_ = false;
    faved_stickers_loading_ = false;
    custom_emoji_loading_ = false;
    sticker_packs_loading_ = false;
    custom_emoji_packs_loading_ = false;
    opened_sticker_pack_loading_ = false;
    recent_stickers_.clear();
    recent_stickers_hash_ = 0;
    faved_stickers_.clear();
    faved_stickers_hash_ = 0;
    installed_sticker_packs_.clear();
    installed_sticker_packs_hash_ = 0;
    installed_custom_emoji_packs_.clear();
    installed_custom_emoji_packs_hash_ = 0;
    opened_sticker_pack_ = {};
    opened_sticker_pack_stickers_.clear();
    opened_sticker_pack_custom_emoji_ = false;
    queued_sticker_pack_ = {};
    queued_sticker_pack_custom_emoji_ = false;
    custom_emoji_documents_.clear();
    custom_emoji_unavailable_ids_.clear();
    custom_emoji_thumbnail_unavailable_ids_.clear();
    custom_emoji_animation_unavailable_ids_.clear();
    history_loading_ = false;
    cancel_media_completion(true);
    pending_media_ = {};
    requested_media_ = {};
    model_.chat_open = false;
    model_.forum_open = false;
    model_.forum_loading = false;
    model_.active_topic_id = 0;
    model_.active_topic_title.clear();
    active_forum_peer_ = {};
    active_topic_id_ = 0;
    model_.connected = false;
    model_.can_compose = false;
    model_.cached_read_only = false;
    model_.phase = AppPhase::SessionRevoked;
    model_.status = "Sign in again";
    model_.detail =
        "This console is no longer signed in. Saved chats are still readable.";
    rebuild_model();
}

bool AppController::begin_logout() {
    if (logout_request_id_ != 0 || model_.logout_pending) return false;
    if (pending_send_.active || send_request_id_ != 0) {
        model_.status = "Message still sending";
        model_.detail = "Wait for delivery before logging out";
        return false;
    }
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        model_.status = "Could not log out";
        model_.detail = "Reconnect to Telegram, then try again";
        return false;
    }
    std::vector<std::uint8_t> request = mtproto::make_auth_log_out();
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, logout_request_id_, error)) {
        logout_request_id_ = 0;
        model_.logout_pending = false;
        model_.status = "Could not log out";
        model_.detail = "Your account is still connected on this console";
        return false;
    }
    api_initialized_ = true;
    model_.logout_pending = true;
    model_.status = "Logging out";
    model_.detail = "Waiting for Telegram";
    refresh_capabilities();
    return true;
}

bool AppController::remove_cached_media(std::string* error) {
    media_file_index_.clear();
    std::vector<std::string> paths;
    const auto collect_media = [this, &paths](const mtproto::ApiMedia& media) {
        const std::string path = media_file_path(state_path_, media);
        if (!path.empty()) paths.push_back(path);
    };
    for (const auto& history : histories_) {
        for (const mtproto::ApiMessage& message : history) {
            collect_media(message.media_info);
        }
    }
    for (const mtproto::ApiMessage& preview : dialog_previews_) {
        collect_media(preview.media_info);
    }
    for (const cache::ForumTopicsCache& forum : forum_topics_) {
        for (const mtproto::ApiForumTopic& topic : forum.topics) {
            collect_media(topic.preview.media_info);
        }
    }
    for (const cache::ForumTopicHistoryCache& history :
         forum_topic_histories_) {
        for (const mtproto::ApiMessage& message : history.messages) {
            collect_media(message.media_info);
        }
    }
    const bool directory_read =
        collect_cached_media_paths(state_path_, paths, error);
    return remove_cached_media_paths(paths, error) && directory_read;
}

void AppController::complete_logout() {
    reset_sponsored();
    stop_calls(false);
    cancel_cache_continuations();
    drain_runtime_checkpoints();
    cancel_media_completion(true);
    drain_cache_writer();
    reset_message_tools();
    const std::int64_t logged_out_user_id = session_.user_id;
    const std::int32_t active_media_dc = media_target_dc_id_;
    stop_media_key_thread();
    reset_media_transport(true);
    if (active_media_dc > 0) {
        remove_media_session_cache(active_media_dc, logged_out_user_id);
    }
    for (const mtproto::AuthDcOption& option : media_dc_options_) {
        if (option.dc_id > 0 && option.dc_id != active_media_dc) {
            remove_media_session_cache(option.dc_id, logged_out_user_id);
        }
    }
    std::string media_clear_error;
    if (!remove_cached_media(&media_clear_error)) {
        trace("could not clear all cached media after logout: " +
              media_clear_error);
    }
    if (connection_) {
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    const auto remove_file = [](const std::string& path) {
        if (path.empty()) return;
        (void)std::remove(path.c_str());
        (void)std::remove((path + ".tmp").c_str());
        (void)std::remove((path + ".bak").c_str());
        (void)std::remove((path + ".bak.tmp").c_str());
        (void)std::remove((path + ".recover.tmp").c_str());
        (void)std::remove((path + ".replace-old").c_str());
        (void)std::remove((path + ".bak.replace-old").c_str());
    };
    std::string session_clear_error;
    if (!clear_session_files(session_path_, session_clear_error)) {
        trace("could not clear all account session generations: " +
              session_clear_error);
    }
    remove_file(state_path_);
    remove_dialog_cache_generations(cache_path_);
    remove_file(flood_wait_path_);
    const bool cloud_drafts_cleared = clear_cloud_drafts(state_path_ + ".draft-sync");
    if (!cloud_drafts_cleared) {
        trace("could not clear all cloud draft generations after logout");
    }
    std::string outbox_error;
    if (!outbox::clear(outbox_path_, outbox_error)) {
        trace("could not clear outbox generations after logout: " +
              outbox_error);
    }
    outbox_recovery_required_ = false;
    initialize();
    if (!cloud_drafts_cleared)
        model_.detail = "Signed out, but local drafts could not be fully removed. Check the SD card";
}

bool AppController::clear_cached_history() {
    cancel_media_completion(true);
    drain_cache_writer();
    if (session_.user_id <= 0) return false;

    // The connection owns the wire request, but the controller owns whether
    // its eventual reply is still admissible. Invalidate the complete local
    // history transaction before touching storage: a getHistory reply that
    // was already in flight must not repopulate a cache the user just cleared.
    invalidate_history_load();
    topic_history_request_id_ = 0;
    topic_history_loading_ = false;
    topic_history_loading_peer_ = {};
    topic_history_loading_id_ = 0;
    topic_history_prepend_ = false;
    topic_history_requires_single_record_ = false;
    pending_topic_history_.clear();

    stop_media_key_thread();
    reset_media_transport(true);
    cancel_media_completion(true);
    pending_media_ = {};
    requested_media_ = {};
    media_request_id_ = 0;
    media_failures_.clear();

    std::string media_error;
    if (!remove_cached_media(&media_error)) {
        trace("cache clear left media behind: " + media_error);
        rebuild_model();
        model_.status = "Could not clear cache";
        model_.detail = "Some files could not be removed. Check storage and try again";
        return false;
    }

    const bool previous_chat_open = model_.chat_open;
    std::vector<std::vector<mtproto::ApiMessage>> previous_histories =
        std::move(histories_);
    std::vector<bool> previous_history_loaded = std::move(history_loaded_);
    std::vector<bool> previous_history_complete = std::move(history_complete_);
    std::vector<cache::ForumTopicHistoryCache> previous_topic_histories =
        std::move(forum_topic_histories_);
    forum_topic_histories_.clear();
    histories_.resize(previous_histories.size());
    history_loaded_.assign(previous_histories.size(), false);
    history_complete_.assign(previous_histories.size(), false);
    std::vector<std::vector<std::uint8_t>> previous_thumbnails;
    std::vector<std::int32_t> previous_thumbnail_sizes;
    previous_thumbnails.reserve(dialog_previews_.size());
    previous_thumbnail_sizes.reserve(dialog_previews_.size());
    for (mtproto::ApiMessage& preview : dialog_previews_) {
        previous_thumbnails.push_back(
            std::move(preview.media_info.thumbnail));
        previous_thumbnail_sizes.push_back(preview.media_info.thumbnail_size);
        preview.media_info.thumbnail_size = 0;
    }
    struct ForumPreviewThumbnail {
        std::size_t forum = 0;
        std::size_t topic = 0;
        std::vector<std::uint8_t> bytes;
        std::int32_t size = 0;
    };
    std::vector<ForumPreviewThumbnail> previous_forum_thumbnails;
    for (std::size_t forum_index = 0; forum_index < forum_topics_.size();
         ++forum_index) {
        for (std::size_t topic_index = 0;
             topic_index < forum_topics_[forum_index].topics.size();
             ++topic_index) {
            mtproto::ApiMedia& media =
                forum_topics_[forum_index].topics[topic_index]
                    .preview.media_info;
            if (media.thumbnail.empty() && media.thumbnail_size == 0) continue;
            previous_forum_thumbnails.push_back(
                {forum_index, topic_index, std::move(media.thumbnail),
                 media.thumbnail_size});
            media.thumbnail_size = 0;
        }
    }
    const std::int32_t previous_active_topic_id = active_topic_id_;
    const std::string previous_active_topic_title = model_.active_topic_title;
    active_topic_id_ = 0;
    model_.active_topic_id = 0;
    model_.active_topic_title.clear();
    model_.chat_open = false;

    // A user-requested clear/retention operation must not leave an older
    // backup generation capable of restoring the data they just removed.
    std::string error;
    bool saved = false;
    bool durable_clear = false;
    invalidate_durable_cache();
    if (remove_dialog_cache_generations(cache_path_, &error)) {
        saved = save_dialog_cache(error);
        durable_clear = saved;
        if (!saved) {
            // save may have left a partial temporary. No cache at all is a safe
            // clear result; remove every generation once more before claiming
            // that outcome.
            std::string cleanup_error;
            invalidate_durable_cache();
            if (remove_dialog_cache_generations(cache_path_, &cleanup_error)) {
                durable_clear = true;
                model_.dialog_cache_bytes = 0;
            } else if (!cleanup_error.empty()) {
                if (!error.empty()) error += "; ";
                error += cleanup_error;
            }
        }
    }

    if (!durable_clear) {
        histories_ = std::move(previous_histories);
        history_loaded_ = std::move(previous_history_loaded);
        history_complete_ = std::move(previous_history_complete);
        forum_topic_histories_ = std::move(previous_topic_histories);
        for (std::size_t index = 0;
             index < dialog_previews_.size() &&
             index < previous_thumbnails.size(); ++index) {
            dialog_previews_[index].media_info.thumbnail =
                std::move(previous_thumbnails[index]);
            dialog_previews_[index].media_info.thumbnail_size =
                previous_thumbnail_sizes[index];
        }
        for (ForumPreviewThumbnail& thumbnail : previous_forum_thumbnails) {
            if (thumbnail.forum >= forum_topics_.size() ||
                thumbnail.topic >=
                    forum_topics_[thumbnail.forum].topics.size()) {
                continue;
            }
            mtproto::ApiMedia& media =
                forum_topics_[thumbnail.forum].topics[thumbnail.topic]
                    .preview.media_info;
            media.thumbnail = std::move(thumbnail.bytes);
            media.thumbnail_size = thumbnail.size;
        }
        active_topic_id_ = previous_active_topic_id;
        model_.active_topic_id = previous_active_topic_id;
        model_.active_topic_title = previous_active_topic_title;
        model_.chat_open = previous_chat_open;
        std::string restore_error;
        if (!save_dialog_cache(restore_error)) {
            trace("could not restore cache after failed clear: " +
                  restore_error);
        }
    }

    rebuild_model();
    model_.status = durable_clear ? "Cache cleared" : "Could not clear cache";
    model_.detail = durable_clear
                        ? (saved ? "Chats will download again when opened"
                                 : "Local cache removed; chats will download again")
                        : (error.empty()
                               ? "Check storage and try again"
                               : error);
    return durable_clear;
}

void AppController::apply_history_retention(std::int32_t days) {
    cancel_media_completion(true);
    drain_cache_writer();
    if (days != 0 && days != 7 && days != 30 && days != 90) return;
    history_retention_days_ = days;
    if (days == 0 || session_.user_id <= 0) return;
    const std::time_t now = std::time(nullptr);
    if (now <= 0) return;
    const std::int64_t cutoff = static_cast<std::int64_t>(now) -
                                static_cast<std::int64_t>(days) * 86400LL;
    // A page started under the old retention policy must not land after the
    // transaction and immediately persist messages older than the cutoff.
    invalidate_history_load();
    struct RemovedMessage {
        std::size_t history = 0;
        std::size_t position = 0;
        mtproto::ApiMessage message;
    };
    struct PreviousHistoryFlags {
        std::size_t history = 0;
        bool loaded = false;
        bool complete = false;
    };
    std::vector<RemovedMessage> removed_messages;
    std::vector<PreviousHistoryFlags> previous_flags;
    std::vector<std::string> media_to_remove;
    bool changed = false;
    for (std::size_t index = 0; index < histories_.size(); ++index) {
        std::vector<mtproto::ApiMessage>& history = histories_[index];
        bool pruned_history = false;
        for (std::size_t position = history.size(); position-- > 0;) {
            if (history[position].timestamp <= 0 ||
                history[position].timestamp >= cutoff) {
                continue;
            }
            if (!pruned_history) {
                previous_flags.push_back(
                    {index, history_loaded_[index], history_complete_[index]});
                pruned_history = true;
            }
            const std::string path =
                media_file_path(state_path_, history[position].media_info);
            if (!path.empty()) media_to_remove.push_back(path);
            removed_messages.push_back(
                {index, position, std::move(history[position])});
            history.erase(history.begin() +
                          static_cast<std::ptrdiff_t>(position));
            changed = true;
        }
        if (pruned_history) {
            if (index < history_complete_.size()) {
                history_complete_[index] = false;
            }
            if (history.empty() && index < history_loaded_.size()) {
                history_loaded_[index] = false;
            }
        }
    }
    if (!changed) return;

    // Telegram documents/photos can be referenced by more than one message.
    // Retention removes a physical file only when no retained projection still
    // points at it; otherwise pruning one old duplicate would break a newer
    // message that shares the same media id.
    std::sort(media_to_remove.begin(), media_to_remove.end());
    media_to_remove.erase(
        std::unique(media_to_remove.begin(), media_to_remove.end()),
        media_to_remove.end());
    std::vector<std::string> retained_media_paths;
    const auto collect_retained_media =
        [this, &retained_media_paths](const mtproto::ApiMessage& message) {
            const std::string path =
                media_file_path(state_path_, message.media_info);
            if (!path.empty()) retained_media_paths.push_back(path);
        };
    for (const auto& history : histories_) {
        for (const mtproto::ApiMessage& message : history) {
            collect_retained_media(message);
        }
    }
    for (const mtproto::ApiMessage& preview : dialog_previews_) {
        collect_retained_media(preview);
    }
    for (const mtproto::ApiMessage& message : pending_history_) {
        collect_retained_media(message);
    }
    std::sort(retained_media_paths.begin(), retained_media_paths.end());
    retained_media_paths.erase(
        std::unique(retained_media_paths.begin(), retained_media_paths.end()),
        retained_media_paths.end());
    media_to_remove.erase(
        std::remove_if(
            media_to_remove.begin(), media_to_remove.end(),
            [&retained_media_paths](const std::string& path) {
                return std::binary_search(retained_media_paths.begin(),
                                          retained_media_paths.end(), path);
            }),
        media_to_remove.end());

    const auto request_was_pruned =
        [this, &removed_messages](const mtproto::ApiInputPeer& peer,
                                  std::int32_t message_id) {
            if (message_id <= 0) return false;
            const mtproto::ApiPeerRef peer_ref = peer_ref_for(peer);
            return std::any_of(
                removed_messages.begin(), removed_messages.end(),
                [&peer_ref, message_id](const RemovedMessage& item) {
                    return item.message.id == message_id &&
                           peer_refs_equal(item.message.peer, peer_ref);
                });
        };
    if (pending_media_.active &&
        std::binary_search(media_to_remove.begin(), media_to_remove.end(),
                           pending_media_.path)) {
        // A downloader must not recreate an expired file after the unlink.
        stop_media_key_thread();
        reset_media_transport(true);
    }
    if (requested_media_.active &&
        request_was_pruned(requested_media_.peer,
                           requested_media_.message_id)) {
        requested_media_ = {};
    }
    media_failures_.erase(
        std::remove_if(
            media_failures_.begin(), media_failures_.end(),
            [&request_was_pruned](const MediaFailure& failure) {
                return request_was_pruned(failure.peer, failure.message_id);
            }),
        media_failures_.end());

    std::string error;
    if (!remove_cached_media_paths(media_to_remove, &error)) {
        // Keep the records when any backing file could not be removed. Files
        // already deleted are harmless: their messages remain represented and
        // can be downloaded again on demand.
        for (auto item = removed_messages.rbegin();
             item != removed_messages.rend(); ++item) {
            std::vector<mtproto::ApiMessage>& history =
                histories_[item->history];
            const std::size_t position =
                std::min(item->position, history.size());
            history.insert(
                history.begin() + static_cast<std::ptrdiff_t>(position),
                std::move(item->message));
        }
        for (const PreviousHistoryFlags& flags : previous_flags) {
            history_loaded_[flags.history] = flags.loaded;
            history_complete_[flags.history] = flags.complete;
        }
        rebuild_model();
        model_.status = "Could not update local history";
        model_.detail = "Some files could not be removed. Check storage and try again";
        return;
    }

    bool restored = false;
    const auto restore_in_memory = [this, &removed_messages, &previous_flags,
                                    &restored]() {
        if (restored) return;
        for (auto item = removed_messages.rbegin();
             item != removed_messages.rend(); ++item) {
            std::vector<mtproto::ApiMessage>& history =
                histories_[item->history];
            const std::size_t position =
                std::min(item->position, history.size());
            history.insert(
                history.begin() + static_cast<std::ptrdiff_t>(position),
                std::move(item->message));
        }
        for (const PreviousHistoryFlags& flags : previous_flags) {
            history_loaded_[flags.history] = flags.loaded;
            history_complete_[flags.history] = flags.complete;
        }
        restored = true;
    };
    const auto restore_and_checkpoint =
        [this, &restore_in_memory]() {
            restore_in_memory();
            std::string restore_error;
            if (!save_dialog_cache(restore_error)) {
                trace("could not restore cache after failed retention: " +
                      restore_error);
            }
        };

    bool saved = save_dialog_cache(error);
    bool failed_closed = false;
    if (!saved) {
        trace("could not persist retained history: " + error);
        // A full or interrupted SD write must not leave the old primary and
        // backup capable of silently restoring data outside the selected
        // retention window. Prefer an empty cache to that false promise.
        std::string removal_error;
        invalidate_durable_cache();
        if (remove_dialog_cache_generations(cache_path_, &removal_error)) {
            failed_closed = true;
            std::string retry_error;
            saved = save_dialog_cache(retry_error);
            if (!saved && !retry_error.empty()) error = retry_error;
        } else {
            if (!removal_error.empty()) error += "; " + removal_error;
            // No durable outcome was achieved. Restore the exact in-memory
            // order and flags so the UI cannot claim retention was applied.
            restore_and_checkpoint();
        }
    }
    if (saved) {
        // save_dialog_cache intentionally preserves the previous generation.
        // It predates the retention operation, so it must be removed before
        // reporting success; otherwise corruption of the primary could bring
        // expired messages back on the next boot.
        std::string backup_error;
        if (!remove_dialog_cache_backup_generations(cache_path_,
                                                    &backup_error)) {
            // Re-saving the already-retained primary rotates that same safe
            // generation into the backup even if unlink is unavailable.
            std::string rotate_error;
            if (!save_dialog_cache(rotate_error)) {
                saved = false;
                error = rotate_error.empty() ? backup_error : rotate_error;
                // The retained primary exists, but an older backup may still
                // be recoverable. Either remove every generation (safe empty
                // cache) or roll RAM back and checkpoint the pre-operation
                // projection. Never report success in the ambiguous middle.
                std::string removal_error;
                invalidate_durable_cache();
                if (remove_dialog_cache_generations(cache_path_,
                                                    &removal_error)) {
                    failed_closed = true;
                    std::string retry_error;
                    saved = save_dialog_cache(retry_error);
                    if (!saved && !retry_error.empty()) error = retry_error;
                } else {
                    if (!removal_error.empty()) {
                        if (!error.empty()) error += "; ";
                        error += removal_error;
                    }
                    restore_and_checkpoint();
                }
            }
        }
    }
    const bool retention_applied = saved || failed_closed;
    rebuild_model();
    model_.status = retention_applied ? "Local history updated"
                                      : "Could not update local history";
    model_.detail = retention_applied
                        ? "Older messages can download again when needed"
                        : (error.empty() ? "Try again when storage is available"
                                         : error);
}

void AppController::refresh_storage_stats() {
    model_.cached_message_count = 0;
    for (const auto& history : histories_) {
        model_.cached_message_count += history.size();
    }
    model_.pending_outbox_count =
        (pending_send_.active ? 1U : 0U) + queued_sends_.size();
    model_.pending_outbox = model_.pending_outbox_count > 0;
    model_.outbox_recovery_required = outbox_recovery_required_;
    // Byte totals are informational Settings data, not delivery state.
    // Coalesce refresh requests without restarting an in-progress scan.
    storage_stats_dirty_ = true;
}

void AppController::pump_storage_stats() {
    if (!storage_stats_requested_) return;
    platform::ScopedSlowTrace trace("storage-stats-step");
    if (storage_stat_files_.empty()) {
        if (!storage_stats_dirty_) return;
        storage_stats_dirty_ = false;
        storage_stat_cursor_ = 0;
        for (auto& bytes : storage_stat_bytes_) bytes = 0;
        storage_stat_files_.push_back({cache_path_, 0});
        storage_stat_files_.push_back({cache_path_ + ".bak", 0});
        storage_stat_files_.push_back({outbox_path_, 2});
        storage_stat_files_.push_back({outbox_path_ + ".bak", 2});
        for (int suffix = 0; suffix <= 8; ++suffix) {
            storage_stat_files_.push_back({outbox_path_ + ".corrupt" +
                (suffix == 0 ? std::string() : "." + std::to_string(suffix)), 2});
        }
        std::set<std::string> media_paths;
        const auto add_media = [&](const mtproto::ApiMedia& media) {
            const auto path = media_file_path(state_path_, media);
            if (!path.empty() && media_paths.insert(path).second) {
                storage_stat_files_.push_back({path, 1});
            }
        };
        for (const auto& history : histories_) {
            for (const auto& message : history) add_media(message.media_info);
        }
        for (const auto& preview : dialog_previews_) add_media(preview.media_info);
    }
    // A single SD metadata call per frame bounds work even on a slow card.
    // Publish complete totals together; a rebuild during this scan requests
    // a follow-up snapshot instead of starving completion.
    const auto& file = storage_stat_files_[storage_stat_cursor_++];
    storage_stat_bytes_[file.category] +=
        std::max<std::int64_t>(0, existing_file_size(file.path));
    if (storage_stat_cursor_ < storage_stat_files_.size()) return;
    model_.dialog_cache_bytes = storage_stat_bytes_[0];
    model_.media_cache_bytes = storage_stat_bytes_[1];
    model_.outbox_bytes = storage_stat_bytes_[2];
    storage_stat_files_.clear();
    storage_stat_cursor_ = 0;
    storage_stats_requested_ = false;
}

bool AppController::send_auth_request(const std::vector<std::uint8_t>& body,
                                      std::string& error) {
    error.clear();
    if (!auth_mode_ || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        error = "Telegram login connection is not open";
        return false;
    }
    if (auth_request_id_ != 0) {
        error = "Telegram login request is already in flight";
        return false;
    }
    if (body.empty()) {
        error = "Telegram login request is empty";
        return false;
    }

    std::vector<std::uint8_t> request = body;
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
    }
    if (request.empty() || !connection_->send_rpc(request, auth_request_id_, error)) {
        auth_request_id_ = 0;
        return false;
    }
    auth_request_sent_us_ = platform::monotonic_time_microseconds();
    // initConnection belongs around the first auth request. Subsequent
    // auth.sendCode/auth.signIn/account.getPassword calls use the same
    // initialized encrypted connection.
    api_initialized_ = true;
    return true;
}

bool AppController::start_auth_key_exchange(
    std::int32_t dc_id,
    const std::vector<mtproto::AuthDcOption>& endpoints) {
    if (dc_id <= 0 || auth_key_thread_.joinable()) return false;
    std::vector<mtproto::AuthDcOption> candidates =
        auth_key_candidates(dc_id, endpoints);
    if (candidates.empty()) return false;

    {
        std::lock_guard<std::mutex> lock(auth_key_mutex_);
        auth_key_task_ = {};
    }
    auth_key_cancel_ = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<std::atomic<bool>> cancellation = auth_key_cancel_;
    auth_key_thread_ = std::thread(
        [this, dc_id, candidates = std::move(candidates), cancellation] {
            AuthKeyTask task;
            task.dc_id = dc_id;
            const auto publish = [this](AuthKeyTask&& completed) {
                std::lock_guard<std::mutex> lock(auth_key_mutex_);
                auth_key_task_ = std::move(completed);
                auth_key_task_.done = true;
            };
            if (cancellation->load(std::memory_order_relaxed)) {
                task.error = "Telegram connection cancelled";
                publish(std::move(task));
                return;
            }
            std::string internet_detail;
            if (network_.probe_internet(3000, internet_detail)) {
                append_auth_debug(task.debug_detail, internet_detail);
            } else {
                append_auth_debug(task.debug_detail,
                                  "internet unavailable (" + internet_detail +
                                      ")");
            }
            if (cancellation->load(std::memory_order_relaxed)) {
                task.error = "Telegram connection cancelled";
                publish(std::move(task));
                return;
            }

            std::string clock_error;
            if (network_.synchronize_clock(3000, clock_error)) {
                append_auth_debug(task.debug_detail, "clock: synchronized");
            } else {
                trace("clock sync unavailable: " + clock_error);
                append_auth_debug(task.debug_detail,
                                  "clock: unavailable (" + clock_error + ")");
            }

            for (std::size_t index = 0; index < candidates.size(); ++index) {
                if (cancellation->load(std::memory_order_relaxed)) {
                    task.error = "Telegram connection cancelled";
                    break;
                }
                const mtproto::AuthDcOption& endpoint = candidates[index];
                task.error.clear();
                task.auth_key = {};
                task.time_offset = 0;
                task.server_salt = 0;
                if (mtproto::create_auth_key(
                        endpoint.address, endpoint.port, dc_id, task.auth_key,
                        task.time_offset, task.server_salt, task.error,
                        cancellation.get())) {
                    task.success = true;
                    task.server_address = endpoint.address;
                    task.server_port = endpoint.port;
                    append_auth_debug(
                        task.debug_detail,
                        "auth: " + endpoint.address + ":" +
                            std::to_string(endpoint.port) + " ready");
                    break;
                }
                if (cancellation->load(std::memory_order_relaxed)) break;

                const std::string endpoint_error =
                    task.error.empty() ? "auth exchange failed" : task.error;
                append_auth_debug(task.debug_detail,
                                  "auth " + endpoint.address + ": " +
                                      endpoint_error);
                if (!can_retry_auth_endpoint(endpoint_error) ||
                    index + 1 == candidates.size()) {
                    break;
                }
            }
            publish(std::move(task));
        });
    return true;
}

bool AppController::begin_native_login() {
    stop_calls(false);
    cancel_cache_continuations();
    drain_runtime_checkpoints();
    cancel_media_completion(true);
    drain_cache_writer();
    // Reap a completed cancellable worker here; never start two handshakes on
    // top of one another.
    poll_native_login();
    if (auth_mode_ && connection_) {
        return true;
    }
    if (auth_key_thread_.joinable()) {
        model_.phase = AppPhase::AuthConnecting;
        model_.status = "Signing you in";
        model_.detail = "Please wait";
        return false;
    }
    if (!client_config::credentials_configured()) {
        model_.connected = false;
        model_.can_compose = false;
        model_.phase = AppPhase::SessionUnavailable;
        model_.status = "Login unavailable";
        model_.detail = "This build has no Telegram API configuration";
        return false;
    }

    // A rejected session is still the key for its account-bound cache. Keep
    // it aside until login succeeds so B can cancel back to cached reading.
    // Retries from the phone form must not overwrite this saved copy with the
    // temporary, empty auth session.
    if (model_.phase == AppPhase::SessionRevoked) {
        auth_previous_session_ = session_;
        auth_from_revoked_ = auth_previous_session_.user_id > 0;
    } else if (!auth_from_revoked_) {
        auth_previous_session_ = {};
    }

    if (connection_) {
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    next_reconnect_us_ = 0;
    next_dialog_sync_us_ = 0;
    next_update_sync_us_ = 0;
    next_channel_update_sync_us_ = 0;
    reconnect_attempt_ = 0;
    dialog_sync_retry_attempt_ = 0;
    update_sync_retry_attempt_ = 0;
    channel_update_sync_retry_attempt_ = 0;
    updates_request_id_ = 0;
    channel_updates_request_id_ = 0;
    active_channel_update_sync_id_ = 0;
    pending_channel_update_sync_.clear();
    if (difference_waiting_for_dialogs_ ||
        difference_dialogs_reconciled_) {
        difference_waiting_for_dialogs_ = true;
        difference_dialogs_reconciled_ = false;
        refresh_after_updates_ = true;
        force_dialog_refresh_after_updates_ = true;
    }
    if (channel_difference_waiting_for_dialogs_ > 0 ||
        channel_difference_dialogs_reconciled_ > 0) {
        const std::int64_t channel_id =
            channel_difference_waiting_for_dialogs_ > 0
                ? channel_difference_waiting_for_dialogs_
                : channel_difference_dialogs_reconciled_;
        channel_difference_waiting_for_dialogs_ = channel_id;
        channel_difference_dialogs_reconciled_ = 0;
        pending_channel_update_sync_.push_back(channel_id);
        refresh_after_updates_ = true;
        force_dialog_refresh_after_updates_ = true;
    }
    update_sync_phase_ = UpdateSyncPhase::Idle;
    update_sync_again_ = false;
    drain_cache_writer();
    session_ = {};
    recent_stickers_.clear();
    recent_stickers_hash_ = 0;
    recent_stickers_request_id_ = 0;
    recent_stickers_loading_ = false;
    faved_stickers_.clear();
    faved_stickers_hash_ = 0;
    faved_stickers_request_id_ = 0;
    installed_sticker_packs_.clear();
    installed_sticker_packs_hash_ = 0;
    sticker_packs_request_id_ = 0;
    sticker_packs_loading_ = false;
    installed_custom_emoji_packs_.clear();
    installed_custom_emoji_packs_hash_ = 0;
    custom_emoji_packs_request_id_ = 0;
    custom_emoji_packs_loading_ = false;
    opened_sticker_pack_ = {};
    opened_sticker_pack_stickers_.clear();
    opened_sticker_pack_custom_emoji_ = false;
    queued_sticker_pack_ = {};
    queued_sticker_pack_custom_emoji_ = false;
    sticker_pack_request_id_ = 0;
    opened_sticker_pack_loading_ = false;
    sticker_favorite_request_id_ = 0;
    dialog_pin_request_id_ = 0;
    pending_dialog_pin_ = {};
    faved_stickers_loading_ = false;
    auth_request_id_ = 0;
    auth_phone_.clear();
    auth_phone_code_hash_.clear();
    auth_password_ = {};
    auth_dc_options_.clear();
    auth_qr_import_token_.clear();
    auth_password_retry_notice_ = false;
    auth_phone_submit_pending_ = false;
    auth_wait_until_us_ = 0;
    auth_resume_attempts_ = 0;
    auth_resume_due_us_ = 0;
    auth_resume_action_ = AuthResume::None;
    auth_qr_auto_refresh_us_ = 0;
    auth_mode_ = true;
    api_initialized_ = false;
    model_.connected = false;
    model_.can_compose = false;
    model_.chat_open = false;
    model_.cached_read_only = false;
    model_.auth_phone.clear();
    model_.auth_qr_url.clear();
    model_.auth_qr_expires = 0;
    model_.phase = AppPhase::AuthConnecting;
    model_.status = "Connecting to Telegram";
    model_.detail = "Checking your connection";
    model_.debug_detail.clear();

    std::string error;
    if (!network_.initialize(error)) {
        auth_mode_ = false;
        model_.debug_detail = error;
        if (schedule_login_retry(error)) {
            model_.phase = AppPhase::AuthConnecting;
            model_.status = "Connecting to Telegram";
            model_.detail = "Waiting for Wi-Fi. Trying again automatically";
            return false;
        }
        model_.phase = AppPhase::AuthPhone;
        model_.status = "Login failed";
        model_.detail = "Telegram is unavailable on this connection. Press Y to try again";
        return false;
    }

    mtproto::AuthDcOption primary;
    primary.dc_id = client_config::kDefaultDcId;
    primary.address = client_config::kDefaultDcAddress;
    primary.port = client_config::kDefaultPort;
    mtproto::AuthDcOption fallback = primary;
    fallback.address = client_config::kDefaultDcFallbackAddress;
    if (!start_auth_key_exchange(client_config::kDefaultDcId,
                                 {primary, fallback})) {
        auth_mode_ = false;
        model_.phase = AppPhase::AuthPhone;
        model_.status = "Couldn't sign you in";
        model_.detail = "Please try again";
        return false;
    }
    return true;
}

void AppController::poll_native_login() {
    if (!auth_key_thread_.joinable()) {
        return;
    }

    bool done = false;
    {
        std::lock_guard<std::mutex> lock(auth_key_mutex_);
        done = auth_key_task_.done;
    }
    if (!done) {
        model_.status = "Connecting to Telegram";
        model_.detail = "This may take a moment";
        return;
    }

    auth_key_thread_.join();
    auth_key_cancel_.reset();
    AuthKeyTask task;
    {
        std::lock_guard<std::mutex> lock(auth_key_mutex_);
        task = std::move(auth_key_task_);
        auth_key_task_ = {};
    }

    // B can cancel the UI while the bootstrap worker unwinds. Its result is
    // deliberately discarded instead of resurrecting a login screen the user
    // already left.
    if (!auth_mode_ || model_.phase != AppPhase::AuthConnecting) {
        return;
    }
    if (!task.success) {
        trace("auth key exchange failed: " + task.error);
        log_diagnostic("auth-key", task.debug_detail.empty()
                                       ? task.error
                                       : task.error + " | " + task.debug_detail);
        auth_mode_ = false;
        model_.connected = false;
        model_.can_compose = false;
        model_.debug_detail = task.debug_detail.empty()
                                  ? task.error
                                  : task.debug_detail;
        if (auth_qr_import_token_.empty() && schedule_login_retry(task.error)) {
            // Same screen the handshake was already drawing, so nothing
            // flickers between attempts.
            model_.phase = AppPhase::AuthConnecting;
            model_.status = "Connecting to Telegram";
            model_.detail = "Waiting for Wi-Fi. Trying again automatically";
            return;
        }
        model_.phase = auth_qr_import_token_.empty()
                           ? AppPhase::AuthPhone
                           : AppPhase::AuthQrExpired;
        model_.status = "Couldn't sign you in";
        model_.auth_phone = auth_phone_;
        model_.detail = friendly_auth_connection_detail(task.error);
        return;
    }
    login_retry_attempt_ = 0;
    next_login_retry_us_ = 0;

    session_.dc_id = task.dc_id > 0 ? task.dc_id
                                    : client_config::kDefaultDcId;
    session_.port = task.server_port == 0 ? client_config::kDefaultPort
                                          : task.server_port;
    session_.api_id = client_config::api_id();
    session_.server_address = task.server_address.empty()
                                  ? client_config::kDefaultDcAddress
                                  : task.server_address;
    session_.auth_key = task.auth_key;
    runtime_state_ = {};
    std::int64_t session_id = 0;
    if (!make_session_id(session_id)) {
        auth_mode_ = false;
        model_.phase = AppPhase::AuthPhone;
        model_.status = "Couldn't sign you in";
        model_.auth_phone = auth_phone_;
        model_.detail = "Please try again";
        return;
    }
    runtime_state_.reset(session_id);
    runtime_state_.server_salt = task.server_salt;
    runtime_state_.time_offset_seconds = task.time_offset;

    std::string error;
    connection_ = std::make_unique<mtproto::Connection>(session_, runtime_state_);
    ++connection_generation_;
    if (!connection_->start(error)) {
        trace("auth connection start failed: " + error);
        connection_.reset();
        auth_mode_ = false;
        model_.phase = AppPhase::AuthPhone;
        model_.status = "Couldn't sign you in";
        model_.auth_phone = auth_phone_;
        model_.detail = friendly_auth_connection_detail(error);
    }
}

bool AppController::request_auth_config() {
    auth_flow_qr_ = true;
    model_.phase = AppPhase::AuthQrConfig;
    model_.status = "Preparing QR sign-in";
    model_.detail = "One moment";
    std::string error;
    if (!send_auth_request(mtproto::make_help_get_config(), error)) {
        model_.phase = AppPhase::AuthPhone;
        model_.status = "QR sign-in unavailable";
        model_.detail = "Enter your phone number instead";
        return false;
    }
    return true;
}

bool AppController::request_login_qr() {
    if (auth_wait_until_us_ != 0) {
        const std::int64_t now = platform::unix_time_microseconds();
        if (now < auth_wait_until_us_) {
            const std::int64_t seconds =
                (auth_wait_until_us_ - now + 999999LL) / 1000000LL;
            model_.phase = AppPhase::AuthQrExpired;
            model_.status = "Please wait before trying again";
            model_.detail = "New code available in " +
                            std::to_string(seconds) + " s";
            return false;
        }
        auth_wait_until_us_ = 0;
    }
    model_.auth_qr_url.clear();
    model_.auth_qr_expires = 0;
    if (!auth_mode_ || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        return begin_native_login();
    }
    model_.phase = AppPhase::AuthQrLoading;
    model_.status = "Creating sign-in code";
    model_.detail = "One moment";
    std::string error;
    if (!send_auth_request(mtproto::make_auth_export_login_token(
                               session_.api_id, client_config::api_hash()),
                           error)) {
        model_.phase = AppPhase::AuthQrExpired;
        model_.status = "Could not create code";
        model_.detail = "Press Y to try again";
        return false;
    }
    return true;
}

bool AppController::begin_qr_migration(
    const mtproto::AuthLoginToken& token) {
    cancel_cache_continuations();
    drain_runtime_checkpoints();
    if (token.kind != mtproto::AuthLoginTokenKind::MigrateTo ||
        token.dc_id <= 0 || token.token.empty()) {
        return false;
    }
    if (connection_) {
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    auth_request_id_ = 0;
    auth_qr_import_token_ = token.token;
    drain_cache_writer();
    session_ = {};
    runtime_state_ = {};
    api_initialized_ = false;
    model_.connected = false;
    model_.auth_qr_url.clear();
    model_.auth_qr_expires = 0;
    model_.phase = AppPhase::AuthConnecting;
    model_.status = "Finishing QR sign-in";
    model_.detail = "Almost there";
    if (!start_auth_key_exchange(token.dc_id, auth_dc_options_)) {
        auth_qr_import_token_.clear();
        model_.phase = AppPhase::AuthQrExpired;
        model_.status = "QR sign-in needs a new code";
        model_.detail = "Press Y to try again";
        return false;
    }
    return true;
}

void AppController::use_phone_login() {
    auth_flow_qr_ = false;
    auth_qr_auto_refresh_us_ = 0;
    model_.auth_qr_url.clear();
    model_.auth_qr_expires = 0;
    auth_qr_import_token_.clear();
    model_.phase = AppPhase::AuthPhone;
    model_.status = "Enter phone number";
    model_.detail = "Use your country code, for example +90";
}

void AppController::stop_native_login_thread() {
    if (auth_key_cancel_) {
        auth_key_cancel_->store(true, std::memory_order_relaxed);
    }
    if (auth_key_thread_.joinable()) {
        auth_key_thread_.join();
    }
    auth_key_cancel_.reset();
    std::lock_guard<std::mutex> lock(auth_key_mutex_);
    auth_key_task_ = {};
}

void AppController::cancel_native_login() {
    cancel_cache_continuations();
    drain_runtime_checkpoints();
    if (!auth_mode_ && model_.phase != AppPhase::AuthConnecting &&
        model_.phase != AppPhase::AuthQrConfig &&
        model_.phase != AppPhase::AuthQrLoading &&
        model_.phase != AppPhase::AuthQr &&
        model_.phase != AppPhase::AuthQrExpired &&
        model_.phase != AppPhase::AuthQrImporting &&
        model_.phase != AppPhase::AuthPhone &&
        model_.phase != AppPhase::AuthSendingCode &&
        model_.phase != AppPhase::AuthCode &&
        model_.phase != AppPhase::AuthPasswordLoading &&
        model_.phase != AppPhase::AuthPassword &&
        model_.phase != AppPhase::AuthSigningIn) {
        return;
    }
    if (auth_key_cancel_) {
        auth_key_cancel_->store(true, std::memory_order_relaxed);
    }
    if (connection_) {
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    auth_mode_ = false;
    auth_request_id_ = 0;
    auth_phone_.clear();
    model_.auth_phone.clear();
    model_.auth_qr_url.clear();
    model_.auth_qr_expires = 0;
    next_reconnect_us_ = 0;
    next_dialog_sync_us_ = 0;
    next_update_sync_us_ = 0;
    next_channel_update_sync_us_ = 0;
    reconnect_attempt_ = 0;
    dialog_sync_retry_attempt_ = 0;
    update_sync_retry_attempt_ = 0;
    channel_update_sync_retry_attempt_ = 0;
    updates_request_id_ = 0;
    channel_updates_request_id_ = 0;
    active_channel_update_sync_id_ = 0;
    pending_channel_update_sync_.clear();
    update_sync_phase_ = UpdateSyncPhase::Idle;
    update_sync_again_ = true;
    auth_phone_code_hash_.clear();
    auth_password_ = {};
    auth_dc_options_.clear();
    auth_qr_import_token_.clear();
    auth_password_retry_notice_ = false;
    auth_wait_until_us_ = 0;
    api_initialized_ = false;
    drain_cache_writer();
    session_ = {};
    model_.connected = false;
    model_.can_compose = false;
    model_.chat_open = false;
    if (auth_from_revoked_ && auth_previous_session_.user_id > 0) {
        session_ = auth_previous_session_;
        auth_previous_session_ = {};
        auth_from_revoked_ = false;
        model_.cached_read_only = false;
        model_.phase = AppPhase::SessionRevoked;
        model_.status = "Sign in again";
        model_.detail =
            "This console is no longer signed in. Saved chats are still readable.";
        rebuild_model();
        return;
    }
    auth_previous_session_ = {};
    auth_from_revoked_ = false;
    const bool native_login_configured =
        client_config::credentials_configured();
    model_.phase = native_login_configured ? AppPhase::AuthPhone
                                           : AppPhase::SessionUnavailable;
    model_.status = "Connect Telegram";
    model_.detail = native_login_configured
                        ? "Enter your phone number with country code"
                        : "This build has no Telegram API configuration";
    rebuild_model();
}

bool AppController::submit_login_input(const std::string& input) {
    // The first phone submit starts the native login transport. All later
    // steps require the encrypted connection, but the phone form itself must
    // remain usable after a failed attempt so Y can retry in place.
    if (!auth_mode_ && model_.phase != AppPhase::AuthPhone) {
        model_.status = "Login unavailable";
        model_.detail = "Press A to start login";
        return false;
    }
    if (auth_wait_until_us_ != 0) {
        const std::int64_t now = platform::unix_time_microseconds();
        if (now < auth_wait_until_us_) {
            const std::int64_t seconds =
                (auth_wait_until_us_ - now + 999999LL) / 1000000LL;
            model_.status = "Telegram asks to wait";
            model_.detail = "Retry in " + std::to_string(seconds) + " s";
            return false;
        }
        auth_wait_until_us_ = 0;
    }

    std::string error;
    if (model_.phase == AppPhase::AuthPhone && auth_flow_qr_) {
        // A QR sign-in never asks for a number. Whatever arrived here was
        // typed for another step (the two-step password, most likely) and
        // must not be parsed, sent or echoed as a phone number.
        model_.status = "Login connection lost";
        model_.detail = "Getting a new code";
        auth_qr_auto_refresh_us_ = platform::monotonic_time_microseconds();
        return false;
    }
    switch (model_.phase) {
        case AppPhase::AuthPhone: {
            const std::string phone = normalize_phone(input);
            if (phone.empty()) {
                model_.status = "Invalid phone number";
                model_.detail = "Use country code, for example +90...";
                return false;
            }
            if (!auth_mode_) {
                if (!begin_native_login()) {
                    // begin_native_login clears transient auth fields while
                    // rebuilding the secure transport. Keep the number in
                    // the form after a failed attempt.
                    auth_phone_ = phone;
                    model_.auth_phone = phone;
                    auth_phone_submit_pending_ = false;
                    return false;
                }
                // begin_native_login resets the transient auth fields while
                // creating the new key. Keep the user's phone until the
                // SocketConnected event can submit auth.sendCode.
                auth_phone_ = phone;
                model_.auth_phone = phone;
                auth_phone_submit_pending_ = true;
                return true;
            }
            if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
                model_.status = "Login connection lost";
                model_.detail = "Press Y to retry";
                return false;
            }
            auth_phone_ = phone;
            model_.phase = AppPhase::AuthSendingCode;
            model_.status = "Sending your code";
            model_.detail = "Telegram is sending it now";
            const std::vector<std::uint8_t> request = mtproto::make_auth_send_code(
                auth_phone_, session_.api_id, client_config::api_hash());
            if (!send_auth_request(request, error)) {
                model_.phase = AppPhase::AuthPhone;
                model_.status = "Could not send code";
                model_.detail = friendly_auth_connection_detail(error);
                return false;
            }
            return true;
        }
        case AppPhase::AuthCode: {
            if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
                model_.status = "Login connection lost";
                model_.detail = "Press B, then A to try again";
                return false;
            }
            const std::string code = normalize_code(input);
            if (code.empty()) {
                model_.status = "Invalid Telegram code";
                model_.detail = "Enter the digits from Telegram";
                return false;
            }
            model_.phase = AppPhase::AuthSigningIn;
            model_.status = "Checking your code";
            model_.detail = "One moment";
            log_diagnostic("auth-code", "signIn phone " + auth_phone_ +
                                            " code " + code + " hash " +
                                            std::to_string(
                                                auth_phone_code_hash_.size()));
            const std::vector<std::uint8_t> request = mtproto::make_auth_sign_in(
                auth_phone_, auth_phone_code_hash_, code);
            if (!send_auth_request(request, error)) {
                model_.phase = AppPhase::AuthCode;
                model_.status = "Could not check code";
                model_.detail = friendly_auth_connection_detail(error);
                return false;
            }
            return true;
        }
        case AppPhase::AuthPassword: {
            if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
                model_.status = "Login connection lost";
                model_.detail = "Press B, then A to try again";
                return false;
            }
            if (input.empty()) {
                model_.status = "Password required";
                model_.detail = "Enter your Telegram two-step password";
                return false;
            }
            model_.phase = AppPhase::AuthSigningIn;
            model_.status = "Checking your password";
            model_.detail = "One moment";
            const std::vector<std::uint8_t> request =
                mtproto::make_auth_check_password(auth_password_, input, error);
            if (request.empty() || !send_auth_request(request, error)) {
                model_.phase = AppPhase::AuthPassword;
                model_.status = "Could not check password";
                model_.detail = error.empty() ? "Invalid password request" : error;
                return false;
            }
            return true;
        }
        default:
            model_.status = "Login is busy";
            model_.detail = "Wait for Telegram to finish the current step";
            return false;
    }
}

void AppController::complete_native_login(std::int64_t user_id) {
    auth_flow_qr_ = false;
    auth_qr_auto_refresh_us_ = 0;
    auth_resume_attempts_ = 0;
    reset_sponsored();
    cancel_cache_continuations();
    drain_cache_writer();
    reset_message_tools();
    if (user_id <= 0) {
        model_.status = "Login failed";
        model_.detail = "Telegram returned no account identity";
        model_.phase = AppPhase::AuthCode;
        return;
    }
    const std::int64_t previous_user_id = auth_previous_session_.user_id;
    if (previous_user_id > 0 && previous_user_id != user_id) {
        next_privacy_check_us_ = 0;
        privacy_cache_retry_ = false;
        privacy_scan_all_media_ = false;
        privacy_media_cleanup_paths_.clear();
        privacy_expired_messages_.clear();
        // Cache and pending sends are account-bound. Never render them under
        // credentials for another Telegram account after re-pairing.
        remove_cached_media();
        remove_dialog_cache_generations(cache_path_);
        contacts_.clear();
        recent_dialog_peers_.clear();
        archived_dialog_peers_.clear();
        recent_pinned_peers_.clear();
        archived_pinned_peers_.clear();
        recent_dialog_user_ids_.clear();
        top_peer_user_ids_.clear();
        histories_.assign(1, {});
        history_loaded_.assign(1, false);
        history_complete_.assign(1, false);
        reset_notifications(true);
        forum_topics_.clear();
        forum_topic_histories_.clear();
        pending_topic_history_.clear();
        history_live_changes_ = {};
        topic_history_live_changes_ = {};
        history_view_peer_ = {};
        history_view_topic_id_ = 0;
        history_view_anchor_id_ = 0;
        forum_topics_request_id_ = 0;
        topic_history_request_id_ = 0;
        forum_topics_loading_ = false;
        forum_topics_loading_more_ = false;
        forum_topics_loading_peer_ = {};
        topic_history_loading_ = false;
        topic_history_loading_peer_ = {};
        topic_history_loading_id_ = 0;
        active_forum_peer_ = {};
        active_topic_id_ = 0;
        model_.forum_open = false;
        model_.forum_topics.clear();
        model_.active_topic_id = 0;
        model_.active_topic_title.clear();
        unread_counts_.assign(1, 0);
        dialog_previews_.assign(1, {});
        read_inbox_max_ids_.assign(1, 0);
        server_read_inbox_max_ids_.assign(1, 0);
        read_outbox_max_ids_.assign(1, 0);
        read_report_due_us_.assign(1, 0);
        read_request_id_ = 0;
        active_read_peer_ = {};
        active_read_max_id_ = 0;
    active_read_topic_id_ = 0;
        read_retry_attempt_ = 0;
        visible_history_indices_.clear();
        pending_history_.clear();
        cancel_media_completion(true);
    pending_media_ = {};
        requested_media_ = {};
        media_failures_.clear();
        clear_all_pending_sends();
        account_name_.clear();
        account_phone_.clear();
        last_sync_.clear();
        update_state_ = {};
        channel_update_states_.clear();
        channel_available_ranges_.clear();
        pending_channel_update_sync_.clear();
        active_channel_update_sync_id_ = 0;
        difference_waiting_for_dialogs_ = false;
        difference_dialogs_reconciled_ = false;
        channel_difference_waiting_for_dialogs_ = 0;
        channel_difference_dialogs_reconciled_ = 0;
        has_update_state_ = false;
        update_sync_phase_ = UpdateSyncPhase::Idle;
        update_sync_again_ = false;
        const std::int32_t previous_media_dc = media_target_dc_id_;
        stop_media_key_thread();
        reset_media_transport(true);
        if (previous_media_dc > 0) {
            remove_media_session_cache(previous_media_dc, previous_user_id);
        }
        for (const mtproto::AuthDcOption& option : media_dc_options_) {
            if (option.dc_id > 0 && option.dc_id != previous_media_dc) {
                remove_media_session_cache(option.dc_id, previous_user_id);
            }
        }
    }
    auth_previous_session_ = {};
    auth_from_revoked_ = false;
    session_.user_id = user_id;
    account_phone_ = auth_phone_;
    std::string error;
    if (!save_session(session_path_, session_, error)) {
        model_.status = "Login not saved";
        model_.detail = error.empty() ? "Could not save account on SD card" : error;
        model_.phase = AppPhase::AuthCode;
        return;
    }
    // A missing account session can send the user through login while a valid
    // account-bound outbox still exists. Reconcile it before this newly
    // authorized account is allowed to enqueue anything. Foreign or damaged
    // generations remain fail-closed and untouched.
    std::string outbox_error;
    if (!load_pending_send(outbox_error)) {
        trace("could not restore pending messages after login: " +
              outbox_error);
    }
    if (!save_runtime_state(error)) {
        trace("could not persist runtime state after login: " + error);
    }
    auth_mode_ = false;
    auth_request_id_ = 0;
    auth_phone_.clear();
    model_.auth_phone.clear();
    auth_phone_code_hash_.clear();
    auth_password_ = {};
    auth_dc_options_.clear();
    auth_qr_import_token_.clear();
    auth_phone_submit_pending_ = false;
    auth_wait_until_us_ = 0;
    model_.auth_qr_url.clear();
    model_.auth_qr_expires = 0;
    next_reconnect_us_ = 0;
    next_dialog_sync_us_ = 0;
    next_update_sync_us_ = 0;
    next_channel_update_sync_us_ = 0;
    reconnect_attempt_ = 0;
    dialog_sync_retry_attempt_ = 0;
    update_sync_retry_attempt_ = 0;
    channel_update_sync_retry_attempt_ = 0;
    updates_request_id_ = 0;
    channel_updates_request_id_ = 0;
    active_channel_update_sync_id_ = 0;
    pending_channel_update_sync_.clear();
    if (difference_waiting_for_dialogs_ ||
        difference_dialogs_reconciled_) {
        difference_waiting_for_dialogs_ = true;
        difference_dialogs_reconciled_ = false;
        refresh_after_updates_ = true;
        force_dialog_refresh_after_updates_ = true;
    }
    if (channel_difference_waiting_for_dialogs_ > 0 ||
        channel_difference_dialogs_reconciled_ > 0) {
        const std::int64_t channel_id =
            channel_difference_waiting_for_dialogs_ > 0
                ? channel_difference_waiting_for_dialogs_
                : channel_difference_dialogs_reconciled_;
        channel_difference_waiting_for_dialogs_ = channel_id;
        channel_difference_dialogs_reconciled_ = 0;
        pending_channel_update_sync_.push_back(channel_id);
        refresh_after_updates_ = true;
        force_dialog_refresh_after_updates_ = true;
    }
    update_sync_phase_ = UpdateSyncPhase::Idle;
    update_sync_again_ = true;
    model_.chat_open = false;
    model_.connected = true;
    model_.can_compose = false;
    model_.phase = AppPhase::Connected;
    model_.status = "Account connected";
    model_.detail = "Opening recent chats";
    rebuild_model();
    if (!begin_dialogs_load(false)) {
        schedule_dialog_sync_retry("post-login dialog sync did not start");
    }
    if (!begin_update_sync(false)) {
        schedule_update_sync("post-login update catch-up did not start");
    }
}

void AppController::handle_auth_result(const mtproto::ConnectionEvent& event) {
    auth_resume_attempts_ = 0;
    const AppPhase phase = model_.phase;
    auth_request_id_ = 0;
    std::string error;
    if (phase == AppPhase::AuthQrConfig) {
        std::vector<mtproto::AuthDcOption> options;
        if (!mtproto::parse_auth_dc_options(event.body, options, error)) {
            use_phone_login();
            model_.status = "QR sign-in unavailable";
            model_.detail = "Enter your phone number instead";
            return;
        }
        auth_dc_options_ = std::move(options);
        (void)request_login_qr();
        return;
    }
    if (phase == AppPhase::AuthQrLoading ||
        phase == AppPhase::AuthQrImporting) {
        mtproto::AuthLoginToken result;
        if (!mtproto::parse_auth_login_token(event.body, result, error)) {
            model_.phase = AppPhase::AuthQrExpired;
            model_.status = "Could not create sign-in code";
            model_.detail = "Press Y to try again";
            return;
        }
        if (result.kind == mtproto::AuthLoginTokenKind::Success) {
            complete_native_login(result.user_id);
            return;
        }
        if (result.kind == mtproto::AuthLoginTokenKind::MigrateTo) {
            if (!begin_qr_migration(result)) {
                model_.phase = AppPhase::AuthQrExpired;
                model_.status = "Sign-in code needs refreshing";
                model_.detail = "Press Y for a new code";
            }
            return;
        }
        const std::string url = mtproto::auth_login_token_url(result.token);
        if (url.empty() || url.size() > 106 || result.expires <= 0) {
            model_.phase = AppPhase::AuthQrExpired;
            model_.status = "Could not create sign-in code";
            model_.detail = "Press Y to try again";
            return;
        }
        auth_qr_import_token_.clear();
        model_.auth_qr_url = url;
        model_.auth_qr_expires = result.expires;
        if (platform::unix_time_microseconds() / 1000000LL >=
            model_.auth_qr_expires) {
            model_.phase = AppPhase::AuthQrExpired;
            model_.status = "Code expired";
            model_.detail = "Press Y for a new code";
        } else {
            model_.phase = AppPhase::AuthQr;
            model_.status = "Scan with Telegram";
            model_.detail = "Settings > Devices > Link Desktop Device";
        }
        return;
    }
    if (phase == AppPhase::AuthSendingCode) {
        mtproto::AuthSentCode result;
        if (!mtproto::parse_auth_sent_code(event.body, result, error)) {
            model_.phase = AppPhase::AuthPhone;
            model_.status = "Could not start login";
            model_.detail = error;
            return;
        }
        if (result.already_authorized) {
            complete_native_login(result.user_id);
            return;
        }
        if (result.phone_code_hash.empty()) {
            model_.phase = AppPhase::AuthPhone;
            model_.status = "Could not start login";
            model_.detail = "Telegram returned no code state";
            return;
        }
        log_diagnostic("auth-code",
                       "sentCode type " + std::to_string(result.code_type) +
                           " length " + std::to_string(result.code_length) +
                           " timeout " + std::to_string(result.timeout));
        auth_phone_code_hash_ = std::move(result.phone_code_hash);
        model_.phase = AppPhase::AuthCode;
        model_.status = "Enter Telegram code";
        model_.detail = result.timeout > 0
                            ? "The code expires in about " +
                                  std::to_string(result.timeout) + " s"
                            : "Telegram sent a code to your active sessions";
        return;
    }
    if (phase == AppPhase::AuthPasswordLoading) {
        mtproto::AuthPassword result;
        if (!mtproto::parse_auth_password(event.body, result, error) ||
            !result.has_password) {
            model_.phase = AppPhase::AuthCode;
            model_.status = "Two-step login unavailable";
            model_.detail = error.empty() ? "Telegram returned no password state"
                                          : error;
            return;
        }
        const bool retry_notice = auth_password_retry_notice_;
        auth_password_retry_notice_ = false;
        auth_password_ = std::move(result);
        model_.phase = AppPhase::AuthPassword;
        model_.status = retry_notice ? "Password didn't work"
                                     : "Enter two-step password";
        model_.detail = retry_notice
                            ? "Check capitals and symbols, then try again"
                            : "SELECT capitals / X keyboard";
        return;
    }
    if (phase == AppPhase::AuthSigningIn) {
        std::int64_t user_id = 0;
        if (!mtproto::parse_auth_authorization(event.body, user_id, error)) {
            model_.phase = auth_password_.has_password ? AppPhase::AuthPassword
                                                        : AppPhase::AuthCode;
            model_.status = "Login failed";
            model_.detail = error;
            return;
        }
        complete_native_login(user_id);
        return;
    }
    model_.status = "Login failed";
    model_.detail = "Telegram returned an unexpected login response";
}

void AppController::handle_auth_error(const mtproto::ConnectionEvent& event) {
    const AppPhase phase = model_.phase;
    auth_request_id_ = 0;
    const std::string detail = event.detail.empty()
                                   ? "Telegram rejected the login request"
                                   : event.detail;
    // Record which request the rejection answers: the same error text means
    // very different things after exportLoginToken, importLoginToken or
    // signIn, and without the phase the log cannot tell them apart.
    log_diagnostic("auth-rpc", detail + " | phase " +
                                   std::to_string(static_cast<int>(phase)));
    const auto reload_password_state = [this](const char* status,
                                               const char* message) {
        auth_password_ = {};
        model_.phase = AppPhase::AuthPasswordLoading;
        model_.status = status;
        model_.detail = message;
        std::string error;
        if (!send_auth_request(mtproto::make_account_get_password(), error)) {
            model_.phase = AppPhase::AuthPassword;
            model_.status = "Could not continue sign-in";
            model_.detail = "Please try your password again";
        }
    };
    const std::int32_t flood_seconds = parse_flood_wait_seconds(detail);
    if (flood_seconds > 0) {
        auth_wait_until_us_ = platform::unix_time_microseconds() +
                              static_cast<std::int64_t>(flood_seconds) * 1000000LL;
        if (is_qr_auth_phase(phase)) {
            model_.phase = AppPhase::AuthQrExpired;
        } else if (phase == AppPhase::AuthPassword ||
            (phase == AppPhase::AuthSigningIn && auth_password_.has_password)) {
            model_.phase = AppPhase::AuthPassword;
        } else if (phase == AppPhase::AuthCode ||
                   phase == AppPhase::AuthSigningIn ||
                   phase == AppPhase::AuthPasswordLoading) {
            model_.phase = AppPhase::AuthCode;
        } else {
            model_.phase = AppPhase::AuthPhone;
        }
        model_.status = "Telegram asks to wait";
        model_.detail = "Retry in " + std::to_string(flood_seconds) + " s";
        return;
    }
    // SESSION_PASSWORD_NEEDED is not a failure and must be handled before the
    // generic QR branch below. Telegram answers the exportLoginToken poll with
    // it once the code has been scanned and the account has two-step
    // verification: the scan succeeded and only the password is missing.
    // Letting the QR branch catch it first turned every such sign-in into
    // "Sign-in code expired", which is why QR login never worked for an
    // account with two-step verification enabled.
    if (detail.find("SESSION_PASSWORD_NEEDED") != std::string::npos) {
        auth_password_retry_notice_ = false;
        reload_password_state("Finishing sign-in", "One more moment");
        return;
    }
    if (is_qr_auth_phase(phase)) {
        if (detail.find("AUTH_RESTART") != std::string::npos) {
            (void)request_login_qr();
            return;
        }
        model_.phase = AppPhase::AuthQrExpired;
        model_.status = detail.find("AUTH_TOKEN_ALREADY_ACCEPTED") !=
                                std::string::npos
                            ? "Finishing sign-in"
                            : "Sign-in code expired";
        model_.detail = "Press Y for a new code";
        return;
    }
    if (detail.find("AUTH_RESTART") != std::string::npos) {
        (void)begin_native_login();
        return;
    }
    if (detail.find("PHONE_NUMBER_INVALID") != std::string::npos) {
        auth_phone_.clear();
        model_.auth_phone.clear();
        model_.phase = AppPhase::AuthPhone;
        model_.status = "Invalid phone number";
        model_.detail = "Check the country code and number";
        return;
    }
    if (detail.find("PHONE_CODE_EXPIRED") != std::string::npos ||
        detail.find("PHONE_CODE_INVALID") != std::string::npos ||
        detail.find("PHONE_CODE_EMPTY") != std::string::npos) {
        model_.phase = AppPhase::AuthCode;
        model_.status = "Invalid Telegram code";
        model_.detail = "Request a new code or enter it again";
        return;
    }
    if (detail.find("PASSWORD_HASH_INVALID") != std::string::npos ||
        detail.find("SRP_ID_INVALID") != std::string::npos ||
        detail.find("SRP_PASSWORD_CHANGED") != std::string::npos) {
        // Telegram's SRP id is tied to the password parameters returned by
        // account.getPassword. After a failed attempt those parameters may no
        // longer be reusable, so obtain a fresh set before showing the field
        // again. Reusing the old id turns a normal typo into SRP_ID_INVALID.
        auth_password_retry_notice_ = true;
        reload_password_state("Preparing another try", "One moment");
        return;
    }
    model_.phase = (phase == AppPhase::AuthPassword ||
                    (phase == AppPhase::AuthSigningIn &&
                     auth_password_.has_password))
                       ? AppPhase::AuthPassword
                       : AppPhase::AuthCode;
    model_.status = "Login failed";
    model_.detail = "Please check the password and try again";
}

bool AppController::recover_from_clock_skew() {
    if (clock_skew_recovery_attempts_ >= kMaxClockSkewRecoveryAttempts) {
        return false;
    }
    ++clock_skew_recovery_attempts_;

    std::int64_t session_id = 0;
    if (!make_session_id(session_id)) {
        set_error("Clock synchronization failed",
                  "secure random failed while refreshing the MTProto session");
        return true;
    }

    // Telegram already sent an authenticated envelope before the
    // bad_msg_notification. It contains the current salt and server time;
    // retain those, but discard the old session's monotonically increasing
    // outbound id so the next request can use the corrected clock.
    runtime_state_.restart_preserving_transport_state(session_id);
    std::string error;
    if (!request_runtime_checkpoint(error)) {
        set_error("Clock synchronization failed", error);
        return true;
    }

    if (connection_) {
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    if (!start_connection()) {
        schedule_reconnect("clock recovery transport start failed");
        return true;
    }
    model_.status = "Correcting Telegram clock";
    model_.detail = "Reconnecting safely";
    return true;
}

void AppController::schedule_reconnect(const std::string& debug_detail) {
    stop_calls(false);
    if (auth_mode_ || session_.user_id <= 0 || exit_requested_ ||
        model_.phase == AppPhase::SessionRevoked) {
        return;
    }
    if (!debug_detail.empty()) {
        trace("scheduled reconnect: " + debug_detail);
    }
    // A drop that happens behind a closed lid is invisible: by the time the
    // user looks at the screen all that is left is "Connecting". Record which
    // side of the lid the transport died on, and why.
    log_diagnostic("net", std::string(lid_closed_ ? "lid-closed" : "lid-open") +
                              " ac=" + std::to_string(network_.link_status()) +
                              " drop after " + std::to_string(reconnect_attempt_) +
                              " retries: " +
                              (debug_detail.empty() ? "unspecified" : debug_detail));
    if (connection_) {
        std::string error;
        (void)request_runtime_checkpoint(error);
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    const std::size_t slot = std::min<std::size_t>(
        reconnect_attempt_, kReconnectDelaysUs.size() - 1);
    const std::int64_t delay = kReconnectDelaysUs[slot];
    if (reconnect_attempt_ < std::numeric_limits<std::uint8_t>::max()) {
        ++reconnect_attempt_;
    }
    next_reconnect_us_ = platform::monotonic_time_microseconds() + delay;
    next_dialog_sync_us_ = 0;
    model_.phase = AppPhase::Connecting;
    model_.status = model_.dialogs.size() > 1 ? "Reconnecting"
                                              : "Opening your chats";
    model_.detail = "Trying again automatically";
    refresh_capabilities();
}

void AppController::maybe_reconnect() {
    if (connection_ || next_reconnect_us_ <= 0 || auth_mode_ ||
        session_.user_id <= 0 || exit_requested_ ||
        model_.phase == AppPhase::SessionRevoked) {
        return;
    }
    const std::int64_t now = platform::monotonic_time_microseconds();
    if (now < next_reconnect_us_) {
        const std::int64_t seconds =
            (next_reconnect_us_ - now + 999999LL) / 1000000LL;
        model_.detail = "Trying again in " + std::to_string(seconds) + " s";
        return;
    }
    next_reconnect_us_ = 0;
    if (!start_connection()) {
        schedule_reconnect("automatic transport start failed");
    }
}

void AppController::schedule_dialog_sync_retry(
    const std::string& debug_detail) {
    if (auth_mode_ || session_.user_id <= 0 || exit_requested_ ||
        model_.phase == AppPhase::SessionRevoked) {
        return;
    }
    if (!debug_detail.empty()) {
        trace("scheduled dialog sync retry: " + debug_detail);
    }
    if (dialog_sync_retry_attempt_ >= kDialogSyncDelaysUs.size()) {
        next_dialog_sync_us_ = 0;
        model_.phase = model_.connected ? AppPhase::Ready : AppPhase::Error;
        model_.status = "Couldn't update chats";
        model_.detail = "Press Y to try again";
        return;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    const std::int64_t delay =
        kDialogSyncDelaysUs[dialog_sync_retry_attempt_++];
    next_dialog_sync_us_ = std::max(now + delay, flood_wait_until_us_);
    model_.phase = model_.connected ? AppPhase::Ready : AppPhase::Connecting;
    model_.status = model_.dialogs.size() > 1 ? "Chats available"
                                              : "Updating your chats";
    model_.detail = "Trying again automatically";
}

void AppController::maybe_retry_dialog_sync() {
    if (next_dialog_sync_us_ <= 0 || auth_mode_ || session_.user_id <= 0 ||
        !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        dialogs_request_id_ != 0 || dialogs_loading_ || contacts_loading_ ||
        top_peers_loading_) {
        return;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    if (flood_wait_until_us_ > now) {
        next_dialog_sync_us_ = std::max(next_dialog_sync_us_,
                                        flood_wait_until_us_);
    }
    if (now < next_dialog_sync_us_) {
        const std::int64_t seconds =
            (next_dialog_sync_us_ - now + 999999LL) / 1000000LL;
        model_.detail = "Trying again in " + std::to_string(seconds) + " s";
        return;
    }
    next_dialog_sync_us_ = 0;
    if (!begin_dialogs_load(false)) {
        schedule_dialog_sync_retry("automatic dialog sync did not start");
    }
}

bool AppController::begin_update_sync(bool initialize_api) {
    if (cache_continuation_pending()) return false;
    if (auth_mode_ || session_.user_id <= 0 || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        updates_request_id_ != 0 ||
        update_sync_phase_ != UpdateSyncPhase::Idle ||
        difference_waiting_for_dialogs_ ||
        force_dialog_refresh_after_updates_ ||
        refresh_open_history_after_dialogs_) {
        return false;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    if (flood_wait_until_us_ > now) {
        next_update_sync_us_ = flood_wait_until_us_;
        return false;
    }

    std::vector<std::uint8_t> request;
    const auto& checkpoint_state = background_work_enabled_ ? durable_update_state_ : update_state_;
    const bool checkpoint_valid = background_work_enabled_
        ? durable_cache_account_ == session_.user_id && durable_has_update_state_ : has_update_state_;
    const UpdateSyncPhase phase =
        checkpoint_valid && checkpoint_state.valid()
            ? UpdateSyncPhase::LoadingDifference
            : UpdateSyncPhase::LoadingState;
    if (phase == UpdateSyncPhase::LoadingDifference) {
        request = mtproto::make_get_updates_difference(checkpoint_state);
    } else {
        request = mtproto::make_get_updates_state();
    }
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, updates_request_id_, error)) {
        updates_request_id_ = 0;
        update_sync_phase_ = UpdateSyncPhase::Idle;
        api_initialized_ = false;
        trace("could not start update catch-up: " + error);
        return false;
    }
    update_sync_phase_ = phase;
    update_sync_again_ = false;
    next_update_sync_us_ = 0;
    trace(phase == UpdateSyncPhase::LoadingDifference
              ? "requested updates.getDifference"
              : "requested updates.getState");
    return true;
}

void AppController::schedule_update_sync(const std::string& debug_detail) {
    if (auth_mode_ || session_.user_id <= 0 || exit_requested_ ||
        model_.phase == AppPhase::SessionRevoked) {
        return;
    }
    if (!debug_detail.empty()) {
        trace("scheduled update catch-up: " + debug_detail);
    }
    update_sync_again_ = true;
    if (updates_request_id_ != 0 ||
        update_sync_phase_ != UpdateSyncPhase::Idle) {
        return;
    }
    const std::size_t slot = std::min<std::size_t>(
        update_sync_retry_attempt_, kDialogSyncDelaysUs.size() - 1);
    const std::int64_t now = platform::unix_time_microseconds();
    next_update_sync_us_ = std::max(
        now + kDialogSyncDelaysUs[slot], flood_wait_until_us_);
    if (update_sync_retry_attempt_ <
        std::numeric_limits<std::uint8_t>::max()) {
        ++update_sync_retry_attempt_;
    }
}

void AppController::maybe_retry_update_sync() {
    if (cache_continuation_pending()) return;
    if (!update_sync_again_ || auth_mode_ || session_.user_id <= 0 ||
        !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        updates_request_id_ != 0 ||
        update_sync_phase_ != UpdateSyncPhase::Idle ||
        force_dialog_refresh_after_updates_ ||
        refresh_open_history_after_dialogs_ ||
        difference_waiting_for_dialogs_) {
        return;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    if (flood_wait_until_us_ > now) {
        next_update_sync_us_ = std::max(next_update_sync_us_,
                                        flood_wait_until_us_);
    }
    if (next_update_sync_us_ > now) return;
    if (!begin_update_sync(false)) {
        schedule_update_sync("automatic update catch-up did not start");
    }
}

void AppController::finish_update_state(const mtproto::UpdateState& state) {
    updates_request_id_ = 0;
    update_sync_phase_ = UpdateSyncPhase::Idle;
    const mtproto::UpdateState previous_state = update_state_;
    const bool previously_had_state = has_update_state_;
    update_state_ = state;
    has_update_state_ = state.valid();
    std::string cache_error;
    CacheContinuation continuation;
    continuation.kind = CacheContinuationKind::AccountState;
    if (!checkpoint_then(continuation, cache_error)) {
        update_state_ = previous_state;
        has_update_state_ = previously_had_state;
        schedule_update_sync("update state was not saved");
    }
}

void AppController::finish_update_difference(
    const mtproto::DifferenceResult& result) {
    updates_request_id_ = 0;
    update_sync_phase_ = UpdateSyncPhase::Idle;

    if (result.kind == mtproto::DifferenceKind::TooLong) {
        // Telegram no longer has a bounded delta for this cursor. Keep the
        // cached rows visible, refresh dialog truth, and establish a fresh
        // baseline; every opened history is independently re-read online.
        has_update_state_ = false;
        update_state_ = {};
        difference_waiting_for_dialogs_ = true;
        difference_dialogs_reconciled_ = false;
        require_dialog_reconciliation();
        update_sync_again_ = true;
        next_update_sync_us_ = 0;
        trace("updates difference was too long at pts=" +
              std::to_string(result.too_long_pts));
        return;
    }

    for (const mtproto::ApiUser& user : result.users) {
        (void)ensure_user_dialog(user);
    }
    for (const mtproto::ApiChat& chat : result.chats) {
        (void)ensure_chat_dialog(chat);
    }

    const auto message_target_is_known = [this](
                                             const mtproto::ApiMessage& message) {
        return message.id > 0 &&
               message.peer.type != mtproto::ApiPeerType::None &&
               canonical_index_for_peer_ref(message.peer) != kNoIndex;
    };
    const bool unknown_message_target = std::any_of(
        result.new_messages.begin(), result.new_messages.end(),
        [&message_target_is_known](const mtproto::ApiMessage& message) {
            return !message_target_is_known(message);
        });
    const bool unknown_update_target = std::any_of(
        result.other_updates.begin(), result.other_updates.end(),
        [this](const mtproto::ApiUpdate& update) {
            return update_needs_dialog_reconciliation(update);
        });
    const bool unknown_supported_target =
        unknown_message_target || unknown_update_target;
    const bool unhandled_stateful = std::any_of(
        result.other_updates.begin(), result.other_updates.end(),
        [](const mtproto::ApiUpdate& update) {
            return update.kind == mtproto::ApiUpdateKind::Other &&
                   (update.pts > 0 || update.pts_count > 0 ||
                    update.channel_scoped);
        });
    // Unknown presentation types may advance only after a complete dialog
    // snapshot was atomically saved. A supported update whose target remains
    // unknown never advances: doing so would lose an actual message/read/delete.
    const bool needs_reconciliation =
        unknown_supported_target ||
        unhandled_stateful ||
        (result.has_unhandled && !difference_dialogs_reconciled_);

    const mtproto::UpdateState previous_state = update_state_;
    const bool previously_had_state = has_update_state_;
    const std::vector<mtproto::ChannelUpdateState> previous_channel_states =
        channel_update_states_;
    bool changed = false;
    bool channel_state_changed = false;
    for (const mtproto::ApiMessage& message : result.new_messages) {
        if (message_target_is_known(message)) {
            changed = apply_new_message(message) || changed;
        }
    }
    for (const mtproto::ApiUpdate& update : result.other_updates) {
        if (update.kind == mtproto::ApiUpdateKind::Other) {
            if (update.channel_scoped && update.channel_id > 0) {
                schedule_channel_update_sync(
                    update.channel_id, "unsupported channel update", true);
            }
            continue;
        }
        if (update_needs_dialog_reconciliation(update)) continue;
        if (update.channel_scoped) {
            if (needs_reconciliation &&
                update.kind != mtproto::ApiUpdateKind::ChannelTooLong) {
                // Show known content, but leave every channel ledger at its
                // durable value until the account difference can commit.
                changed = apply_update_content(update) || changed;
            } else {
                changed = apply_channel_update(update, true,
                                               channel_state_changed) || changed;
            }
        } else {
            changed = apply_update_content(update) || changed;
        }
    }
    if (needs_reconciliation) {
        channel_update_states_ = previous_channel_states;
        update_state_ = previous_state;
        has_update_state_ = previously_had_state;
        if (changed) rebuild_model();
        std::string cache_error;
        if (!request_cache_checkpoint(cache_error)) {
            trace("could not persist pre-reconciliation updates: " +
                  cache_error);
        }
        if (!difference_dialogs_reconciled_) {
            difference_waiting_for_dialogs_ = true;
            require_dialog_reconciliation();
            update_sync_again_ = true;
            next_update_sync_us_ = 0;
            trace("updates difference needs a durable dialog reconciliation");
        } else {
            // One saved dialog pass did not resolve a supported target. Keep
            // the old cursor and retry with normal backoff; do not hammer
            // getDialogs in a loop.
            schedule_update_sync(
                "difference target is still unknown after dialog refresh");
        }
        return;
    }
    if (result.kind == mtproto::DifferenceKind::Empty) {
        // A push may have advanced date/seq while this RPC was in flight.
        // Empty closes the requested gap but must never move that live cursor
        // backwards.
        update_state_.date = std::max(update_state_.date, result.date);
        update_state_.seq = std::max(update_state_.seq, result.seq);
    } else {
        update_state_ = result.state;
        if (previously_had_state && previous_state.valid()) {
            const bool response_is_older =
                result.state.pts < previous_state.pts ||
                result.state.qts < previous_state.qts ||
                result.state.date < previous_state.date ||
                result.state.seq < previous_state.seq;
            update_state_.pts =
                std::max(update_state_.pts, previous_state.pts);
            update_state_.qts =
                std::max(update_state_.qts, previous_state.qts);
            update_state_.date =
                std::max(update_state_.date, previous_state.date);
            update_state_.seq =
                std::max(update_state_.seq, previous_state.seq);
            if (response_is_older) {
                update_state_.unread_count = previous_state.unread_count;
            }
        }
    }
    has_update_state_ = update_state_.valid();
    if (changed) rebuild_model();

    std::string cache_error;
    CacheContinuation continuation;
    continuation.kind = CacheContinuationKind::AccountDifference;
    continuation.more = result.kind == mtproto::DifferenceKind::Slice;
    if (!checkpoint_then(continuation, cache_error)) {
        update_state_ = previous_state;
        has_update_state_ = previously_had_state;
        channel_update_states_ = previous_channel_states;
        schedule_update_sync("caught-up updates were not saved");
    }
}

mtproto::ChannelUpdateState* AppController::channel_update_state(
    std::int64_t channel_id) {
    const auto found = std::find_if(
        channel_update_states_.begin(), channel_update_states_.end(),
        [channel_id](const mtproto::ChannelUpdateState& state) {
            return state.channel_id == channel_id;
        });
    return found == channel_update_states_.end() ? nullptr : &*found;
}

const mtproto::ChannelUpdateState* AppController::channel_update_state(
    std::int64_t channel_id) const {
    const auto found = std::find_if(
        channel_update_states_.begin(), channel_update_states_.end(),
        [channel_id](const mtproto::ChannelUpdateState& state) {
            return state.channel_id == channel_id;
        });
    return found == channel_update_states_.end() ? nullptr : &*found;
}

mtproto::ApiInputPeer AppController::channel_input_peer(
    std::int64_t channel_id) const {
    const auto found = std::find_if(
        contacts_.begin(), contacts_.end(),
        [channel_id](const mtproto::ApiContact& contact) {
            return contact.peer.kind == mtproto::ApiPeerKind::Channel &&
                   contact.peer.user_id == channel_id &&
                   contact.peer.access_hash != 0;
        });
    return found == contacts_.end() ? mtproto::ApiInputPeer{} : found->peer;
}

void AppController::seed_channel_update_state(std::int64_t channel_id,
                                              std::int32_t pts) {
    if (channel_id <= 0 || pts <= 0 || channel_update_state(channel_id)) {
        return;
    }
    channel_update_states_.push_back({channel_id, pts});
}

void AppController::schedule_channel_update_sync(
    std::int64_t channel_id, const std::string& debug_detail,
    bool immediate) {
    if (channel_id <= 0 || auth_mode_ || session_.user_id <= 0 ||
        exit_requested_ || model_.phase == AppPhase::SessionRevoked) {
        return;
    }
    if (!debug_detail.empty()) {
        trace("scheduled channel " + std::to_string(channel_id) +
              " catch-up: " + debug_detail);
    }
    if (std::find(pending_channel_update_sync_.begin(),
                  pending_channel_update_sync_.end(), channel_id) ==
        pending_channel_update_sync_.end()) {
        pending_channel_update_sync_.push_back(channel_id);
    }
    if (channel_updates_request_id_ != 0) return;
    const std::int64_t now = platform::unix_time_microseconds();
    const std::int64_t delay = immediate
                                   ? 0
                                   : (channel_update_sync_retry_attempt_ == 0
                                          ? kChannelGapGraceUs
                                          : kDialogSyncDelaysUs[std::min<std::size_t>(
                                                channel_update_sync_retry_attempt_ - 1,
                                                kDialogSyncDelaysUs.size() - 1)]);
    const std::int64_t wanted = now + delay;
    if (next_channel_update_sync_us_ == 0 ||
        wanted < next_channel_update_sync_us_) {
        next_channel_update_sync_us_ = wanted;
    }
    next_channel_update_sync_us_ = std::max(next_channel_update_sync_us_,
                                            flood_wait_until_us_);
}

bool AppController::begin_channel_update_sync() {
    if (cache_continuation_pending()) return false;
    if (auth_mode_ || session_.user_id <= 0 || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        updates_request_id_ != 0 ||
        update_sync_phase_ != UpdateSyncPhase::Idle ||
        channel_updates_request_id_ != 0 ||
        active_channel_update_sync_id_ != 0 ||
        channel_difference_waiting_for_dialogs_ > 0 ||
        force_dialog_refresh_after_updates_ ||
        refresh_open_history_after_dialogs_) {
        return false;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    if (flood_wait_until_us_ > now) {
        next_channel_update_sync_us_ = flood_wait_until_us_;
        return false;
    }

    while (!pending_channel_update_sync_.empty()) {
        const std::int64_t channel_id = pending_channel_update_sync_.front();
        pending_channel_update_sync_.erase(
            pending_channel_update_sync_.begin());
        const mtproto::ChannelUpdateState* state = channel_update_state(channel_id);
        if (background_work_enabled_) {
            const auto durable = std::find_if(durable_channel_states_.begin(), durable_channel_states_.end(),
                [channel_id](const auto& item) { return item.channel_id == channel_id; });
            state = durable_cache_account_ == session_.user_id && durable != durable_channel_states_.end()
                ? &*durable : nullptr;
        }
        const mtproto::ApiInputPeer peer = channel_input_peer(channel_id);
        if (!state || !state->valid() ||
            peer.kind != mtproto::ApiPeerKind::Channel) {
            // getDialogs supplies both the access hash and initial pts. Ask
            // for that truth once instead of looping an impossible RPC.
            require_dialog_reconciliation();
            trace("cannot catch up channel without dialog state: " +
                  std::to_string(channel_id));
            continue;
        }
        const bool force =
            model_.chat_open &&
            peer_for_dialog(model_.selected_dialog).kind ==
                mtproto::ApiPeerKind::Channel &&
            peer_for_dialog(model_.selected_dialog).user_id == channel_id;
        std::vector<std::uint8_t> request =
            mtproto::make_get_channel_difference(peer, state->pts, 100,
                                                 force);
        if (!api_initialized_) {
            request = mtproto::make_initial_api_query(session_.api_id,
                                                       request);
            api_initialized_ = true;
        }
        std::string error;
        if (request.empty() || !connection_->send_rpc(
                                   request, channel_updates_request_id_,
                                   error)) {
            channel_updates_request_id_ = 0;
            pending_channel_update_sync_.insert(
                pending_channel_update_sync_.begin(), channel_id);
            if (channel_update_sync_retry_attempt_ <
                std::numeric_limits<std::uint8_t>::max()) {
                ++channel_update_sync_retry_attempt_;
            }
            schedule_channel_update_sync(
                channel_id, "channel difference did not start: " + error,
                false);
            api_initialized_ = false;
            return false;
        }
        active_channel_update_sync_id_ = channel_id;
        next_channel_update_sync_us_ = 0;
        trace("requested updates.getChannelDifference for " +
              std::to_string(channel_id) + " at pts=" +
              std::to_string(state->pts));
        return true;
    }
    next_channel_update_sync_us_ = 0;
    return false;
}

void AppController::maybe_retry_channel_update_sync() {
    if (cache_continuation_pending()) return;
    if (pending_channel_update_sync_.empty() || auth_mode_ ||
        session_.user_id <= 0 || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        updates_request_id_ != 0 ||
        update_sync_phase_ != UpdateSyncPhase::Idle ||
        channel_updates_request_id_ != 0 ||
        active_channel_update_sync_id_ != 0 ||
        channel_difference_waiting_for_dialogs_ > 0 ||
        force_dialog_refresh_after_updates_ ||
        refresh_open_history_after_dialogs_) {
        return;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    if (flood_wait_until_us_ > now) {
        next_channel_update_sync_us_ = std::max(
            next_channel_update_sync_us_, flood_wait_until_us_);
    }
    if (next_channel_update_sync_us_ > now) return;
    (void)begin_channel_update_sync();
}

void AppController::finish_channel_difference(
    const mtproto::ChannelDifferenceResult& result) {
    const std::int64_t channel_id = active_channel_update_sync_id_;
    channel_updates_request_id_ = 0;
    active_channel_update_sync_id_ = 0;
    if (channel_id <= 0) return;
    if (result.kind == mtproto::ChannelDifferenceKind::TooLong &&
        result.dialog_peer.id != channel_id) {
        if (channel_update_sync_retry_attempt_ <
            std::numeric_limits<std::uint8_t>::max()) {
            ++channel_update_sync_retry_attempt_;
        }
        schedule_channel_update_sync(
            channel_id, "channel difference belongs to another channel",
            false);
        return;
    }

    for (const mtproto::ApiUser& user : result.users) {
        (void)ensure_user_dialog(user);
    }
    for (const mtproto::ApiChat& chat : result.chats) {
        (void)ensure_chat_dialog(chat);
    }

    const auto message_target_is_known = [this](
                                             const mtproto::ApiMessage& message) {
        return message.id > 0 &&
               message.peer.type != mtproto::ApiPeerType::None &&
               canonical_index_for_peer_ref(message.peer) != kNoIndex;
    };
    const bool unknown_message_target = std::any_of(
        result.new_messages.begin(), result.new_messages.end(),
        [&message_target_is_known](const mtproto::ApiMessage& message) {
            return !message_target_is_known(message);
        });
    const bool unknown_update_target = std::any_of(
        result.other_updates.begin(), result.other_updates.end(),
        [this](const mtproto::ApiUpdate& update) {
            return update_needs_dialog_reconciliation(update);
        });
    const bool unknown_supported_target =
        unknown_message_target || unknown_update_target;
    const bool already_reconciled =
        channel_difference_dialogs_reconciled_ == channel_id;
    const bool unhandled_stateful = std::any_of(
        result.other_updates.begin(), result.other_updates.end(),
        [](const mtproto::ApiUpdate& update) {
            return update.kind == mtproto::ApiUpdateKind::Other &&
                   (update.pts > 0 || update.pts_count > 0 ||
                    update.channel_scoped);
        });
    const bool needs_reconciliation =
        unknown_supported_target ||
        unhandled_stateful ||
        (result.has_unhandled && !already_reconciled);
    const std::vector<mtproto::ChannelUpdateState> previous_channel_states =
        channel_update_states_;
    const mtproto::ChannelUpdateState* previous_channel_state =
        [&previous_channel_states, channel_id]()
            -> const mtproto::ChannelUpdateState* {
            const auto found = std::find_if(
                previous_channel_states.begin(), previous_channel_states.end(),
                [channel_id](const mtproto::ChannelUpdateState& state) {
                    return state.channel_id == channel_id;
                });
            return found == previous_channel_states.end() ? nullptr : &*found;
        }();

    bool changed = false;
    for (const mtproto::ApiMessage& message : result.new_messages) {
        if (message.peer.type == mtproto::ApiPeerType::Channel &&
            message.peer.id != channel_id) {
            schedule_channel_update_sync(
                message.peer.id, "cross-channel difference item", true);
        }
        if (message_target_is_known(message)) {
            changed = apply_new_message(message) || changed;
        }
    }
    for (const mtproto::ApiUpdate& update : result.other_updates) {
        const std::int64_t item_channel_id = update_channel_id(update);
        if (item_channel_id > 0 && item_channel_id != channel_id) {
            // A channel difference owns only the requested channel's root
            // pts. Persist known cross-channel content, then recover that
            // channel's independent ledger through its own difference.
            schedule_channel_update_sync(
                item_channel_id, "cross-channel difference update", true);
        }
        if (update.kind == mtproto::ApiUpdateKind::Other) {
            continue;
        }
        if (update_needs_dialog_reconciliation(update)) continue;
        if (update.kind == mtproto::ApiUpdateKind::ChannelTooLong) {
            bool ignored_state_change = false;
            (void)apply_channel_update(update, true, ignored_state_change);
            continue;
        }
        changed = apply_update_content(update) || changed;
    }

    const std::int32_t next_pts =
        result.kind == mtproto::ChannelDifferenceKind::TooLong
            ? result.dialog_pts
            : result.pts;
    if (result.kind == mtproto::ChannelDifferenceKind::TooLong &&
        result.dialog_peer.id == channel_id) {
        const std::size_t index = canonical_index_for_peer_ref(
            result.dialog_peer);
        if (index != kNoIndex && index < unread_counts_.size() &&
            index < read_inbox_max_ids_.size() &&
            index < server_read_inbox_max_ids_.size() &&
            index < read_outbox_max_ids_.size() &&
            index < read_report_due_us_.size()) {
            const std::int32_t old_unread = unread_counts_[index];
            const std::int32_t old_local_inbox = read_inbox_max_ids_[index];
            const std::int32_t old_server_inbox =
                server_read_inbox_max_ids_[index];
            const std::int32_t old_outbox = read_outbox_max_ids_[index];
            const std::int32_t old_preview = dialog_previews_[index].id;
            const std::int32_t server_inbox = std::max<std::int32_t>(
                0, result.dialog_read_inbox_max_id);
            server_read_inbox_max_ids_[index] = std::max(
                server_read_inbox_max_ids_[index], server_inbox);
            read_inbox_max_ids_[index] = std::max(
                read_inbox_max_ids_[index],
                server_read_inbox_max_ids_[index]);
            read_outbox_max_ids_[index] = std::max(
                read_outbox_max_ids_[index],
                std::max<std::int32_t>(
                    0, result.dialog_read_outbox_max_id));
            const bool response_is_older =
                old_preview > result.dialog_top_message ||
                old_server_inbox > server_inbox ||
                (previous_channel_state &&
                 previous_channel_state->pts > next_pts);
            if (!response_is_older) {
                unread_counts_[index] =
                    std::max<std::int32_t>(0, result.dialog_unread_count);
            }
            if (result.dialog_top_message > 0 &&
                read_inbox_max_ids_[index] >= result.dialog_top_message) {
                unread_counts_[index] = 0;
            }
            if (read_inbox_max_ids_[index] >
                server_read_inbox_max_ids_[index]) {
                read_report_due_us_[index] = 1;
            }
            changed = changed || old_unread != unread_counts_[index] ||
                      old_local_inbox != read_inbox_max_ids_[index] ||
                      old_server_inbox !=
                          server_read_inbox_max_ids_[index] ||
                      old_outbox != read_outbox_max_ids_[index];
        }
    }

    if (needs_reconciliation) {
        channel_update_states_ = previous_channel_states;
        if (changed) rebuild_model();
        std::string cache_error;
        if (!request_cache_checkpoint(cache_error)) {
            trace("could not persist pre-reconciliation channel updates: " +
                  cache_error);
        }
        if (!already_reconciled) {
            channel_difference_waiting_for_dialogs_ = channel_id;
            channel_difference_dialogs_reconciled_ = 0;
            const auto queued = std::find(
                pending_channel_update_sync_.begin(),
                pending_channel_update_sync_.end(), channel_id);
            if (queued != pending_channel_update_sync_.end()) {
                pending_channel_update_sync_.erase(queued);
            }
            pending_channel_update_sync_.insert(
                pending_channel_update_sync_.begin(), channel_id);
            next_channel_update_sync_us_ = 0;
            require_dialog_reconciliation();
            trace("channel difference needs a durable dialog reconciliation");
        } else {
            if (channel_update_sync_retry_attempt_ <
                std::numeric_limits<std::uint8_t>::max()) {
                ++channel_update_sync_retry_attempt_;
            }
            schedule_channel_update_sync(
                channel_id,
                "channel target is still unknown after dialog refresh",
                false);
        }
        return;
    }

    mtproto::ChannelUpdateState* state = channel_update_state(channel_id);
    if (!state) {
        seed_channel_update_state(channel_id, next_pts);
    } else {
        // A live push can advance this channel while its difference response
        // is travelling back. Replaying older content is harmless; moving the
        // durable pts backwards is not useful and can create an endless page.
        state->pts = std::max(state->pts, next_pts);
    }
    if (changed) rebuild_model();

    std::string cache_error;
    CacheContinuation continuation;
    continuation.kind = CacheContinuationKind::ChannelDifference;
    continuation.channel = channel_id;
    continuation.more = !result.final;
    continuation.timeout = result.timeout;
    if (!checkpoint_then(continuation, cache_error)) {
        channel_update_states_ = previous_channel_states;
        if (channel_update_sync_retry_attempt_ < std::numeric_limits<std::uint8_t>::max())
            ++channel_update_sync_retry_attempt_;
        schedule_channel_update_sync(channel_id, "channel update state was not saved", false);
    }
}

void AppController::retry_connection() {
    stop_calls(false);
    if (suspended_) return;
    next_reconnect_us_ = 0;
    next_dialog_sync_us_ = 0;
    reconnect_attempt_ = 0;
    dialog_sync_retry_attempt_ = 0;
    if (connection_) {
        // Preserve any transport state accumulated since the most recent
        // frame before replacing the connection object.
        std::string error;
        (void)request_runtime_checkpoint(error);
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    if (!start_connection()) {
        schedule_reconnect("manual transport start failed");
    }
}

void AppController::suspend_for_sleep() {
    if (suspended_) return;
    stop_calls(true);
    calls_.reset();
    suspended_ = true;
    next_reconnect_us_ = 0;
    cancel_cache_continuations();
    stop_outgoing_status();
    if (content_dirty_) persist_content_receipts();
    // APT invokes this synchronously on the application thread before the
    // title sleeps, while SD storage and the socket service are still usable.
    if (auth_mode_ || session_.user_id <= 0) return;

    if (attachment_preparation_ && attachment_preparation_->active() &&
        pending_send_.active &&
        pending_send_.random_id == preparing_random_id_) {
        pending_send_.state = MessageState::Queued;
        pending_send_.error = "Attachment preparation paused while sleeping";
        pending_send_.prepared_bytes = 0;
    }
    cancel_attachment_preparation();
    if (pending_send_.active && pending_send_.has_attachment()) {
        pending_send_.integrity_verified = false;
    }
    cancel_attachment_verification();

    if (upload_request_id_ != 0 && pending_send_.active &&
        pending_send_.state == MessageState::Sending) {
        pending_send_.state = MessageState::Queued;
        pending_send_.error = "Upload paused while sleeping";
    } else if (send_request_id_ != 0 && pending_send_.active &&
               pending_send_.state == MessageState::Sending) {
        pending_send_.state = MessageState::Unknown;
        pending_send_.error = "Delivery not confirmed after sleeping";
    }
    if (pending_send_.active || !queued_sends_.empty()) {
        std::string error;
        if (!persist_pending_send(error)) {
            trace("could not checkpoint outbox before sleep: " + error);
        }
    }

    std::string cache_error;
    if (!save_dialog_cache(cache_error)) {
        trace("could not checkpoint chat cache before sleep: " + cache_error);
    }
    stop_media_key_thread();
    reset_media_transport(true);
    drain_runtime_checkpoints();
    if (connection_) {
        std::string state_error;
        if (!save_runtime_state(state_error)) {
            trace("could not checkpoint MTProto state before sleep: " +
                  state_error);
        }
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    model_.connected = false;
    model_.can_compose = false;
    model_.status = "Paused";
    model_.detail = "Reconnecting when the console wakes";
}

void AppController::resume_after_sleep() {
    suspended_ = false;
    set_foreground(true, true);
    media_file_index_.clear();
    // Login has its own temporary authorization key and step state. Let that
    // state machine finish or report its own transport error rather than
    // replacing it with an authenticated-account reconnect.
    if (auth_mode_ || session_.user_id <= 0 ||
        model_.phase == AppPhase::SessionRevoked) {
        return;
    }
    retry_connection();
    if (connection_ && model_.phase == AppPhase::Connecting) {
        model_.phase = AppPhase::Connecting;
        model_.status = "Resumed";
        model_.detail = "Reconnecting after sleep";
        model_.logout_pending = false;
    }
}

bool AppController::schedule_login_retry(const std::string& reason) {
    // A Telegram-side refusal is not something waiting will fix; only a
    // transport that could not be reached earns an automatic retry.
    if (!can_retry_auth_endpoint(reason) &&
        reason.rfind("soc:", 0) != 0 && reason.rfind("ps:", 0) != 0 &&
        reason.find("timed out") == std::string::npos &&
        reason.find("timeout") == std::string::npos &&
        reason.find("wifi") == std::string::npos &&
        reason.find("Wi-Fi") == std::string::npos) {
        return false;
    }
    if (login_retry_attempt_ >= kLoginRetryDelaysUs.size()) return false;
    next_login_retry_us_ = platform::monotonic_time_microseconds() +
                           kLoginRetryDelaysUs[login_retry_attempt_];
    ++login_retry_attempt_;
    trace("scheduled login retry " + std::to_string(login_retry_attempt_) +
          ": " + reason);
    return true;
}

void AppController::maybe_retry_login() {
    if (next_login_retry_us_ <= 0) return;
    // Anything that moved the user off the connecting screen - B, the phone
    // form, a manual Y - cancels the automatic attempt.
    if (exit_requested_ || auth_mode_ || auth_key_thread_.joinable() ||
        model_.phase != AppPhase::AuthConnecting) {
        next_login_retry_us_ = 0;
        return;
    }
    if (platform::monotonic_time_microseconds() < next_login_retry_us_) return;
    next_login_retry_us_ = 0;
    (void)begin_native_login();
}

void AppController::note_lid(bool closed) {
    if (lid_known_ && closed == lid_closed_) return;
    const bool first = !lid_known_;
    const std::int64_t now = platform::monotonic_time_microseconds();
    lid_known_ = true;
    lid_closed_ = closed;
    const std::string policy =
        std::string(" sleep_allowed=") +
        (platform::notifications_sleep_allowed() ? "1" : "0") + " lid_service=" +
        (platform::notifications_shell_known() ? "1" : "0") + " ndm=" +
        (network_.exclusive_network() ? "1" : "0") + " ac=" +
        std::to_string(network_.link_status());
    if (first) {
        // One line per launch, so an empty run can still be told apart from a
        // console whose shell service never answered.
        log_diagnostic("lid", std::string("boot ") + (closed ? "closed" : "open") +
                                  policy);
        if (!closed) return;
    }
    if (closed) {
        lid_closed_at_us_ = now;
        log_diagnostic("lid", "closed" + policy + " connected=" +
                                  (model_.connected ? "1" : "0"));
        return;
    }
    const std::int64_t seconds =
        lid_closed_at_us_ > 0 ? (now - lid_closed_at_us_) / 1000000 : -1;
    lid_closed_at_us_ = 0;
    log_diagnostic("lid", "open after " + std::to_string(seconds) + "s" + policy +
                              " connected=" + (model_.connected ? "1" : "0") +
                              " transport=" + (connection_ ? "up" : "down"));
    // Whatever killed the socket behind the lid, the user is looking at the
    // screen now. Serve the pending attempt immediately instead of leaving
    // them on "Connecting" for the rest of a backoff step; the ladder itself
    // is preserved so a genuinely unreachable DC still backs off.
    if (!connection_ && next_reconnect_us_ > now) next_reconnect_us_ = now;
}

void AppController::set_pocket_mode(bool enabled) {
    network_.set_network_exclusive(enabled);
}

void AppController::note_apt_sleep(bool sleeping) {
    log_diagnostic("lid", sleeping ? "apt sleep" : "apt wake");
}

bool AppController::begin_contacts_load(bool initialize_api) {
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        set_error("Network offline", "Telegram is not connected");
        return false;
    }
    if (flood_wait_active()) {
        return false;
    }
    if (contacts_request_id_ != 0 || contacts_loading_ ||
        dialogs_request_id_ != 0 || dialogs_loading_ ||
        top_peers_request_id_ != 0 || top_peers_loading_) {
        return true;
    }
    std::vector<std::uint8_t> request = mtproto::make_get_contacts();
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() || !connection_->send_rpc(request, contacts_request_id_, error)) {
        api_initialized_ = false;
        set_error("Contact sync failed", error.empty() ? "Could not send contacts request" : error);
        return false;
    }
    contacts_loading_ = true;
    model_.phase = AppPhase::SyncingDialogs;
    model_.status = "Syncing contacts";
    model_.detail = "Reading direct contacts from Telegram";
    return true;
}

void AppController::schedule_contact_search(const std::string& query) {
    contact_search_peers_.clear();
    contact_search_pending_query_.clear();
    contact_search_due_us_ = 0;
    if (!server_search_query_ready(query)) {
        model_.contact_search_loading = false;
        return;
    }
    contact_search_pending_query_ = query;
    contact_search_due_us_ = platform::unix_time_microseconds() +
                             kContactSearchDebounceUs;
    model_.contact_search_loading =
        connection_ && connection_->phase() == mtproto::ConnectionPhase::Open;
}

void AppController::maybe_begin_contact_search() {
    if (contact_search_request_id_ != 0 ||
        contact_search_pending_query_.empty() ||
        contact_search_pending_query_ != model_.contact_filter ||
        !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active()) {
        return;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    if (contact_search_due_us_ > now) return;

    const std::string query = contact_search_pending_query_;
    std::vector<std::uint8_t> request =
        mtproto::make_search_contacts(query, 40);
    std::string error;
    if (request.empty() || !connection_->send_rpc(
                               request, contact_search_request_id_, error)) {
        contact_search_request_id_ = 0;
        contact_search_pending_query_.clear();
        contact_search_due_us_ = 0;
        model_.contact_search_loading = false;
        trace("contact search request failed: " + error);
        return;
    }
    contact_search_in_flight_query_ = query;
    contact_search_pending_query_.clear();
    contact_search_due_us_ = 0;
    model_.contact_search_loading = true;
}

void AppController::discard_search_only_contacts() {
    contact_search_peers_.clear();
    for (std::size_t index = contacts_.size(); index > 0; --index) {
        const std::size_t contact_index = index - 1;
        if (!contacts_[contact_index].search_only) continue;
        const std::size_t slot = contact_index + 1;
        contacts_.erase(contacts_.begin() +
                        static_cast<std::ptrdiff_t>(contact_index));
        histories_.erase(histories_.begin() +
                         static_cast<std::ptrdiff_t>(slot));
        history_loaded_.erase(history_loaded_.begin() +
                              static_cast<std::ptrdiff_t>(slot));
        history_complete_.erase(history_complete_.begin() +
                                static_cast<std::ptrdiff_t>(slot));
        unread_counts_.erase(unread_counts_.begin() +
                             static_cast<std::ptrdiff_t>(slot));
        dialog_previews_.erase(dialog_previews_.begin() +
                               static_cast<std::ptrdiff_t>(slot));
        read_inbox_max_ids_.erase(read_inbox_max_ids_.begin() +
                                  static_cast<std::ptrdiff_t>(slot));
        server_read_inbox_max_ids_.erase(
            server_read_inbox_max_ids_.begin() +
            static_cast<std::ptrdiff_t>(slot));
        read_outbox_max_ids_.erase(read_outbox_max_ids_.begin() +
                                   static_cast<std::ptrdiff_t>(slot));
        read_report_due_us_.erase(read_report_due_us_.begin() +
                                  static_cast<std::ptrdiff_t>(slot));
    }
}

void AppController::finish_contact_search(
    const mtproto::ContactSearchResult& result, const std::string& query) {
    contact_search_request_id_ = 0;
    contact_search_in_flight_query_.clear();
    if (query != model_.contact_filter) return;
    if (contact_search_pending_query_ == query) {
        contact_search_pending_query_.clear();
        contact_search_due_us_ = 0;
    }
    discard_search_only_contacts();

    const auto append_peer = [this, &result](const mtproto::ApiPeerRef& ref) {
        std::size_t canonical = canonical_index_for_peer_ref(ref);
        if (ref.type == mtproto::ApiPeerType::User) {
            const auto user = std::find_if(
                result.users.begin(), result.users.end(),
                [&ref](const mtproto::ApiUser& candidate) {
                    return candidate.id == ref.id;
                });
            if (user != result.users.end()) {
                canonical = ensure_user_dialog(*user, true);
            }
        } else if (ref.type == mtproto::ApiPeerType::Chat ||
                   ref.type == mtproto::ApiPeerType::Channel) {
            const auto chat = std::find_if(
                result.chats.begin(), result.chats.end(),
                [&ref](const mtproto::ApiChat& candidate) {
                    return peer_refs_equal(candidate.peer, ref);
                });
            if (chat != result.chats.end()) {
                canonical = ensure_chat_dialog(*chat, true);
            }
        }
        if (canonical == kNoIndex || canonical == 0 ||
            canonical > contacts_.size()) {
            return;
        }
        const mtproto::ApiInputPeer peer = contacts_[canonical - 1].peer;
        if (std::none_of(contact_search_peers_.begin(),
                         contact_search_peers_.end(),
                         [&peer](const mtproto::ApiInputPeer& candidate) {
                             return peers_equal(candidate, peer);
                         })) {
            contact_search_peers_.push_back(peer);
        }
    };
    for (const mtproto::ApiPeerRef& peer : result.my_results) {
        append_peer(peer);
    }
    for (const mtproto::ApiPeerRef& peer : result.results) {
        append_peer(peer);
    }
    model_.contact_search_loading = false;
    rebuild_model();
    if (model_.selected_dialog == 0 && model_.dialogs.size() > 1) {
        model_.selected_dialog = 1;
    }
}

void AppController::fail_contact_search(const std::string& detail) {
    const std::string failed_query = contact_search_in_flight_query_;
    contact_search_request_id_ = 0;
    contact_search_in_flight_query_.clear();
    if (contact_search_pending_query_ == failed_query) {
        contact_search_pending_query_.clear();
        contact_search_due_us_ = 0;
    }
    model_.contact_search_loading =
        !contact_search_pending_query_.empty() &&
        contact_search_pending_query_ == model_.contact_filter;
    trace("contact search rejected; local results remain: " + detail);
    rebuild_model();
}

void AppController::promote_search_result(std::size_t dialog_index) {
    const std::size_t history_index = history_index_for_dialog(dialog_index);
    if (history_index == kNoIndex || history_index == 0 ||
        history_index > contacts_.size()) {
        return;
    }
    mtproto::ApiContact& contact = contacts_[history_index - 1];
    if (!contact.search_only) return;
    contact.search_only = false;
    contact.from_dialogs = true;
}

// ── Three lookups: a username, the reaction set, the account's folders ──────
//
// One request each, in flight at a time, matched by its own id — the shape
// every other simple request here uses.

bool AppController::begin_resolve_username(const std::string& username) {
    if (resolve_username_request_id_ != 0) return false;
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active()) {
        return false;
    }
    std::vector<std::uint8_t> request =
        mtproto::make_resolve_username(username);
    if (request.empty()) {
        // Rejected before the wire: the builder validates the name against
        // Telegram's own bounds, and a request that cannot succeed still
        // counts against the flood limit.
        model_.resolved_username = username;
        model_.resolved_dialog_id = 0;
        model_.resolved_error = "That is not a username";
        model_.resolved_pending = false;
        ++model_.resolved_serial;
        return false;
    }
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
    }
    std::string error;
    if (!connection_->send_rpc(request, resolve_username_request_id_, error)) {
        resolve_username_request_id_ = 0;
        return false;
    }
    api_initialized_ = true;
    resolve_username_pending_ = username;
    model_.resolved_username = username;
    model_.resolved_dialog_id = 0;
    model_.resolved_title.clear();
    model_.resolved_error.clear();
    // Asked, not answered. The serial moves here because the previous answer
    // has to stop standing for this question — and a reader that took the
    // serial alone as "an answer arrived" then read this cleared state as
    // "no such name", before the request had even left.
    model_.resolved_pending = true;
    ++model_.resolved_serial;
    return true;
}

void AppController::finish_resolve_username(
    const std::vector<std::uint8_t>& body) {
    resolve_username_request_id_ = 0;
    const std::string asked = resolve_username_pending_;
    resolve_username_pending_.clear();

    mtproto::ApiResolvedPeer resolved;
    std::string error;
    if (!mtproto::parse_resolved_peer(body, resolved, error)) {
        model_.resolved_username = asked;
        model_.resolved_dialog_id = 0;
        model_.resolved_error = error.empty() ? "Could not find that name"
                                              : error;
        model_.resolved_pending = false;
        ++model_.resolved_serial;
        rebuild_model();
        return;
    }

    // A name the account has never spoken to is in no list, and an id without
    // its access hash cannot be addressed — so the peer is recorded the way a
    // global search hit is, as a process-local entry that becomes permanent
    // only when the chat is actually opened.
    const std::size_t existing = canonical_index_for_peer(resolved.peer);
    if (existing == kNoIndex) {
        mtproto::ApiContact contact;
        contact.peer = resolved.peer;
        contact.title = resolved.title.empty() ? asked : resolved.title;
        contact.search_only = true;
        contact.writable = true;
        contacts_.push_back(std::move(contact));
        append_canonical_slot();
    }
    // A contact alone is not a **row**: outside a search the list is built from
    // the recent-dialog order and nothing else, so a peer that is not in that
    // order cannot be reached — and it cannot be revealed with a search either,
    // because `FilterContacts` discards every search-only contact before it
    // runs. The lookup therefore puts the peer at the head of the recent order,
    // which is what it now is. Nothing of this reaches the card: the snapshot
    // keeps only the peers whose contact is not search-only.
    if (!std::any_of(recent_dialog_peers_.begin(), recent_dialog_peers_.end(),
                     [&resolved](const mtproto::ApiInputPeer& peer) {
                         return peers_equal(peer, resolved.peer);
                     })) {
        recent_dialog_peers_.insert(recent_dialog_peers_.begin(),
                                    resolved.peer);
    }

    model_.resolved_username = asked;
    // The interface works in dialog ids, and a group or a channel is folded to
    // a negative one — the same trap the folder lists fell into.
    model_.resolved_dialog_id = dialog_model_id(resolved.peer, session_.user_id);
    model_.resolved_title = resolved.title;
    model_.resolved_error.clear();
    model_.resolved_pending = false;
    ++model_.resolved_serial;
    rebuild_model();
}

bool AppController::begin_delete_chat(std::size_t dialog_index, bool revoke) {
    if (delete_chat_request_id_ != 0) return false;
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active() || dialog_index >= model_.dialogs.size()) {
        return false;
    }
    // Saved Messages and the archive's own row are not conversations anyone
    // can delete, and the folder row is not a chat at all.
    if (model_.dialogs[dialog_index].kind == DialogKind::Saved ||
        model_.dialogs[dialog_index].kind == DialogKind::Folder) {
        model_.status = "This chat cannot be deleted";
        model_.detail = "Saved Messages and the archive stay";
        rebuild_model();
        return false;
    }
    const mtproto::ApiInputPeer peer = peer_for_dialog(dialog_index);
    // Removing it for the other side is only Telegram's to allow in a private
    // chat; asking for it anywhere else is asking for a refusal.
    const bool both_sides =
        revoke && peer.kind == mtproto::ApiPeerKind::User;
    std::vector<std::uint8_t> request =
        mtproto::make_delete_history(peer, both_sides);
    if (request.empty()) return false;
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
    }
    std::string error;
    if (!connection_->send_rpc(request, delete_chat_request_id_, error)) {
        delete_chat_request_id_ = 0;
        return false;
    }
    api_initialized_ = true;
    model_.status = "Deleting the chat";
    model_.detail = both_sides ? "For both sides" : "For this account";
    rebuild_model();
    return true;
}

void AppController::finish_delete_chat() {
    delete_chat_request_id_ = 0;
    // The chat is gone on the server; the local ordering has to be asked for
    // again rather than guessed at, and the open conversation is no longer a
    // conversation.
    model_.chat_open = false;
    model_.status = "Chat deleted";
    model_.detail.clear();
    force_dialog_refresh_after_updates_ = true;
    rebuild_model();
    (void)begin_dialogs_load(false, model_.archive_open ? 1 : 0);
}

bool AppController::begin_transcribe_audio(std::int32_t message_id) {
    if (transcribe_request_id_ != 0) return false;
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active()) {
        return false;
    }
    const mtproto::ApiInputPeer peer = peer_for_dialog(model_.selected_dialog);
    std::vector<std::uint8_t> request =
        mtproto::make_transcribe_audio(peer, message_id);
    if (request.empty()) return false;
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
    }
    std::string error;
    if (!connection_->send_rpc(request, transcribe_request_id_, error)) {
        transcribe_request_id_ = 0;
        return false;
    }
    api_initialized_ = true;
    transcribe_pending_message_ = message_id;
    model_.transcription_message_id = message_id;
    model_.transcription_text.clear();
    model_.transcription_error.clear();
    model_.transcription_pending = true;
    ++model_.transcription_serial;
    model_.status = "Transcribing";
    model_.detail = "Telegram is listening to this message";
    rebuild_model();
    return true;
}

void AppController::finish_transcribe_audio(
    const std::vector<std::uint8_t>& body) {
    transcribe_request_id_ = 0;
    const std::int64_t asked = transcribe_pending_message_;
    transcribe_pending_message_ = 0;

    mtproto::ApiTranscribedAudio parsed;
    std::string error;
    if (!mtproto::parse_transcribed_audio(body, parsed, error)) {
        model_.transcription_message_id = asked;
        model_.transcription_pending = false;
        model_.transcription_error =
            error.empty() ? "Could not read the transcription" : error;
        ++model_.transcription_serial;
        rebuild_model();
        return;
    }
    model_.transcription_message_id = asked;
    model_.transcription_text = std::move(parsed.text);
    model_.transcription_error.clear();
    // Still working: the rest arrives as `updateTranscribedAudio`, which this
    // client does not yet read — so what is on screen is what came back, and
    // the wait is said out loud rather than left as an empty box.
    model_.transcription_pending = parsed.pending;
    ++model_.transcription_serial;
    if (parsed.pending && model_.transcription_text.empty()) {
        model_.status = "Still transcribing";
        model_.detail = "Ask again in a moment";
    }
    rebuild_model();
}

bool AppController::begin_available_reactions_load() {
    if (available_reactions_request_id_ != 0) return false;
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active()) {
        return false;
    }
    std::vector<std::uint8_t> request =
        mtproto::make_get_available_reactions(0);
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, available_reactions_request_id_,
                               error)) {
        available_reactions_request_id_ = 0;
        return false;
    }
    api_initialized_ = true;
    return true;
}

void AppController::finish_available_reactions_load(
    const std::vector<std::uint8_t>& body) {
    available_reactions_request_id_ = 0;
    std::vector<mtproto::ApiAvailableReaction> reactions;
    std::string error;
    if (!mtproto::parse_available_reactions(body, reactions, error)) {
        trace("available reactions parse failed: " + error);
        return;
    }
    // An empty answer is `availableReactionsNotModified`: what is held is
    // current, so keeping it is right and replacing it with nothing is not.
    if (reactions.empty()) return;
    model_.available_reactions.clear();
    for (const mtproto::ApiAvailableReaction& reaction : reactions) {
        // Premium reactions need an entitlement this client cannot check, and
        // offering one the server will refuse is worse than not offering it.
        if (reaction.premium) continue;
        model_.available_reactions.push_back(reaction.emoji);
    }
    ++model_.available_reactions_serial;
    rebuild_model();
}

bool AppController::begin_dialog_filters_load() {
    trace("dialog filters: asked");
    if (dialog_filters_request_id_ != 0) return false;
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active()) {
        return false;
    }
    std::vector<std::uint8_t> request = mtproto::make_get_dialog_filters();
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, dialog_filters_request_id_, error)) {
        dialog_filters_request_id_ = 0;
        return false;
    }
    api_initialized_ = true;
    return true;
}

void AppController::finish_dialog_filters_load(
    const std::vector<std::uint8_t>& body) {
    dialog_filters_request_id_ = 0;
    std::vector<mtproto::ApiDialogFilter> filters;
    std::string error;
    if (!mtproto::parse_dialog_filters(body, filters, error)) {
        trace("dialog filters parse failed: " + error);
        return;
    }
    trace("dialog filters: parsed " + std::to_string(filters.size()));
    model_.dialog_folders.clear();
    for (const mtproto::ApiDialogFilter& filter : filters) {
        AppModel::DialogFolder folder;
        folder.id = filter.id;
        folder.title = filter.title;
        folder.emoticon = filter.emoticon;
        folder.contacts = filter.contacts;
        folder.non_contacts = filter.non_contacts;
        folder.groups = filter.groups;
        folder.broadcasts = filter.broadcasts;
        folder.bots = filter.bots;
        folder.exclude_muted = filter.exclude_muted;
        folder.exclude_read = filter.exclude_read;
        folder.exclude_archived = filter.exclude_archived;
        // The filter names peers; the interface works in dialog ids, and the
        // two are **not** the same number — a group is folded to a negative id
        // and a channel to a different negative id, which is exactly what
        // `dialog_model_id` exists to do. Copying `user_id` across would have
        // given every group and channel in a folder an id no row carries.
        for (const mtproto::ApiInputPeer& peer : filter.include) {
            folder.include.push_back(dialog_model_id(peer, session_.user_id));
        }
        for (const mtproto::ApiInputPeer& peer : filter.exclude) {
            folder.exclude.push_back(dialog_model_id(peer, session_.user_id));
        }
        model_.dialog_folders.push_back(std::move(folder));
    }
    ++model_.dialog_folders_serial;
    rebuild_model();
}

void AppController::open_archive() {
    if (session_.user_id <= 0) return;
    if (model_.chat_open) {
        queue_read_report(history_index_for_dialog(model_.selected_dialog),
                          true);
        maybe_send_read_report();
        model_.chat_open = false;
    }
    model_.archive_open = true;
    model_.selected_dialog = 0;
    archive_refresh_wanted_ = true;
    rebuild_model();
    if (model_.phase == AppPhase::SessionRevoked ||
        !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        model_.status = archived_dialog_peers_.empty() ? "Archive"
                                                       : "Saved archive";
        model_.detail = archived_dialog_peers_.empty()
                            ? "No saved archived chats on this console"
                            : "Showing saved chats while Telegram connects";
        return;
    }
    (void)begin_dialogs_load(false, 1);
}

void AppController::close_archive() {
    if (!model_.archive_open || model_.chat_open) return;
    model_.archive_open = false;
    model_.selected_dialog = 0;
    archive_refresh_wanted_ = false;
    rebuild_model();
    if (model_.phase == AppPhase::Ready) {
        model_.status = "Chats ready";
        model_.detail = "Recent chats appear first";
    }
}

cache::ForumTopicsCache* AppController::forum_cache(
    const mtproto::ApiInputPeer& peer) {
    const auto found = std::find_if(
        forum_topics_.begin(), forum_topics_.end(),
        [&peer](const cache::ForumTopicsCache& entry) {
            return peers_equal(entry.peer, peer);
        });
    return found == forum_topics_.end() ? nullptr : &*found;
}

const cache::ForumTopicsCache* AppController::forum_cache(
    const mtproto::ApiInputPeer& peer) const {
    const auto found = std::find_if(
        forum_topics_.begin(), forum_topics_.end(),
        [&peer](const cache::ForumTopicsCache& entry) {
            return peers_equal(entry.peer, peer);
        });
    return found == forum_topics_.end() ? nullptr : &*found;
}

cache::ForumTopicHistoryCache* AppController::forum_topic_history(
    const mtproto::ApiInputPeer& peer, std::int32_t topic_id, bool create) {
    const auto found = std::find_if(
        forum_topic_histories_.begin(), forum_topic_histories_.end(),
        [&peer, topic_id](const cache::ForumTopicHistoryCache& entry) {
            return entry.topic_id == topic_id && peers_equal(entry.peer, peer);
        });
    if (found != forum_topic_histories_.end()) return &*found;
    if (!create || !input_peer_usable(peer) || topic_id <= 0) return nullptr;
    if (forum_topic_histories_.size() >= kForumTopicHistoryCacheLimit) {
        const auto evict = std::find_if(
            forum_topic_histories_.begin(), forum_topic_histories_.end(),
            [this](const cache::ForumTopicHistoryCache& entry) {
                return entry.local_read_inbox_max_id <= entry.server_read_inbox_max_id &&
                       !(peers_equal(entry.peer, active_read_peer_) &&
                         entry.topic_id == active_read_topic_id_ && read_request_id_ != 0) &&
                       (!peers_equal(entry.peer, active_forum_peer_) ||
                        entry.topic_id != active_topic_id_);
            });
        if (evict == forum_topic_histories_.end()) return nullptr;
        forum_topic_histories_.erase(evict);
    }
    forum_topic_histories_.push_back({});
    cache::ForumTopicHistoryCache& created = forum_topic_histories_.back();
    created.peer = peer;
    created.topic_id = topic_id;
    if (const auto* forum = forum_cache(peer)) {
        for (const auto& topic : forum->topics) {
            if (topic.id != topic_id) continue;
            created.local_read_inbox_max_id = topic.read_inbox_max_id;
            created.server_read_inbox_max_id = topic.read_inbox_max_id;
            created.read_outbox_max_id = topic.read_outbox_max_id;
        }
    }
    return &created;
}

const cache::ForumTopicHistoryCache* AppController::forum_topic_history(
    const mtproto::ApiInputPeer& peer, std::int32_t topic_id) const {
    const auto found = std::find_if(
        forum_topic_histories_.begin(), forum_topic_histories_.end(),
        [&peer, topic_id](const cache::ForumTopicHistoryCache& entry) {
            return entry.topic_id == topic_id && peers_equal(entry.peer, peer);
        });
    return found == forum_topic_histories_.end() ? nullptr : &*found;
}

void AppController::open_forum(std::size_t dialog_index) {
    reset_message_tools();
    if (dialog_index >= model_.dialogs.size() ||
        !model_.dialogs[dialog_index].forum) {
        return;
    }
    const mtproto::ApiInputPeer peer = peer_for_dialog(dialog_index);
    if (peer.kind != mtproto::ApiPeerKind::Channel ||
        !input_peer_usable(peer)) {
        set_error("Topics unavailable", "This forum cannot be opened yet");
        return;
    }
    if (model_.chat_open) {
        queue_read_report(history_index_for_dialog(model_.selected_dialog),
                          true);
        maybe_send_read_report();
    }
    model_.selected_dialog = dialog_index;
    model_.forum_open = true;
    model_.chat_open = false;
    model_.selected_forum_topic = 0;
    active_forum_peer_ = peer;
    active_topic_id_ = 0;
    model_.active_topic_id = 0;
    model_.active_topic_title.clear();
    if (!forum_cache(peer)) {
        if (forum_topics_.size() >= kForumCacheLimit) {
            const auto evict = std::find_if(
                forum_topics_.begin(), forum_topics_.end(),
                [&peer](const cache::ForumTopicsCache& entry) {
                    return !peers_equal(entry.peer, peer);
                });
            forum_topics_.erase(evict == forum_topics_.end()
                                    ? forum_topics_.begin()
                                    : evict);
        }
        forum_topics_.push_back({});
        forum_topics_.back().peer = peer;
    }
    rebuild_model();
    const cache::ForumTopicsCache* saved = forum_cache(peer);
    if (model_.phase == AppPhase::SessionRevoked || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        model_.status = saved && !saved->topics.empty() ? "Saved topics"
                                                        : "Topics unavailable";
        model_.detail = saved && !saved->topics.empty()
                            ? "Showing saved topics while Telegram connects"
                            : "Connect to load this forum";
        return;
    }
    (void)begin_forum_topics_load(false);
}

void AppController::close_forum() {
    if (!model_.forum_open) return;
    reset_message_tools();
    model_.chat_open = false;
    model_.forum_open = false;
    model_.selected_forum_topic = 0;
    model_.active_topic_id = 0;
    model_.active_topic_title.clear();
    active_forum_peer_ = {};
    active_topic_id_ = 0;
    rebuild_model();
    if (model_.phase == AppPhase::Ready) {
        model_.status = model_.archive_open ? "Archive ready" : "Chats ready";
        model_.detail = model_.archive_open ? "Archived chats are up to date"
                                            : "Recent chats appear first";
    }
}

bool AppController::begin_forum_topics_load(bool more) {
    if (!model_.forum_open || active_forum_peer_.kind !=
                                  mtproto::ApiPeerKind::Channel ||
        !input_peer_usable(active_forum_peer_)) {
        return false;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        model_.status = "Offline";
        model_.detail = "Showing saved topics; reconnect to update";
        return false;
    }
    if (flood_wait_active()) return false;
    if (forum_topics_request_id_ != 0 || forum_topics_loading_) return true;

    cache::ForumTopicsCache* saved = forum_cache(active_forum_peer_);
    if (!saved) return false;
    if (more && (saved->complete || saved->topics.empty())) return false;

    forum_topics_loading_peer_ = active_forum_peer_;
    forum_topics_loading_more_ = more;
    forum_topics_loading_ = true;
    if (more) {
        forum_topics_confirmed_ = std::min(forum_topics_confirmed_,
                                           saved->topics.size());
        if (forum_topics_confirmed_ == 0) {
            forum_topics_confirmed_ = saved->topics.size();
        }
        const mtproto::ApiForumTopic& cursor =
            saved->topics[forum_topics_confirmed_ - 1];
        forum_topics_offset_date_ =
            std::max<std::int32_t>(0, cursor.date);
        forum_topics_offset_id_ =
            std::max<std::int32_t>(0, cursor.top_message);
        forum_topics_offset_topic_ =
            std::max<std::int32_t>(0, cursor.id);
    } else {
        forum_topics_confirmed_ = 0;
        forum_topics_offset_date_ = 0;
        forum_topics_offset_id_ = 0;
        forum_topics_offset_topic_ = 0;
    }

    forum_notify_revision_ = notify_revision_;
    std::vector<std::uint8_t> request = mtproto::make_get_forum_topics(
        forum_topics_loading_peer_, forum_topics_offset_date_,
        forum_topics_offset_id_, forum_topics_offset_topic_,
        static_cast<std::int32_t>(kForumTopicPageSize));
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, forum_topics_request_id_, error)) {
        api_initialized_ = false;
        fail_forum_topics_load(error.empty() ? "Could not request topics"
                                             : error);
        return false;
    }
    rebuild_model();
    model_.phase = AppPhase::SyncingDialogs;
    model_.status = more ? "Loading more topics" : "Loading topics";
    model_.detail = more ? "Reading further through this forum"
                         : "Updating this forum";
    return true;
}

void AppController::finish_forum_topics_load(
    const mtproto::ForumTopicsResult& result) {
    const mtproto::ApiInputPeer target_peer = forum_topics_loading_peer_;
    const bool more = forum_topics_loading_more_;
    const std::size_t prior_confirmed = forum_topics_confirmed_;
    forum_topics_request_id_ = 0;
    forum_topics_loading_ = false;
    forum_topics_loading_more_ = false;
    forum_topics_loading_peer_ = {};

    for (const mtproto::ApiUser& user : result.users) {
        (void)ensure_user_dialog(user);
    }
    for (const mtproto::ApiChat& chat : result.chats) {
        (void)ensure_chat_dialog(chat);
    }

    cache::ForumTopicsCache* saved = forum_cache(target_peer);
    if (!saved) {
        if (forum_topics_.size() >= kForumCacheLimit) {
            forum_topics_.erase(forum_topics_.begin());
        }
        forum_topics_.push_back({});
        forum_topics_.back().peer = target_peer;
        saved = &forum_topics_.back();
    }

    std::vector<mtproto::ApiForumTopic> page;
    page.reserve(result.topics.size());
    for (mtproto::ApiForumTopic topic : result.topics) {
        if (topic.id <= 0 || topic.top_message <= 0 ||
            std::any_of(page.begin(), page.end(),
                        [&topic](const mtproto::ApiForumTopic& known) {
                            return known.id == topic.id;
                        })) {
            forum_topics_loading_peer_ = target_peer;
            fail_forum_topics_load("Telegram returned an invalid topic page");
            return;
        }
        if (topic.preview.id > 0) topic.preview.topic_id = topic.id;
        (void)store_notify_settings(mtproto::ApiNotifyScope::ForumTopic, target_peer,
                                   topic.id, topic.notify_settings, forum_notify_revision_);
        for (const auto& entry : peer_notify_settings_) {
            if (entry.topic_id == topic.id && peers_equal(entry.peer, target_peer)) {
                topic.notify_settings = entry.settings;
                break;
            }
        }
        // A push received after this RPC was sent is causally newer than the
        // page. Keep its preview/unread state instead of letting the older
        // response visually roll the topic backwards.
        const auto live = std::find_if(
            saved->topics.begin(), saved->topics.end(),
            [&topic](const mtproto::ApiForumTopic& known) {
                return known.id == topic.id;
            });
        const bool kept_live_unread = live != saved->topics.end() &&
            live->preview.id > topic.preview.id;
        if (kept_live_unread) {
            topic.preview = live->preview;
            topic.top_message = live->top_message;
            topic.date = live->date;
            topic.unread_count = live->unread_count;
            topic.unread_mentions_count = live->unread_mentions_count;
            topic.unread_reactions_count = live->unread_reactions_count;
        }
        if (auto* history = forum_topic_history(target_peer, topic.id, false)) {
            const auto response_read_max = topic.read_inbox_max_id;
            history->server_read_inbox_max_id = std::max(history->server_read_inbox_max_id,
                                                        topic.read_inbox_max_id);
            history->local_read_inbox_max_id = std::max(history->local_read_inbox_max_id,
                                                       history->server_read_inbox_max_id);
            history->read_outbox_max_id = std::max(history->read_outbox_max_id, topic.read_outbox_max_id);
            topic.read_inbox_max_id = history->server_read_inbox_max_id;
            topic.read_outbox_max_id = history->read_outbox_max_id;
            if (live != saved->topics.end() &&
                live->read_inbox_max_id > response_read_max) {
                topic.unread_count = std::min(topic.unread_count, live->unread_count);
            }
            if (history->local_read_inbox_max_id >= topic.top_message) {
                topic.unread_count = 0;
            } else if (!kept_live_unread) {
                for (const auto& message : history->messages) {
                    if (!message.outgoing && message.id > response_read_max &&
                        message.id <= history->local_read_inbox_max_id && topic.unread_count > 0) {
                        --topic.unread_count;
                    }
                }
            }
            queue_topic_read_report(*history, true);
        }
        page.push_back(std::move(topic));
    }

    if (!page.empty()) {
        const mtproto::ApiForumTopic& cursor = page.back();
        forum_topics_offset_date_ =
            std::max<std::int32_t>(0, cursor.date);
        forum_topics_offset_id_ =
            std::max<std::int32_t>(0, cursor.top_message);
        forum_topics_offset_topic_ = cursor.id;
    }

    if (more) {
        std::size_t insertion = std::min(prior_confirmed,
                                         saved->topics.size());
        for (mtproto::ApiForumTopic& topic : page) {
            const auto existing = std::find_if(
                saved->topics.begin(), saved->topics.end(),
                [&topic](const mtproto::ApiForumTopic& known) {
                    return known.id == topic.id;
                });
            if (existing != saved->topics.end()) {
                const std::size_t position = static_cast<std::size_t>(
                    std::distance(saved->topics.begin(), existing));
                if (position < insertion) continue;
                saved->topics.erase(existing);
            }
            saved->topics.insert(
                saved->topics.begin() + static_cast<std::ptrdiff_t>(insertion),
                std::move(topic));
            ++insertion;
        }
        forum_topics_confirmed_ = insertion;
    } else {
        std::vector<mtproto::ApiForumTopic> cached = std::move(saved->topics);
        saved->topics = std::move(page);
        forum_topics_confirmed_ = saved->topics.size();
        if (result.total_count >
            static_cast<std::int32_t>(forum_topics_confirmed_)) {
            for (mtproto::ApiForumTopic& topic : cached) {
                if (saved->topics.size() >= kForumTopicCacheLimit) break;
                if (std::none_of(
                        saved->topics.begin(), saved->topics.end(),
                        [&topic](const mtproto::ApiForumTopic& known) {
                            return known.id == topic.id;
                        })) {
                    saved->topics.push_back(std::move(topic));
                }
            }
        }
    }

    if (saved->topics.size() > kForumTopicCacheLimit) {
        saved->topics.resize(kForumTopicCacheLimit);
    }
    forum_topics_confirmed_ = std::min(forum_topics_confirmed_,
                                       saved->topics.size());
    saved->total_count = std::max<std::int32_t>(
        result.total_count,
        static_cast<std::int32_t>(forum_topics_confirmed_));
    saved->complete = result.topics.empty() ||
                      forum_topics_confirmed_ >=
                          static_cast<std::size_t>(saved->total_count) ||
                      forum_topics_confirmed_ >= kForumTopicCacheLimit;
    if (saved->complete && saved->topics.size() > forum_topics_confirmed_) {
        saved->topics.resize(forum_topics_confirmed_);
    }

    std::string cache_error;
    if (!request_cache_checkpoint(cache_error)) {
        trace("could not persist forum topic cache: " + cache_error);
    }
    const bool still_open = model_.forum_open &&
                            peers_equal(active_forum_peer_, target_peer);
    rebuild_model();
    model_.phase = model_.connected ? AppPhase::Ready : AppPhase::Error;
    if (still_open) {
        model_.status = saved->topics.empty() ? "No topics yet" : "Topics ready";
        model_.detail = saved->complete
                            ? "Forum is up to date"
                            : "More topics load as you browse";
    } else if (model_.forum_open) {
        (void)begin_forum_topics_load(false);
    }
}

void AppController::fail_forum_topics_load(const std::string& detail) {
    const mtproto::ApiInputPeer target_peer = forum_topics_loading_peer_;
    forum_topics_request_id_ = 0;
    forum_topics_loading_ = false;
    forum_topics_loading_more_ = false;
    forum_topics_loading_peer_ = {};
    const bool still_open = model_.forum_open &&
                            peers_equal(active_forum_peer_, target_peer);
    rebuild_model();
    model_.phase = model_.connected ? AppPhase::Ready : AppPhase::Error;
    if (still_open) {
        const cache::ForumTopicsCache* saved = forum_cache(target_peer);
        model_.status = saved && !saved->topics.empty() ? "Using saved topics"
                                                        : "Topics unavailable";
        model_.detail = detail.empty() ? "Try again later" : detail;
    } else if (model_.forum_open) {
        (void)begin_forum_topics_load(false);
    }
}

bool AppController::begin_forum_topic_history_load(std::size_t topic_index) {
    if (!model_.forum_open || topic_index >= model_.forum_topics.size() ||
        !input_peer_usable(active_forum_peer_)) {
        return false;
    }
    const ForumTopic& topic = model_.forum_topics[topic_index];
    if (topic.id <= 0) return false;
    if (!model_.chat_open || active_topic_id_ != topic.id) reset_message_tools();
    model_.selected_forum_topic = topic_index;
    active_topic_id_ = topic.id;
    if (!peers_equal(history_view_peer_, active_forum_peer_) ||
        history_view_topic_id_ != active_topic_id_) {
        history_view_peer_ = active_forum_peer_;
        history_view_topic_id_ = active_topic_id_;
        history_view_anchor_id_ = 0;
    }
    model_.active_topic_id = topic.id;
    model_.active_topic_title = topic.title;
    model_.chat_open = true;
    cache::ForumTopicHistoryCache* saved = forum_topic_history(
        active_forum_peer_, active_topic_id_, true);
    rebuild_model();

    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        model_.status = saved && saved->loaded ? "Saved topic" : "Offline";
        model_.detail = saved && saved->loaded
                            ? "Showing saved messages; reconnect to update"
                            : "Reconnect to load this topic";
        return false;
    }
    if (flood_wait_active()) return false;
    if (topic_history_request_id_ != 0 || topic_history_loading_) return true;

    topic_history_replace_window_ = false;
    topic_history_loading_peer_ = active_forum_peer_;
    topic_history_loading_id_ = active_topic_id_;
    topic_history_live_changes_ = {};
    topic_history_offset_id_ = 0;
    topic_history_anchor_id_ = 0;
    topic_history_prepend_ = false;
    topic_history_requires_single_record_ = false;
    pending_topic_history_.clear();
    topic_history_loading_ = true;
    rebuild_model();
    model_.phase = AppPhase::SyncingDialogs;
    model_.status = "Loading topic";
    model_.detail = "Reading recent messages";
    return request_forum_topic_history_page(false);
}

bool AppController::begin_older_forum_topic_history_load() {
    if (!model_.forum_open || !model_.chat_open || active_topic_id_ <= 0 ||
        !input_peer_usable(active_forum_peer_)) {
        return false;
    }
    cache::ForumTopicHistoryCache* saved = forum_topic_history(
        active_forum_peer_, active_topic_id_, false);
    if (!saved || !saved->loaded || saved->complete || saved->messages.empty()) {
        return false;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        model_.status = "Offline";
        model_.detail = "Reconnect to load older messages";
        return false;
    }
    if (flood_wait_active()) return false;
    if (topic_history_request_id_ != 0 || topic_history_loading_) return true;

    topic_history_loading_peer_ = active_forum_peer_;
    topic_history_loading_id_ = active_topic_id_;
    topic_history_live_changes_ = {};
    topic_history_anchor_id_ = saved->messages.front().id;
    topic_history_offset_id_ = topic_history_anchor_id_;
    topic_history_prepend_ = true;
    topic_history_requires_single_record_ = false;
    pending_topic_history_.clear();
    topic_history_loading_ = true;
    rebuild_model();
    model_.phase = AppPhase::SyncingDialogs;
    model_.status = "Loading older messages";
    model_.detail = "Reading further back in this topic";
    return request_forum_topic_history_page(false);
}

bool AppController::request_forum_topic_history_page(bool initialize_api) {
    const std::size_t remaining =
        kHistoryWindow > pending_topic_history_.size()
            ? kHistoryWindow - pending_topic_history_.size()
            : 1;
    const std::int32_t limit = topic_history_requires_single_record_
                                   ? 1
                                   : static_cast<std::int32_t>(remaining);
    std::vector<std::uint8_t> request = mtproto::make_get_topic_replies(
        topic_history_loading_peer_, topic_history_loading_id_, limit,
        topic_history_offset_id_);
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() || !connection_ ||
        !connection_->send_rpc(request, topic_history_request_id_, error)) {
        api_initialized_ = false;
        finish_forum_topic_history_load(
            "Topic unavailable",
            error.empty() ? "Could not request messages" : error, false,
            false);
        return false;
    }
    return true;
}

void AppController::merge_forum_topic_history_page(
    const mtproto::HistoryResult& result) {
    for (const mtproto::ApiUser& user : result.users) {
        (void)ensure_user_dialog(user);
    }
    for (const mtproto::ApiChat& chat : result.chats) {
        (void)ensure_chat_dialog(chat);
    }
    if (result.requires_single_record) {
        if (topic_history_requires_single_record_) {
            finish_forum_topic_history_load(
                "Topic unavailable",
                "Telegram returned an unreadable message window", false,
                false);
            return;
        }
        topic_history_requires_single_record_ = true;
        pending_topic_history_.clear();
        topic_history_offset_id_ = topic_history_anchor_id_;
        model_.status = topic_history_prepend_ ? "Loading older messages"
                                               : "Loading topic";
        model_.detail = "Rich messages detected; reading safely";
        (void)request_forum_topic_history_page(false);
        return;
    }
    if (result.messages.empty()) {
        finish_forum_topic_history_load(
            "Topic ready",
            topic_history_prepend_ ? "Beginning of the topic"
                                   : "Loaded recent messages",
            true, true);
        return;
    }

    const std::int32_t max_unavailable_id =
        channel_max_unavailable_id(topic_history_loading_peer_.user_id);
    std::int32_t previous_id = topic_history_offset_id_;
    for (mtproto::ApiMessage message : result.messages) {
        if (message.id <= 0 ||
            (previous_id != 0 && message.id >= previous_id)) {
            finish_forum_topic_history_load(
                "Topic unavailable",
                "Telegram returned an unordered message window", false,
                false);
            return;
        }
        previous_id = message.id;
        if (message.topic_id == 0) {
            message.topic_id = topic_history_loading_id_;
        } else if (message.topic_id != topic_history_loading_id_) {
            finish_forum_topic_history_load(
                "Topic unavailable",
                "Telegram returned messages from another topic", false,
                false);
            return;
        }
        if (max_unavailable_id == 0 || message.id > max_unavailable_id) {
            pending_topic_history_.push_back(std::move(message));
        }
    }
    topic_history_offset_id_ = previous_id;
    if (max_unavailable_id > 0 && previous_id <= max_unavailable_id) {
        finish_forum_topic_history_load(
            "Topic ready", "Beginning of the available topic", true, true);
        return;
    }
    if (pending_topic_history_.size() >= kHistoryWindow) {
        finish_forum_topic_history_load(
            "Topic ready",
            topic_history_prepend_ ? "Loaded older messages"
                                   : "Loaded recent messages",
            true, false);
        return;
    }
    (void)request_forum_topic_history_page(false);
}

void AppController::finish_forum_topic_history_load(
    const std::string& status, const std::string& detail,
    bool commit_history, bool reached_beginning) {
    const mtproto::ApiInputPeer target_peer = topic_history_loading_peer_;
    const std::int32_t target_topic = topic_history_loading_id_;
    const bool prepend = topic_history_prepend_;
    topic_history_request_id_ = 0;
    topic_history_loading_ = false;
    topic_history_prepend_ = false;
    topic_history_requires_single_record_ = false;
    topic_history_loading_peer_ = {};
    topic_history_loading_id_ = 0;

    const bool retry_snapshot = commit_history &&
                                topic_history_live_changes_.invalidated;
    if (retry_snapshot) commit_history = false;
    cache::ForumTopicHistoryCache* saved = nullptr;
    if (commit_history) {
        saved = forum_topic_history(target_peer, target_topic, true);
        if (saved) {
            const bool disjoint_newer = !prepend && !saved->messages.empty() &&
                !pending_topic_history_.empty() &&
                pending_topic_history_.back().id > saved->messages.back().id;
            const bool protected_position = history_view_anchor_id_ > 0 &&
                peers_equal(history_view_peer_, target_peer) &&
                history_view_topic_id_ == target_topic;
            if (topic_history_replace_window_ ||
                (disjoint_newer && !protected_position)) {
                saved->messages.clear();
                saved->complete = false;
            } else if (disjoint_newer) {
                // Keep the continuous older window while the user reads it.
                // LoadLatestMessages explicitly restores the current tail.
                pending_topic_history_.clear();
                commit_history = false;
            }
            if (commit_history) {
                saved->complete = merge_history_window(
                    saved->messages, pending_topic_history_, prepend,
                    reached_beginning, saved->complete,
                    topic_history_live_changes_,
                    channel_max_unavailable_id(target_peer.user_id));
                saved->loaded = true;
            }
        }
    }
    topic_history_live_changes_ = {};
    pending_topic_history_.clear();
    const bool still_open = model_.forum_open && model_.chat_open &&
                            target_topic == active_topic_id_ &&
                            peers_equal(target_peer, active_forum_peer_);
    rebuild_model();
    model_.phase = model_.connected ? AppPhase::Ready : AppPhase::Error;
    if (still_open) {
        model_.status = status;
        model_.detail = detail;
    }
    if (commit_history) {
        std::string cache_error;
        if (!request_cache_checkpoint(cache_error)) {
            trace("could not persist forum topic history: " + cache_error);
        }
    }

    if ((!still_open || retry_snapshot) && model_.forum_open &&
        model_.chat_open && active_topic_id_ > 0) {
        const auto current = std::find_if(
            model_.forum_topics.begin(), model_.forum_topics.end(),
            [this](const ForumTopic& topic) {
                return topic.id == active_topic_id_;
            });
        if (current != model_.forum_topics.end()) {
            (void)begin_forum_topic_history_load(static_cast<std::size_t>(
                std::distance(model_.forum_topics.begin(), current)));
        }
    }
}

bool AppController::toggle_dialog_pin(std::size_t dialog_index) {
    if (dialog_pin_request_id_ != 0 || pending_dialog_pin_.active) return true;
    if (!model_.contact_filter.empty() || dialog_index >= model_.dialogs.size() ||
        model_.dialogs[dialog_index].kind == DialogKind::Saved ||
        model_.dialogs[dialog_index].kind == DialogKind::Folder) {
        return false;
    }
    const mtproto::ApiInputPeer peer = peer_for_dialog(dialog_index);
    if (!input_peer_usable(peer) ||
        !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active()) {
        return false;
    }
    const auto contains = [&peer](
                              const std::vector<mtproto::ApiInputPeer>& peers) {
        return std::any_of(
            peers.begin(), peers.end(),
            [&peer](const mtproto::ApiInputPeer& candidate) {
                return peers_equal(candidate, peer);
            });
    };
    const bool in_archive = contains(archived_dialog_peers_);
    const bool in_inbox = contains(recent_dialog_peers_);
    if (!in_archive && !in_inbox) return false;
    const std::int32_t folder_id =
        model_.archive_open && in_archive ? 1 : (in_inbox ? 0 : 1);
    const bool pinned = !dialog_is_pinned(peer, folder_id);
    std::vector<std::uint8_t> request =
        mtproto::make_toggle_dialog_pin(peer, pinned);
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, dialog_pin_request_id_, error)) {
        api_initialized_ = false;
        dialog_pin_request_id_ = 0;
        pending_dialog_pin_ = {};
        trace("dialog pin request failed: " + error);
        model_.status = "Chat pin not changed";
        model_.detail = "Try again after reconnecting";
        rebuild_model();
        return false;
    }
    pending_dialog_pin_.active = true;
    pending_dialog_pin_.peer = peer;
    pending_dialog_pin_.folder_id = folder_id;
    pending_dialog_pin_.pinned = pinned;
    model_.status = pinned ? "Pinning chat" : "Unpinning chat";
    model_.detail = "Updating your chat list";
    rebuild_model();
    return true;
}

void AppController::finish_dialog_pin(
    const std::vector<std::uint8_t>& body) {
    const PendingDialogPin pending = pending_dialog_pin_;
    dialog_pin_request_id_ = 0;
    pending_dialog_pin_ = {};
    bool accepted = false;
    std::string error;
    if (!pending.active ||
        !mtproto::parse_bool_result(body, accepted, error) || !accepted) {
        trace("dialog pin rejected: " + error);
        model_.status = "Chat pin not changed";
        model_.detail = error.empty()
                            ? "Telegram did not accept this change"
                            : error;
        rebuild_model();
        return;
    }

    (void)apply_dialog_pin(peer_ref_for(pending.peer), pending.folder_id,
                           pending.pinned);
    std::string cache_error;
    const bool saved = save_dialog_cache(cache_error);
    if (!saved) trace("could not persist dialog pin: " + cache_error);
    model_.status = pending.pinned ? "Chat pinned" : "Chat unpinned";
    model_.detail = saved ? "Chat list updated"
                          : "Updated for this session";
    rebuild_model();
}

bool AppController::begin_dialogs_load(bool initialize_api,
                                       std::int32_t folder_id) {
    if (folder_id != 0 && folder_id != 1) return false;
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open ||
        dialogs_request_id_ != 0 || dialogs_loading_) {
        return false;
    }
    if (flood_wait_active()) {
        return false;
    }
    const bool mandatory_reconciliation =
        folder_id == 0 && force_dialog_refresh_after_updates_;

    bool& more_available = folder_id == 1 ? archive_more_available_
                                          : dialogs_more_available_;
    std::int32_t& offset_date = folder_id == 1 ? archive_offset_date_
                                                : dialogs_offset_date_;
    std::int32_t& offset_id = folder_id == 1 ? archive_offset_id_
                                              : dialogs_offset_id_;
    mtproto::ApiInputPeer& offset_peer =
        folder_id == 1 ? archive_offset_peer_ : dialogs_offset_peer_;
    std::size_t& server_items_seen =
        folder_id == 1 ? archive_server_items_seen_
                       : dialogs_server_items_seen_;
    std::size_t& confirmed_peers =
        folder_id == 1 ? archive_confirmed_peers_
                       : dialogs_confirmed_peers_;

    dialogs_loading_more_ = false;
    more_available = false;
    offset_date = 0;
    offset_id = 0;
    offset_peer = {};
    server_items_seen = 0;
    confirmed_peers = 0;
    dialogs_live_promotions_.clear();
    dialogs_live_pin_updates_.clear();
    dialogs_live_deletions_.clear();
    dialogs_live_message_flags_.clear();
    dialogs_live_hidden_peers_.clear();
    dialogs_notify_revision_ = notify_revision_;
    std::vector<std::uint8_t> request =
        mtproto::make_get_dialogs(folder_id);
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    dialogs_loading_folder_id_ = folder_id;
    if (request.empty() || !connection_->send_rpc(request, dialogs_request_id_, error)) {
        api_initialized_ = false;
        dialogs_request_id_ = 0;
        dialogs_loading_folder_id_ = 0;
        return false;
    }
    dialogs_loading_ = true;
    dialogs_reconciliation_request_ = mandatory_reconciliation;
    dialogs_reconciliation_generation_ = reconciliation_generation_;
    if (folder_id == 1) archive_refresh_wanted_ = false;
    if (mandatory_reconciliation) {
        refresh_after_updates_ = false;
        force_dialog_refresh_after_updates_ = false;
        refresh_open_history_after_dialogs_ = true;
    }
    model_.phase = AppPhase::SyncingDialogs;
    model_.status = folder_id == 1 ? "Updating archive"
                                   : "Loading recent chats";
    model_.detail = folder_id == 1
                        ? "Saved archived chats stay available"
                        : "Reading conversations, unread counts and previews";
    model_.archive_loading = folder_id == 1;
    return true;
}

bool AppController::begin_more_dialogs_load() {
    const std::int32_t folder_id = model_.archive_open ? 1 : 0;
    bool& more_available = folder_id == 1 ? archive_more_available_
                                          : dialogs_more_available_;
    std::int32_t& offset_date = folder_id == 1 ? archive_offset_date_
                                                : dialogs_offset_date_;
    std::int32_t& offset_id = folder_id == 1 ? archive_offset_id_
                                              : dialogs_offset_id_;
    mtproto::ApiInputPeer& offset_peer =
        folder_id == 1 ? archive_offset_peer_ : dialogs_offset_peer_;
    std::size_t& server_items_seen =
        folder_id == 1 ? archive_server_items_seen_
                       : dialogs_server_items_seen_;
    if (!more_available || server_items_seen >= kDialogCacheLimit ||
        !connection_ || connection_->phase() != mtproto::ConnectionPhase::Open ||
        dialogs_request_id_ != 0 || dialogs_loading_ || flood_wait_active()) {
        return false;
    }
    dialogs_live_promotions_.clear();
    dialogs_live_pin_updates_.clear();
    dialogs_live_deletions_.clear();
    dialogs_live_message_flags_.clear();
    dialogs_live_hidden_peers_.clear();
    dialogs_notify_revision_ = notify_revision_;
    const std::vector<std::uint8_t> request = mtproto::make_get_dialogs_page(
        offset_date, offset_id, offset_peer,
        static_cast<std::int32_t>(kDialogPageSize), true, folder_id);
    std::string error;
    dialogs_loading_folder_id_ = folder_id;
    if (request.empty() ||
        !connection_->send_rpc(request, dialogs_request_id_, error)) {
        dialogs_request_id_ = 0;
        dialogs_loading_folder_id_ = 0;
        model_.status = folder_id == 1 ? "Archive ready" : "Chats ready";
        model_.detail = folder_id == 1
                            ? "Couldn't load more archived chats"
                            : "Couldn't load more chats; press Y to retry";
        return false;
    }
    dialogs_loading_ = true;
    dialogs_loading_more_ = true;
    dialogs_reconciliation_request_ = false;
    model_.phase = AppPhase::SyncingDialogs;
    dialogs_reconciliation_generation_ = reconciliation_generation_;
    model_.status = folder_id == 1 ? "Loading more archived chats"
                                   : "Loading more chats";
    model_.detail = "Cached conversations stay available";
    model_.archive_loading = folder_id == 1;
    return true;
}

void AppController::maybe_load_more_dialogs() {
    const bool archive = model_.archive_open;
    const bool more_available = archive ? archive_more_available_
                                        : dialogs_more_available_;
    const std::size_t confirmed_peers = archive
                                            ? archive_confirmed_peers_
                                            : dialogs_confirmed_peers_;
    if (model_.chat_open || model_.forum_open || !model_.contact_filter.empty() ||
        !more_available || dialogs_loading_ ||
        force_dialog_refresh_after_updates_ ||
        difference_waiting_for_dialogs_ ||
        channel_difference_waiting_for_dialogs_ > 0) {
        return;
    }
    // Inbox has Saved Messages plus the Archive entry; Archive itself has no
    // synthetic rows. Start before the selection reaches the confirmed edge
    // while a longer cache-only tail remains visible.
    std::size_t confirmed_end =
        confirmed_peers + (archive ? 0U : 2U);
    if (model_.dialog_section != DialogSection::All) {
        // Count the confirmed prefix in the filtered surface, not in the
        // unfiltered server page. Empty/sparse sections must keep paging.
        confirmed_end = 0;
        const auto& peers = archive ? archived_dialog_peers_ : recent_dialog_peers_;
        const auto end = peers.begin() + std::min(confirmed_peers, peers.size());
        for (std::size_t i = 0; i < model_.dialogs.size(); ++i) {
            if (model_.dialogs[i].kind == DialogKind::Saved) {
                ++confirmed_end;
                continue;
            }
            const auto peer = peer_for_dialog(i);
            if (std::find_if(peers.begin(), end, [&peer](const auto& candidate) {
                    return peers_equal(peer, candidate);
                }) != end) ++confirmed_end;
        }
    }
    if (model_.selected_dialog + kDialogPrefetchRows >= confirmed_end) {
        (void)begin_more_dialogs_load();
    }
}

bool AppController::update_dialogs_offset(
    const mtproto::DialogsResult& result, std::int32_t folder_id) {
    std::int32_t& offset_date = folder_id == 1 ? archive_offset_date_
                                                : dialogs_offset_date_;
    std::int32_t& offset_id = folder_id == 1 ? archive_offset_id_
                                              : dialogs_offset_id_;
    mtproto::ApiInputPeer& offset_peer =
        folder_id == 1 ? archive_offset_peer_ : dialogs_offset_peer_;
    for (auto dialog = result.dialogs.rbegin(); dialog != result.dialogs.rend();
         ++dialog) {
        if (dialog->top_message <= 0) continue;
        const auto message = std::find_if(
            result.messages.rbegin(), result.messages.rend(),
            [&dialog](const mtproto::ApiMessage& candidate) {
                return candidate.id == dialog->top_message &&
                       peer_refs_equal(candidate.peer, dialog->peer) &&
                       candidate.timestamp > 0;
            });
        if (message == result.messages.rend()) continue;

        const std::size_t index = canonical_index_for_peer_ref(dialog->peer);
        if (index == kNoIndex) continue;
        offset_peer = index == 0 ? mtproto::ApiInputPeer{}
                                 : contacts_[index - 1].peer;
        offset_date = message->timestamp;
        offset_id = dialog->top_message;
        return true;
    }
    offset_date = 0;
    offset_id = 0;
    offset_peer = {};
    return false;
}

bool AppController::begin_top_peers_load() {
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        top_peers_request_id_ != 0 || top_peers_loading_) {
        return false;
    }

    std::string error;
    const std::vector<std::uint8_t> request = mtproto::make_get_top_peers();
    if (request.empty() ||
        !connection_->send_rpc(request, top_peers_request_id_, error)) {
        top_peers_request_id_ = 0;
        return false;
    }
    top_peers_loading_ = true;
    model_.phase = AppPhase::SyncingDialogs;
    model_.status = "Prioritizing conversations";
    model_.detail = "Reading frequent direct chats";
    return true;
}

bool AppController::begin_recent_stickers_load(bool initialize_api) {
    if (recent_stickers_request_id_ != 0 || recent_stickers_loading_) {
        return true;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        if (recent_stickers_.empty()) {
            model_.status = "Stickers unavailable";
            model_.detail = "Connect to Telegram to load them";
        }
        rebuild_model();
        return false;
    }
    if (flood_wait_active()) return false;

    std::vector<std::uint8_t> request =
        mtproto::make_get_recent_stickers(recent_stickers_hash_);
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, recent_stickers_request_id_, error)) {
        api_initialized_ = false;
        recent_stickers_request_id_ = 0;
        recent_stickers_loading_ = false;
        trace("recent stickers request failed: " + error);
        if (recent_stickers_.empty()) {
            model_.status = "Stickers unavailable";
            model_.detail = "Try again after reconnecting";
        }
        rebuild_model();
        return false;
    }
    recent_stickers_loading_ = true;
    model_.status = "Loading stickers";
    model_.detail = "Getting your recent stickers";
    rebuild_model();
    return true;
}

bool AppController::begin_faved_stickers_load(bool initialize_api) {
    if (faved_stickers_request_id_ != 0 || faved_stickers_loading_) {
        return true;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        if (faved_stickers_.empty()) {
            model_.status = "Favorites unavailable";
            model_.detail = "Connect to Telegram to load them";
        }
        rebuild_model();
        return false;
    }
    if (flood_wait_active()) return false;

    std::vector<std::uint8_t> request =
        mtproto::make_get_faved_stickers(faved_stickers_hash_);
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, faved_stickers_request_id_, error)) {
        api_initialized_ = false;
        faved_stickers_request_id_ = 0;
        faved_stickers_loading_ = false;
        trace("favorite stickers request failed: " + error);
        if (faved_stickers_.empty()) {
            model_.status = "Favorites unavailable";
            model_.detail = "Try again after reconnecting";
        }
        rebuild_model();
        return false;
    }
    faved_stickers_loading_ = true;
    model_.status = "Loading favorites";
    model_.detail = "Getting your favorite stickers";
    rebuild_model();
    return true;
}

bool AppController::begin_all_stickers_load(bool initialize_api) {
    if (sticker_packs_request_id_ != 0 || sticker_packs_loading_) {
        return true;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        if (installed_sticker_packs_.empty()) {
            model_.status = "Sticker packs unavailable";
            model_.detail = "Connect to Telegram to load them";
        }
        rebuild_model();
        return false;
    }
    if (flood_wait_active()) return false;

    std::vector<std::uint8_t> request =
        mtproto::make_get_all_stickers(installed_sticker_packs_hash_);
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, sticker_packs_request_id_, error)) {
        api_initialized_ = false;
        sticker_packs_request_id_ = 0;
        sticker_packs_loading_ = false;
        trace("sticker packs request failed: " + error);
        if (installed_sticker_packs_.empty()) {
            model_.status = "Sticker packs unavailable";
            model_.detail = "Try again after reconnecting";
        }
        rebuild_model();
        return false;
    }
    sticker_packs_loading_ = true;
    model_.status = "Loading sticker packs";
    model_.detail = "Getting your installed packs";
    rebuild_model();
    return true;
}

bool AppController::begin_custom_emoji_packs_load(bool initialize_api) {
    if (custom_emoji_packs_request_id_ != 0 ||
        custom_emoji_packs_loading_) {
        return true;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        if (installed_custom_emoji_packs_.empty()) {
            model_.status = "Emoji packs unavailable";
            model_.detail = "Connect to Telegram to load them";
        }
        rebuild_model();
        return false;
    }
    if (flood_wait_active()) return false;

    std::vector<std::uint8_t> request = mtproto::make_get_emoji_stickers(
        installed_custom_emoji_packs_hash_);
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, custom_emoji_packs_request_id_,
                               error)) {
        api_initialized_ = false;
        custom_emoji_packs_request_id_ = 0;
        custom_emoji_packs_loading_ = false;
        trace("custom emoji packs request failed: " + error);
        if (installed_custom_emoji_packs_.empty()) {
            model_.status = "Emoji packs unavailable";
            model_.detail = "Try again after reconnecting";
        }
        rebuild_model();
        return false;
    }
    custom_emoji_packs_loading_ = true;
    model_.status = "Loading emoji packs";
    model_.detail = "Getting your installed emoji";
    rebuild_model();
    return true;
}

bool AppController::begin_sticker_pack_load(std::size_t pack_index,
                                            StickerPickerTab source_tab,
                                            bool initialize_api) {
    if (source_tab != StickerPickerTab::Packs &&
        source_tab != StickerPickerTab::CustomEmoji) {
        return false;
    }
    const bool custom_emoji = source_tab == StickerPickerTab::CustomEmoji;
    const std::vector<mtproto::ApiStickerSet>& packs =
        custom_emoji ? installed_custom_emoji_packs_
                     : installed_sticker_packs_;
    if (pack_index >= packs.size()) return false;
    const mtproto::ApiStickerSet requested = packs[pack_index];
    if (!requested.usable()) return false;
    if (sticker_pack_request_id_ != 0 || opened_sticker_pack_loading_) {
        const bool already_loading =
            opened_sticker_pack_.id == requested.id &&
            opened_sticker_pack_.access_hash == requested.access_hash &&
            opened_sticker_pack_custom_emoji_ == custom_emoji;
        if (already_loading) {
            // The latest user choice returned to the active request.
            queued_sticker_pack_ = {};
            queued_sticker_pack_custom_emoji_ = false;
            return true;
        }
        queued_sticker_pack_ = requested;
        queued_sticker_pack_custom_emoji_ = custom_emoji;
        model_.status = custom_emoji ? "Opening emoji pack"
                                     : "Opening sticker pack";
        model_.detail = requested.title.empty()
                            ? "Waiting for the current pack"
                            : requested.title;
        rebuild_model();
        return true;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        if (opened_sticker_pack_.id != requested.id ||
            opened_sticker_pack_custom_emoji_ != custom_emoji ||
            opened_sticker_pack_stickers_.empty()) {
            model_.status = custom_emoji ? "Emoji pack unavailable"
                                         : "Sticker pack unavailable";
            model_.detail = "Connect to Telegram to open it";
        }
        rebuild_model();
        return false;
    }
    if (flood_wait_active()) return false;

    const bool same_pack = opened_sticker_pack_.id == requested.id &&
                           opened_sticker_pack_.access_hash ==
                               requested.access_hash &&
                           opened_sticker_pack_custom_emoji_ == custom_emoji;
    if (!same_pack) {
        opened_sticker_pack_ = requested;
        opened_sticker_pack_stickers_.clear();
        opened_sticker_pack_custom_emoji_ = custom_emoji;
    }
    std::vector<std::uint8_t> request = mtproto::make_get_sticker_set(
        requested, same_pack ? opened_sticker_pack_.hash : 0);
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, sticker_pack_request_id_, error)) {
        api_initialized_ = false;
        sticker_pack_request_id_ = 0;
        opened_sticker_pack_loading_ = false;
        trace(std::string(custom_emoji ? "custom emoji" : "sticker") +
              " pack request failed: " + error);
        model_.status = custom_emoji ? "Emoji pack unavailable"
                                     : "Sticker pack unavailable";
        model_.detail = opened_sticker_pack_stickers_.empty()
                            ? "Try again after reconnecting"
                            : "Showing the saved pack";
        rebuild_model();
        return false;
    }
    opened_sticker_pack_loading_ = true;
    model_.status = custom_emoji ? "Loading emoji pack"
                                 : "Loading sticker pack";
    model_.detail = requested.title.empty()
                        ? (custom_emoji ? "Getting emoji" : "Getting stickers")
                        : requested.title;
    rebuild_model();
    return true;
}

bool AppController::maybe_begin_queued_sticker_pack_load() {
    if (!queued_sticker_pack_.usable()) return false;

    const mtproto::ApiStickerSet requested = queued_sticker_pack_;
    const bool custom_emoji = queued_sticker_pack_custom_emoji_;
    queued_sticker_pack_ = {};
    queued_sticker_pack_custom_emoji_ = false;

    const std::vector<mtproto::ApiStickerSet>& packs =
        custom_emoji ? installed_custom_emoji_packs_
                     : installed_sticker_packs_;
    const auto found = std::find_if(
        packs.begin(), packs.end(),
        [&requested](const mtproto::ApiStickerSet& pack) {
            return pack.id == requested.id &&
                   pack.access_hash == requested.access_hash;
        });
    if (found == packs.end()) {
        model_.status = custom_emoji ? "Emoji pack changed"
                                     : "Sticker pack changed";
        model_.detail = "Return to the pack list and choose it again";
        rebuild_model();
        return true;
    }

    (void)begin_sticker_pack_load(
        static_cast<std::size_t>(found - packs.begin()),
        custom_emoji ? StickerPickerTab::CustomEmoji
                     : StickerPickerTab::Packs,
        false);
    return true;
}

bool AppController::begin_custom_emoji_documents_load(
    const std::vector<std::int64_t>& document_ids, bool initialize_api) {
    if (document_ids.empty() || document_ids.size() > kMaxCustomEmojiRequest) {
        return false;
    }
    if (custom_emoji_request_id_ != 0 || custom_emoji_loading_) {
        return true;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active()) {
        return false;
    }

    std::vector<std::int64_t> requested;
    requested.reserve(document_ids.size());
    for (const std::int64_t id : document_ids) {
        if (id == 0 || std::find(requested.begin(), requested.end(), id) !=
                           requested.end()) {
            return false;
        }
        requested.push_back(id);
    }
    std::vector<std::uint8_t> request =
        mtproto::make_get_custom_emoji_documents(requested);
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() || !connection_->send_rpc(request,
                                                   custom_emoji_request_id_,
                                                   error)) {
        // There is no user action to retry here. Remember this small batch for
        // the current process so a failed socket cannot resend it every frame.
        api_initialized_ = false;
        custom_emoji_request_id_ = 0;
        custom_emoji_loading_ = false;
        for (const std::int64_t id : requested) {
            if (std::find(custom_emoji_unavailable_ids_.begin(),
                          custom_emoji_unavailable_ids_.end(), id) ==
                custom_emoji_unavailable_ids_.end()) {
                custom_emoji_unavailable_ids_.push_back(id);
            }
        }
        if (custom_emoji_unavailable_ids_.size() > kMaxCustomEmojiUnavailable) {
            custom_emoji_unavailable_ids_.erase(
                custom_emoji_unavailable_ids_.begin(),
                custom_emoji_unavailable_ids_.begin() +
                    (custom_emoji_unavailable_ids_.size() -
                     kMaxCustomEmojiUnavailable));
        }
        trace("custom emoji request failed: " + error);
        refresh_custom_emoji_model();
        return false;
    }
    pending_custom_emoji_ids_ = std::move(requested);
    custom_emoji_loading_ = true;
    // Do not replace the ordinary chat status with transport machinery merely
    // because one inline icon is resolving.
    refresh_custom_emoji_model();
    return true;
}

void AppController::remember_opened_custom_emoji_documents(
    const std::vector<ui::DraftEntity>& entities) {
    if (!opened_sticker_pack_custom_emoji_ || entities.empty()) return;

    bool changed = false;
    for (const ui::DraftEntity& entity : entities) {
        if(entity.kind!=MessageEntityKind::CustomEmoji)continue;
        const auto source = std::find_if(
            opened_sticker_pack_stickers_.begin(),
            opened_sticker_pack_stickers_.end(),
            [&entity](const mtproto::ApiMedia& document) {
                return document.id == entity.document_id &&
                       document.kind == mtproto::ApiMediaKind::Sticker &&
                       document.sticker_alt == entity.alt;
            });
        if (source == opened_sticker_pack_stickers_.end()) continue;

        const auto existing = std::find_if(
            custom_emoji_documents_.begin(), custom_emoji_documents_.end(),
            [&entity](const mtproto::ApiMedia& document) {
                return document.id == entity.document_id;
            });
        if (existing == custom_emoji_documents_.end()) {
            custom_emoji_documents_.push_back(*source);
        } else {
            *existing = *source;
        }
        custom_emoji_unavailable_ids_.erase(
            std::remove(custom_emoji_unavailable_ids_.begin(),
                        custom_emoji_unavailable_ids_.end(),
                        entity.document_id),
            custom_emoji_unavailable_ids_.end());
        changed = true;
    }
    if (!changed) return;
    if (custom_emoji_documents_.size() > kMaxCustomEmojiDocuments) {
        custom_emoji_documents_.erase(
            custom_emoji_documents_.begin(),
            custom_emoji_documents_.begin() +
                (custom_emoji_documents_.size() - kMaxCustomEmojiDocuments));
    }
    ++custom_emoji_revision_;
}

void AppController::set_media_viewport(const ui::UiAction& action) {
    if (action.account_id != session_.user_id || action.message_ids.size() > 12 ||
        !model_.chat_open || model_.selected_dialog >= model_.dialogs.size() ||
        action.dialog_id != model_.dialogs[model_.selected_dialog].id ||
        action.topic_id != model_.active_topic_id) return;
    if (media_viewport_account_ == action.account_id &&
        media_viewport_dialog_ == action.dialog_id && media_viewport_topic_ == action.topic_id &&
        media_viewport_ids_ == action.message_ids) return;
    media_viewport_account_ = action.account_id;
    media_viewport_dialog_ = action.dialog_id;
    media_viewport_topic_ = action.topic_id;
    media_viewport_ids_ = action.message_ids;
    ++media_work_revision_;
}

std::vector<std::size_t> AppController::media_window_indices(
    const std::vector<mtproto::ApiMessage>& history) const {
    std::vector<std::size_t> indices;
    indices.reserve(12);
    const bool scoped = media_viewport_account_ == session_.user_id &&
        model_.selected_dialog < model_.dialogs.size() &&
        media_viewport_dialog_ == model_.dialogs[model_.selected_dialog].id &&
        media_viewport_topic_ == model_.active_topic_id;
    if (scoped) {
        for (const auto id : media_viewport_ids_) {
            const auto found = std::lower_bound(history.begin(), history.end(), id,
                [](const auto& message, std::int64_t wanted) { return message.id < wanted; });
            if (found != history.end() && found->id == id)
                indices.push_back(static_cast<std::size_t>(found - history.begin()));
        }
    } else {
        for (std::size_t i = history.size(); i > 0 && indices.size() < 12; --i)
            indices.push_back(i - 1);
    }
    return indices;
}

std::vector<std::int64_t> AppController::media_window_emoji_ids(
    const std::vector<mtproto::ApiMessage>& history) const {
    std::vector<std::int64_t> ids;
    ids.reserve(kMaxCustomEmojiDocuments);
    const auto add = [&](std::int64_t id) {
        if (id && ids.size() < kMaxCustomEmojiDocuments &&
            std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    };
    for (const auto i : media_window_indices(history)) {
        for (const auto& entity : history[i].entities)
            if (entity.kind == mtproto::ApiTextEntityKind::CustomEmoji) add(entity.related_id);
        for (const auto& reaction : history[i].reactions)
            if (reaction.kind == mtproto::ApiReactionKind::CustomEmoji) add(reaction.custom_emoji_id);
        if (ids.size() == kMaxCustomEmojiDocuments) break;
    }
    return ids;
}

std::vector<std::int64_t> AppController::unresolved_visible_custom_emoji_ids(
    const std::vector<mtproto::ApiMessage>& history) const {
    std::vector<std::int64_t> wanted;
    for (const auto id : media_window_emoji_ids(history)) {
        if (std::none_of(custom_emoji_documents_.begin(), custom_emoji_documents_.end(),
                [id](const auto& doc) { return doc.id == id; }) &&
            std::find(custom_emoji_unavailable_ids_.begin(), custom_emoji_unavailable_ids_.end(), id) ==
                custom_emoji_unavailable_ids_.end()) wanted.push_back(id);
        if (wanted.size() == kMaxCustomEmojiRequest) break;
    }
    return wanted;
}

void AppController::maybe_load_visible_custom_emojis() {
    if (custom_emoji_request_id_ != 0 || custom_emoji_loading_ ||
        history_loading_ || !model_.chat_open || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active()) {
        return;
    }
    const auto now = platform::monotonic_time_microseconds();
    if (emoji_scan_revision_ == media_work_revision_ && now < emoji_scan_retry_us_) return;
    emoji_scan_revision_ = media_work_revision_;
    emoji_scan_retry_us_ = now + 30000000;
    const std::size_t index = history_index_for_dialog(model_.selected_dialog);
    const auto* topic = model_.forum_open && active_topic_id_ > 0
        ? forum_topic_history(active_forum_peer_, active_topic_id_) : nullptr;
    const auto* history = topic ? &topic->messages :
        (index < histories_.size() && history_loaded_[index] ? &histories_[index] : nullptr);
    if (!history) return;
    const auto wanted = unresolved_visible_custom_emoji_ids(*history);
    if (!wanted.empty()) (void)begin_custom_emoji_documents_load(wanted, false);
}

void AppController::finish_custom_emoji_documents_load(
    const std::vector<std::uint8_t>& body) {
    const std::vector<std::int64_t> requested =
        pending_custom_emoji_ids_;
    custom_emoji_request_id_ = 0;
    custom_emoji_loading_ = false;

    mtproto::CustomEmojiDocumentsResult result;
    std::string error;
    if (!mtproto::parse_custom_emoji_documents_result(body, result, error)) {
        trace("custom emoji parse failed: " + error);
        fail_custom_emoji_documents_load(error);
        return;
    }
    pending_custom_emoji_ids_.clear();

    bool changed = false;
    std::vector<std::int64_t> received;
    received.reserve(result.documents.size());
    for (mtproto::ApiMedia& document : result.documents) {
        if (document.id == 0 ||
            std::find(requested.begin(), requested.end(), document.id) ==
                requested.end()) {
            continue;
        }
        received.push_back(document.id);
        const auto existing = std::find_if(
            custom_emoji_documents_.begin(), custom_emoji_documents_.end(),
            [&document](const mtproto::ApiMedia& candidate) {
                return candidate.id == document.id;
            });
        if (existing == custom_emoji_documents_.end()) {
            custom_emoji_documents_.push_back(std::move(document));
        } else {
            *existing = std::move(document);
        }
        changed = true;
    }
    for (const std::int64_t id : requested) {
        if (std::find(received.begin(), received.end(), id) == received.end() &&
            std::find(custom_emoji_unavailable_ids_.begin(),
                      custom_emoji_unavailable_ids_.end(), id) ==
                custom_emoji_unavailable_ids_.end()) {
            custom_emoji_unavailable_ids_.push_back(id);
        }
    }
    if (custom_emoji_unavailable_ids_.size() > kMaxCustomEmojiUnavailable) {
        custom_emoji_unavailable_ids_.erase(
            custom_emoji_unavailable_ids_.begin(),
            custom_emoji_unavailable_ids_.begin() +
                (custom_emoji_unavailable_ids_.size() -
                 kMaxCustomEmojiUnavailable));
    }
    if (custom_emoji_documents_.size() > kMaxCustomEmojiDocuments) {
        custom_emoji_documents_.erase(
            custom_emoji_documents_.begin(),
            custom_emoji_documents_.begin() +
                (custom_emoji_documents_.size() - kMaxCustomEmojiDocuments));
        changed = true;
    }
    if (changed) ++custom_emoji_revision_;
    refresh_custom_emoji_model();
}

void AppController::fail_custom_emoji_documents_load(const std::string& detail) {
    // The message's original Unicode remains drawable, so a custom document
    // failure is an inline fallback, not a chat-level error surface.
    for (const std::int64_t id : pending_custom_emoji_ids_) {
        if (std::find(custom_emoji_unavailable_ids_.begin(),
                      custom_emoji_unavailable_ids_.end(), id) ==
            custom_emoji_unavailable_ids_.end()) {
            custom_emoji_unavailable_ids_.push_back(id);
        }
    }
    pending_custom_emoji_ids_.clear();
    custom_emoji_request_id_ = 0;
    custom_emoji_loading_ = false;
    if (custom_emoji_unavailable_ids_.size() > kMaxCustomEmojiUnavailable) {
        custom_emoji_unavailable_ids_.erase(
            custom_emoji_unavailable_ids_.begin(),
            custom_emoji_unavailable_ids_.begin() +
                (custom_emoji_unavailable_ids_.size() -
                 kMaxCustomEmojiUnavailable));
    }
    if (!detail.empty()) trace("custom emoji unavailable: " + detail);
    refresh_custom_emoji_model();
}

bool AppController::maybe_request_sticker_preview() {
    if(preview_sticker_account_!=session_.user_id||!model_.chat_open||preview_sticker_id_==0)return false;
    const mtproto::ApiMedia* document=nullptr;
    for(const auto* list:{&recent_stickers_,&faved_stickers_,&opened_sticker_pack_stickers_,&custom_emoji_documents_}) {
        const auto found=std::find_if(list->begin(),list->end(),[this](const auto& m){return m.id==preview_sticker_id_;});
        if(found!=list->end()){document=&*found;break;}
    }
    if(!document||!document->has_file_reference()||document->dc_id<=0||
       document->size<=0||document->size>sticker_download_limit(*document))return false;
#ifdef __SWITCH__
    // A static sticker's own WebP file *is* its picture: Telegram often ships
    // no thumbs for one at all, so the picker has nothing to draw until the
    // file is here. The explicit path — request_media_download — has always
    // allowed exactly this, and sticker_download_limit already distinguishes
    // the two kinds (kMaxStaticStickerBytes); only this silent path refused.
    //
    // WebM stays out deliberately: it is not an image, and decode_image_file
    // would reject it after paying for the download.
    // All three sticker formats, because this platform can draw all three: TGS
    // through thorvg, static WebP through the image decoder, and WebM — which
    // is what most packs people make themselves are — through ffmpeg. The
    // explicit path (request_media_download) has always allowed stickers of any
    // kind, and sticker_download_limit already distinguishes them; only this
    // silent path refused, which is why the picker showed nothing but TGS.
    const bool animated=is_tgs_sticker(*document);
    if(!animated&&document->mime_type!="image/webp"&&
       document->mime_type!="video/webm")return false;
    // A failed fetch of a non-TGS sticker is recorded in the thumbnail list,
    // not the animation one, so the guard has to look in the matching place or
    // a broken sticker is re-requested for the rest of the session.
    const auto& unavailable=animated?custom_emoji_animation_unavailable_ids_
                                    :custom_emoji_thumbnail_unavailable_ids_;
#else
    if(!is_tgs_sticker(*document))return false;
    const auto& unavailable=custom_emoji_animation_unavailable_ids_;
#endif
    const auto path=media_file_path(state_path_,*document);
    if(media_file_index_.size(path,existing_file_size)>0||
       std::find(unavailable.begin(),unavailable.end(),document->id)!=unavailable.end())return false;
    const auto partial=media_part_path(path);auto offset=existing_file_size(partial);
    if(offset<0)offset=0;
    if(offset>document->size||offset%1024!=0){(void)std::remove(partial.c_str());offset=0;}
    auto request=mtproto::make_get_file_for_document(*document,offset,media_download_chunk_size(*document));
    if(request.empty())return false;
    PendingMedia pending;pending.active=true;pending.silent=true;pending.media=*document;
    pending.kind=MediaRequestKind::Sticker;pending.path=path;pending.offset=offset;
    // This historical field identifies any silent TGS document download.
    // The existing atomic validator/cache path also serves picker previews.
    pending.custom_emoji_document_id=document->id;
    return queue_media_request(pending,std::move(request));
}

bool AppController::maybe_request_custom_emoji_media() {
    if (!model_.chat_open || custom_emoji_documents_.empty()) return false;
    const auto index = history_index_for_dialog(model_.selected_dialog);
    const auto* topic = model_.forum_open && active_topic_id_ > 0
        ? forum_topic_history(active_forum_peer_, active_topic_id_) : nullptr;
    const auto* history = topic ? &topic->messages :
        (index < histories_.size() && history_loaded_[index] ? &histories_[index] : nullptr);
    if (!history) return false;

    std::vector<std::int64_t> seen;
    seen.reserve(kMaxCustomEmojiDocuments);
    enum class MediaRequest {
        Skip,
        Queued,
        Deferred,
    };
    const auto request_media = [this, &seen](std::int64_t document_id) {
        if (document_id == 0 ||
            std::find(seen.begin(), seen.end(), document_id) != seen.end()) {
            return MediaRequest::Skip;
        }
        seen.push_back(document_id);
        const auto document = std::find_if(
            custom_emoji_documents_.begin(), custom_emoji_documents_.end(),
            [document_id](const mtproto::ApiMedia& candidate) {
                return candidate.id == document_id;
            });
        if (document == custom_emoji_documents_.end() ||
            document->kind != mtproto::ApiMediaKind::Sticker ||
            !document->has_file_reference() || document->dc_id <= 0) {
            return MediaRequest::Skip;
        }

        if (is_tgs_sticker(*document)) {
            if (document->size <= 0 ||
                document->size > sticker_download_limit(*document) ||
                media_file_index_.size(media_file_path(state_path_, *document), existing_file_size) >
                    0 ||
                std::find(custom_emoji_animation_unavailable_ids_.begin(),
                          custom_emoji_animation_unavailable_ids_.end(),
                          document->id) !=
                    custom_emoji_animation_unavailable_ids_.end()) {
                return MediaRequest::Skip;
            }
            const std::string final_path =
                media_file_path(state_path_, *document);
            const std::string partial_path = media_part_path(final_path);
            std::int64_t offset = existing_file_size(partial_path);
            if (offset < 0) offset = 0;
            if (offset > 0 &&
                (offset % 1024 != 0 || offset > document->size)) {
                (void)std::remove(partial_path.c_str());
                offset = 0;
            }
            std::vector<std::uint8_t> request =
                mtproto::make_get_file_for_document(
                    *document, offset, media_download_chunk_size(*document));
            if (request.empty()) {
                remember_custom_emoji_thumbnail_unavailable(
                    custom_emoji_animation_unavailable_ids_, document->id);
                return MediaRequest::Skip;
            }
            PendingMedia pending;
            pending.active = true;
            pending.media = *document;
            pending.kind = MediaRequestKind::Sticker;
            pending.custom_emoji_document_id = document->id;
            pending.silent = true;
            pending.path = final_path;
            pending.offset = offset;
            return queue_media_request(pending, std::move(request))
                       ? MediaRequest::Queued
                       : MediaRequest::Deferred;
        }

        if (!document->thumbnail.empty() ||
            std::find(custom_emoji_thumbnail_unavailable_ids_.begin(),
                      custom_emoji_thumbnail_unavailable_ids_.end(),
                      document->id) !=
                custom_emoji_thumbnail_unavailable_ids_.end()) {
            return MediaRequest::Skip;
        }
        const bool static_webp = is_static_webp_sticker(*document);
        if (!static_webp && document->thumbnail_type.empty()) {
            // Never guess a thumbnail route for WebM or unknown formats:
            // without an explicit Telegram thumb type, `m` could only create
            // a pointless RPC.
            return MediaRequest::Skip;
        }
        // A past explicit document download can already satisfy the renderer;
        // fetching a second thumbnail would be pointless.
        if (static_webp &&
            media_file_index_.size(media_file_path(state_path_, *document), existing_file_size) > 0) {
            return MediaRequest::Skip;
        }
        std::vector<std::uint8_t> request = mtproto::make_get_file_for_document(
            *document, 0, kMediaThumbnailChunkSize,
            document->thumbnail_type.empty() ? "m" : document->thumbnail_type);
        if (request.empty()) {
            remember_custom_emoji_thumbnail_unavailable(
                custom_emoji_thumbnail_unavailable_ids_, document->id);
            return MediaRequest::Skip;
        }
        PendingMedia pending;
        pending.active = true;
        pending.media = *document;
        pending.kind = MediaRequestKind::Thumbnail;
        pending.custom_emoji_document_id = document->id;
        pending.silent = true;
        if (queue_media_request(pending, std::move(request))) {
            return MediaRequest::Queued;
        }
        // queue_media_request may have reached an unavailable media DC. Let
        // regular explicit media scheduling continue instead of retrying a
        // second presentation thumbnail in this frame.
        return MediaRequest::Deferred;
    };
    for (const auto id : media_window_emoji_ids(*history)) {
        const auto requested = request_media(id);
        if (requested == MediaRequest::Queued) return true;
        if (requested == MediaRequest::Deferred) return false;
    }
    return false;
}

bool AppController::begin_history_load(std::size_t dialog_index,
                                       bool initialize_api) {
    // Opening a row is a navigation action, not a promise that Telegram is
    // reachable. Enter the conversation immediately so a slow socket,
    // FLOOD_WAIT, or an unusable peer is visible as an honest loading/error
    // state instead of making A look like it did nothing.
    if (dialog_index >= model_.dialogs.size()) {
        return false;
    }
    model_.selected_dialog = dialog_index;
    model_.chat_open = true;
    rebuild_model();

    // Opening a filtered row expands the list for chat switching/forwarding.
    // Rebuild preserves its peer, but its visible index may have changed.
    dialog_index = model_.selected_dialog;
    const std::size_t history_index = history_index_for_dialog(dialog_index);
    const mtproto::ApiInputPeer peer = peer_for_dialog(dialog_index);
    if (!peers_equal(history_view_peer_, peer) || history_view_topic_id_ != 0) {
        history_view_peer_ = peer;
        history_view_topic_id_ = 0;
        history_view_anchor_id_ = 0;
    }
    if (history_index == kNoIndex || history_index >= histories_.size() ||
        !input_peer_usable(peer)) {
        set_error("Conversation unavailable",
                  "This chat has no usable Telegram peer yet");
        return false;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        if (history_loaded_[history_index]) {
            // Offline with a cache: the conversation stays readable and the
            // status says so, instead of hiding confirmed content behind an
            // error.
            rebuild_model();
            model_.status = "Offline";
            model_.detail = "Showing saved messages; press Y to reconnect";
            return false;
        }
        set_error("Network offline", "Reconnect before opening a conversation");
        return false;
    }
    if (flood_wait_active()) {
        if (history_loaded_[history_index]) {
            rebuild_model();
        }
        return false;
    }
    if (history_request_id_ != 0 || history_loading_) {
        // One page at a time. finish_history_load() follows the latest
        // selection once the in-flight page has landed.
        rebuild_model();
        return true;
    }
    history_replace_window_ = false;
    loading_peer_ = peer;
    pending_history_.clear();
    history_live_changes_ = {};
    history_offset_id_ = 0;
    history_anchor_id_ = 0;
    history_prepend_ = false;
    history_requires_single_record_ = false;
    history_loading_ = true;
    // Keep an already confirmed view visible while Telegram refreshes it.
    rebuild_model();
    model_.phase = AppPhase::SyncingDialogs;
    model_.status = "Loading messages";
    model_.detail = "Reading recent messages";
    return request_history_page(initialize_api);
}

bool AppController::begin_older_history_load() {
    const std::size_t history_index =
        history_index_for_dialog(model_.selected_dialog);
    const mtproto::ApiInputPeer peer = peer_for_dialog(model_.selected_dialog);
    if (!model_.chat_open || history_index == kNoIndex ||
        history_index >= histories_.size() ||
        !history_loaded_[history_index] ||
        history_complete_[history_index] ||
        histories_[history_index].empty() || !input_peer_usable(peer)) {
        return false;
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        model_.status = "Offline";
        model_.detail = "Reconnect to load older messages";
        return false;
    }
    if (flood_wait_active()) {
        return false;
    }
    if (history_request_id_ != 0 || history_loading_) {
        return true;
    }
    loading_peer_ = peer;
    pending_history_.clear();
    history_live_changes_ = {};
    // Strictly older than the oldest confirmed message already cached.
    history_anchor_id_ = histories_[history_index].front().id;
    history_offset_id_ = history_anchor_id_;
    history_prepend_ = true;
    history_requires_single_record_ = false;
    history_loading_ = true;
    rebuild_model();
    model_.phase = AppPhase::SyncingDialogs;
    model_.status = "Loading older messages";
    model_.detail = "Reading further back in this conversation";
    return request_history_page(false);
}

void AppController::invalidate_history_load() {
    history_request_id_ = 0;
    history_loading_ = false;
    pending_history_.clear();
    history_live_changes_ = {};
    loading_peer_ = {};
    history_offset_id_ = 0;
    history_anchor_id_ = 0;
    history_prepend_ = false;
    history_requires_single_record_ = false;
    history_refresh_wanted_ = false;
}

void AppController::record_history_change(const mtproto::ApiMessage& message,
                                          bool deleted, bool edited,
                                          bool mark_edited) {
    if (message.id <= 0) return;
    const auto record = [&](HistoryChanges& changes,
                            const mtproto::ApiInputPeer& peer,
                            std::int32_t topic_id) {
        if (changes.invalidated) return;
        const mtproto::ApiPeerRef target = peer_ref_for(peer);
        if (message.peer.type == mtproto::ApiPeerType::None) {
            if (!deleted || target.type == mtproto::ApiPeerType::Channel) return;
        } else if (!peer_refs_equal(message.peer, target)) {
            return;
        }
        if (!deleted && topic_id > 0 && message.topic_id > 0 &&
            message.topic_id != topic_id) return;
        auto found = std::find_if(changes.mutations.begin(),
                                  changes.mutations.end(),
            [&message](const HistoryMutation& mutation) {
                return mutation.message.id == message.id;
            });
        HistoryMutation mutation{message, deleted, edited};
        if (edited && mark_edited) mutation.message.edited = true;
        const std::size_t prior_bytes = found == changes.mutations.end()
            ? 0 : cache::message_memory_bytes(found->message);
        const std::size_t next_bytes = changes.bytes - prior_bytes +
                                      cache::message_memory_bytes(mutation.message);
        if (next_bytes > 512U * 1024U ||
            (found == changes.mutations.end() && changes.mutations.size() >= 256)) {
            changes.mutations.clear();
            changes.bytes = 0;
            changes.invalidated = true;
        } else if (found != changes.mutations.end()) {
            // Edits to an item created after the request remain an insert.
            mutation.edited = edited && found->edited;
            *found = std::move(mutation);
            changes.bytes = next_bytes;
        } else {
            changes.mutations.push_back(std::move(mutation));
            changes.bytes = next_bytes;
        }
    };
    if (message_tool_.request_id &&
        (message_tool_.kind == MessageToolKind::Jump ||
         message_tool_.kind == MessageToolKind::Refresh))
        record(message_tool_.changes, message_tool_.peer, message_tool_.topic_id);
    if (history_loading_) {
        const auto index = canonical_index_for_peer(loading_peer_);
        const bool missing_tail = index < histories_.size() &&
            !histories_[index].empty() && dialog_previews_[index].id > histories_[index].back().id;
        if (deleted || edited || !history_prepend_ || !missing_tail ||
            message.id <= histories_[index].back().id) {
            record(history_live_changes_, loading_peer_, 0);
        }
    }
    if (topic_history_loading_) {
        const auto* history = forum_topic_history(topic_history_loading_peer_, topic_history_loading_id_);
        std::int32_t top = 0;
        if (const auto* forum = forum_cache(topic_history_loading_peer_)) for (const auto& topic : forum->topics) {
            if (topic.id == topic_history_loading_id_) top = topic.top_message;
        }
        const bool missing_tail = history && !history->messages.empty() && top > history->messages.back().id;
        if (deleted || edited || !topic_history_prepend_ || !missing_tail ||
            message.id <= history->messages.back().id) {
            record(topic_history_live_changes_, topic_history_loading_peer_, topic_history_loading_id_);
        }
    }
}

bool AppController::merge_history_window(
    std::vector<mtproto::ApiMessage>& history,
    std::vector<mtproto::ApiMessage>& page, bool prepend,
    bool reached_beginning, bool previously_complete,
    const HistoryChanges& changes, std::int32_t max_unavailable_id) {
    std::reverse(page.begin(), page.end());
    const std::int32_t oldest = page.empty() ? 0 : page.front().id;
    bool kept_older = false;
    if (!prepend) {
        // A latest-page refresh owns only the range it actually fetched.
        // Keep earlier pages the user already loaded instead of collapsing
        // the window (and the reading position) to the newest ten messages.
        const auto replace_from = oldest > 0
            ? std::lower_bound(history.begin(), history.end(), oldest,
                [](const mtproto::ApiMessage& known, std::int32_t id) {
                    return known.id < id;
                })
            : history.begin();
        kept_older = replace_from != history.begin();
        history.erase(replace_from, history.end());
    }
    const auto upsert = [&history](const mtproto::ApiMessage& message,
                                   bool only_existing) {
        auto position = std::lower_bound(history.begin(), history.end(),
            message.id, [](const mtproto::ApiMessage& known, std::int32_t id) {
                return known.id < id;
            });
        if (position != history.end() && position->id == message.id) {
            *position = message;
        } else if (!only_existing) {
            history.insert(position, message);
        }
    };
    for (const mtproto::ApiMessage& message : page) upsert(message, false);
    for (const HistoryMutation& mutation : changes.mutations) {
        if (mutation.deleted) {
            history.erase(std::remove_if(history.begin(), history.end(),
                [&mutation](const mtproto::ApiMessage& message) {
                    return message.id == mutation.message.id;
                }), history.end());
        } else {
            upsert(mutation.message, mutation.edited);
        }
    }
    if (max_unavailable_id > 0) {
        history.erase(std::remove_if(history.begin(), history.end(),
            [max_unavailable_id](const mtproto::ApiMessage& message) {
                return message.id <= max_unavailable_id;
            }), history.end());
    }
    return reached_beginning || (!prepend && kept_older && previously_complete);
}

bool AppController::request_history_page(bool initialize_api) {
    const std::size_t remaining = kHistoryWindow > pending_history_.size()
                                      ? kHistoryWindow - pending_history_.size()
                                      : 1;
    const std::int32_t limit = history_requires_single_record_
                                   ? 1
                                   : static_cast<std::int32_t>(remaining);
    std::vector<std::uint8_t> request =
        mtproto::make_get_history_for_peer(loading_peer_, limit, history_offset_id_);
    if (initialize_api || !api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() || !connection_ ||
        !connection_->send_rpc(request, history_request_id_, error)) {
        api_initialized_ = false;
        history_loading_ = false;
        finish_history_load("History unavailable",
                            error.empty() ? "Could not request messages" : error,
                            false, false);
        return false;
    }
    return true;
}

bool AppController::reply_target_valid(std::size_t history_index,
                                       std::int32_t message_id) const {
    if (message_id == 0) return true;
    if (message_id < 0 || history_index >= histories_.size()) return false;
    return reply_target_valid(histories_[history_index], message_id);
}

bool AppController::reply_target_valid(
    const std::vector<mtproto::ApiMessage>& history,
    std::int32_t message_id) {
    if (message_id == 0) return true;
    if (message_id < 0) return false;
    return std::any_of(
        history.begin(), history.end(),
        [message_id](const mtproto::ApiMessage& message) {
            return message.id == message_id;
        });
}

bool AppController::selected_compose_context(
    std::int32_t topic_id, mtproto::ApiInputPeer& peer,
    const std::vector<mtproto::ApiMessage>*& history) const {
    peer = {};
    history = nullptr;
    if (!model_.chat_open || topic_id < 0) return false;
    if (topic_id > 0) {
        if (!model_.forum_open || active_topic_id_ != topic_id ||
            active_forum_peer_.kind != mtproto::ApiPeerKind::Channel ||
            !input_peer_usable(active_forum_peer_)) {
            return false;
        }
        const cache::ForumTopicsCache* topics = forum_cache(active_forum_peer_);
        if (!topics) return false;
        const auto topic = std::find_if(
            topics->topics.begin(), topics->topics.end(),
            [topic_id](const mtproto::ApiForumTopic& candidate) {
                return candidate.id == topic_id;
            });
        if (topic == topics->topics.end() || topic->closed) return false;
        const cache::ForumTopicHistoryCache* thread =
            forum_topic_history(active_forum_peer_, topic_id);
        if (!thread) return false;
        peer = active_forum_peer_;
        history = &thread->messages;
        return true;
    }
    if (model_.forum_open || active_topic_id_ != 0) return false;
    const std::size_t history_index =
        history_index_for_dialog(model_.selected_dialog);
    if (history_index == kNoIndex || history_index >= histories_.size()) {
        return false;
    }
    peer = peer_for_dialog(model_.selected_dialog);
    if (!input_peer_usable(peer)) return false;
    history = &histories_[history_index];
    return true;
}

const mtproto::ApiMessage* AppController::confirmed_outgoing_message(
    std::size_t dialog_index, std::int32_t message_id) const {
    if (message_id <= 0) return nullptr;
    const auto* history = action_history(dialog_index);
    if (!history) return nullptr;
    // Telegram does not set the `out` flag on messages in Saved Messages:
    // both ends of that chat are this account, so there is no direction to
    // report. Reading the flag strictly therefore makes your own saved notes
    // uneditable and undeletable — in the self-chat every message is ours by
    // definition, and that is what this says.
    //
    // Declared mutable and then assigned rather than `const bool … = false` on
    // the other branch: a const false is usable in a constant expression, so
    // clang calls the lambda's capture of it unnecessary and `-Werror` on the
    // host suite turns that into a build failure. gcc in devkitA64 says
    // nothing, which is how it went unnoticed.
    bool self_chat = false;
#ifdef __SWITCH__
    self_chat = dialog_index < model_.dialogs.size() &&
                model_.dialogs[dialog_index].kind == DialogKind::Saved;
#endif
    const auto found = std::find_if(
        history->begin(), history->end(),
        [message_id, self_chat](const mtproto::ApiMessage& message) {
            return message.id == message_id &&
                   (message.outgoing || self_chat) && !message.service;
        });
    return found == history->end() ? nullptr : &*found;
}

const mtproto::ApiMessage* AppController::confirmed_forwardable_message(
    std::size_t dialog_index, std::int32_t message_id) const {
    if (message_id <= 0) return nullptr;
    const auto* history = action_history(dialog_index);
    if (!history) return nullptr;
    const auto found = std::find_if(
        history->begin(), history->end(),
        [message_id](const mtproto::ApiMessage& message) {
            return message.id == message_id && !message.service &&
                   !message.no_forwards;
        });
    return found == history->end() ? nullptr : &*found;
}

const mtproto::ApiMessage* AppController::confirmed_reactable_message(
    std::size_t dialog_index, std::int32_t message_id) const {
    if (message_id <= 0) return nullptr;
    const auto* history = action_history(dialog_index);
    if (!history) return nullptr;
    const auto found = std::find_if(
        history->begin(), history->end(),
        [message_id](const mtproto::ApiMessage& message) {
            return message.id == message_id && !message.service;
        });
    return found == history->end() ? nullptr : &*found;
}

bool AppController::edit_confirmed_message(std::size_t dialog_index,
                                           std::int32_t message_id,
                                           const std::string& text,
                                           const std::vector<MessageEntity>& entities) {
    const mtproto::ApiInputPeer peer = model_.forum_open ? active_forum_peer_ : peer_for_dialog(dialog_index);
    const mtproto::ApiMessage* message =
        confirmed_outgoing_message(dialog_index, message_id);
    if (!model_.chat_open || dialog_index != model_.selected_dialog ||
        session_.user_id <= 0 || model_.cached_read_only ||
        model_.phase == AppPhase::SessionRevoked || logout_request_id_ != 0 || auth_mode_ || !message ||
        !input_peer_usable(peer)) {
        set_error("Could not edit message", "This message is no longer editable");
        return false;
    }
    if (edit_request_id_ != 0 || delete_request_id_ != 0) {
        set_error("Message action pending", "Wait for Telegram to finish it");
        return false;
    }
    const bool caption = message->media_info.kind != mtproto::ApiMediaKind::None &&
        message->media_info.kind != mtproto::ApiMediaKind::Sticker &&
        message->media_info.kind != mtproto::ApiMediaKind::VideoNote;
    if ((!caption && text.empty()) || message->poll.id || message->contact.present ||
        message->location.present || message->media_info.kind == mtproto::ApiMediaKind::Sticker ||
        message->media_info.kind == mtproto::ApiMediaKind::VideoNote) {
        set_error("Could not edit message", "A message cannot be empty");
        return false;
    }
    if (flood_wait_active()) return false;
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        set_error("Could not edit message", "Reconnect to Telegram and try again");
        return false;
    }
    std::vector<mtproto::ApiTextEntity> protocol_entities;
    for (const auto& e : entities) protocol_entities.push_back({
        static_cast<mtproto::ApiTextEntityKind>(e.kind),e.offset,e.length,e.data,e.related_id,e.collapsed});
    std::vector<std::uint8_t> request =
        mtproto::make_edit_message(peer, message_id, text, protocol_entities);
    if (request.empty()) {
        set_error("Could not edit message", "Text or formatting is not supported");
        return false;
    }
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, edit_request_id_, error)) {
        api_initialized_ = false;
        edit_request_id_ = 0;
        set_error("Could not edit message",
                  error.empty() ? "Telegram request was not sent" : error);
        return false;
    }
    model_.confirmed_edit_pending = true;
    pending_confirmed_edit_.active = true;
    pending_confirmed_edit_.peer = peer;
    pending_confirmed_edit_.message_id = message_id;
    pending_confirmed_edit_.text = text;
    pending_confirmed_edit_.account_id = session_.user_id;
    pending_confirmed_edit_.topic_id = model_.forum_open ? active_topic_id_ : 0;
    model_.status = "Editing message";
    model_.detail = "Waiting for Telegram";
    return true;
}

bool AppController::delete_confirmed_message(std::size_t dialog_index,
                                             std::int32_t message_id) {
    const mtproto::ApiInputPeer peer = model_.forum_open ? active_forum_peer_ : peer_for_dialog(dialog_index);
    const mtproto::ApiMessage* message =
        confirmed_outgoing_message(dialog_index, message_id);
    if (!model_.chat_open || dialog_index != model_.selected_dialog ||
        session_.user_id <= 0 || model_.cached_read_only ||
        model_.phase == AppPhase::SessionRevoked || logout_request_id_ != 0 || auth_mode_ || !message ||
        !input_peer_usable(peer)) {
        set_error("Could not delete message", "This message is no longer deletable");
        return false;
    }
    if (edit_request_id_ != 0 || delete_request_id_ != 0) {
        set_error("Message action pending", "Wait for Telegram to finish it");
        return false;
    }
    if (flood_wait_active()) return false;
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        set_error("Could not delete message", "Reconnect to Telegram and try again");
        return false;
    }
    std::vector<std::uint8_t> request =
        mtproto::make_delete_message(peer, message_id, true);
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, delete_request_id_, error)) {
        api_initialized_ = false;
        delete_request_id_ = 0;
        set_error("Could not delete message",
                  error.empty() ? "Telegram request was not sent" : error);
        return false;
    }
    pending_confirmed_delete_.active = true;
    pending_confirmed_delete_.peer = peer;
    pending_confirmed_delete_.message_id = message_id;
    pending_confirmed_delete_.account_id = session_.user_id;
    pending_confirmed_delete_.topic_id = model_.forum_open ? active_topic_id_ : 0;
    model_.status = "Deleting message";
    model_.detail = "Waiting for Telegram";
    return true;
}

bool AppController::react_to_confirmed_message(std::size_t dialog_index,
                                               std::int32_t message_id,
                                               const std::string& emoji) {
    const mtproto::ApiInputPeer peer = model_.forum_open ? active_forum_peer_ : peer_for_dialog(dialog_index);
    const mtproto::ApiMessage* message =
        confirmed_reactable_message(dialog_index, message_id);
    // Unlike an outgoing text message, a reaction may be allowed on a
    // broadcast channel. Do not smuggle peer_writable() into this condition:
    // Telegram remains the authority for per-chat reaction permissions.
    if (!model_.chat_open || dialog_index != model_.selected_dialog ||
        session_.user_id <= 0 || model_.cached_read_only ||
        model_.phase == AppPhase::SessionRevoked || logout_request_id_ != 0 || auth_mode_ || !model_.can_react ||
        !message || !input_peer_usable(peer)) {
        set_error("Could not react", "This message cannot be reacted to now");
        return false;
    }
    if (emoji.size() > 64U) {
        set_error("Could not react", "This reaction is not supported");
        return false;
    }
    if (edit_request_id_ != 0 || delete_request_id_ != 0 ||
        reaction_request_id_ != 0) {
        set_error("Message action pending", "Wait for Telegram to finish it");
        return false;
    }
    if (flood_wait_active()) return false;
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        set_error("Could not react", "Reconnect to Telegram and try again");
        return false;
    }
    std::vector<std::uint8_t> request =
        mtproto::make_send_reaction(peer, message_id, emoji);
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, reaction_request_id_, error)) {
        api_initialized_ = false;
        reaction_request_id_ = 0;
        set_error("Could not react",
                  error.empty() ? "Telegram request was not sent" : error);
        return false;
    }
    pending_confirmed_reaction_.active = true;
    pending_confirmed_reaction_.peer = peer;
    pending_confirmed_reaction_.message_id = message_id;
    pending_confirmed_reaction_.emoji = emoji;
    pending_confirmed_reaction_.account_id = session_.user_id;
    pending_confirmed_reaction_.topic_id = model_.forum_open ? active_topic_id_ : 0;
    model_.status = emoji.empty() ? "Removing reaction" : "Sending reaction";
    model_.detail = "Waiting for Telegram";
    return true;
}

void AppController::refresh_after_confirmed_mutation(
    const mtproto::ApiInputPeer& peer, const std::string& reason,
    std::int32_t topic_id) {
    if (peer.kind == mtproto::ApiPeerKind::Channel) {
        if (channel_update_state(peer.user_id) != nullptr) {
            schedule_channel_update_sync(peer.user_id, reason, true);
        } else {
            require_dialog_reconciliation();
        }
    } else {
        schedule_update_sync(reason);
    }

    const bool transport_open =
        connection_ && connection_->phase() == mtproto::ConnectionPhase::Open;
    const bool target_open = transport_open && model_.chat_open &&
        peers_equal(peer_for_dialog(model_.selected_dialog), peer);
    if (target_open) {
        if (model_.forum_open) {
            if (topic_id > 0 && active_topic_id_ == topic_id &&
                peers_equal(active_forum_peer_, peer))
                (void)begin_forum_topic_history_load(model_.selected_forum_topic);
            return;
        }
        if (history_loading_)
            history_refresh_wanted_ = true;
        else
            (void)begin_history_load(model_.selected_dialog, false);
    } else {
        require_dialog_reconciliation();
    }
}

void AppController::finish_confirmed_edit(
    const std::vector<std::uint8_t>& body) {
    const PendingConfirmedEdit pending = pending_confirmed_edit_;
    edit_request_id_ = 0;
    pending_confirmed_edit_ = {};
    model_.confirmed_edit_pending = false;
    if (!pending.active || pending.account_id != session_.user_id) return;

    mtproto::UpdatesResult updates;
    std::string error;
    if (!mtproto::parse_updates(body, updates, error)) {
        model_.status = "Could not confirm edit";
        model_.detail = error.empty() ? "Refreshing the conversation" : error;
        refresh_after_confirmed_mutation(pending.peer,
                                         "edit confirmation was unreadable", pending.topic_id);
        return;
    }
    const bool matching_update = std::any_of(
        updates.updates.begin(), updates.updates.end(),
        [this, &pending](const mtproto::ApiUpdate& update) {
            return update.kind == mtproto::ApiUpdateKind::EditMessage &&
                   update.message.id == pending.message_id &&
                   peer_refs_equal(update.message.peer, peer_ref_for(pending.peer));
        });
    const bool applied = apply_updates(updates);
    if (!matching_update || !applied) {
        refresh_after_confirmed_mutation(
            pending.peer, matching_update ? "edited message was outside cache"
                                          : "edit result lacked message update", pending.topic_id);
    }
    const bool editing_context_open = model_.chat_open &&
        peers_equal(model_.forum_open ? active_forum_peer_ : peer_for_dialog(model_.selected_dialog), pending.peer) &&
        (model_.forum_open ? active_topic_id_ : 0) == pending.topic_id;
    // A matching RPC result still confirms the edit when its push update
    // arrived first and the pts ledger correctly rejects a duplicate.
    if (matching_update && editing_context_open) {
        model_.edited_message_id = pending.message_id;
        ++model_.confirmed_edit_serial;
    }
    model_.status = matching_update ? "Message edited" : "Checking message edit";
    model_.detail = matching_update ? "Updated in Telegram"
                                    : "Refreshing the conversation";
}

void AppController::finish_confirmed_delete(
    const std::vector<std::uint8_t>& body) {
    const PendingConfirmedDelete pending = pending_confirmed_delete_;
    delete_request_id_ = 0;
    pending_confirmed_delete_ = {};
    if (!pending.active || pending.account_id != session_.user_id) return;

    mtproto::AffectedMessagesResult affected;
    std::string error;
    if (!mtproto::parse_affected_messages(body, affected, error)) {
        model_.status = "Could not confirm deletion";
        model_.detail = error.empty() ? "Refreshing the conversation" : error;
        refresh_after_confirmed_mutation(
            pending.peer, "delete confirmation was unreadable", pending.topic_id);
        return;
    }
    trace("delete accepted with pts=" + std::to_string(affected.pts));

    const bool changed = apply_deleted_messages(
        {pending.message_id}, peer_ref_for(pending.peer));
    if (changed) {
        rebuild_model();
        std::string cache_error;
        if (!save_dialog_cache(cache_error)) {
            trace("could not persist confirmed deletion: " + cache_error);
        }
    }
    // The affectedMessages cursor is not a complete update container.  Keep
    // the account/channel ledger authoritative by reconciling from Telegram
    // instead of trying to infer a cross-peer pts transition here.
    refresh_after_confirmed_mutation(pending.peer, "message deletion confirmed", pending.topic_id);
    model_.status = "Message deleted";
    model_.detail = "Removed in Telegram";
}

void AppController::finish_confirmed_reaction(
    const std::vector<std::uint8_t>& body) {
    const PendingConfirmedReaction pending = pending_confirmed_reaction_;
    reaction_request_id_ = 0;
    pending_confirmed_reaction_ = {};
    if (!pending.active || pending.account_id != session_.user_id) return;

    mtproto::UpdatesResult updates;
    std::string error;
    if (!mtproto::parse_updates(body, updates, error)) {
        model_.status = "Could not confirm reaction";
        model_.detail = error.empty() ? "Refreshing the conversation" : error;
        refresh_after_confirmed_mutation(
            pending.peer, "reaction confirmation was unreadable", pending.topic_id);
        return;
    }
    const mtproto::ApiPeerRef target = peer_ref_for(pending.peer);
    const bool matching_update = std::any_of(
        updates.updates.begin(), updates.updates.end(),
        [&pending, &target](const mtproto::ApiUpdate& update) {
            return update.kind == mtproto::ApiUpdateKind::MessageReactions &&
                   update.message_id == pending.message_id &&
                   peer_refs_equal(update.peer, target);
        });
    const bool applied = apply_updates(updates);
    if (!matching_update || !applied) {
        refresh_after_confirmed_mutation(
            pending.peer,
            matching_update ? "reaction was outside cache"
                            : "reaction result lacked a reaction update", pending.topic_id);
    }
    model_.status = pending.emoji.empty() ? "Reaction removed"
                                           : "Reaction sent";
    model_.detail = matching_update ? "Updated in Telegram"
                                    : "Refreshing the conversation";
}

bool AppController::send_message_to_selected(
    const std::string& draft, const std::vector<ui::DraftEntity>& draft_entities,
    std::int32_t reply_to_message_id, std::int32_t topic_id) {
    mtproto::ApiInputPeer peer;
    const std::vector<mtproto::ApiMessage>* history = nullptr;
    const bool valid_context =
        selected_compose_context(topic_id, peer, history);
    const std::size_t pending_count =
        (pending_send_.active ? 1U : 0U) + queued_sends_.size();
    std::vector<mtproto::ApiTextEntity> entities =
        to_api_entities(draft_entities);
    if (draft.empty() ||
        !mtproto::valid_outgoing_text_entities(draft, entities) ||
        !valid_context || pending_count >= kMaxPendingSends ||
        !peer_writable(peer) ||
        !reply_target_valid(*history, reply_to_message_id)) {
        return false;
    }
    std::int64_t random_id = 0;
    bool unique_random_id = false;
    for (int attempt = 0; attempt < 4 && !unique_random_id; ++attempt) {
        if (!make_session_id(random_id) || random_id == 0) continue;
        if (random_id > 0) random_id = -random_id;
        unique_random_id =
            (!pending_send_.active || pending_send_.random_id != random_id) &&
            std::none_of(queued_sends_.begin(), queued_sends_.end(),
                         [random_id](const PendingSend& existing) {
                             return existing.random_id == random_id;
                         });
    }
    if (!unique_random_id) {
        set_error("Send failed", "secure random failed");
        return false;
    }
    // A composer submission is a new logical message and gets a fresh
    // random_id. Retries reuse the pending record instead.
    PendingSend pending;
    pending.active = true;
    pending.text = draft;
    pending.entities = std::move(entities);
    pending.random_id = random_id;
    pending.peer = peer;
    pending.state = MessageState::Queued;
    pending.after_id = history->empty() ? 0 : history->back().id;
    pending.reply_to_message_id = reply_to_message_id;
    pending.topic_id = topic_id;
    const bool starts_queue = !pending_send_.active;
    if (starts_queue) {
        pending_send_ = std::move(pending);
    } else {
        queued_sends_.push_back(std::move(pending));
    }
    // The SD record is the commit point. Never put a Telegram request on the
    // wire unless the exact peer/text/random_id tuple can survive a crash.
    std::string outbox_error;
    if (!persist_pending_send(outbox_error)) {
        if (starts_queue) {
            pending_send_ = {};
        } else {
            queued_sends_.pop_back();
        }
        set_error("Message not queued", "Could not save the message on SD card");
        trace("could not create pending outbox: " + outbox_error);
        return false;
    }
    ++model_.durable_submission_serial;
    remember_opened_custom_emoji_documents(draft_entities);
    rebuild_model();
    if (starts_queue) return submit_pending_send();
    model_.status = "Message queued";
    model_.detail = std::to_string(pending_count + 1) +
                    " messages waiting locally";
    return true;
}

bool AppController::forward_confirmed_message(
    std::size_t source_dialog_index, std::int32_t source_message_id,
    std::size_t target_dialog_index, bool drop_author) {
    const std::size_t source_history_index =
        history_index_for_dialog(source_dialog_index);
    const std::size_t target_history_index =
        history_index_for_dialog(target_dialog_index);
    const mtproto::ApiInputPeer source_peer =
        peer_for_dialog(source_dialog_index);
    const mtproto::ApiInputPeer target_peer =
        peer_for_dialog(target_dialog_index);
    const mtproto::ApiMessage* message =
        confirmed_forwardable_message(source_dialog_index, source_message_id);
    const std::size_t pending_count =
        (pending_send_.active ? 1U : 0U) + queued_sends_.size();
    if (!model_.chat_open || source_dialog_index != model_.selected_dialog ||
        session_.user_id <= 0 || model_.cached_read_only ||
        model_.phase == AppPhase::SessionRevoked || outbox_recovery_required_ ||
        logout_request_id_ != 0 || message == nullptr ||
        source_history_index == kNoIndex || target_history_index == kNoIndex ||
        source_history_index >= histories_.size() ||
        target_history_index >= histories_.size() ||
        pending_count >= kMaxPendingSends || !input_peer_usable(source_peer) ||
        !input_peer_usable(target_peer) || !peer_writable(target_peer) ||
        peers_equal(source_peer, target_peer)) {
        set_error("Could not forward message",
                  "Choose an available writable chat and try again");
        return false;
    }
    if (flood_wait_active()) return false;

    std::int64_t random_id = 0;
    bool unique_random_id = false;
    for (int attempt = 0; attempt < 4 && !unique_random_id; ++attempt) {
        if (!make_session_id(random_id) || random_id == 0) continue;
        if (random_id > 0) random_id = -random_id;
        unique_random_id =
            (!pending_send_.active || pending_send_.random_id != random_id) &&
            std::none_of(queued_sends_.begin(), queued_sends_.end(),
                         [random_id](const PendingSend& existing) {
                             return existing.random_id == random_id;
                         });
    }
    if (!unique_random_id) {
        set_error("Forward failed", "secure random failed");
        return false;
    }

    PendingSend pending;
    pending.active = true;
    pending.text = message->text;
    pending.random_id = random_id;
    pending.peer = target_peer;
    pending.state = MessageState::Queued;
    pending.after_id = histories_[target_history_index].empty()
                           ? 0
                           : histories_[target_history_index].back().id;
    pending.is_forward = true;
    pending.forward_drop_author = drop_author;
    pending.forward_from_peer = source_peer;
    pending.forward_message_id = source_message_id;
    pending.forward_media_kind = message->media_info.kind;
    const bool starts_queue = !pending_send_.active;
    if (starts_queue) {
        pending_send_ = std::move(pending);
    } else {
        queued_sends_.push_back(std::move(pending));
    }

    // The durable record is the forward's commit point. A reconnect/retry
    // must reuse both random_id and source id, otherwise Telegram can turn an
    // uncertain send into a duplicated or differently attributed message.
    std::string outbox_error;
    if (!persist_pending_send(outbox_error)) {
        if (starts_queue) {
            pending_send_ = {};
        } else {
            queued_sends_.pop_back();
        }
        set_error("Message not queued", "Could not save the message on SD card");
        trace("could not create pending forward: " + outbox_error);
        return false;
    }
    ++model_.durable_submission_serial;
    rebuild_model();
    if (starts_queue) return submit_pending_send();
    model_.status = "Forward queued";
    model_.detail = std::to_string(pending_count + 1) +
                    " messages waiting locally";
    return true;
}

bool AppController::send_sticker_to_selected(std::size_t sticker_index,
                                             StickerPickerTab tab,
                                             std::int32_t reply_to_message_id,
                                             std::int32_t topic_id) {
    mtproto::ApiInputPeer peer;
    const std::vector<mtproto::ApiMessage>* history = nullptr;
    const bool valid_context =
        selected_compose_context(topic_id, peer, history);
    const std::size_t pending_count =
        (pending_send_.active ? 1U : 0U) + queued_sends_.size();
    const std::vector<mtproto::ApiMedia>& stickers =
        tab == StickerPickerTab::Favorites
            ? faved_stickers_
            : (tab == StickerPickerTab::Packs ? opened_sticker_pack_stickers_
                                              : recent_stickers_);
    if (sticker_index >= stickers.size() || !valid_context ||
        pending_count >= kMaxPendingSends ||
        !peer_writable(peer) ||
        !reply_target_valid(*history, reply_to_message_id)) {
        return false;
    }
    const mtproto::ApiMedia& source = stickers[sticker_index];
    if (source.kind != mtproto::ApiMediaKind::Sticker ||
        !source.has_file_reference()) {
        return false;
    }

    std::int64_t random_id = 0;
    bool unique_random_id = false;
    for (int attempt = 0; attempt < 4 && !unique_random_id; ++attempt) {
        if (!make_session_id(random_id) || random_id == 0) continue;
        if (random_id > 0) random_id = -random_id;
        unique_random_id =
            (!pending_send_.active || pending_send_.random_id != random_id) &&
            std::none_of(queued_sends_.begin(), queued_sends_.end(),
                         [random_id](const PendingSend& existing) {
                             return existing.random_id == random_id;
                         });
    }
    if (!unique_random_id) {
        set_error("Sticker not queued", "Could not create a secure send id");
        return false;
    }

    // Persist only the identity Telegram needs to send this existing document.
    // Picker thumbnails are a cache, not durable upload payload.
    mtproto::ApiMedia sticker;
    sticker.kind = mtproto::ApiMediaKind::Sticker;
    sticker.id = source.id;
    sticker.access_hash = source.access_hash;
    sticker.file_reference = source.file_reference;
    sticker.sticker_alt = source.sticker_alt;

    PendingSend pending;
    pending.active = true;
    pending.random_id = random_id;
    pending.peer = peer;
    pending.state = MessageState::Queued;
    pending.after_id = history->empty() ? 0 : history->back().id;
    pending.reply_to_message_id = reply_to_message_id;
    pending.topic_id = topic_id;
    pending.media_kind = MediaKind::Sticker;
    pending.remote_media = std::move(sticker);
    const bool starts_queue = !pending_send_.active;
    if (starts_queue) {
        pending_send_ = std::move(pending);
    } else {
        queued_sends_.push_back(std::move(pending));
    }

    std::string outbox_error;
    if (!persist_pending_send(outbox_error)) {
        if (starts_queue) {
            pending_send_ = {};
        } else {
            queued_sends_.pop_back();
        }
        set_error("Sticker not queued", "Could not save it on the SD card");
        trace("could not create sticker outbox entry: " + outbox_error);
        return false;
    }
    ++model_.durable_submission_serial;
    rebuild_model();
    if (starts_queue) return submit_pending_send();
    model_.status = "Sticker queued";
    model_.detail = std::to_string(pending_count + 1) +
                    " messages waiting locally";
    return true;
}

bool AppController::toggle_sticker_favorite(std::size_t sticker_index,
                                            StickerPickerTab tab) {
    if (sticker_favorite_request_id_ != 0) return true;
    const std::vector<mtproto::ApiMedia>& stickers =
        tab == StickerPickerTab::Favorites
            ? faved_stickers_
            : (tab == StickerPickerTab::Packs ? opened_sticker_pack_stickers_
                                              : recent_stickers_);
    if (sticker_index >= stickers.size() || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        flood_wait_active()) {
        return false;
    }

    const bool unfave = tab == StickerPickerTab::Favorites;
    std::vector<std::uint8_t> request =
        mtproto::make_fave_sticker(stickers[sticker_index], unfave);
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, sticker_favorite_request_id_, error)) {
        api_initialized_ = false;
        sticker_favorite_request_id_ = 0;
        trace("favorite sticker request failed: " + error);
        model_.status = "Favorite not changed";
        model_.detail = "Try again after reconnecting";
        rebuild_model();
        return false;
    }
    model_.status = unfave ? "Removing favorite" : "Saving favorite";
    model_.detail = unfave ? "Updating your favorite stickers"
                           : "Adding sticker to favorites";
    rebuild_model();
    return true;
}

bool AppController::send_attachment_to_selected(
    const std::string& path, MediaKind kind, const std::string& caption,
    const std::vector<ui::DraftEntity>& draft_entities,
    std::int32_t reply_to_message_id, std::int32_t topic_id) {
    mtproto::ApiInputPeer peer;
    const std::vector<mtproto::ApiMessage>* history = nullptr;
    const bool valid_context =
        selected_compose_context(topic_id, peer, history);
    const std::size_t pending_count =
        (pending_send_.active ? 1U : 0U) + queued_sends_.size();
    std::vector<mtproto::ApiTextEntity> entities =
        to_api_entities(draft_entities);
    if ((kind != MediaKind::Photo && kind != MediaKind::File) ||
        caption.size() > 16U * 1024U || !valid_context ||
        !mtproto::valid_outgoing_text_entities(caption, entities) ||
        pending_count >= kMaxPendingSends ||
        !peer_writable(peer) ||
        !reply_target_valid(*history, reply_to_message_id)) {
        return false;
    }

    upload::SourceFile source;
    std::string error;
    if (!upload::inspect(path, source, error)) {
        model_.status = "Attachment unavailable";
        model_.detail = error;
        return false;
    }
    if (kind == MediaKind::Photo && !source.photo) {
        model_.status = "Not a supported photo";
        model_.detail = "Choose a JPEG or PNG image, or send it as a file";
        return false;
    }
    if (kind == MediaKind::Photo && source.size > kMaxPhotoBytes) {
        model_.status = "Photo is too large";
        model_.detail = "Send it as a file instead";
        return false;
    }

    std::int64_t random_id = 0;
    std::int64_t file_id = 0;
    bool unique_ids = false;
    for (int attempt = 0; attempt < 4 && !unique_ids; ++attempt) {
        if (!make_session_id(random_id) || !make_session_id(file_id) ||
            random_id == 0 || file_id == 0) {
            continue;
        }
        if (random_id > 0) random_id = -random_id;
        if (file_id < 0) {
            file_id = file_id == std::numeric_limits<std::int64_t>::min()
                          ? std::numeric_limits<std::int64_t>::max()
                          : -file_id;
        }
        unique_ids = file_id != -random_id &&
            (!pending_send_.active ||
             (pending_send_.random_id != random_id &&
              pending_send_.file_id != file_id)) &&
            std::none_of(queued_sends_.begin(), queued_sends_.end(),
                         [random_id, file_id](const PendingSend& existing) {
                             return existing.random_id == random_id ||
                                    existing.file_id == file_id;
                         });
    }
    if (!unique_ids) {
        set_error("Attachment not queued", "Could not create a secure upload id");
        return false;
    }

    const std::string staged_path =
        state_path_ + ".upload-" + std::to_string(file_id) + ".bin";

    PendingSend pending;
    pending.active = true;
    pending.text = caption;
    pending.entities = std::move(entities);
    pending.random_id = random_id;
    pending.peer = peer;
    pending.state = MessageState::Queued;
    pending.after_id = history->empty() ? 0 : history->back().id;
    pending.reply_to_message_id = reply_to_message_id;
    pending.topic_id = topic_id;
    pending.media_kind = kind;
    pending.local_path = staged_path;
    pending.source_path = path;
    pending.file_name = source.name;
    pending.mime_type = source.mime_type;
    pending.file_size = source.size;
    pending.file_id = file_id;
    pending.total_parts = upload::part_count(source.size);
    if (pending.total_parts <= 0) {
        discard_staged_attachment(pending);
        model_.status = "Attachment not queued";
        model_.detail = "The selected file cannot be split for upload";
        return false;
    }

    const bool starts_queue = !pending_send_.active;
    if (starts_queue) {
        pending_send_ = std::move(pending);
    } else {
        queued_sends_.push_back(std::move(pending));
    }
    std::string outbox_error;
    if (!persist_pending_send(outbox_error)) {
        PendingSend discarded;
        if (starts_queue) {
            discarded = std::move(pending_send_);
            pending_send_ = {};
        } else {
            discarded = std::move(queued_sends_.back());
            queued_sends_.pop_back();
        }
        discard_staged_attachment(discarded);
        set_error("Attachment not queued",
                  "Could not save the upload queue on the SD card");
        trace("could not create attachment outbox: " + outbox_error);
        return false;
    }
    ++model_.durable_submission_serial;
    remember_opened_custom_emoji_documents(draft_entities);
    rebuild_model();
    if (starts_queue) {
        model_.status = kind == MediaKind::Photo ? "Preparing photo"
                                                 : "Preparing file";
        model_.detail = "0%";
        return begin_pending_attachment_preparation();
    }
    model_.status = "Attachment queued";
    model_.detail = std::to_string(pending_count + 1) +
                    " messages waiting locally";
    return true;
}

bool AppController::send_voice_to_selected(
    const std::string& path, std::int32_t duration,
    const std::vector<std::uint8_t>& waveform,
    const std::string& md5_checksum, std::int32_t reply_to_message_id,
    std::int32_t topic_id) {
    mtproto::ApiInputPeer peer;
    const std::vector<mtproto::ApiMessage>* history = nullptr;
    const bool valid_context =
        selected_compose_context(topic_id, peer, history);
    const std::size_t pending_count =
        (pending_send_.active ? 1U : 0U) + queued_sends_.size();
    if (!valid_context || pending_count >= kMaxPendingSends ||
        !peer_writable(peer) || duration <= 0 ||
        duration > kMaxVoiceDurationSeconds || waveform.empty() ||
        waveform.size() > 63 || !valid_md5(md5_checksum) ||
        path.rfind(kVoiceDraftPrefix, 0) != 0 ||
        path.find("..") != std::string::npos ||
        !reply_target_valid(*history, reply_to_message_id)) {
        model_.status = "Voice message not queued";
        model_.detail = "The recording could not be verified";
        return false;
    }

    upload::SourceFile source;
    std::string error;
    if (!upload::inspect(path, source, error) ||
        source.mime_type != "audio/ogg" || source.size > kMaxAutoVoiceBytes) {
        model_.status = "Voice message unavailable";
        model_.detail = error.empty()
                            ? "The recording could not be opened"
                            : error;
        return false;
    }

    std::int64_t random_id = 0;
    std::int64_t file_id = 0;
    bool unique_ids = false;
    for (int attempt = 0; attempt < 4 && !unique_ids; ++attempt) {
        if (!make_session_id(random_id) || !make_session_id(file_id) ||
            random_id == 0 || file_id == 0) {
            continue;
        }
        if (random_id > 0) random_id = -random_id;
        if (file_id < 0) {
            file_id = file_id == std::numeric_limits<std::int64_t>::min()
                          ? std::numeric_limits<std::int64_t>::max()
                          : -file_id;
        }
        unique_ids = file_id != -random_id &&
            (!pending_send_.active ||
             (pending_send_.random_id != random_id &&
              pending_send_.file_id != file_id)) &&
            std::none_of(queued_sends_.begin(), queued_sends_.end(),
                         [random_id, file_id](const PendingSend& existing) {
                             return existing.random_id == random_id ||
                                    existing.file_id == file_id;
                         });
    }
    if (!unique_ids) {
        set_error("Voice message not queued",
                  "Could not create a secure upload id");
        return false;
    }

    PendingSend pending;
    pending.active = true;
    pending.random_id = random_id;
    pending.peer = peer;
    pending.state = MessageState::Queued;
    pending.after_id = history->empty() ? 0 : history->back().id;
    pending.reply_to_message_id = reply_to_message_id;
    pending.topic_id = topic_id;
    pending.media_kind = MediaKind::Voice;
    // The recorder already writes atomically into the app-private directory,
    // so this immutable file is itself the durable staged upload.
    pending.local_path = path;
    pending.file_name = source.name;
    pending.mime_type = "audio/ogg";
    pending.md5_checksum = md5_checksum;
    pending.file_size = source.size;
    pending.file_id = file_id;
    pending.total_parts = upload::part_count(source.size);
    pending.duration = duration;
    pending.waveform = waveform;
    if (pending.total_parts <= 0) {
        model_.status = "Voice message not queued";
        model_.detail = "The recording could not be prepared";
        return false;
    }

    const bool starts_queue = !pending_send_.active;
    if (starts_queue) {
        pending_send_ = std::move(pending);
    } else {
        queued_sends_.push_back(std::move(pending));
    }
    std::string outbox_error;
    if (!persist_pending_send(outbox_error)) {
        if (starts_queue) {
            pending_send_ = {};
        } else {
            queued_sends_.pop_back();
        }
        set_error("Voice message not queued",
                  "Could not save the recording queue on the SD card");
        trace("could not create voice outbox: " + outbox_error);
        return false;
    }
    ++model_.durable_submission_serial;
    rebuild_model();
    if (starts_queue) return submit_pending_send();
    model_.status = "Voice message queued";
    model_.detail = std::to_string(pending_count + 1) +
                    " messages waiting locally";
    return true;
}

bool AppController::begin_pending_attachment_preparation() {
    if (!pending_send_.active || !pending_send_.needs_preparation() ||
        pending_send_.state != MessageState::Queued) {
        return false;
    }
    if (attachment_preparation_ && attachment_preparation_->active() &&
        preparing_random_id_ == pending_send_.random_id) {
        return true;
    }
    cancel_attachment_preparation();
    attachment_preparation_.reset(
        new (std::nothrow) upload::StagingJob());
    std::string error;
    if (!attachment_preparation_ ||
        !attachment_preparation_->begin(
            pending_send_.source_path, pending_send_.local_path,
            pending_send_.file_size, true, error)) {
        cancel_attachment_preparation();
        pending_send_.state = MessageState::Failed;
        pending_send_.error = error.empty()
                                  ? "Could not prepare the attachment"
                                  : error;
        std::string persist_error;
        if (!persist_pending_send(persist_error)) {
            trace("could not checkpoint failed attachment preparation: " +
                  persist_error);
        }
        rebuild_model();
        model_.status = "Attachment not queued";
        model_.detail = pending_send_.error;
        return false;
    }
    preparing_random_id_ = pending_send_.random_id;
    preparation_reported_percent_ = 0;
    pending_send_.prepared_bytes = 0;
    rebuild_model();
    model_.status = pending_send_.media_kind == MediaKind::Photo
                        ? "Preparing photo"
                        : "Preparing file";
    model_.detail = "0%";
    return true;
}

void AppController::pump_attachment_preparation() {
    if (!pending_send_.active || !pending_send_.needs_preparation() ||
        pending_send_.state != MessageState::Queued) {
        if (attachment_preparation_) cancel_attachment_preparation();
        return;
    }
    if (!attachment_preparation_ || !attachment_preparation_->active() ||
        preparing_random_id_ != pending_send_.random_id) {
        if (!begin_pending_attachment_preparation()) return;
    }

    std::string error;
    const upload::StageStep result = attachment_preparation_->step(
        kAttachmentPreparationBytesPerPump, error);
    pending_send_.prepared_bytes =
        attachment_preparation_->copied_bytes();
    const int percent = pending_send_.file_size > 0
                            ? static_cast<int>(std::min<std::int64_t>(
                                  100, pending_send_.prepared_bytes * 100 /
                                           pending_send_.file_size))
                            : 0;
    if (result == upload::StageStep::InProgress) {
        if (percent != preparation_reported_percent_) {
            preparation_reported_percent_ = percent;
            rebuild_model();
            model_.status = pending_send_.media_kind == MediaKind::Photo
                                ? "Preparing photo"
                                : "Preparing file";
            model_.detail = std::to_string(percent) + "%";
        }
        return;
    }
    if (result == upload::StageStep::Failed) {
        cancel_attachment_preparation();
        pending_send_.prepared_bytes = 0;
        pending_send_.state = MessageState::Failed;
        pending_send_.error = error.empty()
                                  ? "Could not prepare the attachment"
                                  : error;
        std::string persist_error;
        if (!persist_pending_send(persist_error)) {
            trace("could not checkpoint failed attachment preparation: " +
                  persist_error);
        }
        rebuild_model();
        model_.status = "Attachment not queued";
        model_.detail = pending_send_.error;
        return;
    }

    const std::string source_path = pending_send_.source_path;
    pending_send_.md5_checksum = attachment_preparation_->md5_digest();
    pending_send_.source_path.clear();
    pending_send_.prepared_bytes = pending_send_.file_size;
    // Staging hashed exactly the bytes it atomically promoted into the private
    // outbox file. Reuse that proof for the immediate first upload; every
    // restart, sleep or replacement connection clears it and re-verifies.
    pending_send_.integrity_verified = true;
    cancel_attachment_preparation();
    std::string persist_error;
    if (!persist_pending_send(persist_error)) {
        // The previous durable record still describes a preparation from the
        // original source. Do not put bytes on the wire until the completed
        // private copy itself has been checkpointed.
        pending_send_.source_path = source_path;
        pending_send_.md5_checksum.clear();
        pending_send_.prepared_bytes = 0;
        pending_send_.integrity_verified = false;
        pending_send_.state = MessageState::Failed;
        pending_send_.error =
            "Could not save the attachment queue on the SD card";
        rebuild_model();
        model_.status = "Attachment not queued";
        model_.detail = pending_send_.error;
        trace("could not finish attachment outbox: " + persist_error);
        return;
    }
    rebuild_model();
    model_.status = "Attachment queued";
    model_.detail = model_.connected ? "Starting upload"
                                     : "It will send after reconnecting";
    if (connection_ &&
        connection_->phase() == mtproto::ConnectionPhase::Open) {
        (void)submit_pending_send();
    }
}

void AppController::cancel_attachment_preparation() {
    if (attachment_preparation_) {
        attachment_preparation_->cancel();
        attachment_preparation_.reset();
    }
    preparing_random_id_ = 0;
    preparation_reported_percent_ = -1;
}

bool AppController::begin_pending_attachment_verification() {
    if (!pending_send_.active || !pending_send_.has_attachment() ||
        pending_send_.needs_preparation() ||
        pending_send_.state != MessageState::Queued) {
        return false;
    }
    if (pending_send_.integrity_verified) return true;
    if (attachment_verification_ && attachment_verification_->active() &&
        verifying_random_id_ == pending_send_.random_id) {
        return true;
    }

    cancel_attachment_verification();
    if (existing_file_size(pending_send_.local_path) !=
        pending_send_.file_size) {
        const std::string detail =
            "Queued attachment is missing from the SD card";
        mark_pending_send(MessageState::Failed, detail);
        finish_send_failure(detail);
        return false;
    }
    if (!pending_send_.md5_checksum.empty() &&
        !valid_md5(pending_send_.md5_checksum)) {
        const std::string detail = "Queued attachment checksum is invalid";
        mark_pending_send(MessageState::Failed, detail);
        finish_send_failure(detail);
        return false;
    }
    if (pending_send_.md5_checksum.empty() &&
        pending_send_.file_size <= upload::kSmallFileLimit) {
        const std::string detail = "Queued attachment could not be verified";
        mark_pending_send(MessageState::Failed, detail);
        finish_send_failure(detail);
        return false;
    }

    attachment_verification_.reset(
        new (std::nothrow) upload::ChecksumJob());
    std::string error;
    if (!attachment_verification_ ||
        !attachment_verification_->begin(
            pending_send_.local_path, pending_send_.file_size, error)) {
        cancel_attachment_verification();
        const std::string detail = error.empty()
            ? "Queued attachment could not be verified"
            : error;
        mark_pending_send(MessageState::Failed, detail);
        finish_send_failure(detail);
        return false;
    }
    verifying_random_id_ = pending_send_.random_id;
    verification_reported_percent_ = -1;
    model_.status = "Verifying attachment";
    model_.detail = "0%";
    return true;
}

void AppController::pump_attachment_verification() {
    if (!attachment_verification_) return;
    if (!pending_send_.active || !pending_send_.has_attachment() ||
        pending_send_.needs_preparation() ||
        pending_send_.state != MessageState::Queued ||
        verifying_random_id_ != pending_send_.random_id) {
        cancel_attachment_verification();
        return;
    }
    if (!attachment_verification_->active()) {
        cancel_attachment_verification();
        return;
    }

    std::string error;
    const upload::StageStep result = attachment_verification_->step(
        kAttachmentPreparationBytesPerPump, error);
    const std::int64_t processed =
        attachment_verification_->processed_bytes();
    const int percent = pending_send_.file_size > 0
        ? static_cast<int>(std::min<std::int64_t>(
              100, processed * 100 / pending_send_.file_size))
        : 0;
    if (result == upload::StageStep::InProgress) {
        if (percent != verification_reported_percent_) {
            verification_reported_percent_ = percent;
            model_.status = "Verifying attachment";
            model_.detail = std::to_string(percent) + "%";
        }
        return;
    }
    if (result == upload::StageStep::Failed) {
        cancel_attachment_verification();
        pending_send_.integrity_verified = false;
        const std::string detail = error.empty()
            ? "Queued attachment could not be verified"
            : error;
        mark_pending_send(MessageState::Failed, detail);
        finish_send_failure(detail);
        return;
    }

    const std::string digest = attachment_verification_->md5_digest();
    cancel_attachment_verification();
    if (!valid_md5(digest)) {
        pending_send_.integrity_verified = false;
        const std::string detail = "Queued attachment could not be verified";
        mark_pending_send(MessageState::Failed, detail);
        finish_send_failure(detail);
        return;
    }
    if (!pending_send_.md5_checksum.empty() &&
        digest != pending_send_.md5_checksum) {
        pending_send_.integrity_verified = false;
        const std::string detail =
            "Queued attachment changed on the SD card";
        mark_pending_send(MessageState::Failed, detail);
        finish_send_failure(detail);
        return;
    }
    const bool migrated_legacy_checksum =
        pending_send_.md5_checksum.empty();
    if (migrated_legacy_checksum) {
        pending_send_.md5_checksum = digest;
        std::string persist_error;
        if (!persist_pending_send(persist_error)) {
            pending_send_.md5_checksum.clear();
            const std::string detail =
                "Could not save the verified attachment queue";
            mark_pending_send(MessageState::Failed, detail);
            finish_send_failure(detail);
            trace("could not migrate attachment checksum: " + persist_error);
            return;
        }
    }
    pending_send_.integrity_verified = true;
    model_.status = "Attachment verified";
    model_.detail = pending_send_.uploaded_parts >= pending_send_.total_parts
                        ? "Sending the message"
                        : "Continuing upload";
    (void)submit_pending_send();
}

void AppController::cancel_attachment_verification() {
    if (attachment_verification_) {
        attachment_verification_->cancel();
        attachment_verification_.reset();
    }
    verifying_random_id_ = 0;
    verification_reported_percent_ = -1;
}

void AppController::invalidate_media_files(const std::string& path) {
    media_file_index_.invalidate(path);
    media_file_index_.invalidate(media_part_path(path));
}

bool AppController::request_media_download(std::size_t message_index,
                                           bool replace_cached) {
    if (purge_message_privacy(true)) { rebuild_model(); return false; }
    if (!model_.chat_open || message_index >= model_.messages.size()) {
        return false;
    }
    const Message& visible = model_.messages[message_index];
    if (visible.media.ttl_seconds != 0) return false;
    const bool photo = visible.media.kind == MediaKind::Photo;
    const bool voice = visible.media.kind == MediaKind::Voice;
    const bool sticker = visible.media.kind == MediaKind::Sticker;
    const bool document = is_generic_document(static_cast<mtproto::ApiMediaKind>(visible.media.kind));
    if ((!photo && !voice && !sticker && !document) || visible.id <= 0) {
        return false;
    }
    invalidate_media_files(visible.media.local_path);
    if (replace_cached && !visible.media.local_path.empty()) {
        (void)std::remove(visible.media.local_path.c_str());
        (void)std::remove(media_part_path(visible.media.local_path).c_str());
    } else if (visible.media.transfer_state == MediaTransferState::Ready &&
        existing_file_size(visible.media.local_path) > 0) {
        model_.status = photo ? "Photo ready"
                              : (voice ? "Voice ready" : (document ? "File ready" : "Sticker ready"));
        model_.detail = "Stored on the SD card";
        return true;
    }

    const std::size_t history_index =
        history_index_for_dialog(model_.selected_dialog);
    const bool topic_thread = model_.forum_open && active_topic_id_ > 0;
    const cache::ForumTopicHistoryCache* topic_history =
        topic_thread
            ? forum_topic_history(active_forum_peer_, active_topic_id_)
            : nullptr;
    const std::vector<mtproto::ApiMessage>* source =
        topic_thread
            ? (topic_history ? &topic_history->messages : nullptr)
            : (history_index != kNoIndex && history_index < histories_.size()
                   ? &histories_[history_index]
                   : nullptr);
    const mtproto::ApiInputPeer peer = topic_thread
                                               ? active_forum_peer_
                                               : peer_for_dialog(
                                                     model_.selected_dialog);
    const MediaRequestKind requested_kind =
        photo ? MediaRequestKind::Photo
              : (voice ? MediaRequestKind::Voice : (document ? MediaRequestKind::Document : MediaRequestKind::Sticker));
    const auto reject = [this, &visible, &peer, requested_kind]() {
        remember_media_failure(visible.id, peer, requested_kind, model_.detail);
        rebuild_model();
        return false;
    };
    if (!source) {
        model_.status = "File unavailable";
        model_.detail = "Refresh this conversation and try again";
        return reject();
    }
    const auto expected = static_cast<mtproto::ApiMediaKind>(visible.media.kind);
    const auto found = std::find_if(
        source->begin(), source->end(),
        [&visible, expected](const mtproto::ApiMessage& message) {
            return message.id == visible.id &&
                   message.media_info.kind == expected &&
                   message.media_info.id == visible.media.id;
        });
    if (found == source->end()) {
        model_.status = photo ? "Photo unavailable"
                              : (voice ? "Voice unavailable"
                                       : (document ? "File unavailable" : "Sticker unavailable"));
        model_.detail = "Refresh this conversation and try again";
        return reject();
    }
    if (sticker && !is_supported_sticker(found->media_info)) {
        model_.status = "Video sticker";
        model_.detail = "Preview is available in this version";
        return reject();
    }
    const std::int64_t size_limit =
        photo ? kMaxPhotoBytes
              : (voice ? kMaxAutoVoiceBytes
                       : (document ? kMaxDocumentBytes : sticker_download_limit(found->media_info)));
    if (found->media_info.size > size_limit) {
        model_.status = photo ? "Photo is too large"
                              : (voice ? "Voice is too large"
                                       : (document ? "File is too large" : "Sticker is too large"));
        model_.detail = photo
                            ? "This console can open photos up to 16 MB"
                            : (voice
                                   ? "This console can play voice messages up to 8 MB"
                                   : (document ? "Downloads are limited to 512 MB per file" : (is_tgs_sticker(found->media_info)
                                          ? "This animation is too large for this console"
                                          : "This console can open stickers up to 2 MB")));
        return reject();
    }
    if (photo && found->media_info.full_size_type.empty()) {
        model_.status = "Photo needs refresh";
        model_.detail = "Reconnect and refresh this conversation";
        return reject();
    }

    media_failures_.erase(
        std::remove_if(media_failures_.begin(), media_failures_.end(),
                       [&peer, &visible,
                        requested_kind](const MediaFailure& failure) {
                           return failure.kind == requested_kind &&
                                  failure.message_id == visible.id &&
                                  peers_equal(failure.peer, peer);
                       }),
        media_failures_.end());
    requested_media_ = {};
    requested_media_.active = true;
    requested_media_.message_id = visible.id;
    requested_media_.peer = peer;
    requested_media_.topic_id = topic_thread ? active_topic_id_ : 0;
    requested_media_.kind = requested_kind;
    requested_media_.media_id = visible.media.id;
    rebuild_model();
    model_.status = photo ? "Photo queued"
                          : (voice ? "Voice queued" : (document ? "File queued" : "Sticker queued"));
    model_.detail = model_.connected
                        ? (photo ? "Preparing the full image"
                                 : (voice ? "Preparing playback"
                                          : (document ? "Preparing the file" : "Preparing the sticker")))
                        : "It will download after reconnecting";
    maybe_request_media();
    return true;
}

bool AppController::refresh_requested_media_reference() {
    if (!requested_media_.active || requested_media_.reference_refresh_attempted ||
        !connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) return false;
    // A stale reference must reload the exact requested topic, never the
    // currently selected chat after the user has moved elsewhere.
    bool started = false;
    if (requested_media_.topic_id > 0) {
        if (!model_.forum_open || !peers_equal(active_forum_peer_, requested_media_.peer) ||
            active_topic_id_ != requested_media_.topic_id) return false;
        const auto topic = std::find_if(model_.forum_topics.begin(), model_.forum_topics.end(),
            [this](const ForumTopic& candidate) { return candidate.id == requested_media_.topic_id; });
        if (topic == model_.forum_topics.end()) return false;
        requested_media_.reference_refresh_attempted = true;
        started = begin_forum_topic_history_load(static_cast<std::size_t>(topic - model_.forum_topics.begin()));
    } else {
        if (!model_.chat_open || (model_.forum_open && active_topic_id_ > 0) ||
            !peers_equal(peer_for_dialog(model_.selected_dialog), requested_media_.peer)) return false;
        requested_media_.reference_refresh_attempted = true;
        started = begin_history_load(model_.selected_dialog, false);
    }
    if (started) {
        model_.status = "Refreshing file access";
        model_.detail = "The download continues after this conversation refreshes";
    }
    return started;
}

bool AppController::submit_pending_send() {
    if (pending_send_commit_pending_ || !pending_send_.active || send_request_id_ != 0 ||
        upload_request_id_ != 0) {
        return false;
    }
    if (pending_send_.needs_preparation()) {
        return begin_pending_attachment_preparation();
    }
    if (pending_send_.has_attachment() &&
        !pending_send_.integrity_verified) {
        return begin_pending_attachment_verification();
    }
    if (!connection_ || connection_->phase() != mtproto::ConnectionPhase::Open) {
        mark_pending_send(MessageState::Queued, "Waiting for connection");
        set_error("Network offline", "Reconnect, then retry the message");
        return false;
    }
    if (flood_wait_active()) {
        mark_pending_send(MessageState::Queued, model_.detail);
        return false;
    }
    if (pending_send_.has_attachment() &&
        pending_send_.uploaded_parts < pending_send_.total_parts) {
        return submit_pending_upload_part();
    }
    return submit_pending_payload();
}

bool AppController::submit_pending_upload_part() {
    if (!pending_send_.active || !pending_send_.has_attachment() ||
        pending_send_.needs_preparation() ||
        pending_send_.uploaded_parts < 0 ||
        pending_send_.uploaded_parts >= pending_send_.total_parts ||
        upload_request_id_ != 0 || send_request_id_ != 0) {
        return false;
    }
    if (existing_file_size(pending_send_.local_path) !=
        pending_send_.file_size) {
        mark_pending_send(MessageState::Failed,
                          "Queued attachment is missing from the SD card");
        finish_send_failure("The queued attachment is no longer available");
        return false;
    }
    const std::int64_t offset =
        static_cast<std::int64_t>(pending_send_.uploaded_parts) *
        upload::kPartSize;
    std::vector<std::uint8_t> bytes;
    std::string error;
    if (!upload::read_part(pending_send_.local_path, offset,
                           upload::kPartSize, bytes, error)) {
        mark_pending_send(MessageState::Failed, error);
        finish_send_failure(error);
        return false;
    }
    const bool big_file = pending_send_.file_size > upload::kSmallFileLimit;
    const std::vector<std::uint8_t> request = mtproto::make_save_file_part(
        pending_send_.file_id, pending_send_.uploaded_parts,
        pending_send_.total_parts, bytes, big_file);
    if (request.empty() ||
        !connection_->send_rpc(request, upload_request_id_, error)) {
        upload_request_id_ = 0;
        const std::string detail =
            error.empty() ? "Could not upload attachment" : error;
        mark_pending_send(MessageState::Failed, detail);
        finish_send_failure(detail);
        return false;
    }
    mark_pending_send(MessageState::Sending, "");
    const std::int64_t uploaded = std::min<std::int64_t>(
        pending_send_.file_size, offset + static_cast<std::int64_t>(bytes.size()));
    model_.status = pending_send_.media_kind == MediaKind::Photo
                        ? "Uploading photo"
                        : (pending_send_.media_kind == MediaKind::Voice
                               ? "Uploading voice message"
                               : "Uploading file");
    model_.detail = std::to_string(
        static_cast<int>((uploaded * 100) / pending_send_.file_size)) + "%";
    return true;
}

bool AppController::submit_pending_payload() {
    if (!pending_send_.active || send_request_id_ != 0 ||
        upload_request_id_ != 0 || pending_send_.needs_preparation()) {
        return false;
    }
    if (pending_send_.has_attachment() &&
        !pending_send_.integrity_verified) {
        return begin_pending_attachment_verification();
    }
    std::vector<std::uint8_t> request;
    if (pending_send_.is_forward) {
        request = mtproto::make_forward_message(
            pending_send_.forward_from_peer,
            pending_send_.forward_message_id, pending_send_.peer,
            pending_send_.random_id, pending_send_.forward_drop_author);
    } else if (pending_send_.has_remote_sticker()) {
        request = mtproto::make_send_existing_sticker(
            pending_send_.peer, pending_send_.remote_media,
            pending_send_.random_id, pending_send_.reply_to_message_id,
            pending_send_.topic_id);
    } else if (pending_send_.media_kind == MediaKind::Voice) {
        request = mtproto::make_send_uploaded_voice(
            pending_send_.peer, pending_send_.text,
            pending_send_.random_id, pending_send_.file_id,
            pending_send_.total_parts, pending_send_.file_name,
            pending_send_.md5_checksum, pending_send_.duration,
            pending_send_.waveform, pending_send_.reply_to_message_id,
            pending_send_.entities, pending_send_.topic_id);
    } else if (pending_send_.has_attachment()) {
        const mtproto::ApiMediaKind kind =
            pending_send_.media_kind == MediaKind::Photo
                ? mtproto::ApiMediaKind::Photo
                : mtproto::ApiMediaKind::File;
        request = mtproto::make_send_uploaded_media(
            pending_send_.peer, kind, pending_send_.text,
            pending_send_.random_id, pending_send_.file_id,
            pending_send_.total_parts, pending_send_.file_name,
            pending_send_.mime_type, pending_send_.md5_checksum,
            pending_send_.file_size > upload::kSmallFileLimit,
            pending_send_.reply_to_message_id, pending_send_.entities,
            pending_send_.topic_id);
    } else {
        request = mtproto::make_send_message_to_peer(
            pending_send_.peer, pending_send_.text, pending_send_.random_id,
            pending_send_.reply_to_message_id, pending_send_.entities,
            pending_send_.topic_id);
    }
    std::string error;
    if (request.empty() ||
        !connection_->send_rpc(request, send_request_id_, error)) {
        send_request_id_ = 0;
        const std::string detail =
            error.empty() ? "Could not send message" : error;
        mark_pending_send(MessageState::Failed, detail);
        set_error("Send failed", detail);
        return false;
    }
    mark_pending_send(MessageState::Sending, "");
    ayu_after_send(pending_send_.peer);
    model_.status = pending_send_.is_forward
                        ? "Forwarding message"
                        : (pending_send_.has_remote_sticker()
                        ? "Sending sticker"
                        : (pending_send_.media_kind == MediaKind::Voice
                               ? "Sending voice message"
                               : (pending_send_.has_attachment()
                                      ? "Sending attachment"
                                      : "Sending message")));
    model_.detail = "Waiting for Telegram";
    return true;
}

void AppController::finish_upload_part(
    const std::vector<std::uint8_t>& body) {
    upload_request_id_ = 0;
    bool accepted = false;
    std::string error;
    if (!pending_send_.active || !pending_send_.has_attachment() ||
        pending_send_.uploaded_parts >= pending_send_.total_parts ||
        !mtproto::parse_bool_result(body, accepted, error) || !accepted) {
        const std::string detail = error.empty()
                                       ? "Telegram rejected an upload part"
                                       : error;
        mark_pending_send(MessageState::Failed, detail);
        finish_send_failure(detail);
        return;
    }
    ++pending_send_.uploaded_parts;
    mark_pending_send(MessageState::Queued, "");
    if (pending_send_.uploaded_parts < pending_send_.total_parts) {
        (void)submit_pending_send();
        return;
    }
    model_.status = "Upload complete";
    model_.detail = "Checking the complete upload";
    // Verify once more after the final part. This proves the file did not
    // change while parts were being read; otherwise Telegram could receive a
    // same-size mixture that InputFileBig has no wire MD5 to reject.
    pending_send_.integrity_verified = false;
    (void)submit_pending_send();
}

void AppController::continue_pending_queue() {
    if (pending_send_commit_pending_) {
        if (platform::monotonic_time_microseconds() <
            pending_send_commit_retry_us_) return;
        if (!clear_pending_send(true)) return;
        rebuild_model();
    }
    if (send_request_id_ == 0 && upload_request_id_ == 0 &&
        pending_send_.active &&
        pending_send_.state == MessageState::Queued &&
        connection_ &&
        connection_->phase() == mtproto::ConnectionPhase::Open &&
        flood_wait_until_us_ <= platform::unix_time_microseconds()) {
        (void)submit_pending_send();
    }
}

void AppController::mark_pending_send(MessageState state,
                                      const std::string& error) {
    pending_send_.state = state;
    pending_send_.error = error;
    std::string persist_error;
    if (!persist_pending_send(persist_error)) {
        // The pre-send Queued record still contains the same random_id, so a
        // restart remains deduplicated even if this later status update fails.
        trace("could not update pending outbox: " + persist_error);
    }
    rebuild_model();
}

bool AppController::pending_send_visible() const {
    if (!model_.chat_open) return false;
    const bool topic_thread = model_.forum_open && active_topic_id_ > 0;
    const std::int32_t topic_id = topic_thread ? active_topic_id_ : 0;
    const mtproto::ApiInputPeer peer =
        topic_thread ? active_forum_peer_
                     : peer_for_dialog(model_.selected_dialog);
    if (!input_peer_usable(peer)) return false;
    if (pending_send_.active && pending_send_.topic_id == topic_id &&
        peers_equal(peer, pending_send_.peer)) {
        return true;
    }
    return std::any_of(
        queued_sends_.begin(), queued_sends_.end(),
        [&peer, topic_id](const PendingSend& pending) {
            return pending.active && pending.topic_id == topic_id &&
                   peers_equal(peer, pending.peer);
        });
}

const AppController::PendingSend* AppController::pending_send_for_message(
    std::size_t message_index) const {
    if (!pending_send_visible() || message_index >= model_.messages.size()) {
        return nullptr;
    }
    const std::int64_t id = model_.messages[message_index].id;
    if (pending_send_.active &&
        local_message_id(pending_send_.random_id) == id) {
        return &pending_send_;
    }
    const auto found = std::find_if(
        queued_sends_.begin(), queued_sends_.end(),
        [id](const PendingSend& pending) {
            return pending.active &&
                   local_message_id(pending.random_id) == id;
        });
    return found == queued_sends_.end() ? nullptr : &*found;
}

AppController::PendingSend* AppController::pending_send_for_message(
    std::size_t message_index) {
    return const_cast<PendingSend*>(
        static_cast<const AppController*>(this)->pending_send_for_message(
            message_index));
}

void AppController::finish_send_failure(const std::string& detail) {
    // An RPC rejection is not a socket failure. Keep the confirmed
    // conversation and the compose affordance; the local copy stays in the
    // history marked as failed for an intentional retry, edit, or delete.
    refresh_capabilities();
    model_.phase = model_.connected ? AppPhase::Ready : AppPhase::Error;
    model_.status = "Send failed";
    model_.detail = detail;
}

void AppController::discard_staged_attachment(const PendingSend& pending) {
    if (!pending.has_attachment() || pending.local_path.empty()) return;
    (void)std::remove(pending.local_path.c_str());
    (void)std::remove((pending.local_path + ".part").c_str());
}

void AppController::merge_history_page(const mtproto::HistoryResult& result) {
    for (const mtproto::ApiChat& chat : result.chats) {
        (void)ensure_chat_dialog(chat);
    }
    if (result.requires_single_record) {
        if (history_requires_single_record_) {
            finish_history_load("History unavailable",
                                "Telegram returned an unreadable message window",
                                false, false);
            return;
        }
        // Re-read this window from its anchor. No partial page is trusted
        // after the TL parser encounters a variable-size Message tail.
        history_requires_single_record_ = true;
        pending_history_.clear();
        history_offset_id_ = history_anchor_id_;
        model_.status = history_prepend_ ? "Loading older messages"
                                         : "Loading messages";
        model_.detail = "Rich messages detected; reading safely";
        (void)request_history_page(false);
        return;
    }
    if (result.messages.empty()) {
        finish_history_load("Conversation ready",
                            history_prepend_ ? "Beginning of the conversation"
                                             : "Loaded recent messages",
                            true, true);
        return;
    }
    const std::int32_t max_unavailable_id =
        loading_peer_.kind == mtproto::ApiPeerKind::Channel
            ? channel_max_unavailable_id(loading_peer_.user_id)
            : 0;
    std::int32_t previous_id = history_offset_id_;
    for (const mtproto::ApiMessage& message : result.messages) {
        if (message.id <= 0 ||
            (previous_id != 0 && message.id >= previous_id)) {
            finish_history_load("History unavailable",
                                "Telegram returned an unordered message window",
                                false, false);
            return;
        }
        previous_id = message.id;
        if (max_unavailable_id == 0 || message.id > max_unavailable_id) {
            pending_history_.push_back(message);
        }
    }
    history_offset_id_ = previous_id;
    if (max_unavailable_id > 0 && previous_id <= max_unavailable_id) {
        finish_history_load("Conversation ready",
                            history_prepend_
                                ? "Beginning of the available conversation"
                                : "Loaded available messages",
                            true, true);
        return;
    }
    if (pending_history_.size() >= kHistoryWindow) {
        finish_history_load("Conversation ready",
                            history_prepend_ ? "Loaded older messages"
                                             : "Loaded recent messages",
                            true, false);
        return;
    }
    (void)request_history_page(false);
}

void AppController::finish_contacts_load(const mtproto::ContactsResult& result) {
    contacts_loading_ = false;
    unavailable_contacts_ = result.unavailable_count;
    if (!result.not_modified) {
        const mtproto::ApiInputPeer selected_peer =
            peer_for_dialog(model_.selected_dialog);
        const std::vector<mtproto::ApiContact> prior_contacts = contacts_;
        const std::vector<std::vector<mtproto::ApiMessage>> prior_histories =
            histories_;
        const std::vector<bool> prior_history_loaded = history_loaded_;
        const std::vector<bool> prior_history_complete = history_complete_;
        const std::vector<int> prior_unread = unread_counts_;
        const std::vector<mtproto::ApiMessage> prior_previews = dialog_previews_;
        const std::vector<std::int32_t> prior_read_inbox =
            read_inbox_max_ids_;
        const std::vector<std::int32_t> prior_server_read_inbox =
            server_read_inbox_max_ids_;
        const std::vector<std::int32_t> prior_read_outbox =
            read_outbox_max_ids_;
        const std::vector<std::int64_t> prior_read_due = read_report_due_us_;
        contacts_ = result.contacts;
        // Conversations learned from dialogs or updates are not in the
        // address book; keep them listed across a contacts refresh.
        for (const mtproto::ApiContact& prior : prior_contacts) {
            if (!prior.from_dialogs) continue;
            bool present = false;
            for (const mtproto::ApiContact& contact : contacts_) {
                if (peers_equal(contact.peer, prior.peer)) {
                    present = true;
                    break;
                }
            }
            if (!present) contacts_.push_back(prior);
        }
        std::stable_sort(contacts_.begin(), contacts_.end(),
                         [](const mtproto::ApiContact& left,
                            const mtproto::ApiContact& right) {
                             return fold_contact_search(left.title) <
                                    fold_contact_search(right.title);
                         });
        histories_.assign(contacts_.size() + 1, {});
        history_loaded_.assign(contacts_.size() + 1, false);
        history_complete_.assign(contacts_.size() + 1, false);
        unread_counts_.assign(contacts_.size() + 1, 0);
        dialog_previews_.assign(contacts_.size() + 1, {});
        read_inbox_max_ids_.assign(contacts_.size() + 1, 0);
        server_read_inbox_max_ids_.assign(contacts_.size() + 1, 0);
        read_outbox_max_ids_.assign(contacts_.size() + 1, 0);
        read_report_due_us_.assign(contacts_.size() + 1, 0);
        if (!prior_unread.empty()) {
            unread_counts_[0] = prior_unread[0];
        }
        if (!prior_previews.empty()) {
            dialog_previews_[0] = prior_previews[0];
        }
        if (!prior_read_inbox.empty()) {
            read_inbox_max_ids_[0] = prior_read_inbox[0];
        }
        if (!prior_server_read_inbox.empty()) {
            server_read_inbox_max_ids_[0] = prior_server_read_inbox[0];
        }
        if (!prior_read_outbox.empty()) {
            read_outbox_max_ids_[0] = prior_read_outbox[0];
        }
        if (!prior_read_due.empty()) {
            read_report_due_us_[0] = prior_read_due[0];
        }
        if (!prior_histories.empty()) {
            histories_[0] = prior_histories[0];
        }
        if (!prior_history_loaded.empty()) {
            history_loaded_[0] = prior_history_loaded[0];
        }
        if (!prior_history_complete.empty()) {
            history_complete_[0] = prior_history_complete[0];
        }
        for (std::size_t next = 0; next < contacts_.size(); ++next) {
            for (std::size_t prior = 0; prior < prior_contacts.size(); ++prior) {
                if (peers_equal(contacts_[next].peer,
                                prior_contacts[prior].peer) &&
                    prior + 1 < prior_histories.size()) {
                    if(!contacts_[next].photo.known) contacts_[next].photo=prior_contacts[prior].photo;
                    histories_[next + 1] = prior_histories[prior + 1];
                    if (prior + 1 < prior_history_loaded.size()) {
                        history_loaded_[next + 1] = prior_history_loaded[prior + 1];
                    }
                    if (prior + 1 < prior_history_complete.size()) {
                        history_complete_[next + 1] =
                            prior_history_complete[prior + 1];
                    }
                    if (prior + 1 < prior_unread.size()) {
                        unread_counts_[next + 1] = prior_unread[prior + 1];
                    }
                    if (prior + 1 < prior_previews.size()) {
                        dialog_previews_[next + 1] = prior_previews[prior + 1];
                    }
                    if (prior + 1 < prior_read_inbox.size()) {
                        read_inbox_max_ids_[next + 1] =
                            prior_read_inbox[prior + 1];
                    }
                    if (prior + 1 < prior_server_read_inbox.size()) {
                        server_read_inbox_max_ids_[next + 1] =
                            prior_server_read_inbox[prior + 1];
                    }
                    if (prior + 1 < prior_read_outbox.size()) {
                        read_outbox_max_ids_[next + 1] =
                            prior_read_outbox[prior + 1];
                    }
                    if (prior + 1 < prior_read_due.size()) {
                        read_report_due_us_[next + 1] =
                            prior_read_due[prior + 1];
                    }
                    break;
                }
            }
        }
        model_.selected_dialog = 0;
        rebuild_model();
        const std::size_t preserved_dialog =
            dialog_index_for_peer(selected_peer);
        if (preserved_dialog != kNoIndex) {
            model_.selected_dialog = preserved_dialog;
        }
    }
    contacts_synced_ = true;
    rebuild_model();
    complete_contacts_load(!recent_dialog_peers_.empty(), false);
    std::string cache_error;
    if (!request_cache_checkpoint(cache_error)) {
        trace("could not persist contacts cache: " + cache_error);
    }
}

void AppController::finish_dialogs_load(const mtproto::DialogsResult& result) {
    const std::int32_t folder_id = dialogs_loading_folder_id_ == 1 ? 1 : 0;
    const bool archive = folder_id == 1;
    const bool loading_more = dialogs_loading_more_;
    const bool reconciles_updates = dialogs_reconciliation_request_;
    const auto reconciliation_generation = dialogs_reconciliation_generation_;
    std::vector<mtproto::ApiInputPeer>& ordered_peers =
        archive ? archived_dialog_peers_ : recent_dialog_peers_;
    std::vector<mtproto::ApiInputPeer>& pinned_peers =
        archive ? archived_pinned_peers_ : recent_pinned_peers_;
    std::size_t& confirmed_peers = archive ? archive_confirmed_peers_
                                           : dialogs_confirmed_peers_;
    std::size_t& server_items_seen = archive
                                         ? archive_server_items_seen_
                                         : dialogs_server_items_seen_;
    bool& more_available = archive ? archive_more_available_
                                   : dialogs_more_available_;
    // Dialogs this reply carried that say they belong to the other folder.
    std::size_t folder_mismatch = 0;
    const std::vector<mtproto::ChannelUpdateState>
        channel_states_before_dialogs = channel_update_states_;
    dialogs_loading_ = false;
    dialogs_loading_more_ = false;
    dialogs_loading_folder_id_ = 0;
    dialogs_reconciliation_request_ = false;
    dialogs_request_id_ = 0;
    model_.archive_loading = false;
    if (!archive && !loading_more) {
        next_dialog_sync_us_ = 0;
        dialog_sync_retry_attempt_ = 0;
    }
    if (!result.not_modified) {
        // Dialog payloads are self-contained: users provide access hashes,
        // while chats/channels provide titles and channel access hashes.
        for (const mtproto::ApiUser& user : result.users) {
            (void)ensure_user_dialog(user);
        }
        for (const mtproto::ApiChat& chat : result.chats) {
            (void)ensure_chat_dialog(chat);
        }
        std::vector<mtproto::ApiInputPeer> page_peers;
        std::vector<mtproto::ApiInputPeer> page_pinned_peers;
        for (const mtproto::ApiDialog& dialog : result.dialogs) {
            const auto notify_index = canonical_index_for_peer_ref(dialog.peer);
            if (notify_index > 0 && notify_index != kNoIndex && notify_index - 1 < contacts_.size()) {
                (void)store_notify_settings(mtproto::ApiNotifyScope::Peer,
                    contacts_[notify_index - 1].peer, 0, dialog.notify_settings, dialogs_notify_revision_);
            }

            const std::size_t index = canonical_index_for_peer_ref(dialog.peer);
            if (index == kNoIndex) continue;
            const bool hidden_after_request = std::any_of(
                dialogs_live_hidden_peers_.begin(),
                dialogs_live_hidden_peers_.end(),
                [&dialog](const mtproto::ApiPeerRef& hidden) {
                    return peer_refs_equal(hidden, dialog.peer);
                });
            if (hidden_after_request) continue;
            if (dialog.peer.type == mtproto::ApiPeerType::Channel &&
                dialog.pts > 0) {
                // Dialog pts is an initial state, not a routine fast-forward.
                // Existing cursors may be behind precisely because updates
                // still need to be recovered.
                seed_channel_update_state(dialog.peer.id, dialog.pts);
            }
            // Telegram states each dialog's folder on the dialog itself, and
            // that is the answer to "which list does this belong in" — the
            // folder the **request** named is a different question. Believing
            // the request is how the same chats ended up claimed by both
            // lists, each load taking them back from the other.
            if (dialog.folder_id != folder_id) {
                ++folder_mismatch;
                continue;
            }
            if (index > 0) {
                const mtproto::ApiInputPeer peer = contacts_[index - 1].peer;
                if (std::none_of(page_peers.begin(), page_peers.end(),
                                 [&peer](const mtproto::ApiInputPeer& known) {
                                     return peers_equal(peer, known);
                                 })) {
                    page_peers.push_back(peer);
                    if (!loading_more && dialog.pinned) {
                        page_pinned_peers.push_back(peer);
                    }
                }
            }
            const std::int32_t previous_preview_id =
                dialog_previews_[index].id;
            const std::int32_t max_unavailable_id =
                dialog.peer.type == mtproto::ApiPeerType::Channel
                    ? channel_max_unavailable_id(dialog.peer.id)
                    : 0;
            const bool hidden_dialog_snapshot =
                max_unavailable_id > 0 && dialog.top_message > 0 &&
                dialog.top_message <= max_unavailable_id;
            const std::int32_t previous_server_inbox =
                server_read_inbox_max_ids_[index];
            const std::int32_t server_inbox =
                std::max<std::int32_t>(0, dialog.read_inbox_max_id);
            server_read_inbox_max_ids_[index] = std::max(
                server_read_inbox_max_ids_[index], server_inbox);
            read_inbox_max_ids_[index] =
                std::max(read_inbox_max_ids_[index],
                         server_read_inbox_max_ids_[index]);
            read_outbox_max_ids_[index] = std::max(
                read_outbox_max_ids_[index],
                std::max<std::int32_t>(0, dialog.read_outbox_max_id));
            const bool stale_dialog_snapshot =
                hidden_dialog_snapshot ||
                previous_preview_id > dialog.top_message ||
                previous_server_inbox > server_inbox;
            if (!stale_dialog_snapshot) {
                unread_counts_[index] =
                    std::max<std::int32_t>(0, dialog.unread_count);
            }
            if (dialog.top_message > 0 &&
                read_inbox_max_ids_[index] >= dialog.top_message) {
                // This console already displayed the range. A stale dialog
                // snapshot must not resurrect its badge while the durable
                // readHistory retry is still pending.
                unread_counts_[index] = 0;
            }
            if (read_inbox_max_ids_[index] >
                    server_read_inbox_max_ids_[index] &&
                read_report_due_us_[index] == 0) {
                read_report_due_us_[index] = 1;
            }
            for (const mtproto::ApiMessage& message : result.messages) {
                if (message.id == dialog.top_message &&
                    peer_refs_equal(message.peer, dialog.peer)) {
                    if (hidden_dialog_snapshot ||
                        (max_unavailable_id > 0 &&
                         message.id <= max_unavailable_id)) {
                        break;
                    }
                    const bool deleted_after_request = std::any_of(
                        dialogs_live_deletions_.begin(),
                        dialogs_live_deletions_.end(),
                        [&dialog, &message](
                            const DialogLiveDeletion& deletion) {
                            if (deletion.message_id != message.id) return false;
                            if (deletion.peer.type ==
                                mtproto::ApiPeerType::None) {
                                return dialog.peer.type !=
                                       mtproto::ApiPeerType::Channel;
                            }
                            return peer_refs_equal(deletion.peer,
                                                   dialog.peer);
                        });
                    if (deleted_after_request) break;
                    if (dialog_previews_[index].id < message.id) {
                        mtproto::ApiMessage preview = message;
                        for (const DialogLiveMessageFlags& mutation :
                             dialogs_live_message_flags_) {
                            if (mutation.message_id != preview.id) continue;
                            const bool same_peer =
                                mutation.peer.type ==
                                    mtproto::ApiPeerType::None
                                    ? dialog.peer.type !=
                                          mtproto::ApiPeerType::Channel
                                    : peer_refs_equal(mutation.peer,
                                                      dialog.peer);
                            if (!same_peer) continue;
                            if (mutation.clear_media_unread) {
                                preview.media_unread = false;
                            }
                            if (mutation.has_pinned) {
                                preview.pinned = mutation.pinned;
                            }
                        }
                        dialog_previews_[index] = std::move(preview);
                    }
                    break;
                }
            }
        }

        if (loading_more) {
            std::size_t insertion = std::min(confirmed_peers,
                                             ordered_peers.size());
            for (const mtproto::ApiInputPeer& peer : page_peers) {
                const auto existing = std::find_if(
                    ordered_peers.begin(), ordered_peers.end(),
                    [&peer](const mtproto::ApiInputPeer& known) {
                        return peers_equal(peer, known);
                    });
                if (existing != ordered_peers.end()) {
                    const std::size_t position = static_cast<std::size_t>(
                        std::distance(ordered_peers.begin(), existing));
                    if (position < insertion) {
                        // A live update may already have promoted this peer
                        // into the confirmed prefix. Do not push it backwards.
                        continue;
                    }
                    ordered_peers.erase(existing);
                }
                ordered_peers.insert(
                    ordered_peers.begin() +
                        static_cast<std::ptrdiff_t>(insertion),
                    peer);
                ++insertion;
            }
            confirmed_peers = insertion;
        } else {
            // Keep the unconfirmed cached tail visible while the user reads.
            // Each later server page replaces its corresponding prefix in
            // place, so a reconnect never turns the inbox into an empty list.
            const std::vector<mtproto::ApiInputPeer> cached_peers =
                ordered_peers;
            ordered_peers = std::move(page_peers);
            pinned_peers = std::move(page_pinned_peers);
            confirmed_peers = ordered_peers.size();
            for (const mtproto::ApiInputPeer& peer : cached_peers) {
                if (ordered_peers.size() >= kDialogCacheLimit) break;
                if (std::none_of(
                        ordered_peers.begin(),
                        ordered_peers.end(),
                        [&peer](const mtproto::ApiInputPeer& known) {
                            return peers_equal(peer, known);
                        })) {
                    ordered_peers.push_back(peer);
                }
            }
        }

        // Updates received after this RPC was sent are causally newer than
        // its dialog ordering. Reapply them newest-first after merging the
        // server page and cached tail so the stale response cannot demote a
        // currently active conversation.
        for (const DialogLivePinUpdate& update : dialogs_live_pin_updates_) {
            if (update.full_order) {
                (void)apply_pinned_dialog_order(
                    update.order, update.folder_id, true, false);
            } else {
                (void)apply_dialog_pin(update.peer, update.folder_id,
                                       update.pinned, false);
            }
        }
        for (auto promotion = dialogs_live_promotions_.rbegin();
             promotion != dialogs_live_promotions_.rend(); ++promotion) {
            promote_dialog_peer(*promotion, folder_id);
        }
        dialogs_live_promotions_.clear();
        dialogs_live_pin_updates_.clear();
        dialogs_live_deletions_.clear();
        dialogs_live_message_flags_.clear();
        dialogs_live_hidden_peers_.clear();
        confirmed_peers = std::min(confirmed_peers, ordered_peers.size());
        if (ordered_peers.size() > kDialogCacheLimit) {
            ordered_peers.resize(kDialogCacheLimit);
            confirmed_peers = std::min(confirmed_peers,
                                       ordered_peers.size());
        }
        normalize_dialog_pin_order(folder_id);
        server_items_seen += result.dialogs.size();
        const bool has_offset = update_dialogs_offset(result, folder_id);
        more_available =
            result.is_slice && has_offset &&
            server_items_seen < kDialogCacheLimit;
        if (!more_available && ordered_peers.size() > confirmed_peers) {
            // Once Telegram says the folder is complete, an old cache-only
            // tail is no longer evidence of membership and must disappear.
            ordered_peers.resize(confirmed_peers);
        }

        // A server-confirmed member of one built-in folder cannot remain in
        // the cached ordering of the other.
        std::vector<mtproto::ApiInputPeer>& opposite_peers =
            archive ? recent_dialog_peers_ : archived_dialog_peers_;
        std::vector<mtproto::ApiInputPeer>& opposite_pins =
            archive ? recent_pinned_peers_ : archived_pinned_peers_;
        const std::size_t confirmed_count =
            std::min(confirmed_peers, ordered_peers.size());
        // How many chats this reply takes **out of the other folder**. When
        // pinned chats vanish from the inbox after the archive is opened, this
        // is the line that did it, and the number says whether the archive's
        // reply claimed them or something else moved them first.
        const std::size_t opposite_before = opposite_peers.size();
        const std::size_t opposite_pins_before = opposite_pins.size();
        for (std::size_t index = 0; index < confirmed_count; ++index) {
            const mtproto::ApiInputPeer& peer = ordered_peers[index];
            opposite_peers.erase(
                std::remove_if(opposite_peers.begin(), opposite_peers.end(),
                               [&peer](const mtproto::ApiInputPeer& candidate) {
                                   return peers_equal(candidate, peer);
                               }),
                opposite_peers.end());
            opposite_pins.erase(
                std::remove_if(
                    opposite_pins.begin(), opposite_pins.end(),
                    [&peer](const mtproto::ApiInputPeer& candidate) {
                        return peers_equal(candidate, peer);
                    }),
                opposite_pins.end());
        }
        {
            // Which peers each folder claims as pinned. The counts alone
            // showed both folders taking the same five chats from each other
            // and could not say whether they were the **same** five.
            std::string ids;
            for (const mtproto::ApiInputPeer& pin : pinned_peers) {
                if (!ids.empty()) ids += ",";
                ids += std::to_string(pin.user_id);
            }
            trace("dialogs folder=" + std::to_string(folder_id) +
                  " pinned-ids=" + (ids.empty() ? std::string{"-"} : ids));
        }
        trace("dialogs folder=" + std::to_string(folder_id) +
              (loading_more ? " page" : " full") +
              " got=" + std::to_string(result.dialogs.size()) +
              " kept=" + std::to_string(ordered_peers.size()) +
              " confirmed=" + std::to_string(confirmed_peers) +
              " pins=" + std::to_string(pinned_peers.size()) +
              " opposite-lost=" +
              std::to_string(opposite_before - opposite_peers.size()) +
              " opposite-pins-lost=" +
              std::to_string(opposite_pins_before - opposite_pins.size()) +
              " other-folder=" + std::to_string(folder_mismatch));
        normalize_dialog_pin_order(archive ? 0 : 1);
        normalize_dialog_pin_order(folder_id);
    } else {
        more_available = false;
        dialogs_live_promotions_.clear();
        dialogs_live_pin_updates_.clear();
        dialogs_live_deletions_.clear();
        dialogs_live_message_flags_.clear();
        dialogs_live_hidden_peers_.clear();
    }
    if (archive) {
        std::string cache_error;
        CacheContinuation continuation;
        continuation.kind = CacheContinuationKind::Dialogs;
        continuation.reconciliation = reconciliation_generation;
        if (!checkpoint_then(continuation, cache_error)) {
            trace("could not persist archive cache: " + cache_error);
            channel_update_states_ = channel_states_before_dialogs;
        }
        model_.phase = AppPhase::Ready;
        model_.status = model_.archive_open
                            ? (archived_dialog_peers_.empty()
                                   ? "Archive is empty"
                                   : "Archive ready")
                            : "Chats ready";
        model_.detail = model_.archive_open
                            ? (archive_more_available_
                                   ? "More archived chats load as you browse"
                                   : "Archived chats are up to date")
                            : "Recent chats appear first";
        last_sync_ = current_sync_label();
        rebuild_model();
        if (model_.archive_open && archive_refresh_wanted_ &&
            begin_dialogs_load(false, 1)) {
            return;
        }
        maybe_load_more_dialogs();
        return;
    }
    // messages.getDialogs already carries the peers and previews needed for
    // the inbox. Do not turn contacts.getContacts/top-peers into
    // an automatic boot dependency: Telegram rate-limits those methods much
    // more aggressively than dialog refresh. Contact sync is an explicit,
    // optional action from the UI.
    complete_contacts_load(!recent_dialog_peers_.empty(), true);
    std::string cache_error;
    CacheContinuation continuation;
    continuation.kind = CacheContinuationKind::Dialogs;
    continuation.reconciliation = reconciliation_generation;
    continuation.reconcile_account = reconciles_updates && difference_waiting_for_dialogs_;
    continuation.channel = reconciles_updates ? channel_difference_waiting_for_dialogs_ : 0;
    if (!checkpoint_then(continuation, cache_error)) {
        trace("could not persist dialogs cache: " + cache_error);
        channel_update_states_ = channel_states_before_dialogs;
        if (continuation.reconcile_account || continuation.channel > 0)
            require_dialog_reconciliation();
    }
    if (refresh_open_history_after_dialogs_) {
        refresh_open_history_after_dialogs_ = false;
        if (model_.forum_open) {
            (void)begin_forum_topics_load(false);
            if (model_.chat_open && active_topic_id_ > 0 &&
                topic_history_request_id_ == 0) {
                (void)begin_forum_topic_history_load(
                    model_.selected_forum_topic);
            }
        } else if (model_.chat_open) {
            if (history_loading_) {
                history_refresh_wanted_ = true;
            } else {
                (void)begin_history_load(model_.selected_dialog, false);
            }
        }
    }
    if (model_.archive_open && archive_refresh_wanted_) {
        if (begin_dialogs_load(false, 1)) return;
    }
    maybe_load_more_dialogs();
}

void AppController::finish_top_peers_load(
    const mtproto::TopPeersResult& result) {
    top_peers_loading_ = false;
    top_peers_request_id_ = 0;
    if (!result.not_modified) {
        top_peer_user_ids_ = result.direct_user_ids;
    }
    const bool has_recent_dialogs = !recent_dialog_peers_.empty();
    const bool has_frequent_contacts =
        !result.disabled && !result.not_modified && !top_peer_user_ids_.empty();
    complete_contacts_load(has_recent_dialogs || has_frequent_contacts,
                           !has_recent_dialogs &&
                               (result.disabled || result.not_modified));
    std::string cache_error;
    if (!request_cache_checkpoint(cache_error)) {
        trace("could not persist ranking cache: " + cache_error);
    }
}

void AppController::complete_contacts_load(bool ranked,
                                           bool ranking_unavailable) {
    dialogs_loading_ = false;
    top_peers_loading_ = false;
    model_.phase = AppPhase::Ready;
    model_.status = contacts_.empty() ? "No conversations yet" : "Chats ready";
    if (contacts_.empty()) {
        model_.detail = unavailable_contacts_ == 0
                            ? "Saved Messages is available"
                            : std::to_string(unavailable_contacts_) +
                                  " contact(s) cannot be opened safely";
    } else if (ranked) {
        model_.detail = !recent_dialog_peers_.empty()
                            ? "Recent chats appear first"
                            : "Frequent direct chats appear first";
    } else if (ranking_unavailable) {
        model_.detail = "Chats ready; recent order unavailable";
    } else if (unavailable_contacts_ != 0) {
        model_.detail = std::to_string(unavailable_contacts_) +
                        " contact(s) cannot be opened safely";
    } else {
        model_.detail = "Saved Messages and chats are available";
    }
    last_sync_ = current_sync_label();
    rebuild_model();
    if (model_.forum_open) {
        // A forum has two independent streams. Refresh its topic index without
        // ever substituting the parent channel history for an open thread.
        (void)begin_forum_topics_load(false);
        if (model_.chat_open && active_topic_id_ > 0) {
            (void)begin_forum_topic_history_load(
                model_.selected_forum_topic);
        }
    } else if (model_.chat_open) {
        // A reconnect or a manual sync re-verifies the open conversation.
        (void)begin_history_load(model_.selected_dialog, false);
    }
}

void AppController::finish_history_load(const std::string& status,
                                        const std::string& detail,
                                        bool commit_history,
                                        bool reached_beginning) {
    const bool prepend = history_prepend_;
    // Contacts may have been re-sorted while the page was in flight; the
    // peer, not a remembered index, says where this history belongs.
    const std::size_t target = canonical_index_for_peer(loading_peer_);
    history_loading_ = false;
    history_request_id_ = 0;
    history_requires_single_record_ = false;
    history_prepend_ = false;
    if (commit_history && history_live_changes_.invalidated) {
        commit_history = false;
        history_refresh_wanted_ = true;
    }
    if (commit_history && target != kNoIndex && target < histories_.size()) {
        const bool disjoint_newer = !prepend && !histories_[target].empty() &&
            !pending_history_.empty() &&
            pending_history_.back().id > histories_[target].back().id;
        const bool protected_position = history_view_anchor_id_ > 0 &&
            peers_equal(history_view_peer_, loading_peer_) && history_view_topic_id_ == 0;
        if (history_replace_window_ || (disjoint_newer && !protected_position)) {
            histories_[target].clear();
            history_complete_[target] = false;
        } else if (disjoint_newer) {
            pending_history_.clear();
            commit_history = false;
        }
    }
    if (commit_history && target != kNoIndex && target < histories_.size()) {
        history_complete_[target] = merge_history_window(
            histories_[target], pending_history_, prepend, reached_beginning,
            history_complete_[target], history_live_changes_,
            loading_peer_.kind == mtproto::ApiPeerKind::Channel
                ? channel_max_unavailable_id(loading_peer_.user_id) : 0);
        history_loaded_[target] = true;
    }
    history_live_changes_ = {};
    pending_history_.clear();
    const bool still_open = !model_.forum_open && model_.chat_open &&
                            target != kNoIndex &&
                            history_index_for_dialog(
                                model_.selected_dialog) == target;
    rebuild_model();
    model_.phase = model_.connected ? AppPhase::Ready : AppPhase::Error;
    if (!model_.forum_open || still_open) {
        model_.status = status;
        model_.detail = detail;
    }
    if (commit_history) {
        std::string cache_error;
        if (!request_cache_checkpoint(cache_error)) {
            trace("could not persist history cache: " + cache_error);
        }
    }

    // The person may have moved on while this page was in flight, or a send
    // was confirmed meanwhile. Serve the current conversation now rather
    // than leaving it on stale cache.
    const std::size_t selected =
        history_index_for_dialog(model_.selected_dialog);
    const bool follow_selection = !model_.forum_open && model_.chat_open &&
                                  selected != kNoIndex && selected != target;
    if (follow_selection || history_refresh_wanted_) {
        history_refresh_wanted_ = false;
        (void)begin_history_load(model_.selected_dialog, false);
    }
}

void AppController::refresh_custom_emoji_model() {
    model_.custom_emoji_documents.clear();
    model_.custom_emoji_documents.reserve(custom_emoji_documents_.size());
    for (const auto& document : custom_emoji_documents_) {
        if (!document.id || document.kind != mtproto::ApiMediaKind::Sticker) continue;
        model_.custom_emoji_documents.push_back({document.id,
            to_model_media(document, state_path_, true, &media_file_index_)});
    }
    model_.custom_emoji_loading = custom_emoji_loading_;
    model_.custom_emoji_revision = custom_emoji_revision_;
    ++media_work_revision_;
}

void AppController::refresh_media_projection(const PendingMedia& pending) {
    ++media_work_revision_;
    // A downloaded document may be shown both inline and in several picker
    // catalogs. Refresh that identity without rebuilding unrelated messages.
    if (pending.media.kind == mtproto::ApiMediaKind::Sticker) {
        const auto refresh_catalog = [this, &pending](const auto& source, auto& target) {
            const auto usable = [](const auto& item) {
                return item.kind == mtproto::ApiMediaKind::Sticker && item.has_file_reference();
            };
            const auto count = static_cast<std::size_t>(std::count_if(source.begin(), source.end(), usable));
            if (target.size() != count) {
                target.clear();
                target.reserve(count);
                for (const auto& item : source) if (usable(item))
                    target.push_back(to_model_media(item, state_path_, true, &media_file_index_));
                return;
            }
            const auto document = std::find_if(source.begin(), source.end(), [&](const auto& item) {
                return item.id == pending.media.id && item.access_hash == pending.media.access_hash;
            });
            if (document == source.end()) return;
            for (auto& item : target)
                if (item.id == document->id && item.access_hash == document->access_hash)
                    item = to_model_media(*document, state_path_, true, &media_file_index_);
        };
        refresh_catalog(recent_stickers_, model_.recent_stickers);
        refresh_catalog(faved_stickers_, model_.favorite_stickers);
        refresh_catalog(opened_sticker_pack_stickers_, model_.opened_sticker_pack);
    }
    if (pending.custom_emoji_document_id) { refresh_custom_emoji_model(); return; }
    if (!model_.chat_open || model_.selected_dialog >= model_.dialogs.size() ||
        !peers_equal(peer_for_dialog(model_.selected_dialog), pending.peer)) return;
    auto found = std::find_if(model_.messages.begin(), model_.messages.end(),
        [&](const auto& m) { return m.id == pending.message_id; });
    if (found == model_.messages.end()) return;
    const auto index = history_index_for_dialog(model_.selected_dialog);
    const auto* topic = model_.forum_open && active_topic_id_ > 0
        ? forum_topic_history(active_forum_peer_, active_topic_id_) : nullptr;
    const auto* messages = topic ? &topic->messages : (index < histories_.size() ? &histories_[index] : nullptr);
    if (!messages) return;
    const auto original = std::lower_bound(messages->begin(), messages->end(), pending.message_id,
        [](const auto& m, std::int32_t id) { return m.id < id; });
    if (original == messages->end() || original->id != pending.message_id) return;
    auto next = to_model_media(original->media_info, state_path_, true, &media_file_index_);
    if (next.transfer_state != MediaTransferState::Ready && pending_media_.active &&
        pending_media_.message_id == pending.message_id && pending_media_.kind != MediaRequestKind::Thumbnail) {
        next.transfer_state = MediaTransferState::Downloading;
        next.transfer_bytes = pending_media_.offset;
    }
    for (const auto& failure : media_failures_) if (failure.message_id == pending.message_id &&
        peers_equal(failure.peer, pending.peer)) {
        next.transfer_state = MediaTransferState::Failed; next.transfer_error = failure.detail; break;
    }
    if (next.kind != found->media.kind || next.width != found->media.width ||
        next.height != found->media.height || next.local_path.empty() != found->media.local_path.empty())
        ++model_.message_layout_revision;
    found->media = std::move(next);
}

void AppController::rebuild_model() {
    purge_message_privacy(true);
    if (model_batching_) { model_rebuild_pending_ = true; return; }
    model_rebuild_pending_ = false;
    ++model_.message_layout_revision;
    ++media_work_revision_;
    platform::ScopedSlowTrace trace("model-rebuild");
    bound_history_cache();
#if defined(TG3DS_READ_LEDGER_TRACE)
    platform::ScopedSlowTrace stat_trace("model-file-stat", &file_stat_time_us);
#endif
    const bool has_prior_selection =
        model_.selected_dialog < visible_history_indices_.size();
    const mtproto::ApiInputPeer prior_peer = has_prior_selection
                                                ? peer_for_dialog(model_.selected_dialog)
                                                : mtproto::ApiInputPeer{};
    const std::int32_t prior_topic_id =
        model_.selected_forum_topic < model_.forum_topics.size()
            ? model_.forum_topics[model_.selected_forum_topic].id
            : active_topic_id_;
    const std::string prior_topic_title = model_.active_topic_title;
    model_.dialogs.clear();
    visible_history_indices_.clear();
    model_.messages.clear();
    model_.forum_topics.clear();
    const bool connected = connection_ &&
        connection_->phase() == mtproto::ConnectionPhase::Open;
    const bool current_search_in_flight =
        contact_search_request_id_ != 0 &&
        contact_search_in_flight_query_ == model_.contact_filter;
    const bool current_search_pending =
        !contact_search_pending_query_.empty() &&
        contact_search_pending_query_ == model_.contact_filter;
    model_.contact_search_loading =
        !model_.contact_filter.empty() && connected &&
        (current_search_in_flight || current_search_pending);
    {
        platform::ScopedSlowTrace picker_trace("picker-model");
        const auto copy_picker_stickers = [this](
                                             const std::vector<mtproto::ApiMedia>& source,
                                             std::vector<MessageMedia>& target) {
            target.clear();
            target.reserve(source.size());
            for (const mtproto::ApiMedia& sticker : source) {
                if (sticker.kind != mtproto::ApiMediaKind::Sticker ||
                    !sticker.has_file_reference()) {
                    continue;
                }
                MessageMedia media = to_model_media(sticker, state_path_, true, &media_file_index_);
                target.push_back(std::move(media));
            }
        };
        copy_picker_stickers(recent_stickers_, model_.recent_stickers);
        copy_picker_stickers(faved_stickers_, model_.favorite_stickers);
        copy_picker_stickers(opened_sticker_pack_stickers_,
                             model_.opened_sticker_pack);
        model_.custom_emoji_documents.clear();
        model_.custom_emoji_documents.reserve(custom_emoji_documents_.size());
        for (const mtproto::ApiMedia& document : custom_emoji_documents_) {
            if (document.id == 0 ||
                document.kind != mtproto::ApiMediaKind::Sticker) {
                continue;
            }
            CustomEmojiAsset asset;
            asset.document_id = document.id;
            asset.media = to_model_media(document, state_path_, true, &media_file_index_);
            model_.custom_emoji_documents.push_back(std::move(asset));
        }
    }
    model_.custom_emoji_loading = custom_emoji_loading_;
    model_.custom_emoji_revision = custom_emoji_revision_;
    const auto copy_picker_packs = [](
                                       const std::vector<mtproto::ApiStickerSet>& source,
                                       std::vector<StickerPack>& target) {
        target.clear();
        target.reserve(source.size());
        for (const mtproto::ApiStickerSet& source_pack : source) {
            if (!source_pack.usable()) continue;
            StickerPack pack;
            pack.id = source_pack.id;
            pack.access_hash = source_pack.access_hash;
            pack.hash = source_pack.hash;
            pack.count = source_pack.count;
            pack.title = source_pack.title;
            pack.short_name = source_pack.short_name;
            pack.archived = source_pack.archived;
            pack.masks = source_pack.masks;
            pack.emojis = source_pack.emojis;
            target.push_back(std::move(pack));
        }
    };
    copy_picker_packs(installed_sticker_packs_,
                      model_.installed_sticker_packs);
    copy_picker_packs(installed_custom_emoji_packs_,
                      model_.installed_custom_emoji_packs);
    model_.opened_sticker_pack_id = opened_sticker_pack_.id;
    model_.opened_sticker_pack_title = opened_sticker_pack_.title;
    if (model_.opened_sticker_pack_title.empty()) {
        model_.opened_sticker_pack_title = opened_sticker_pack_.short_name;
    }
    model_.stickers_loading = recent_stickers_loading_;
    model_.favorite_stickers_loading = faved_stickers_loading_;
    model_.sticker_packs_loading = sticker_packs_loading_;
    model_.custom_emoji_packs_loading = custom_emoji_packs_loading_;
    model_.opened_sticker_pack_loading = opened_sticker_pack_loading_;
    model_.archive_loading =
        dialogs_loading_ && dialogs_loading_folder_id_ == 1;
    model_.archive_more_available = archive_more_available_;
    model_.forum_loading =
        forum_topics_loading_ && model_.forum_open &&
        peers_equal(forum_topics_loading_peer_, active_forum_peer_);
    model_.forum_more_available = false;
    model_.active_topic_id = active_topic_id_;
    model_.active_topic_title = prior_topic_title;
    if (model_.forum_open) {
        const cache::ForumTopicsCache* saved = forum_cache(active_forum_peer_);
        if (saved) {
            model_.forum_topics.reserve(saved->topics.size());
            for (const mtproto::ApiForumTopic& source : saved->topics) {
                ForumTopic topic;
                topic.id = source.id;
                topic.title = source.title.empty() ? "Untitled topic"
                                                   : source.title;
                topic.preview = source.preview.id > 0
                                    ? message_preview(source.preview)
                                    : "No messages yet";
                mtproto::ApiMessage timestamp_source = source.preview;
                if (timestamp_source.timestamp <= 0) {
                    timestamp_source.timestamp = source.date;
                }
                topic.time = dialog_time(timestamp_source);
                topic.unread =
                    std::max<std::int32_t>(0, source.unread_count);
                topic.pinned = source.pinned;
                topic.closed = source.closed;
                model_.forum_topics.push_back(std::move(topic));
            }
            model_.forum_more_available = !saved->complete;
        }
        model_.selected_forum_topic = 0;
        for (std::size_t index = 0; index < model_.forum_topics.size();
             ++index) {
            if (model_.forum_topics[index].id == prior_topic_id) {
                model_.selected_forum_topic = index;
                break;
            }
        }
        if (active_topic_id_ > 0) {
            const auto active = std::find_if(
                model_.forum_topics.begin(), model_.forum_topics.end(),
                [this](const ForumTopic& topic) {
                    return topic.id == active_topic_id_;
                });
            if (active != model_.forum_topics.end()) {
                model_.active_topic_title = active->title;
                model_.selected_forum_topic = static_cast<std::size_t>(
                    std::distance(model_.forum_topics.begin(), active));
            }
        }
    } else {
        model_.selected_forum_topic = 0;
        model_.active_topic_id = 0;
        model_.active_topic_title.clear();
    }
    if (session_.user_id > 0) {
        const auto section = model_.chat_open || model_.forum_open
                                 ? DialogSection::All : model_.dialog_section;
        std::vector<bool> included(contacts_.size(), false);
        const auto append_contact = [&](std::size_t contact_index,
                                        bool server_match = false,
                                        bool ignore_filter = false) {
            if (contact_index >= contacts_.size() || included[contact_index]) {
                return;
            }
            const mtproto::ApiContact& contact = contacts_[contact_index];
            if (!server_match && !ignore_filter &&
                !matches_contact_filter(contact.title, model_.contact_filter)) {
                return;
            }
            Dialog dialog{dialog_model_id(contact.peer, session_.user_id),
                          contact.title, "", "", 0};
            dialog.kind = contact.peer.kind == mtproto::ApiPeerKind::Chat
                              ? DialogKind::Group
                              : (contact.peer.kind ==
                                         mtproto::ApiPeerKind::Channel
                                     ? (contact.broadcast
                                            ? DialogKind::Channel
                                            : DialogKind::Group)
                                     : DialogKind::Direct);
            if (!ignore_filter && !dialog_in_section(dialog.kind, section)) return;
            included[contact_index] = true;
            dialog.photo = contact.photo;
            dialog.writable = contact.writable;
            dialog.forum = contact.forum;
            dialog.pinned = dialog_is_pinned(contact.peer, 0) ||
                            dialog_is_pinned(contact.peer, 1);
            dialog.pin_pending =
                pending_dialog_pin_.active &&
                peers_equal(pending_dialog_pin_.peer, contact.peer);
            dialog.server_search_match = server_match;
            model_.dialogs.push_back(std::move(dialog));
            visible_history_indices_.push_back(contact_index + 1);
        };
        using ContactKey = std::pair<int, std::int64_t>;
        std::map<ContactKey, std::size_t> contact_indices;
        std::map<std::int64_t, std::size_t> user_indices;
        for (std::size_t i = 0; i < contacts_.size(); ++i) {
            const auto& peer = contacts_[i].peer;
            contact_indices.emplace(ContactKey{static_cast<int>(peer.kind), peer.user_id}, i);
            user_indices.emplace(peer.user_id, i);
        }
        const auto append_peers = [&](const std::vector<mtproto::ApiInputPeer>& peers) {
            for (const auto& peer : peers) {
                const auto found = contact_indices.find({static_cast<int>(peer.kind), peer.user_id});
                if (found != contact_indices.end()) append_contact(found->second);
            }
        };
        const auto append_user_ids = [&](const std::vector<std::int64_t>& user_ids) {
            for (const auto id : user_ids) {
                const auto found = user_indices.find(id);
                if (found != user_indices.end()) append_contact(found->second);
            }
        };
        const auto append_saved = [&]() {
            if (!dialog_in_section(DialogKind::Saved, section)) return;
            Dialog saved{session_.user_id, "Saved Messages", "", "", 0};
            saved.kind = DialogKind::Saved;
            model_.dialogs.push_back(std::move(saved));
            visible_history_indices_.push_back(0);
        };
        const auto append_archive_entry = [&]() {
            if (!dialog_in_section(DialogKind::Folder, section)) return;
            std::int64_t unread = 0;
            for (const mtproto::ApiInputPeer& peer :
                 archived_dialog_peers_) {
                const std::size_t index = canonical_index_for_peer(peer);
                if (index != kNoIndex && index < unread_counts_.size()) {
                    unread += std::max(0, unread_counts_[index]);
                }
            }
            Dialog archive_entry{
                kArchiveDialogModelId,
                "Archived Chats",
                archived_dialog_peers_.empty()
                    ? "Open archive"
                    : std::to_string(archived_dialog_peers_.size()) +
                          (archived_dialog_peers_.size() == 1 ? " chat"
                                                               : " chats"),
                "",
                static_cast<int>(std::min<std::int64_t>(
                    unread, std::numeric_limits<int>::max()))};
            archive_entry.kind = DialogKind::Folder;
            archive_entry.writable = false;
            model_.dialogs.push_back(std::move(archive_entry));
            visible_history_indices_.push_back(kNoIndex);
        };
        if (!model_.contact_filter.empty()) {
            // Search spans both actual dialogs and the address book.
            append_saved();
            append_peers(recent_dialog_peers_);
            append_peers(archived_dialog_peers_);
            append_user_ids(top_peer_user_ids_);
            for (std::size_t contact_index = 0;
                 contact_index < contacts_.size(); ++contact_index) {
                append_contact(contact_index);
            }
            for (const mtproto::ApiInputPeer& peer : contact_search_peers_) {
                for (std::size_t contact_index = 0;
                     contact_index < contacts_.size(); ++contact_index) {
                    if (peers_equal(contacts_[contact_index].peer, peer)) {
                        append_contact(contact_index, true);
                        break;
                    }
                }
            }
        } else if (model_.archive_open) {
            append_peers(archived_dialog_peers_);
        } else if (!recent_dialog_peers_.empty()) {
            // The inbox is the server's dialog order. Appending the entire
            // address book here produced a convincing but wrong tail of
            // ancient contacts after the genuinely recent conversations.
            append_saved();
            append_archive_entry();
            append_peers(recent_dialog_peers_);
        } else {
            // Cache migration / degraded fallback: keep contacts reachable
            // until messages.getDialogs has supplied a real ordering.
            append_saved();
            append_archive_entry();
            if (archived_dialog_peers_.empty()) {
                append_user_ids(top_peer_user_ids_);
                for (std::size_t contact_index = 0;
                     contact_index < contacts_.size(); ++contact_index) {
                    append_contact(contact_index);
                }
            }
        }
        if (model_.chat_open &&
            prior_peer.kind != mtproto::ApiPeerKind::Self) {
            const std::size_t selected_index =
                canonical_index_for_peer(prior_peer);
            if (selected_index != kNoIndex && selected_index > 0) {
                append_contact(selected_index - 1, false, true);
            }
        }
    }
    if (model_.dialogs.empty()) {
        model_.selected_dialog = 0;
    } else {
        model_.selected_dialog = 0;
        if (has_prior_selection) {
            for (std::size_t dialog_index = 0;
                 dialog_index < model_.dialogs.size(); ++dialog_index) {
                if (peers_equal(peer_for_dialog(dialog_index), prior_peer)) {
                    model_.selected_dialog = dialog_index;
                    break;
                }
            }
        }
    }

    for (std::size_t index = 0; index < model_.dialogs.size(); ++index) {
        const std::size_t history_index = history_index_for_dialog(index);
        if (history_index == kNoIndex || history_index >= histories_.size()) {
            continue;
        }
        const std::vector<mtproto::ApiMessage>& history = histories_[history_index];
        const mtproto::ApiMessage* newest =
            history.empty() ? nullptr : &history.back();
        const mtproto::ApiMessage& preview = dialog_previews_[history_index];
        if (preview.id != 0 && (newest == nullptr || preview.id > newest->id)) {
            newest = &preview;
        }
        Dialog& dialog = model_.dialogs[index];
        if (newest != nullptr) {
            dialog.preview = message_preview(*newest);
            if (!newest->outgoing &&
                (dialog.kind == DialogKind::Group ||
                 dialog.kind == DialogKind::Channel) &&
                !newest->sender_title.empty()) {
                dialog.preview = newest->sender_title + ": " + dialog.preview;
            }
            dialog.time = dialog_time(*newest);
            dialog.preview_outgoing = newest->outgoing;
        }
        dialog.unread = unread_counts_[history_index];
        const mtproto::ApiInputPeer dialog_peer = peer_for_dialog(index);
        const auto apply_pending_preview = [this, &dialog, &dialog_peer](
                                               const PendingSend& pending) {
            if (&pending == &pending_send_ && pending_send_commit_pending_) return;
            if (!pending.active || !peers_equal(dialog_peer, pending.peer)) {
                return;
            }
            if (pending.is_forward) {
                dialog.preview = pending.forward_media_kind ==
                                         mtproto::ApiMediaKind::None
                                     ? (pending.text.empty()
                                            ? "Forwarded message"
                                            : "Forwarded: " + pending.text)
                                     : forwarded_media_label(
                                           pending.forward_media_kind);
                if (pending.forward_media_kind !=
                        mtproto::ApiMediaKind::None &&
                    !pending.text.empty()) {
                    dialog.preview += ": " + pending.text;
                }
            } else if (pending.media_kind == MediaKind::Photo) {
                dialog.preview = pending.text.empty()
                                     ? "Photo"
                                     : "Photo: " + pending.text;
            } else if (pending.media_kind == MediaKind::File) {
                dialog.preview = "File: " + pending.file_name;
                if (!pending.text.empty()) dialog.preview += " - " + pending.text;
            } else if (pending.media_kind == MediaKind::Voice) {
                dialog.preview = "Voice message";
            } else if (pending.has_remote_sticker()) {
                dialog.preview = pending.remote_media.sticker_alt.empty()
                                     ? "Sticker"
                                     : "Sticker " +
                                           pending.remote_media.sticker_alt;
            } else {
                dialog.preview = pending.text;
            }
            dialog.time.clear();
            dialog.preview_outgoing = true;
            dialog.preview_state = pending.state;
        };
        apply_pending_preview(pending_send_);
        for (const PendingSend& pending : queued_sends_) {
            apply_pending_preview(pending);
        }
    }
    const std::size_t selected_history_index =
        history_index_for_dialog(model_.selected_dialog);
    const bool selected_topic_thread =
        model_.forum_open && active_topic_id_ > 0;
    const cache::ForumTopicHistoryCache* selected_topic_history =
        selected_topic_thread
            ? forum_topic_history(active_forum_peer_, active_topic_id_)
            : nullptr;
    const std::vector<mtproto::ApiMessage>* selected_messages =
        selected_topic_thread
            ? (selected_topic_history ? &selected_topic_history->messages
                                      : nullptr)
            : (selected_history_index != kNoIndex &&
                       selected_history_index < histories_.size()
                   ? &histories_[selected_history_index]
                   : nullptr);
    if (model_.chat_open && selected_messages != nullptr) {
        const mtproto::ApiInputPeer selected_peer = selected_topic_thread
                                                         ? active_forum_peer_
                                                         : peer_for_dialog(
                                                               model_.selected_dialog);
        const std::int32_t selected_topic_id =
            selected_topic_thread ? active_topic_id_ : 0;
        std::map<std::int32_t, const mtproto::ApiMessage*> originals;
        for (const auto& message : *selected_messages) originals.emplace(message.id, &message);
        const auto apply_reply_context = [this, &originals](
                                             Message& entry,
                                             std::int32_t reply_to_message_id) {
            entry.reply_to_message_id = reply_to_message_id;
            if (reply_to_message_id <= 0) return;
            const auto found = originals.find(reply_to_message_id);
            if (found == originals.end()) {
                entry.reply_preview = "Original message is not in cache";
                return;
            }
            const auto* original = found->second;
            entry.reply_author = original->outgoing
                                     ? "You"
                                     : (!original->sender_title.empty()
                                            ? original->sender_title
                                            : title_for_dialog(
                                                  model_.selected_dialog));
            entry.reply_preview = reply_preview(*original);
        };
        const auto annotate_transfer = [this, &selected_peer](Message& entry) {
            MediaRequestKind wanted = MediaRequestKind::Thumbnail;
            if (entry.media.kind == MediaKind::Photo) {
                wanted = MediaRequestKind::Photo;
            } else if (entry.media.kind == MediaKind::Voice) {
                wanted = MediaRequestKind::Voice;
            } else if (entry.media.kind == MediaKind::Sticker) {
                wanted = MediaRequestKind::Sticker;
            } else if (is_generic_document(static_cast<mtproto::ApiMediaKind>(entry.media.kind))) {
                wanted = MediaRequestKind::Document;
            } else {
                return;
            }
            if (entry.media.transfer_state == MediaTransferState::Ready) {
                return;
            }
            const std::int64_t partial_size = media_file_index_.size(
                media_part_path(entry.media.local_path), existing_file_size);
            if (partial_size > 0) {
                // A cached .part survives restart, but the explicit queue does
                // not. Keep A Download available until a real request resumes.
                entry.media.transfer_bytes = partial_size;
            }
            if (requested_media_.active &&
                requested_media_.kind == wanted &&
                requested_media_.message_id == entry.id &&
                peers_equal(requested_media_.peer, selected_peer)) {
                entry.media.transfer_state = MediaTransferState::Queued;
            }
            if (pending_media_.active && pending_media_.kind == wanted &&
                pending_media_.message_id == entry.id &&
                peers_equal(pending_media_.peer, selected_peer)) {
                entry.media.transfer_state = MediaTransferState::Downloading;
                entry.media.transfer_bytes =
                    std::max<std::int64_t>(entry.media.transfer_bytes,
                                           pending_media_.offset);
            }
            for (const MediaFailure& failure : media_failures_) {
                if (failure.kind == wanted && failure.message_id == entry.id &&
                    peers_equal(failure.peer, selected_peer)) {
                    entry.media.transfer_state = MediaTransferState::Failed;
                    entry.media.transfer_error = failure.detail;
                    break;
                }
            }
        };
        std::int32_t topic_read_outbox = 0;
        if (selected_topic_thread) {
            const cache::ForumTopicsCache* topics = forum_cache(selected_peer);
            if (topics) {
                const auto topic = std::find_if(
                    topics->topics.begin(), topics->topics.end(),
                    [this](const mtproto::ApiForumTopic& candidate) {
                        return candidate.id == active_topic_id_;
                    });
                if (topic != topics->topics.end()) {
                    topic_read_outbox = topic->read_outbox_max_id;
                }
            }
        }
        for (const mtproto::ApiMessage& api_message : *selected_messages) {
            Message entry{api_message.id,
                          api_message.outgoing
                              ? "You"
                              : (!api_message.sender_title.empty()
                                     ? api_message.sender_title
                                     : title_for_dialog(model_.selected_dialog)),
                          api_message.text, message_time(api_message),
                          api_message.outgoing};
            entry.timestamp = api_message.timestamp;
            entry.ttl_period = api_message.ttl_period;
            entry.poll = api_message.poll;
            entry.contact = api_message.contact;
            entry.location = api_message.location;
            entry.reply_markup = api_message.reply_markup;
            const auto payload_text=ui::message_payload_text(entry);
            if(!payload_text.empty()) {if(!entry.text.empty()) entry.text+="\n\n";entry.text+=payload_text;}
            entry.read = api_message.outgoing && api_message.id > 0 &&
                         (selected_topic_thread
                              ? api_message.id <= topic_read_outbox
                              : (selected_history_index <
                                         read_outbox_max_ids_.size() &&
                                 api_message.id <=
                                     read_outbox_max_ids_[selected_history_index]));
            entry.attachment = api_message.media;
            entry.media = to_model_media(api_message.media_info, state_path_, true, &media_file_index_);
            annotate_transfer(entry);
            entry.service = api_message.service;
            entry.edited = api_message.edited;
            entry.no_forwards = api_message.no_forwards;
            entry.forwarded = api_message.forwarded;
            entry.grouped_id = api_message.grouped_id;
            entry.entities.reserve(api_message.entities.size());
            for (const mtproto::ApiTextEntity& entity : api_message.entities) {
                entry.entities.push_back(to_model_entity(entity));
            }
            entry.reactions.reserve(api_message.reactions.size());
            for (const mtproto::ApiReaction& reaction :
                 api_message.reactions) {
                entry.reactions.push_back(to_model_reaction(reaction));
            }
            apply_reply_context(entry, api_message.reply_to_message_id);
            model_.messages.push_back(std::move(entry));
        }
        if (!selected_topic_thread) {
            ayu_decorate_messages(peer_ref_for(selected_peer), *selected_messages,
                                  selected_history_index < history_complete_.size() &&
                                      history_complete_[selected_history_index]);
        }
        const auto append_pending = [this, &selected_peer, selected_topic_id,
                                     &apply_reply_context](
                                        const PendingSend& pending) {
            if (&pending == &pending_send_ && pending_send_commit_pending_) return;
            if (!pending.active || pending.topic_id != selected_topic_id ||
                !peers_equal(selected_peer, pending.peer)) {
                return;
            }
            Message local{local_message_id(pending.random_id), "You",
                          pending.text, "", true};
            local.state = pending.state;
            local.error = pending.error;
            local.entities.reserve(pending.entities.size());
            for (const mtproto::ApiTextEntity& entity : pending.entities) {
                local.entities.push_back(to_model_entity(entity));
            }
            local.forwarded = pending.is_forward;
            apply_reply_context(local, pending.reply_to_message_id);
            if (pending.is_forward) {
                // The source media may be absent locally. Show only an
                // honest semantic card until Telegram returns the canonical
                // forwarded Message, rather than fabricating a downloadable
                // photo/document identity from the source history.
                if (pending.forward_media_kind !=
                    mtproto::ApiMediaKind::None) {
                    local.attachment =
                        forwarded_media_label(pending.forward_media_kind);
                }
            } else if (pending.has_attachment()) {
                local.attachment =
                    pending.media_kind == MediaKind::Photo
                        ? "Photo"
                        : (pending.media_kind == MediaKind::Voice
                               ? "Voice message"
                               : "File: " + pending.file_name);
                local.media.kind = pending.media_kind;
                local.media.file_name = pending.file_name;
                local.media.mime_type = pending.mime_type;
                local.media.duration = pending.duration;
                local.media.waveform = pending.waveform;
                local.media.local_path = pending.needs_preparation()
                                             ? pending.source_path
                                             : pending.local_path;
                local.media.size = pending.file_size;
                local.media.transfer_total = pending.file_size;
                local.media.transfer_bytes = pending.needs_preparation()
                    ? std::min(pending.file_size, pending.prepared_bytes)
                    : std::min<std::int64_t>(
                          pending.file_size,
                          static_cast<std::int64_t>(pending.uploaded_parts) *
                              upload::kPartSize);
                if (pending.state == MessageState::Failed) {
                    local.media.transfer_state = MediaTransferState::Failed;
                } else if (pending.needs_preparation() &&
                           pending.random_id == preparing_random_id_) {
                    local.media.transfer_state =
                        MediaTransferState::Preparing;
                } else if (pending.uploaded_parts >= pending.total_parts) {
                    local.media.transfer_state = MediaTransferState::Ready;
                    local.media.transfer_bytes = pending.file_size;
                } else if (pending.state == MessageState::Sending) {
                    local.media.transfer_state = MediaTransferState::Uploading;
                } else if (pending.uploaded_parts > 0 && !model_.connected) {
                    local.media.transfer_state = MediaTransferState::Paused;
                } else {
                    local.media.transfer_state = MediaTransferState::Queued;
                }
            } else if (pending.has_remote_sticker()) {
                local.attachment = pending.remote_media.sticker_alt.empty()
                                       ? "Sticker"
                                       : "Sticker " +
                                             pending.remote_media.sticker_alt;
                local.media.kind = MediaKind::Sticker;
                local.media.id = pending.remote_media.id;
                local.media.access_hash = pending.remote_media.access_hash;
                local.media.alt = pending.remote_media.sticker_alt;
                local.media.transfer_state =
                    pending.state == MessageState::Failed
                        ? MediaTransferState::Failed
                        : (pending.state == MessageState::Queued
                               ? MediaTransferState::Queued
                               : MediaTransferState::Remote);
            }
            model_.messages.push_back(std::move(local));
        };
        append_pending(pending_send_);
        for (const PendingSend& pending : queued_sends_) {
            append_pending(pending);
        }
        if (!selected_topic_thread) {
            model_.history_loading = history_loading_;
            model_.history_complete =
                history_complete_[selected_history_index];
        } else {
            model_.history_loading =
                topic_history_loading_ &&
                peers_equal(topic_history_loading_peer_, active_forum_peer_) &&
                topic_history_loading_id_ == active_topic_id_;
            model_.history_complete = selected_topic_history->complete;
        }
    } else {
        model_.history_loading = false;
        model_.history_complete = false;
    }
    // Pending messages live in their own timeline bubbles. Reusing one as a
    // composer draft would duplicate it when the user writes the next line.
    model_.compose_draft.clear();
    model_.account_id = session_.user_id;
    model_.avatar_cache_prefix = state_path_+".avatar";
    model_.avatar_epoch = connection_generation_;
    model_.account_name = account_name_;
    model_.account_phone = account_phone_;
    model_.last_sync = last_sync_;
    model_.logout_pending = logout_request_id_ != 0;
    refresh_storage_stats();
    refresh_capabilities();
    refresh_presence();
    append_sponsored_messages();
}

void AppController::refresh_capabilities() {
    model_.confirmed_edit_pending = edit_request_id_ != 0;
    model_.connected = connection_ &&
        connection_->phase() == mtproto::ConnectionPhase::Open;
    const std::size_t pending_count =
        (pending_send_.active ? 1U : 0U) + queued_sends_.size();
    const std::int32_t compose_topic_id =
        model_.forum_open ? active_topic_id_ : 0;
    mtproto::ApiInputPeer compose_peer;
    const std::vector<mtproto::ApiMessage>* compose_history = nullptr;
    const bool compose_context = selected_compose_context(
        compose_topic_id, compose_peer, compose_history);
    const bool can_queue = session_.user_id > 0 && model_.chat_open &&
        !model_.cached_read_only && model_.phase != AppPhase::SessionRevoked &&
        !outbox_recovery_required_ &&
        logout_request_id_ == 0 && pending_count < kMaxPendingSends;
    model_.can_forward = can_queue && !model_.forum_open &&
                         history_index_for_dialog(model_.selected_dialog) !=
                             kNoIndex;
    model_.can_compose = can_queue && compose_context &&
                         peer_writable(compose_peer);
    // Sending a reaction is never queued: it would otherwise be impossible
    // to distinguish a delayed tap from a new deliberate choice. It also
    // must not be blocked by a text outbox that needs recovery. Telegram owns
    // the per-chat permission and can allow a reaction in a broadcast channel
    // where ordinary posting is disabled.
    model_.can_react = session_.user_id > 0 && model_.chat_open &&
                       !model_.forum_open &&
                       model_.connected && !model_.cached_read_only &&
                       model_.phase != AppPhase::SessionRevoked &&
                       logout_request_id_ == 0 &&
                       history_index_for_dialog(model_.selected_dialog) !=
                           kNoIndex &&
                       input_peer_usable(
                           peer_for_dialog(model_.selected_dialog));
}

std::size_t AppController::canonical_index_for_peer(
    const mtproto::ApiInputPeer& peer) const {
    if (peer.kind == mtproto::ApiPeerKind::Self) {
        return histories_.empty() ? kNoIndex : 0;
    }
    for (std::size_t contact_index = 0; contact_index < contacts_.size();
         ++contact_index) {
        if (peers_equal(contacts_[contact_index].peer, peer)) {
            return contact_index + 1;
        }
    }
    return kNoIndex;
}

std::size_t AppController::history_index_for_dialog(
    std::size_t dialog_index) const {
    if (dialog_index >= visible_history_indices_.size()) {
        return kNoIndex;
    }
    const std::size_t history_index = visible_history_indices_[dialog_index];
    return history_index < histories_.size() ? history_index : kNoIndex;
}

std::size_t AppController::dialog_index_for_peer(
    const mtproto::ApiInputPeer& peer) const {
    for (std::size_t dialog_index = 0;
         dialog_index < visible_history_indices_.size(); ++dialog_index) {
        if (peers_equal(peer_for_dialog(dialog_index), peer)) {
            return dialog_index;
        }
    }
    return kNoIndex;
}

mtproto::ApiInputPeer AppController::peer_for_dialog(std::size_t dialog_index) const {
    const std::size_t history_index = history_index_for_dialog(dialog_index);
    if (history_index == kNoIndex || history_index == 0) {
        return {};
    }
    const std::size_t contact_index = history_index - 1;
    if (contact_index < contacts_.size()) {
        return contacts_[contact_index].peer;
    }
    return {};
}

bool AppController::peer_writable(const mtproto::ApiInputPeer& peer) const {
    if (peer.kind == mtproto::ApiPeerKind::Self) return true;
    const std::size_t index = canonical_index_for_peer(peer);
    return index != kNoIndex && index > 0 &&
           contacts_[index - 1].writable;
}

std::string AppController::title_for_dialog(std::size_t dialog_index) const {
    if (dialog_index < model_.dialogs.size()) {
        return model_.dialogs[dialog_index].title;
    }
    return "Telegram";
}

void AppController::handle_connection_event(const mtproto::ConnectionEvent& event) {
    if (handle_call_event(event)) return;
    if (event.type != mtproto::ConnectionEventType::RpcError && handle_sponsored_event(event)) return;
    if (event.type == mtproto::ConnectionEventType::SocketConnected ||
        event.type == mtproto::ConnectionEventType::Closed || event.type == mtproto::ConnectionEventType::Error) {
        reset_notifications(false);
    }
    if (event.type != mtproto::ConnectionEventType::RpcError && handle_notify_query_event(event)) return;

    if (event.type != mtproto::ConnectionEventType::RpcError && handle_outgoing_status_event(event)) return;
    if (handle_cloud_draft_event(event)) return;
    if (handle_message_tool_event(event)) return;
    switch (event.type) {
        case mtproto::ConnectionEventType::SocketConnected: {
            model_.connected = true;
            if (auth_mode_) {
                model_.can_compose = false;
                if (auth_resume_action_ != AuthResume::None) {
                    auth_resume_attempts_ = 0;
                    if (finish_auth_resume()) return;
                }
                if (!auth_qr_import_token_.empty()) {
                    model_.phase = AppPhase::AuthQrImporting;
                    model_.status = "Finishing QR sign-in";
                    model_.detail = "One moment";
                    std::string error;
                    if (!send_auth_request(
                            mtproto::make_auth_import_login_token(
                                auth_qr_import_token_),
                            error)) {
                        model_.phase = AppPhase::AuthQrExpired;
                        model_.status = "Could not finish QR sign-in";
                        model_.detail = "Press Y for a new code";
                    }
                    return;
                }
                if (auth_phone_submit_pending_) {
                    auth_phone_submit_pending_ = false;
                    model_.phase = AppPhase::AuthSendingCode;
                    model_.status = "Sending your code";
                    model_.detail = "Telegram is sending it now";
                    std::string error;
                    const std::vector<std::uint8_t> request =
                        mtproto::make_auth_send_code(
                            auth_phone_, session_.api_id,
                            client_config::api_hash());
                    if (!send_auth_request(request, error)) {
                        model_.phase = AppPhase::AuthPhone;
                        model_.status = "Could not send code";
                        model_.detail = friendly_auth_connection_detail(error);
                    }
                    return;
                }
                (void)request_auth_config();
                return;
            }
            next_reconnect_us_ = 0;
            reconnect_attempt_ = 0;
            next_dialog_sync_us_ = 0;
            dialog_sync_retry_attempt_ = 0;
            model_.phase = AppPhase::Connected;
            model_.status = "Connected";
            model_.detail = "Reading recent conversations";
            if (!begin_dialogs_load(true)) {
                schedule_dialog_sync_retry("connected dialog sync did not start");
            }
            update_sync_again_ = true;
            next_update_sync_us_ = 0;
            if (!begin_update_sync(false)) {
                schedule_update_sync("connected update catch-up did not start");
            }
            if (server_search_query_ready(model_.contact_filter)) {
                schedule_contact_search(model_.contact_filter);
            }
            refresh_capabilities();
            continue_pending_queue();
            return;
        }
        case mtproto::ConnectionEventType::OutgoingMessageRetried:
            if (event.value == contacts_request_id_) {
                contacts_request_id_ = event.replacement_message_id;
            }
            if (event.value == contact_search_request_id_) {
                contact_search_request_id_ = event.replacement_message_id;
            }
            if (event.value == dialogs_request_id_) {
                dialogs_request_id_ = event.replacement_message_id;
            }
            if (event.value == dialog_pin_request_id_) {
                dialog_pin_request_id_ = event.replacement_message_id;
            }
            if (event.value == top_peers_request_id_) {
                top_peers_request_id_ = event.replacement_message_id;
            }
            if (event.value == recent_stickers_request_id_) {
                recent_stickers_request_id_ = event.replacement_message_id;
            }
            if (event.value == faved_stickers_request_id_) {
                faved_stickers_request_id_ = event.replacement_message_id;
            }
            if (event.value == sticker_packs_request_id_) {
                sticker_packs_request_id_ = event.replacement_message_id;
            }
            if (event.value == custom_emoji_packs_request_id_) {
                custom_emoji_packs_request_id_ =
                    event.replacement_message_id;
            }
            if (event.value == sticker_pack_request_id_) {
                sticker_pack_request_id_ = event.replacement_message_id;
            }
            if (event.value == sticker_favorite_request_id_) {
                sticker_favorite_request_id_ = event.replacement_message_id;
            }
            if (event.value == custom_emoji_request_id_) {
                custom_emoji_request_id_ = event.replacement_message_id;
            }
            if (event.value == resolve_username_request_id_) {
                resolve_username_request_id_ = event.replacement_message_id;
            }
            if (event.value == available_reactions_request_id_) {
                available_reactions_request_id_ = event.replacement_message_id;
            }
            if (event.value == dialog_filters_request_id_) {
                dialog_filters_request_id_ = event.replacement_message_id;
            }
            if (event.value == transcribe_request_id_) {
                transcribe_request_id_ = event.replacement_message_id;
            }
            if (event.value == delete_chat_request_id_) {
                delete_chat_request_id_ = event.replacement_message_id;
            }
            if (event.value == history_request_id_) {
                history_request_id_ = event.replacement_message_id;
            }
            if (event.value == forum_topics_request_id_) {
                forum_topics_request_id_ = event.replacement_message_id;
            }
            if (event.value == topic_history_request_id_) {
                topic_history_request_id_ = event.replacement_message_id;
            }
            if (event.value == updates_request_id_) {
                updates_request_id_ = event.replacement_message_id;
            }
            if (event.value == channel_updates_request_id_) {
                channel_updates_request_id_ = event.replacement_message_id;
            }
            if (event.value == media_config_request_id_) {
                media_config_request_id_ = event.replacement_message_id;
            }
            if (event.value == media_export_request_id_) {
                media_export_request_id_ = event.replacement_message_id;
            }
            if (event.value == send_request_id_) {
                send_request_id_ = event.replacement_message_id;
            }
            if (event.value == edit_request_id_) {
                edit_request_id_ = event.replacement_message_id;
            }
            if (event.value == delete_request_id_) {
                delete_request_id_ = event.replacement_message_id;
            }
            if (event.value == reaction_request_id_) {
                reaction_request_id_ = event.replacement_message_id;
            }
            if (event.value == upload_request_id_) {
                upload_request_id_ = event.replacement_message_id;
            }
            if (event.value == read_request_id_) {
                read_request_id_ = event.replacement_message_id;
            }
            if (event.value == auth_request_id_) {
                auth_request_id_ = event.replacement_message_id;
            }
            if (event.value == logout_request_id_) {
                logout_request_id_ = event.replacement_message_id;
            }
            return;
        case mtproto::ConnectionEventType::RpcResult: {
            if (auth_mode_ && event.value == auth_request_id_ &&
                auth_request_id_ != 0) {
                handle_auth_result(event);
                return;
            }
            if (event.value == media_config_request_id_ &&
                media_config_request_id_ != 0) {
                media_config_request_id_ = 0;
                std::string error;
                std::vector<mtproto::AuthDcOption> options;
                if (!mtproto::parse_auth_dc_options(event.body, options,
                                                    error)) {
                    if (media_target_dc_id_ == session_.dc_id) {
                        media_dc_options_.clear();
                        prepare_media_transport();
                    } else {
                        fail_media_request(
                            error.empty() ? "Could not prepare the photo"
                                          : error);
                    }
                    return;
                }
                media_dc_options_ = std::move(options);
                prepare_media_transport();
                return;
            }
            if (event.value == media_export_request_id_ &&
                media_export_request_id_ != 0) {
                media_export_request_id_ = 0;
                std::string error;
                if (!mtproto::parse_auth_exported_authorization(
                        event.body, media_exported_authorization_, error)) {
                    fail_media_request(
                        error.empty() ? "Could not prepare the photo" : error);
                    return;
                }
                (void)start_media_connection(
                    MediaTransportPhase::ConnectingImport);
                return;
            }
            if (event.value == logout_request_id_ &&
                logout_request_id_ != 0) {
                logout_request_id_ = 0;
                std::string error;
                if (!mtproto::parse_auth_logged_out(event.body, error)) {
                    model_.logout_pending = false;
                    model_.status = "Could not log out";
                    model_.detail =
                        "Your account is still connected on this console";
                    refresh_capabilities();
                    return;
                }
                complete_logout();
                return;
            }
            if (event.value == updates_request_id_ &&
                updates_request_id_ != 0) {
                const UpdateSyncPhase phase = update_sync_phase_;
                std::string error;
                if (phase == UpdateSyncPhase::LoadingState) {
                    mtproto::UpdateState state;
                    if (!mtproto::parse_update_state(event.body, state, error)) {
                        updates_request_id_ = 0;
                        update_sync_phase_ = UpdateSyncPhase::Idle;
                        schedule_update_sync("update state parse failed: " +
                                             error);
                        return;
                    }
                    finish_update_state(state);
                    return;
                }
                if (phase == UpdateSyncPhase::LoadingDifference) {
                    mtproto::DifferenceResult difference;
                    if (!mtproto::parse_updates_difference(
                            event.body, difference, error)) {
                        updates_request_id_ = 0;
                        update_sync_phase_ = UpdateSyncPhase::Idle;
                        schedule_update_sync(
                            "update difference parse failed: " + error);
                        return;
                    }
                    finish_update_difference(difference);
                    return;
                }
                updates_request_id_ = 0;
                schedule_update_sync("unexpected update catch-up response");
                return;
            }
            if (event.value == channel_updates_request_id_ &&
                channel_updates_request_id_ != 0) {
                mtproto::ChannelDifferenceResult difference;
                std::string error;
                if (!mtproto::parse_channel_difference(event.body, difference,
                                                       error)) {
                    const std::int64_t channel_id =
                        active_channel_update_sync_id_;
                    channel_updates_request_id_ = 0;
                    active_channel_update_sync_id_ = 0;
                    if (channel_update_sync_retry_attempt_ <
                        std::numeric_limits<std::uint8_t>::max()) {
                        ++channel_update_sync_retry_attempt_;
                    }
                    schedule_channel_update_sync(
                        channel_id,
                        "channel difference parse failed: " + error, false);
                    return;
                }
                finish_channel_difference(difference);
                return;
            }
            if (event.value == read_request_id_ && read_request_id_ != 0) {
                finish_read_report(event.body);
                return;
            }
            if (event.value == dialog_pin_request_id_ &&
                dialog_pin_request_id_ != 0) {
                finish_dialog_pin(event.body);
                return;
            }
            if (event.value == contact_search_request_id_ &&
                contact_search_request_id_ != 0) {
                const std::string query = contact_search_in_flight_query_;
                mtproto::ContactSearchResult result;
                std::string error;
                if (!mtproto::parse_contact_search_result(
                        event.body, result, error)) {
                    fail_contact_search(error);
                    return;
                }
                finish_contact_search(result, query);
                return;
            }
            if (event.value == contacts_request_id_) {
                contacts_request_id_ = 0;
                mtproto::ContactsResult result;
                std::string error;
                if (!mtproto::parse_contacts_result(event.body, result, error)) {
                    contacts_loading_ = false;
                    set_error("Contact sync failed", error);
                    return;
                }
                finish_contacts_load(result);
                return;
            }
            if (event.value == dialogs_request_id_) {
                const bool archive = dialogs_loading_folder_id_ == 1;
                dialogs_request_id_ = 0;
                mtproto::DialogsResult result;
                std::string error;
                if (!mtproto::parse_dialogs_result(event.body, result, error)) {
                    // The inbox must come from messages.getDialogs. Falling
                    // back to the address book produces a convincing but
                    // chronologically bogus mixture of old contacts.
                    const bool loading_more = dialogs_loading_more_;
                    dialogs_loading_ = false;
                    dialogs_loading_more_ = false;
                    dialogs_loading_folder_id_ = 0;
                    dialogs_reconciliation_request_ = false;
                    model_.archive_loading = false;
                    dialogs_live_promotions_.clear();
                    dialogs_live_pin_updates_.clear();
                    dialogs_live_deletions_.clear();
                    dialogs_live_message_flags_.clear();
                    dialogs_live_hidden_peers_.clear();
                    if (refresh_open_history_after_dialogs_) {
                        refresh_open_history_after_dialogs_ = false;
                        require_dialog_reconciliation();
                    }
                    trace("dialogs parse failed: " + error);
                    if (archive) {
                        model_.phase = AppPhase::Ready;
                        model_.status = archived_dialog_peers_.empty()
                                            ? "Archive unavailable"
                                            : "Saved archive";
                        model_.detail = loading_more
                                            ? "More archived chats could not be opened"
                                            : "Couldn't update archived chats";
                        rebuild_model();
                        return;
                    }
                    if (loading_more) {
                        model_.phase = AppPhase::Ready;
                        model_.status = "Chats ready";
                        model_.detail = "More chats could not be decoded";
                        return;
                    }
                    rebuild_model();
                    schedule_dialog_sync_retry("dialog response could not be decoded");
                    return;
                }
                finish_dialogs_load(result);
                return;
            }
            if (event.value == top_peers_request_id_) {
                top_peers_request_id_ = 0;
                mtproto::TopPeersResult result;
                std::string error;
                if (!mtproto::parse_top_peers_result(event.body, result, error)) {
                    // This is an ordering hint, never a prerequisite for
                    // private chats. Keep the known-safe contacts usable.
                    complete_contacts_load(false, true);
                    return;
                }
                finish_top_peers_load(result);
                return;
            }
            if (event.value == custom_emoji_request_id_ &&
                custom_emoji_request_id_ != 0) {
                finish_custom_emoji_documents_load(event.body);
                return;
            }
            if (event.value == resolve_username_request_id_ &&
                resolve_username_request_id_ != 0) {
                finish_resolve_username(event.body);
                return;
            }
            if (event.value == available_reactions_request_id_ &&
                available_reactions_request_id_ != 0) {
                finish_available_reactions_load(event.body);
                return;
            }
            if (event.value == dialog_filters_request_id_ &&
                dialog_filters_request_id_ != 0) {
                finish_dialog_filters_load(event.body);
                return;
            }
            if (event.value == transcribe_request_id_ &&
                transcribe_request_id_ != 0) {
                finish_transcribe_audio(event.body);
                return;
            }
            if (event.value == delete_chat_request_id_ &&
                delete_chat_request_id_ != 0) {
                finish_delete_chat();
                return;
            }
            if (event.value == recent_stickers_request_id_ &&
                recent_stickers_request_id_ != 0) {
                recent_stickers_request_id_ = 0;
                recent_stickers_loading_ = false;
                mtproto::RecentStickersResult result;
                std::string error;
                if (!mtproto::parse_recent_stickers_result(event.body, result,
                                                           error)) {
                    trace("recent stickers parse failed: " + error);
                    if (recent_stickers_.empty()) {
                        model_.status = "Stickers unavailable";
                        model_.detail = "Try again after reconnecting";
                    }
                    rebuild_model();
                    return;
                }
                if (!result.not_modified) {
                    recent_stickers_ = std::move(result.stickers);
                    recent_stickers_hash_ = result.hash;
                }
                model_.status = recent_stickers_.empty() ? "No recent stickers"
                                                          : "Stickers ready";
                model_.detail = recent_stickers_.empty()
                                    ? "Send one in Telegram, then try again"
                                    : "Choose one to send";
                rebuild_model();
                return;
            }
            if (event.value == faved_stickers_request_id_ &&
                faved_stickers_request_id_ != 0) {
                faved_stickers_request_id_ = 0;
                faved_stickers_loading_ = false;
                mtproto::FavedStickersResult result;
                std::string error;
                if (!mtproto::parse_faved_stickers_result(event.body, result,
                                                          error)) {
                    trace("favorite stickers parse failed: " + error);
                    if (faved_stickers_.empty()) {
                        model_.status = "Favorites unavailable";
                        model_.detail = "Try again after reconnecting";
                    }
                    rebuild_model();
                    return;
                }
                if (!result.not_modified) {
                    faved_stickers_ = std::move(result.stickers);
                    faved_stickers_hash_ = result.hash;
                }
                model_.status = faved_stickers_.empty()
                                    ? "No favorite stickers"
                                    : "Favorites ready";
                model_.detail = faved_stickers_.empty()
                                    ? "Save a sticker, then open this again"
                                    : "Choose one to send";
                rebuild_model();
                return;
            }
            if (event.value == sticker_packs_request_id_ &&
                sticker_packs_request_id_ != 0) {
                sticker_packs_request_id_ = 0;
                sticker_packs_loading_ = false;
                mtproto::AllStickersResult result;
                std::string error;
                if (!mtproto::parse_all_stickers_result(event.body, result,
                                                        error)) {
                    trace("sticker packs parse failed: " + error);
                    if (installed_sticker_packs_.empty()) {
                        model_.status = "Sticker packs unavailable";
                        model_.detail = "Try again after reconnecting";
                    }
                    rebuild_model();
                    return;
                }
                if (!result.not_modified) {
                    result.sets.erase(
                        std::remove_if(
                            result.sets.begin(), result.sets.end(),
                            [](const mtproto::ApiStickerSet& set) {
                                return set.emojis;
                            }),
                        result.sets.end());
                    installed_sticker_packs_ = std::move(result.sets);
                    installed_sticker_packs_hash_ = result.hash;
                }
                model_.status = installed_sticker_packs_.empty()
                                    ? "No sticker packs"
                                    : "Sticker packs ready";
                model_.detail = installed_sticker_packs_.empty()
                                    ? "Install a pack in Telegram, then try again"
                                    : "Choose one to open";
                rebuild_model();
                return;
            }
            if (event.value == custom_emoji_packs_request_id_ &&
                custom_emoji_packs_request_id_ != 0) {
                custom_emoji_packs_request_id_ = 0;
                custom_emoji_packs_loading_ = false;
                mtproto::AllStickersResult result;
                std::string error;
                if (!mtproto::parse_all_stickers_result(event.body, result,
                                                        error)) {
                    trace("custom emoji packs parse failed: " + error);
                    if (installed_custom_emoji_packs_.empty()) {
                        model_.status = "Emoji packs unavailable";
                        model_.detail = "Try again after reconnecting";
                    }
                    rebuild_model();
                    return;
                }
                if (!result.not_modified) {
                    result.sets.erase(
                        std::remove_if(
                            result.sets.begin(), result.sets.end(),
                            [](const mtproto::ApiStickerSet& set) {
                                return !set.emojis;
                            }),
                        result.sets.end());
                    installed_custom_emoji_packs_ = std::move(result.sets);
                    installed_custom_emoji_packs_hash_ = result.hash;
                }
                model_.status = installed_custom_emoji_packs_.empty()
                                    ? "No emoji packs"
                                    : "Emoji packs ready";
                model_.detail = installed_custom_emoji_packs_.empty()
                                    ? "Emoji from this chat are still available"
                                    : "Choose one to open";
                rebuild_model();
                return;
            }
            if (event.value == sticker_pack_request_id_ &&
                sticker_pack_request_id_ != 0) {
                sticker_pack_request_id_ = 0;
                opened_sticker_pack_loading_ = false;
                mtproto::StickerSetResult result;
                std::string error;
                if (!mtproto::parse_sticker_set_result(
                        event.body, result, error,
                        opened_sticker_pack_custom_emoji_)) {
                    trace(std::string(opened_sticker_pack_custom_emoji_
                                          ? "custom emoji"
                                          : "sticker") +
                          " pack parse failed: " + error);
                    model_.status = opened_sticker_pack_custom_emoji_
                                        ? "Emoji pack unavailable"
                                        : "Sticker pack unavailable";
                    model_.detail = opened_sticker_pack_stickers_.empty()
                                        ? "Try again after reconnecting"
                                        : "Showing the saved pack";
                    if (!maybe_begin_queued_sticker_pack_load()) {
                        rebuild_model();
                    }
                    return;
                }
                if (!result.not_modified) {
                    if (!result.set.usable() ||
                        (opened_sticker_pack_.id != 0 &&
                         result.set.id != opened_sticker_pack_.id) ||
                        result.set.emojis !=
                            opened_sticker_pack_custom_emoji_) {
                        trace("sticker pack response did not match request");
                        model_.status = opened_sticker_pack_custom_emoji_
                                            ? "Emoji pack unavailable"
                                            : "Sticker pack unavailable";
                        model_.detail = "Telegram returned a different pack";
                        if (!maybe_begin_queued_sticker_pack_load()) {
                            rebuild_model();
                        }
                        return;
                    }
                    opened_sticker_pack_ = std::move(result.set);
                    opened_sticker_pack_stickers_ = std::move(result.stickers);
                }
                model_.status = opened_sticker_pack_stickers_.empty()
                                    ? (opened_sticker_pack_custom_emoji_
                                           ? "No usable emoji"
                                           : "No usable stickers")
                                    : (opened_sticker_pack_custom_emoji_
                                           ? "Emoji pack ready"
                                           : "Sticker pack ready");
                model_.detail = opened_sticker_pack_stickers_.empty()
                                    ? (opened_sticker_pack_custom_emoji_
                                           ? "This pack has no supported emoji yet"
                                           : "This pack has no supported stickers yet")
                                    : (opened_sticker_pack_custom_emoji_
                                           ? "Choose one to insert"
                                           : "Choose one to send");
                if (!maybe_begin_queued_sticker_pack_load()) {
                    rebuild_model();
                }
                return;
            }
            if (event.value == sticker_favorite_request_id_ &&
                sticker_favorite_request_id_ != 0) {
                sticker_favorite_request_id_ = 0;
                bool accepted = false;
                std::string error;
                if (!mtproto::parse_bool_result(event.body, accepted, error) ||
                    !accepted) {
                    trace("favorite sticker rejected: " + error);
                    model_.status = "Favorite not changed";
                    model_.detail = error.empty()
                                        ? "Telegram did not accept this change"
                                        : error;
                    rebuild_model();
                    return;
                }
                // A mutating request invalidates the hash even if an update
                // races on another session. Refresh only this picker list;
                // never turn an ordinary inbox poll into sticker traffic.
                faved_stickers_hash_ = 0;
                if (!begin_faved_stickers_load(false)) {
                    model_.status = "Favorites updated";
                    model_.detail = "Open Favorites to refresh the list";
                    rebuild_model();
                }
                return;
            }
            if (event.value == edit_request_id_ && edit_request_id_ != 0) {
                finish_confirmed_edit(event.body);
                return;
            }
            if (event.value == delete_request_id_ &&
                delete_request_id_ != 0) {
                finish_confirmed_delete(event.body);
                return;
            }
            if (event.value == reaction_request_id_ &&
                reaction_request_id_ != 0) {
                finish_confirmed_reaction(event.body);
                return;
            }
            if (event.value == forum_topics_request_id_ &&
                forum_topics_request_id_ != 0) {
                mtproto::ForumTopicsResult result;
                std::string error;
                if (!mtproto::parse_forum_topics_result(event.body, result,
                                                        error)) {
                    fail_forum_topics_load(error);
                    return;
                }
                finish_forum_topics_load(result);
                return;
            }
            if (event.value == topic_history_request_id_ &&
                topic_history_request_id_ != 0) {
                topic_history_request_id_ = 0;
                mtproto::HistoryResult result;
                std::string error;
                if (!mtproto::parse_history_result(event.body, result, error)) {
                    finish_forum_topic_history_load(
                        "Topic unavailable", error, false, false);
                    return;
                }
                merge_forum_topic_history_page(result);
                return;
            }
            if (event.value == history_request_id_) {
                history_request_id_ = 0;
                mtproto::HistoryResult result;
                std::string error;
                if (!mtproto::parse_history_result(event.body, result, error)) {
                    finish_history_load("History unavailable", error, false,
                                        false);
                    return;
                }
                merge_history_page(result);
                return;
            }
            if (event.value == upload_request_id_ &&
                upload_request_id_ != 0) {
                finish_upload_part(event.body);
                return;
            }
            if (event.value == send_request_id_) {
                send_request_id_ = 0;
                const PendingSend sent = pending_send_;
                const mtproto::ApiInputPeer peer = sent.peer;
                // sendMessage answers with Updates. Applying them directly
                // shows the confirmed message without another history read,
                // but only updateMessageID for this random_id or the direct
                // updateShortSentMessage response proves delivery. A matching
                // message can have come from another logged-in device.
                mtproto::UpdatesResult confirmation;
                std::string parse_error;
                bool applied = false;
                const bool parsed =
                    mtproto::parse_updates(event.body, confirmation, parse_error);
                trace("send result " + constructor_of(event.body) +
                      (parsed ? " parsed, updates=" +
                                    std::to_string(confirmation.updates.size()) +
                                    (confirmation.sent_confirmation ? " (short sent)" : "")
                              : " parse failed: " + parse_error));
                mtproto::SendConfirmationResult receipt;
                if (parsed && sent.active) {
                    const mtproto::ApiMediaKind expected_media =
                        sent.is_forward
                            ? sent.forward_media_kind
                            : (sent.media_kind == MediaKind::Photo
                                   ? mtproto::ApiMediaKind::Photo
                                   : (sent.media_kind == MediaKind::File
                                          ? mtproto::ApiMediaKind::File
                                          : (sent.media_kind == MediaKind::Voice
                                                 ? mtproto::ApiMediaKind::Voice
                                                 : (sent.has_remote_sticker()
                                                        ? mtproto::ApiMediaKind::Sticker
                                                        : mtproto::ApiMediaKind::None))));
                    receipt = mtproto::match_send_confirmation(
                        confirmation, sent.random_id,
                        peer_ref_for(sent.peer), sent.text, expected_media);
                    if (receipt.confirmed && sent.topic_id > 0) {
                        // New topic messages are routed by reply_to_msg_id;
                        // Telegram normally omits top_msg_id when that target
                        // is the topic root (and always omits it for General).
                        // Bind the causally matched receipt back to the durable
                        // route before generic update application sees it.
                        receipt.message.topic_id = sent.topic_id;
                        for (mtproto::ApiUpdate& update :
                             confirmation.updates) {
                            if (update.kind ==
                                    mtproto::ApiUpdateKind::NewMessage &&
                                update.message.id == receipt.message.id) {
                                update.message.topic_id = sent.topic_id;
                            }
                        }
                    }
                    // updateMessageID is enough to confirm a forward, but
                    // Telegram may omit the Message/FwdHeader payload in the
                    // same Updates container. Preserve the semantic marker
                    // on the temporary text entry until history reconciles.
                    if (receipt.confirmed && sent.is_forward) {
                        receipt.message.forwarded = true;
                    }
                }
                if (parsed) {
                    applied = apply_updates(confirmation);
                }
                if (parsed && sent.active) {
                    if (receipt.confirmed && receipt.payload_complete) {
                        trace("  delivery confirmed as message id=" +
                              std::to_string(receipt.message.id));
                        applied = apply_new_message(receipt.message) || applied;
                    }
                }
                if (receipt.confirmed) {
                    const bool needs_payload_refresh =
                        (sent.has_attachment() || sent.has_remote_sticker() ||
                         (sent.is_forward &&
                          sent.forward_media_kind != mtproto::ApiMediaKind::None)) &&
                        !receipt.payload_complete;
                    // Keep the confirmed item at the queue head until after
                    // its update is applied. Otherwise an identical next
                    // message could be mistaken for this acknowledgement.
                    (void)clear_pending_send(true);
                    model_.status = sent.is_forward ? "Message forwarded"
                                                    : "Message sent";
                    model_.detail = pending_send_commit_pending_
                                        ? "Delivered; retrying the SD queue save"
                                        : needs_payload_refresh
                                        ? "Refreshing the forwarded media"
                                        : "Delivered";
                    rebuild_model();
                    if (applied) {
                        std::string cache_error;
                        if (!save_dialog_cache(cache_error)) {
                            trace("could not persist confirmed send: " +
                                  cache_error);
                        }
                    }
                    if (needs_payload_refresh) {
                        const bool topic_send = sent.topic_id > 0;
                        const bool still_open = model_.chat_open &&
                            (topic_send
                                 ? (model_.forum_open &&
                                    active_topic_id_ == sent.topic_id &&
                                    peers_equal(active_forum_peer_, peer))
                                 : (!model_.forum_open &&
                                    history_index_for_dialog(
                                        model_.selected_dialog) != kNoIndex &&
                                    peers_equal(peer_for_dialog(
                                                    model_.selected_dialog),
                                                peer)));
                        if (still_open) {
                            if (topic_send) {
                                if (!topic_history_loading_) {
                                    (void)begin_forum_topic_history_load(
                                        model_.selected_forum_topic);
                                }
                            } else if (history_loading_) {
                                history_refresh_wanted_ = true;
                            } else {
                                (void)begin_history_load(
                                    model_.selected_dialog, false);
                            }
                        }
                    }
                    continue_pending_queue();
                    return;
                }

                // A syntactically valid RPC result is not automatically a
                // delivery receipt. Preserve the exact random_id on SD and
                // keep it available for an explicit same-random_id retry.
                mark_pending_send(MessageState::Unknown,
                                  "Delivery not confirmed");
                model_.status = "Checking delivery";
                model_.detail = "Refreshing the conversation";
                const bool topic_send = sent.topic_id > 0;
                const bool still_open = model_.chat_open &&
                    (topic_send
                         ? (model_.forum_open &&
                            active_topic_id_ == sent.topic_id &&
                            peers_equal(active_forum_peer_, peer))
                         : (!model_.forum_open &&
                            history_index_for_dialog(
                                model_.selected_dialog) != kNoIndex &&
                            peers_equal(peer_for_dialog(
                                            model_.selected_dialog), peer)));
                if (!still_open) {
                    return;
                }
                if (topic_send) {
                    if (!topic_history_loading_) {
                        (void)begin_forum_topic_history_load(
                            model_.selected_forum_topic);
                    }
                    return;
                }
                if (history_loading_) {
                    history_refresh_wanted_ = true;
                    return;
                }
                (void)begin_history_load(model_.selected_dialog, false);
                return;
            }
            return;
        }
        case mtproto::ConnectionEventType::RpcError: {
            if (auth_mode_ && event.value == auth_request_id_ &&
                auth_request_id_ != 0) {
                handle_auth_error(event);
                return;
            }
            if (!auth_mode_ && is_rejected_session(event.detail)) {
                enter_session_revoked();
                return;
            }
            if (event.value == media_config_request_id_ &&
                media_config_request_id_ != 0) {
                media_config_request_id_ = 0;
                if (media_target_dc_id_ == session_.dc_id) {
                    media_dc_options_.clear();
                    prepare_media_transport();
                } else {
                    fail_media_request(event.detail.empty()
                                           ? "Could not prepare the photo"
                                           : event.detail);
                }
                return;
            }
            if (event.value == media_export_request_id_ &&
                media_export_request_id_ != 0) {
                media_export_request_id_ = 0;
                fail_media_request(event.detail.empty()
                                       ? "Could not prepare the photo"
                                       : event.detail);
                return;
            }
            std::string detail = event.detail.empty()
                                     ? "Telegram rejected the request"
                                     : event.detail;
            const std::int32_t flood_seconds =
                parse_flood_wait_seconds(event.detail);
            if (flood_seconds > 0) {
                flood_wait_until_us_ = platform::unix_time_microseconds() +
                                       static_cast<std::int64_t>(flood_seconds) *
                                           1000000LL;
                std::string flood_error;
                if (!save_flood_wait(flood_wait_path_, flood_wait_until_us_,
                                     flood_error)) {
                    trace("could not persist flood-wait state: " + flood_error);
                }
                detail = "Telegram asks to wait " +
                         std::to_string(flood_seconds) + " s";
            }
            if (handle_sponsored_event(event)) return;
            if (handle_notify_query_event(event)) return;
            if (handle_outgoing_status_event(event)) return;
            if (event.value == logout_request_id_ &&
                logout_request_id_ != 0) {
                logout_request_id_ = 0;
                model_.logout_pending = false;
                model_.status = "Could not log out";
                model_.detail = detail;
                refresh_capabilities();
            } else if (event.value == updates_request_id_) {
                updates_request_id_ = 0;
                update_sync_phase_ = UpdateSyncPhase::Idle;
                schedule_update_sync("update catch-up failed: " + detail);
            } else if (event.value == channel_updates_request_id_ &&
                       channel_updates_request_id_ != 0) {
                const std::int64_t channel_id =
                    active_channel_update_sync_id_;
                channel_updates_request_id_ = 0;
                active_channel_update_sync_id_ = 0;
                if (channel_update_sync_retry_attempt_ <
                    std::numeric_limits<std::uint8_t>::max()) {
                    ++channel_update_sync_retry_attempt_;
                }
                schedule_channel_update_sync(
                    channel_id, "channel catch-up failed: " + detail,
                    false);
            } else if (event.value == contacts_request_id_) {
                contacts_request_id_ = 0;
                contacts_loading_ = false;
                if (contacts_.empty()) {
                    set_error("Contact sync failed", detail);
                    return;
                }
                // The conversations from dialogs stay usable; only the
                // address-book search is degraded until the next attempt.
                complete_contacts_load(!recent_dialog_peers_.empty(), false);
                model_.detail = "Address book unavailable: " + detail;
            } else if (event.value == contact_search_request_id_ &&
                       contact_search_request_id_ != 0) {
                fail_contact_search(detail);
            } else if (event.value == dialogs_request_id_) {
                const bool archive = dialogs_loading_folder_id_ == 1;
                const bool loading_more = dialogs_loading_more_;
                dialogs_request_id_ = 0;
                dialogs_loading_ = false;
                dialogs_loading_more_ = false;
                dialogs_loading_folder_id_ = 0;
                dialogs_reconciliation_request_ = false;
                model_.archive_loading = false;
                dialogs_live_promotions_.clear();
                dialogs_live_pin_updates_.clear();
                dialogs_live_deletions_.clear();
                dialogs_live_message_flags_.clear();
                dialogs_live_hidden_peers_.clear();
                if (refresh_open_history_after_dialogs_) {
                    refresh_open_history_after_dialogs_ = false;
                    require_dialog_reconciliation();
                }
                if (archive) {
                    model_.phase = AppPhase::Ready;
                    model_.status = archived_dialog_peers_.empty()
                                        ? "Archive unavailable"
                                        : "Saved archive";
                    model_.detail = loading_more
                                        ? "More archived chats are unavailable"
                                        : "Couldn't update archived chats";
                    rebuild_model();
                    return;
                }
                if (loading_more) {
                    model_.phase = AppPhase::Ready;
                    model_.status = "Chats ready";
                    model_.detail = "More chats unavailable: " + detail;
                    return;
                }
                rebuild_model();
                schedule_dialog_sync_retry("dialog request failed: " + detail);
            } else if (event.value == dialog_pin_request_id_ &&
                       dialog_pin_request_id_ != 0) {
                dialog_pin_request_id_ = 0;
                pending_dialog_pin_ = {};
                trace("dialog pin request rejected: " + detail);
                model_.status = detail.find("PINNED_DIALOGS_TOO_MUCH") !=
                                        std::string::npos
                                    ? "Pin limit reached"
                                    : "Chat pin not changed";
                model_.detail = detail.find("PINNED_DIALOGS_TOO_MUCH") !=
                                        std::string::npos
                                    ? "Unpin another chat first"
                                    : "Try again later";
                rebuild_model();
            } else if (event.value == top_peers_request_id_) {
                top_peers_request_id_ = 0;
                complete_contacts_load(false, true);
            } else if (event.value == resolve_username_request_id_ &&
                       resolve_username_request_id_ != 0) {
                // USERNAME_NOT_OCCUPIED and friends arrive here. The sentence
                // is the answer, and it belongs with the name that was asked.
                resolve_username_request_id_ = 0;
                model_.resolved_username = resolve_username_pending_;
                resolve_username_pending_.clear();
                model_.resolved_dialog_id = 0;
                model_.resolved_error = detail.empty() ? "Name not found"
                                                       : detail;
                model_.resolved_pending = false;
                ++model_.resolved_serial;
                rebuild_model();
            } else if (event.value == available_reactions_request_id_ &&
                       available_reactions_request_id_ != 0) {
                available_reactions_request_id_ = 0;
                trace("available reactions request rejected: " + detail);
            } else if (event.value == dialog_filters_request_id_ &&
                       dialog_filters_request_id_ != 0) {
                dialog_filters_request_id_ = 0;
                trace("dialog filters request rejected: " + detail);
            } else if (event.value == delete_chat_request_id_ &&
                       delete_chat_request_id_ != 0) {
                delete_chat_request_id_ = 0;
                model_.status = "Chat not deleted";
                model_.detail = detail.empty() ? "Telegram refused" : detail;
                rebuild_model();
            } else if (event.value == transcribe_request_id_ &&
                       transcribe_request_id_ != 0) {
                // For an account without Premium this is the ordinary answer,
                // not a fault: Telegram says so in words and the words are
                // what the reader needs. TRANSCRIPTION_FAILED arrives here too.
                transcribe_request_id_ = 0;
                model_.transcription_message_id = transcribe_pending_message_;
                transcribe_pending_message_ = 0;
                model_.transcription_pending = false;
                model_.transcription_text.clear();
                model_.transcription_error =
                    detail.empty() ? "Telegram would not transcribe this"
                                   : detail;
                ++model_.transcription_serial;
                model_.status = "No transcription";
                model_.detail = model_.transcription_error;
                rebuild_model();
            } else if (event.value == custom_emoji_request_id_ &&
                       custom_emoji_request_id_ != 0) {
                fail_custom_emoji_documents_load(detail);
            } else if (event.value == recent_stickers_request_id_ &&
                       recent_stickers_request_id_ != 0) {
                recent_stickers_request_id_ = 0;
                recent_stickers_loading_ = false;
                trace("recent stickers request rejected: " + detail);
                if (recent_stickers_.empty()) {
                    model_.status = "Stickers unavailable";
                    model_.detail = "Try again after reconnecting";
                } else {
                    model_.status = "Using saved stickers";
                    model_.detail = "Couldn't refresh them just now";
                }
                rebuild_model();
            } else if (event.value == faved_stickers_request_id_ &&
                       faved_stickers_request_id_ != 0) {
                faved_stickers_request_id_ = 0;
                faved_stickers_loading_ = false;
                trace("favorite stickers request rejected: " + detail);
                if (faved_stickers_.empty()) {
                    model_.status = "Favorites unavailable";
                    model_.detail = "Try again after reconnecting";
                } else {
                    model_.status = "Using saved favorites";
                    model_.detail = "Couldn't refresh them just now";
                }
                rebuild_model();
            } else if (event.value == sticker_packs_request_id_ &&
                       sticker_packs_request_id_ != 0) {
                sticker_packs_request_id_ = 0;
                sticker_packs_loading_ = false;
                trace("sticker packs request rejected: " + detail);
                if (installed_sticker_packs_.empty()) {
                    model_.status = "Sticker packs unavailable";
                    model_.detail = "Try again after reconnecting";
                } else {
                    model_.status = "Using saved sticker packs";
                    model_.detail = "Couldn't refresh them just now";
                }
                rebuild_model();
            } else if (event.value == custom_emoji_packs_request_id_ &&
                       custom_emoji_packs_request_id_ != 0) {
                custom_emoji_packs_request_id_ = 0;
                custom_emoji_packs_loading_ = false;
                trace("custom emoji packs request rejected: " + detail);
                if (installed_custom_emoji_packs_.empty()) {
                    model_.status = "Emoji packs unavailable";
                    model_.detail = "Emoji from this chat are still available";
                } else {
                    model_.status = "Using saved emoji packs";
                    model_.detail = "Couldn't refresh them just now";
                }
                rebuild_model();
            } else if (event.value == sticker_pack_request_id_ &&
                       sticker_pack_request_id_ != 0) {
                sticker_pack_request_id_ = 0;
                opened_sticker_pack_loading_ = false;
                trace(std::string(opened_sticker_pack_custom_emoji_
                                      ? "custom emoji"
                                      : "sticker") +
                      " pack request rejected: " + detail);
                if (opened_sticker_pack_stickers_.empty()) {
                    model_.status = opened_sticker_pack_custom_emoji_
                                        ? "Emoji pack unavailable"
                                        : "Sticker pack unavailable";
                    model_.detail = detail.empty() ? "Try again later" : detail;
                } else {
                    model_.status = opened_sticker_pack_custom_emoji_
                                        ? "Using saved emoji pack"
                                        : "Using saved sticker pack";
                    model_.detail = "Couldn't refresh it just now";
                }
                if (!maybe_begin_queued_sticker_pack_load()) {
                    rebuild_model();
                }
            } else if (event.value == sticker_favorite_request_id_ &&
                       sticker_favorite_request_id_ != 0) {
                sticker_favorite_request_id_ = 0;
                trace("favorite sticker request rejected: " + detail);
                model_.status = "Favorite not changed";
                model_.detail = detail.empty() ? "Try again later" : detail;
                rebuild_model();
            } else if (event.value == forum_topics_request_id_ &&
                       forum_topics_request_id_ != 0) {
                fail_forum_topics_load(detail);
            } else if (event.value == topic_history_request_id_ &&
                       topic_history_request_id_ != 0) {
                finish_forum_topic_history_load(
                    "Topic unavailable", detail, false, false);
            } else if (event.value == history_request_id_) {
                finish_history_load("History unavailable", detail, false,
                                    false);
            } else if (event.value == edit_request_id_ &&
                       edit_request_id_ != 0) {
                edit_request_id_ = 0;
                pending_confirmed_edit_ = {};
                model_.confirmed_edit_pending = false;
                model_.status = "Message wasn't edited";
                model_.detail = detail;
            } else if (event.value == delete_request_id_ &&
                       delete_request_id_ != 0) {
                delete_request_id_ = 0;
                pending_confirmed_delete_ = {};
                model_.status = "Message wasn't deleted";
                model_.detail = detail;
            } else if (event.value == reaction_request_id_ &&
                       reaction_request_id_ != 0) {
                reaction_request_id_ = 0;
                pending_confirmed_reaction_ = {};
                model_.status = "Reaction wasn't sent";
                model_.detail = detail.empty() ? "Try again later" : detail;
            } else if (event.value == upload_request_id_ &&
                       upload_request_id_ != 0) {
                upload_request_id_ = 0;
                mark_pending_send(MessageState::Failed, detail);
                finish_send_failure(detail);
            } else if (event.value == send_request_id_) {
                send_request_id_ = 0;
                mark_pending_send(MessageState::Failed, detail);
                finish_send_failure(detail);
            } else if (event.value == read_request_id_ &&
                       read_request_id_ != 0) {
                fail_read_report(detail);
            }
            return;
        }
        case mtproto::ConnectionEventType::Error:
            if (auth_mode_) {
                if (resume_auth_connection(event.detail)) return;
                const bool qr_login = auth_flow_qr_ ||
                                      is_qr_auth_phase(model_.phase);
                auth_mode_ = false;
                auth_request_id_ = 0;
                auth_phone_submit_pending_ = false;
                drain_runtime_checkpoints();
                drain_cache_writer();
    session_ = {};
                model_.connected = false;
                model_.can_compose = false;
                model_.phase = qr_login ? AppPhase::AuthQrExpired
                                        : AppPhase::AuthPhone;
                model_.status = "Login connection lost";
                model_.detail = qr_login
                                    ? "Getting a new code"
                                    : "Telegram connection lost. Press Y to try again";
                if (qr_login) auth_qr_auto_refresh_us_ =
                    platform::monotonic_time_microseconds() + 2000000LL;
                return;
            }
            if (event.error_code == 17 && recover_from_clock_skew()) {
                return;
            }
            [[fallthrough]];
        case mtproto::ConnectionEventType::Closed:
            if (auth_mode_) {
                if (resume_auth_connection(event.detail)) return;
                const bool qr_login = auth_flow_qr_ ||
                                      is_qr_auth_phase(model_.phase);
                auth_mode_ = false;
                auth_request_id_ = 0;
                auth_phone_submit_pending_ = false;
                drain_runtime_checkpoints();
                drain_cache_writer();
    session_ = {};
                model_.connected = false;
                model_.can_compose = false;
                model_.phase = qr_login ? AppPhase::AuthQrExpired
                                        : AppPhase::AuthPhone;
                model_.status = "Login connection lost";
                model_.detail = qr_login
                                    ? "Getting a new code"
                                    : "Telegram connection lost. Press Y to try again";
                if (qr_login) auth_qr_auto_refresh_us_ =
                    platform::monotonic_time_microseconds() + 2000000LL;
                return;
            }
            if (upload_request_id_ != 0 && pending_send_.active) {
                // The part may have landed, but repeating the same
                // file_id/index is safe and does not create a duplicate.
                upload_request_id_ = 0;
                mark_pending_send(MessageState::Queued,
                                  "Upload will continue after reconnecting");
            } else if (send_request_id_ != 0) {
                // The socket died before Telegram answered. The message may
                // or may not have been delivered; a retry reuses the same
                // random_id so Telegram deduplicates it either way.
                send_request_id_ = 0;
                mark_pending_send(MessageState::Unknown,
                                  "Delivery not confirmed");
            }
            if (edit_request_id_ != 0) {
                const mtproto::ApiInputPeer peer = pending_confirmed_edit_.peer;
                edit_request_id_ = 0;
                pending_confirmed_edit_ = {};
                model_.confirmed_edit_pending = false;
                model_.status = "Could not confirm edit";
                model_.detail = "Refreshing after reconnecting";
                refresh_after_confirmed_mutation(
                    peer, "connection closed during message edit");
            }
            if (delete_request_id_ != 0) {
                const mtproto::ApiInputPeer peer = pending_confirmed_delete_.peer;
                delete_request_id_ = 0;
                pending_confirmed_delete_ = {};
                model_.status = "Could not confirm deletion";
                model_.detail = "Refreshing after reconnecting";
                refresh_after_confirmed_mutation(
                    peer, "connection closed during message deletion");
            }
            if (reaction_request_id_ != 0) {
                const mtproto::ApiInputPeer peer =
                    pending_confirmed_reaction_.peer;
                reaction_request_id_ = 0;
                pending_confirmed_reaction_ = {};
                model_.status = "Could not confirm reaction";
                model_.detail = "Refreshing after reconnecting";
                refresh_after_confirmed_mutation(
                    peer, "connection closed during message reaction");
            }
            if (custom_emoji_request_id_ != 0) {
                // The document request is a pure presentation enhancement.
                // Drop its in-flight marker on this socket and let the next
                // healthy connection resolve the original text again.
                custom_emoji_request_id_ = 0;
                pending_custom_emoji_ids_.clear();
                custom_emoji_loading_ = false;
            }
            if (dialog_pin_request_id_ != 0 || pending_dialog_pin_.active) {
                if (pending_dialog_pin_.folder_id == 1) {
                    archive_refresh_wanted_ = true;
                } else {
                    require_dialog_reconciliation();
                }
                dialog_pin_request_id_ = 0;
                pending_dialog_pin_ = {};
                model_.status = "Could not confirm pin";
                model_.detail = "Refreshing after reconnecting";
            }
            requeue_active_read_report(true);
            if (logout_request_id_ != 0) {
                logout_request_id_ = 0;
                model_.logout_pending = false;
            }
            if (active_channel_update_sync_id_ > 0 &&
                std::find(pending_channel_update_sync_.begin(),
                          pending_channel_update_sync_.end(),
                          active_channel_update_sync_id_) ==
                    pending_channel_update_sync_.end()) {
                pending_channel_update_sync_.insert(
                    pending_channel_update_sync_.begin(),
                    active_channel_update_sync_id_);
            }
            channel_updates_request_id_ = 0;
            active_channel_update_sync_id_ = 0;
            next_channel_update_sync_us_ = 0;
            dialogs_request_id_ = 0;
            dialogs_loading_ = false;
            dialogs_loading_more_ = false;
            dialogs_loading_folder_id_ = 0;
            dialogs_reconciliation_request_ = false;
            model_.archive_loading = false;
            if (model_.archive_open) archive_refresh_wanted_ = true;
            dialogs_live_promotions_.clear();
            dialogs_live_pin_updates_.clear();
            dialogs_live_deletions_.clear();
            dialogs_live_message_flags_.clear();
            dialogs_live_hidden_peers_.clear();
            forum_topics_request_id_ = 0;
            forum_topics_loading_ = false;
            forum_topics_loading_more_ = false;
            forum_topics_loading_peer_ = {};
            topic_history_request_id_ = 0;
            topic_history_loading_ = false;
            topic_history_loading_peer_ = {};
            topic_history_loading_id_ = 0;
            topic_history_prepend_ = false;
            topic_history_requires_single_record_ = false;
            pending_topic_history_.clear();
            media_request_id_ = 0;
            cancel_media_completion(true);
    pending_media_ = {};
            reset_media_transport(true);
            // The pin RPC belongs to the closed transport. Rebuild once after
            // clearing it so the row no longer looks busy while reconnecting.
            rebuild_model();
            schedule_reconnect(event.detail.empty() ? "transport closed"
                                                    : event.detail);
            // Transport errors are unauthenticated framing signals. They may
            // guide retry/UI, but cannot revoke or erase an authenticated key.
            if (event.type == mtproto::ConnectionEventType::Error) {
                if (event.error_code == -404) {
                    model_.status = "Telegram did not accept the session";
                    model_.detail = "Retry the connection. If this repeats, sign in again";
                } else if (event.error_code == -429 || event.error_code == -444) {
                    next_reconnect_us_ = std::max<std::int64_t>(next_reconnect_us_,
                        platform::unix_time_microseconds() + 60000000);
                    model_.status = event.error_code == -429 ? "Telegram connection limit"
                                                             : "Telegram refused this connection";
                    model_.detail = event.error_code == -429 ? "Waiting a minute before retrying"
                        : "Retrying in a minute. Check the network if this continues";
                }
            }
            return;
        case mtproto::ConnectionEventType::IncomingMessage: {
            mtproto::UpdatesResult updates;
            std::string parse_error;
            const bool parsed = mtproto::parse_updates(event.body, updates, parse_error);
            std::string kinds;
            for (const mtproto::ApiUpdate& update : updates.updates) {
                kinds += " " + std::to_string(static_cast<int>(update.kind));
                if (update.kind == mtproto::ApiUpdateKind::NewMessage) {
                    kinds += "(id=" + std::to_string(update.message.id) +
                             ",peer=" + std::to_string(update.message.peer.id) + ")";
                }
            }
            trace("incoming " + constructor_of(event.body) +
                  (parsed ? " parsed kinds:" + kinds : " parse failed: " + parse_error));
            if (parsed) {
                apply_call_updates(event.body, updates);
                if (auth_mode_ && updates.login_token_changed &&
                    is_qr_auth_phase(model_.phase)) {
                    (void)request_login_qr();
                    return;
                }
                live_notice_context_ = !auth_mode_;
                apply_updates(updates);
                live_notice_context_ = false;
            } else if (event.body.size() >= 4 &&
                       mtproto::is_updates_constructor(
                           static_cast<std::uint32_t>(event.body[0]) |
                           (static_cast<std::uint32_t>(event.body[1]) << 8) |
                           (static_cast<std::uint32_t>(event.body[2]) << 16) |
                           (static_cast<std::uint32_t>(event.body[3]) << 24))) {
                // An update this build cannot decode still means something
                // changed; catch up both the cursor and visible dialog truth
                // instead of guessing or accepting a later baseline.
                require_dialog_reconciliation();
                schedule_update_sync("incoming update could not be decoded");
            }
            return;
        }
        case mtproto::ConnectionEventType::Pong:
        case mtproto::ConnectionEventType::ServerSaltUpdated:
            return;
    }
}

bool AppController::flood_wait_active() {
    if (flood_wait_until_us_ == 0) {
        return false;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    if (now >= flood_wait_until_us_) {
        flood_wait_until_us_ = 0;
        std::string error;
        if (!save_flood_wait(flood_wait_path_, 0, error)) {
            trace("could not clear flood-wait state: " + error);
        }
        return false;
    }
    const std::int64_t remaining_seconds =
        (flood_wait_until_us_ - now + 999999LL) / 1000000LL;
    set_error("Telegram asks to wait",
              "Retry in " + std::to_string(remaining_seconds) + " s");
    return true;
}

mtproto::ApiPeerRef AppController::peer_ref_for(
    const mtproto::ApiInputPeer& peer) const {
    switch (peer.kind) {
        case mtproto::ApiPeerKind::Self:
            return {mtproto::ApiPeerType::User, session_.user_id};
        case mtproto::ApiPeerKind::User:
            return {mtproto::ApiPeerType::User, peer.user_id};
        case mtproto::ApiPeerKind::Chat:
            return {mtproto::ApiPeerType::Chat, peer.user_id};
        case mtproto::ApiPeerKind::Channel:
            return {mtproto::ApiPeerType::Channel, peer.user_id};
    }
    return {};
}

bool AppController::dialog_is_pinned(
    const mtproto::ApiInputPeer& peer, std::int32_t folder_id) const {
    const std::vector<mtproto::ApiInputPeer>* pins = nullptr;
    if (folder_id == 0) {
        pins = &recent_pinned_peers_;
    } else if (folder_id == 1) {
        pins = &archived_pinned_peers_;
    } else {
        return false;
    }
    return std::any_of(
        pins->begin(), pins->end(),
        [&peer](const mtproto::ApiInputPeer& candidate) {
            return peers_equal(candidate, peer);
        });
}

void AppController::normalize_dialog_pin_order(std::int32_t folder_id) {
    if (folder_id != 0 && folder_id != 1) return;
    std::vector<mtproto::ApiInputPeer>& order =
        folder_id == 1 ? archived_dialog_peers_ : recent_dialog_peers_;
    std::vector<mtproto::ApiInputPeer>& pins =
        folder_id == 1 ? archived_pinned_peers_ : recent_pinned_peers_;
    std::size_t& confirmed = folder_id == 1 ? archive_confirmed_peers_
                                            : dialogs_confirmed_peers_;

    std::vector<mtproto::ApiInputPeer> valid_pins;
    valid_pins.reserve(pins.size());
    for (const mtproto::ApiInputPeer& pin : pins) {
        const auto found = std::find_if(
            order.begin(), order.end(),
            [&pin](const mtproto::ApiInputPeer& candidate) {
                return peers_equal(candidate, pin);
            });
        if (found == order.end() ||
            std::any_of(valid_pins.begin(), valid_pins.end(),
                        [&pin](const mtproto::ApiInputPeer& candidate) {
                            return peers_equal(candidate, pin);
                        })) {
            continue;
        }
        valid_pins.push_back(*found);
    }
    pins = std::move(valid_pins);

    std::vector<mtproto::ApiInputPeer> normalized;
    normalized.reserve(order.size());
    normalized.insert(normalized.end(), pins.begin(), pins.end());
    for (const mtproto::ApiInputPeer& peer : order) {
        if (std::any_of(
                normalized.begin(), normalized.end(),
                [&peer](const mtproto::ApiInputPeer& candidate) {
                    return peers_equal(candidate, peer);
                })) {
            continue;
        }
        normalized.push_back(peer);
    }
    if (normalized.size() > kDialogCacheLimit) {
        normalized.resize(kDialogCacheLimit);
    }
    order = std::move(normalized);
    pins.erase(
        std::remove_if(
            pins.begin(), pins.end(),
            [&order](const mtproto::ApiInputPeer& pin) {
                return std::none_of(
                    order.begin(), order.end(),
                    [&pin](const mtproto::ApiInputPeer& candidate) {
                        return peers_equal(candidate, pin);
                    });
            }),
        pins.end());
    confirmed = std::min(confirmed, order.size());
    if (folder_id == 0) {
        recent_dialog_user_ids_.clear();
        for (const mtproto::ApiInputPeer& peer : recent_dialog_peers_) {
            if (peer.kind == mtproto::ApiPeerKind::User) {
                recent_dialog_user_ids_.push_back(peer.user_id);
            }
        }
    }
}

void AppController::promote_dialog_peer(
    const mtproto::ApiInputPeer& peer, std::int32_t folder_id) {
    if (folder_id != 0 && folder_id != 1) return;
    std::vector<mtproto::ApiInputPeer>& order =
        folder_id == 1 ? archived_dialog_peers_ : recent_dialog_peers_;
    const std::vector<mtproto::ApiInputPeer>& pins =
        folder_id == 1 ? archived_pinned_peers_ : recent_pinned_peers_;
    std::size_t& confirmed = folder_id == 1 ? archive_confirmed_peers_
                                            : dialogs_confirmed_peers_;
    const auto existing = std::find_if(
        order.begin(), order.end(),
        [&peer](const mtproto::ApiInputPeer& candidate) {
            return peers_equal(candidate, peer);
        });
    const bool already_confirmed =
        existing != order.end() &&
        static_cast<std::size_t>(std::distance(order.begin(), existing)) <
            confirmed;
    if (existing != order.end()) order.erase(existing);

    std::size_t insertion = std::min(pins.size(), order.size());
    const auto pinned = std::find_if(
        pins.begin(), pins.end(),
        [&peer](const mtproto::ApiInputPeer& candidate) {
            return peers_equal(candidate, peer);
        });
    if (pinned != pins.end()) {
        insertion = std::min<std::size_t>(
            static_cast<std::size_t>(std::distance(pins.begin(), pinned)),
            order.size());
    }
    order.insert(order.begin() + static_cast<std::ptrdiff_t>(insertion), peer);
    if (!already_confirmed) {
        confirmed = std::min(confirmed + 1, order.size());
    }
    normalize_dialog_pin_order(folder_id);
}

bool AppController::apply_dialog_pin(const mtproto::ApiPeerRef& peer_ref,
                                     std::int32_t folder_id, bool pinned,
                                     bool track_live) {
    if (folder_id != 0 && folder_id != 1) return false;
    const std::size_t index = canonical_index_for_peer_ref(peer_ref);
    if (index == kNoIndex) {
        if (folder_id == 1) {
            archive_refresh_wanted_ = true;
        } else {
            require_dialog_reconciliation();
        }
        return false;
    }
    // Saved Messages has its own fixed row above both folder orderings.
    if (index == 0 || index - 1 >= contacts_.size()) return false;
    const mtproto::ApiInputPeer peer = contacts_[index - 1].peer;
    if (track_live && dialogs_loading_ &&
        dialogs_loading_folder_id_ == folder_id) {
        DialogLivePinUpdate update;
        update.folder_id = folder_id;
        update.pinned = pinned;
        update.peer = peer_ref;
        dialogs_live_pin_updates_.push_back(std::move(update));
    }

    std::vector<mtproto::ApiInputPeer>& order =
        folder_id == 1 ? archived_dialog_peers_ : recent_dialog_peers_;
    std::vector<mtproto::ApiInputPeer>& pins =
        folder_id == 1 ? archived_pinned_peers_ : recent_pinned_peers_;
    std::size_t& confirmed = folder_id == 1 ? archive_confirmed_peers_
                                            : dialogs_confirmed_peers_;
    const auto vectors_equal = [](
                                   const std::vector<mtproto::ApiInputPeer>& a,
                                   const std::vector<mtproto::ApiInputPeer>& b) {
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), peers_equal);
    };
    const std::vector<mtproto::ApiInputPeer> old_order = order;
    const std::vector<mtproto::ApiInputPeer> old_pins = pins;

    const auto existing = std::find_if(
        order.begin(), order.end(),
        [&peer](const mtproto::ApiInputPeer& candidate) {
            return peers_equal(candidate, peer);
        });
    const bool was_present = existing != order.end();
    const bool already_confirmed =
        was_present &&
        static_cast<std::size_t>(std::distance(order.begin(), existing)) <
            confirmed;
    if (existing != order.end()) order.erase(existing);
    pins.erase(
        std::remove_if(
            pins.begin(), pins.end(),
            [&peer](const mtproto::ApiInputPeer& candidate) {
                return peers_equal(candidate, peer);
            }),
        pins.end());

    if (pinned) {
        order.insert(order.begin(), peer);
        pins.insert(pins.begin(), peer);
    } else if (was_present) {
        const std::size_t insertion = std::min(pins.size(), order.size());
        order.insert(order.begin() + static_cast<std::ptrdiff_t>(insertion),
                     peer);
    }
    if ((pinned || was_present) && !already_confirmed) {
        confirmed = std::min(confirmed + 1, order.size());
    }
    normalize_dialog_pin_order(folder_id);
    return !vectors_equal(old_order, order) || !vectors_equal(old_pins, pins);
}

bool AppController::apply_pinned_dialog_order(
    const std::vector<mtproto::ApiPeerRef>& order_refs,
    std::int32_t folder_id, bool has_order, bool track_live) {
    if (folder_id != 0 && folder_id != 1) return false;
    if (!has_order) {
        if (folder_id == 1) {
            archive_refresh_wanted_ = true;
        } else {
            require_dialog_reconciliation();
        }
        return false;
    }

    std::vector<mtproto::ApiInputPeer> resolved;
    resolved.reserve(order_refs.size());
    for (const mtproto::ApiPeerRef& peer_ref : order_refs) {
        const std::size_t index = canonical_index_for_peer_ref(peer_ref);
        if (index == 0) continue;
        if (index == kNoIndex || index - 1 >= contacts_.size()) {
            if (folder_id == 1) {
                archive_refresh_wanted_ = true;
            } else {
                require_dialog_reconciliation();
            }
            return false;
        }
        const mtproto::ApiInputPeer peer = contacts_[index - 1].peer;
        if (std::none_of(
                resolved.begin(), resolved.end(),
                [&peer](const mtproto::ApiInputPeer& candidate) {
                    return peers_equal(candidate, peer);
                })) {
            resolved.push_back(peer);
        }
    }
    if (track_live && dialogs_loading_ &&
        dialogs_loading_folder_id_ == folder_id) {
        DialogLivePinUpdate update;
        update.folder_id = folder_id;
        update.full_order = true;
        update.order = order_refs;
        dialogs_live_pin_updates_.push_back(std::move(update));
    }

    std::vector<mtproto::ApiInputPeer>& order =
        folder_id == 1 ? archived_dialog_peers_ : recent_dialog_peers_;
    std::vector<mtproto::ApiInputPeer>& pins =
        folder_id == 1 ? archived_pinned_peers_ : recent_pinned_peers_;
    std::size_t& confirmed = folder_id == 1 ? archive_confirmed_peers_
                                            : dialogs_confirmed_peers_;
    const auto vectors_equal = [](
                                   const std::vector<mtproto::ApiInputPeer>& a,
                                   const std::vector<mtproto::ApiInputPeer>& b) {
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), peers_equal);
    };
    const std::vector<mtproto::ApiInputPeer> old_order = order;
    const std::vector<mtproto::ApiInputPeer> old_pins = pins;

    std::size_t newly_confirmed = 0;
    for (const mtproto::ApiInputPeer& peer : resolved) {
        const auto existing = std::find_if(
            order.begin(), order.end(),
            [&peer](const mtproto::ApiInputPeer& candidate) {
                return peers_equal(candidate, peer);
            });
        if (existing == order.end() ||
            static_cast<std::size_t>(std::distance(order.begin(), existing)) >=
                confirmed) {
            ++newly_confirmed;
        }
    }
    std::vector<mtproto::ApiInputPeer> reordered = resolved;
    for (const mtproto::ApiInputPeer& peer : order) {
        if (std::none_of(
                reordered.begin(), reordered.end(),
                [&peer](const mtproto::ApiInputPeer& candidate) {
                    return peers_equal(candidate, peer);
                })) {
            reordered.push_back(peer);
        }
    }
    order = std::move(reordered);
    pins = std::move(resolved);
    confirmed = std::min(confirmed + newly_confirmed, order.size());
    normalize_dialog_pin_order(folder_id);
    return !vectors_equal(old_order, order) || !vectors_equal(old_pins, pins);
}

std::size_t AppController::canonical_index_for_user_id(
    std::int64_t user_id) const {
    if (user_id == 0) {
        return kNoIndex;
    }
    if (user_id == session_.user_id) {
        return histories_.empty() ? kNoIndex : 0;
    }
    for (std::size_t contact_index = 0; contact_index < contacts_.size();
         ++contact_index) {
        if (contacts_[contact_index].peer.kind ==
                mtproto::ApiPeerKind::User &&
            contacts_[contact_index].peer.user_id == user_id) {
            return contact_index + 1;
        }
    }
    return kNoIndex;
}

std::size_t AppController::canonical_index_for_peer_ref(
    const mtproto::ApiPeerRef& peer) const {
    if (peer.id == 0 || peer.type == mtproto::ApiPeerType::None) {
        return kNoIndex;
    }
    if (peer.type == mtproto::ApiPeerType::User &&
        peer.id == session_.user_id) {
        return histories_.empty() ? kNoIndex : 0;
    }
    for (std::size_t contact_index = 0; contact_index < contacts_.size();
         ++contact_index) {
        if (peer_refs_equal(peer_ref_for(contacts_[contact_index].peer), peer)) {
            return contact_index + 1;
        }
    }
    return kNoIndex;
}

void AppController::append_canonical_slot() {
    histories_.emplace_back();
    history_loaded_.push_back(false);
    history_complete_.push_back(false);
    unread_counts_.push_back(0);
    dialog_previews_.emplace_back();
    read_inbox_max_ids_.push_back(0);
    server_read_inbox_max_ids_.push_back(0);
    read_outbox_max_ids_.push_back(0);
    read_report_due_us_.push_back(0);
}

std::size_t AppController::ensure_user_dialog(const mtproto::ApiUser& user,
                                              bool from_search) {
    reconcile_presence_context();
    presence_.observe_user(user);
    if (user.id == session_.user_id) {
        if (!user.first_name.empty() || !user.last_name.empty() ||
            !user.username.empty()) {
            account_name_ = user.title();
        }
        if (!user.phone.empty()) account_phone_ = user.phone;
        return histories_.empty() ? kNoIndex : 0;
    }
    const std::size_t known = canonical_index_for_user_id(user.id);
    if (known != kNoIndex) {
        if(known>0 && user.photo.known) contacts_[known-1].photo=user.photo;
        if (known > 0 && !user.min) {
            mtproto::ApiContact& contact = contacts_[known - 1];

            if (!user.title().empty()) contact.title = user.title();
            if (!from_search) {
                contact.from_dialogs = true;
                contact.search_only = false;
            }
        }
        return known;
    }
    // A `min` record or one without an access hash cannot be opened or
    // messaged safely, so it never becomes a fake conversation.
    if (user.id == 0 || user.min || !user.has_access_hash ||
        user.access_hash == 0 || user.deleted) {
        return kNoIndex;
    }
    mtproto::ApiContact contact;
    contact.peer = {mtproto::ApiPeerKind::User, user.id, user.access_hash};
    contact.photo = user.photo;
    contact.title = user.title();
    contact.from_dialogs = !from_search;
    contact.search_only = from_search;
    contacts_.push_back(contact);
    append_canonical_slot();
    return contacts_.size();
}

std::size_t AppController::ensure_chat_dialog(const mtproto::ApiChat& chat,
                                              bool from_search) {
    const std::size_t known = canonical_index_for_peer_ref(chat.peer);
    const bool channel = chat.peer.type == mtproto::ApiPeerType::Channel;
    const bool usable = chat.peer.id > 0 && !chat.forbidden && !chat.left &&
                        !chat.deactivated && !chat.min &&
                        (!channel ||
                         (chat.has_access_hash && chat.access_hash != 0));
    if (known != kNoIndex) {
        if (known > 0) {
            mtproto::ApiContact& contact = contacts_[known - 1];
            if(chat.photo.known) contact.photo=chat.photo;
            if (!chat.title.empty()) contact.title = chat.title;
            if (channel && !chat.min && chat.has_access_hash &&
                chat.access_hash != 0) {
                contact.peer.access_hash = chat.access_hash;
            }
            if (!chat.min) {
                contact.writable = usable && chat.writable;
                contact.broadcast = chat.broadcast;
                contact.forum = chat.forum;
            } else if (chat.forbidden || chat.left || chat.deactivated) {
                contact.writable = false;
            }
            if (!from_search) {
                contact.from_dialogs = true;
                contact.search_only = false;
            }
        }
        return known;
    }
    if (!usable) return kNoIndex;
    mtproto::ApiContact contact;
    contact.peer = {channel ? mtproto::ApiPeerKind::Channel
                            : mtproto::ApiPeerKind::Chat,
                    chat.peer.id, channel ? chat.access_hash : 0};
    contact.photo = chat.photo;
    contact.title = chat.title.empty()
                        ? (chat.broadcast ? "Channel" : "Group")
                        : chat.title;
    contact.from_dialogs = !from_search;
    contact.search_only = from_search;
    contact.writable = chat.writable;
    contact.broadcast = chat.broadcast;
    contact.forum = chat.forum;
    contacts_.push_back(std::move(contact));
    append_canonical_slot();
    return contacts_.size();
}

void AppController::touch_recent(const mtproto::ApiPeerRef& peer_ref) {
    const std::size_t index = canonical_index_for_peer_ref(peer_ref);
    if (index == kNoIndex || index == 0) {
        return;
    }
    const mtproto::ApiInputPeer peer = contacts_[index - 1].peer;
    const bool archived = std::any_of(
        archived_dialog_peers_.begin(), archived_dialog_peers_.end(),
        [&peer](const mtproto::ApiInputPeer& candidate) {
            return peers_equal(candidate, peer);
        });
    const std::int32_t folder_id = archived ? 1 : 0;
    if (dialogs_loading_ && dialogs_loading_folder_id_ == folder_id) {
        const auto pending = std::find_if(
            dialogs_live_promotions_.begin(),
            dialogs_live_promotions_.end(),
            [&peer](const mtproto::ApiInputPeer& candidate) {
                return peers_equal(candidate, peer);
            });
        if (pending != dialogs_live_promotions_.end()) {
            dialogs_live_promotions_.erase(pending);
        }
        dialogs_live_promotions_.insert(dialogs_live_promotions_.begin(),
                                        peer);
    }
    promote_dialog_peer(peer, folder_id);
}

bool AppController::apply_new_message(const mtproto::ApiMessage& message) {
    if (message_expired(message)) {
        remember_expired_message(message);
        return true; // The enclosing update transaction rebuilds/checkpoints.
    }
    record_history_change(message);
    if (message.id <= 0 || message.peer.type == mtproto::ApiPeerType::None) {
        return false;
    }
    const std::size_t index = canonical_index_for_peer_ref(message.peer);
    if (index == kNoIndex) {
        require_dialog_reconciliation();
        return false;
    }
    if (index > 0 && index - 1 < contacts_.size() &&
        contacts_[index - 1].forum && message.topic_id > 0) {
        const mtproto::ApiInputPeer forum_peer = contacts_[index - 1].peer;
        bool changed = false;
        cache::ForumTopicHistoryCache* thread = forum_topic_history(
            forum_peer, message.topic_id, false);
        const cache::ForumTopicsCache* known_topics = forum_cache(forum_peer);
        std::int32_t known_top = 0;
        if (known_topics) for (const auto& topic : known_topics->topics) {
            if (topic.id == message.topic_id) known_top = topic.top_message;
        }
        const bool missing_topic_tail = thread && !thread->messages.empty() &&
            known_top > thread->messages.back().id;
        if (thread && thread->loaded &&
            (!missing_topic_tail || message.id <= thread->messages.back().id) &&
            std::none_of(thread->messages.begin(), thread->messages.end(),
                         [&message](const mtproto::ApiMessage& existing) {
                             return existing.id == message.id;
                         })) {
            const auto position = std::lower_bound(
                thread->messages.begin(), thread->messages.end(), message.id,
                [](const mtproto::ApiMessage& entry, std::int32_t id) {
                    return entry.id < id;
                });
            thread->messages.insert(position, message);
            changed = true;
        }
        cache::ForumTopicsCache* topics = forum_cache(forum_peer);
        if (topics) {
            const auto topic = std::find_if(
                topics->topics.begin(), topics->topics.end(),
                [&message](const mtproto::ApiForumTopic& candidate) {
                    return candidate.id == message.topic_id;
                });
            if (topic != topics->topics.end() &&
                topic->preview.id < message.id) {
                topic->preview = message;
                topic->top_message = message.id;
                topic->date = message.timestamp;
                if (!message.outgoing &&
                    message.id > (thread ? thread->local_read_inbox_max_id : topic->read_inbox_max_id)) {
                    ++topic->unread_count;
                }
                if (!topic->pinned) {
                    mtproto::ApiForumTopic promoted = std::move(*topic);
                    topics->topics.erase(topic);
                    const auto first_unpinned = std::find_if(
                        topics->topics.begin(), topics->topics.end(),
                        [](const mtproto::ApiForumTopic& candidate) {
                            return !candidate.pinned;
                        });
                    topics->topics.insert(first_unpinned,
                                          std::move(promoted));
                }
                changed = true;
            }
        }
        if (dialog_previews_[index].id < message.id) {
            dialog_previews_[index] = message;
            changed = true;
        }
        if (!message.outgoing && changed && message.id > known_top &&
            message.id > (thread ? thread->local_read_inbox_max_id : 0)) {
            ++unread_counts_[index];
        }
        if (changed) touch_recent(message.peer);
        if (changed && message.id > known_top) queue_live_notice(message);
        return changed;
    }
    bool changed = false;
    const bool advances_preview = message.id > dialog_previews_[index].id;
    const bool missing_tail = history_loaded_[index] &&
        !histories_[index].empty() &&
        dialog_previews_[index].id > histories_[index].back().id;
    if (dialog_previews_[index].id < message.id) {
        dialog_previews_[index] = message;
        changed = true;
    }
    if (history_loaded_[index]) {
        std::vector<mtproto::ApiMessage>& history = histories_[index];
        bool known = false;
        for (const mtproto::ApiMessage& existing : history) {
            if (existing.id == message.id) {
                known = true;
                break;
            }
        }
        if (!known && (!missing_tail || history.empty() || message.id <= history.back().id)) {
            const auto position = std::lower_bound(
                history.begin(), history.end(), message.id,
                [](const mtproto::ApiMessage& entry, std::int32_t id) {
                    return entry.id < id;
                });
            history.insert(position, message);
            changed = true;
        }
    } else if (dialog_previews_[index].id < message.id) {
        dialog_previews_[index] = message;
        changed = true;
    }
    if (!message.outgoing && advances_preview && message.id > read_inbox_max_ids_[index]) {
        unread_counts_[index] += 1;
    }
    if (changed) {
        touch_recent(message.peer);
    }
    if (advances_preview) queue_live_notice(message);
    return changed;
}

bool AppController::apply_edited_message(const mtproto::ApiMessage& message,
                                         bool mark_edited) {
    if (message_expired(message)) {
        remember_expired_message(message);
        return true; // Do not drain/replace a pts ledger inside its iterator.
    }
    record_history_change(message, false, true, mark_edited);
    if (message.id <= 0 || message.peer.type == mtproto::ApiPeerType::None) {
        return false;
    }
    const auto update_deadline = [&](PendingMedia& pending) {
        if (pending.active && pending.message_id == message.id &&
            peer_refs_equal(peer_ref_for(pending.peer), message.peer))
            pending.expires_at = message.ttl_period == 0 ? 0 :
                static_cast<std::int64_t>(message.timestamp) + message.ttl_period;
    };
    update_deadline(pending_media_);
    update_deadline(media_completion_.pending);
    const std::size_t index = canonical_index_for_peer_ref(message.peer);
    if (index == kNoIndex) {
        require_dialog_reconciliation();
        return false;
    }
    bool changed = false;
    const auto replace = [this, &message, mark_edited](mtproto::ApiMessage& existing) {
        if (message.media_info.ttl_seconds != 0) queue_private_media(existing.media_info);
        const auto topic_id = existing.topic_id;
        const auto sender_title = existing.sender_title;
        const bool edited = existing.edited;
        existing = message;
        if (existing.topic_id == 0) existing.topic_id = topic_id;
        if (existing.sender_title.empty()) existing.sender_title = sender_title;
        existing.edited = mark_edited || message.edited || edited;
    };
    for (mtproto::ApiMessage& existing : histories_[index]) {
        if (existing.id == message.id) {
            // AyuGram: the version this edit replaces.
            ayu_record_edit(existing, message, index);
            replace(existing);
            changed = true;
            break;
        }
    }
    if (dialog_previews_[index].id == message.id) {
        replace(dialog_previews_[index]);
        changed = true;
    }
    const mtproto::ApiInputPeer edited_peer =
        index == 0 ? mtproto::ApiInputPeer{mtproto::ApiPeerKind::Self, 0, 0}
                   : contacts_[index - 1].peer;
    for (cache::ForumTopicHistoryCache& thread : forum_topic_histories_) {
        if (!peers_equal(thread.peer, edited_peer)) continue;
        for (mtproto::ApiMessage& existing : thread.messages) {
            if (existing.id != message.id) continue;
            replace(existing);
            if (existing.topic_id == 0) existing.topic_id = thread.topic_id;
            changed = true;
            break;
        }
    }
    if (cache::ForumTopicsCache* topics = forum_cache(edited_peer)) {
        for (mtproto::ApiForumTopic& topic : topics->topics) {
            if (topic.preview.id != message.id) continue;
            replace(topic.preview);
            if (topic.preview.topic_id == 0) topic.preview.topic_id = topic.id;
            changed = true;
        }
    }
    return changed;
}

bool AppController::apply_message_reactions(
    const mtproto::ApiPeerRef& peer, std::int32_t message_id,
    const std::vector<mtproto::ApiReaction>& reactions) {
    if (message_id <= 0 || peer.type == mtproto::ApiPeerType::None ||
        peer.id == 0) {
        return false;
    }
    const std::size_t index = canonical_index_for_peer_ref(peer);
    if (index == kNoIndex || index >= histories_.size() ||
        index >= dialog_previews_.size()) {
        require_dialog_reconciliation();
        return false;
    }
    bool changed = false;
    for (mtproto::ApiMessage& message : histories_[index]) {
        if (message.id != message_id) continue;
        if (!reactions_equal(message.reactions, reactions)) {
            message.reactions = reactions;
            changed = true;
        }
        break;
    }
    if (dialog_previews_[index].id == message_id &&
        !reactions_equal(dialog_previews_[index].reactions, reactions)) {
        dialog_previews_[index].reactions = reactions;
        changed = true;
    }
    const mtproto::ApiInputPeer reaction_peer =
        index == 0 ? mtproto::ApiInputPeer{mtproto::ApiPeerKind::Self, 0, 0}
                   : contacts_[index - 1].peer;
    for (cache::ForumTopicHistoryCache& thread : forum_topic_histories_) {
        if (!peers_equal(thread.peer, reaction_peer)) continue;
        for (mtproto::ApiMessage& message : thread.messages) {
            if (message.id != message_id) continue;
            if (!reactions_equal(message.reactions, reactions)) {
                message.reactions = reactions;
                changed = true;
            }
            break;
        }
    }
    return changed;
}

bool AppController::apply_deleted_messages(
    const std::vector<std::int32_t>& ids,
    const mtproto::ApiPeerRef& peer) {
    for (const std::int32_t id : ids) {
        mtproto::ApiMessage tombstone;
        tombstone.id = id;
        tombstone.peer = peer;
        record_history_change(tombstone, true);
    }
    if (dialogs_loading_) {
        for (const std::int32_t id : ids) {
            if (id > 0) dialogs_live_deletions_.push_back({peer, id});
        }
    }
    bool changed = false;
    bool preview_deleted = false;
    const auto deleted = [&ids](std::int32_t id) {
        return std::find(ids.begin(), ids.end(), id) != ids.end();
    };
    for (std::size_t index = 0; index < histories_.size(); ++index) {
        mtproto::ApiPeerRef history_peer;
        if (index == 0) {
            history_peer = {mtproto::ApiPeerType::User, session_.user_id};
        } else if (index - 1 < contacts_.size()) {
            history_peer = peer_ref_for(contacts_[index - 1].peer);
        }
        if (peer.type != mtproto::ApiPeerType::None) {
            if (!peer_refs_equal(peer, history_peer)) continue;
        } else if (history_peer.type == mtproto::ApiPeerType::Channel) {
            // Common message ids are account-wide, but channel ids overlap
            // between channels and with the common sequence.
            continue;
        }
        std::vector<mtproto::ApiMessage>& history = histories_[index];
        // AyuGram: keep a copy before the message leaves the cache.
        for (const mtproto::ApiMessage& entry : history) {
            if (deleted(entry.id)) ayu_record_deleted(entry, history_peer, index);
        }
        const auto end = std::remove_if(
            history.begin(), history.end(),
            [&deleted](const mtproto::ApiMessage& entry) {
                return deleted(entry.id);
            });
        if (end != history.end()) {
            history.erase(end, history.end());
            changed = true;
        }
        if (dialog_previews_[index].id != 0 &&
            deleted(dialog_previews_[index].id)) {
            dialog_previews_[index] = {};
            changed = true;
            preview_deleted = true;
        }
    }
    for (cache::ForumTopicHistoryCache& thread : forum_topic_histories_) {
        const mtproto::ApiPeerRef thread_peer = peer_ref_for(thread.peer);
        if (peer.type != mtproto::ApiPeerType::None) {
            if (!peer_refs_equal(peer, thread_peer)) continue;
        } else if (thread_peer.type == mtproto::ApiPeerType::Channel) {
            continue;
        }
        const auto end = std::remove_if(
            thread.messages.begin(), thread.messages.end(),
            [&deleted](const mtproto::ApiMessage& entry) {
                return deleted(entry.id);
            });
        if (end != thread.messages.end()) {
            thread.messages.erase(end, thread.messages.end());
            changed = true;
        }
    }
    for (cache::ForumTopicsCache& topics : forum_topics_) {
        const mtproto::ApiPeerRef forum_peer = peer_ref_for(topics.peer);
        if (peer.type != mtproto::ApiPeerType::None) {
            if (!peer_refs_equal(peer, forum_peer)) continue;
        } else if (forum_peer.type == mtproto::ApiPeerType::Channel) {
            continue;
        }
        for (mtproto::ApiForumTopic& topic : topics.topics) {
            if (deleted(topic.preview.id)) {
                topic.preview = {};
                changed = true;
                preview_deleted = true;
            }
        }
    }
    if (preview_deleted) {
        // The remaining top message and resulting dialog position are server
        // truth. Fetch them after this update instead of guessing locally.
        require_dialog_reconciliation();
    }
    return changed;
}

bool AppController::apply_read_message_contents(
    const std::vector<std::int32_t>& ids,
    const mtproto::ApiPeerRef& peer) {
    if (ids.empty() ||
        std::any_of(ids.begin(), ids.end(),
                    [](std::int32_t id) { return id <= 0; })) {
        return false;
    }
    if (dialogs_loading_) {
        for (const std::int32_t id : ids) {
            const auto existing = std::find_if(
                dialogs_live_message_flags_.begin(),
                dialogs_live_message_flags_.end(),
                [&peer, id](const DialogLiveMessageFlags& mutation) {
                    return mutation.message_id == id &&
                           peer_refs_equal(mutation.peer, peer);
                });
            if (existing != dialogs_live_message_flags_.end()) {
                existing->clear_media_unread = true;
            } else {
                DialogLiveMessageFlags mutation;
                mutation.peer = peer;
                mutation.message_id = id;
                mutation.clear_media_unread = true;
                dialogs_live_message_flags_.push_back(std::move(mutation));
            }
        }
    }

    const auto affected = [&ids](std::int32_t id) {
        return std::find(ids.begin(), ids.end(), id) != ids.end();
    };
    bool changed = false;
    for (std::size_t index = 0; index < histories_.size(); ++index) {
        mtproto::ApiPeerRef history_peer;
        if (index == 0) {
            history_peer = {mtproto::ApiPeerType::User, session_.user_id};
        } else if (index - 1 < contacts_.size()) {
            history_peer = peer_ref_for(contacts_[index - 1].peer);
        }
        if (peer.type != mtproto::ApiPeerType::None) {
            if (!peer_refs_equal(peer, history_peer)) continue;
        } else if (history_peer.type == mtproto::ApiPeerType::Channel) {
            continue;
        }
        for (mtproto::ApiMessage& message : histories_[index]) {
            if (message.media_unread && affected(message.id)) {
                message.media_unread = false;
                auto mutation = message; mutation.peer = history_peer;
                record_history_change(mutation, false, true, false);
                changed = true;
            }
        }
        mtproto::ApiMessage& preview = dialog_previews_[index];
        if (preview.media_unread && affected(preview.id)) {
            preview.media_unread = false;
            changed = true;
        }
    }
    for (auto& history : forum_topic_histories_) {
        const auto history_peer = peer_ref_for(history.peer);
        if (peer.type == mtproto::ApiPeerType::None || !peer_refs_equal(peer, history_peer)) continue;
        for (auto& message : history.messages) if (message.media_unread && affected(message.id)) {
            message.media_unread = false;
            auto mutation = message; mutation.peer = history_peer; mutation.topic_id = history.topic_id;
            record_history_change(mutation, false, true, false);
            changed = true;
        }
    }
    return changed;
}

bool AppController::apply_pinned_messages(
    const std::vector<std::int32_t>& ids,
    const mtproto::ApiPeerRef& peer, bool pinned) {
    if (peer.type == mtproto::ApiPeerType::None || ids.empty() ||
        std::any_of(ids.begin(), ids.end(),
                    [](std::int32_t id) { return id <= 0; })) {
        return false;
    }
    if (dialogs_loading_) {
        for (const std::int32_t id : ids) {
            const auto existing = std::find_if(
                dialogs_live_message_flags_.begin(),
                dialogs_live_message_flags_.end(),
                [&peer, id](const DialogLiveMessageFlags& mutation) {
                    return mutation.message_id == id &&
                           peer_refs_equal(mutation.peer, peer);
                });
            if (existing != dialogs_live_message_flags_.end()) {
                existing->has_pinned = true;
                existing->pinned = pinned;
            } else {
                DialogLiveMessageFlags mutation;
                mutation.peer = peer;
                mutation.message_id = id;
                mutation.has_pinned = true;
                mutation.pinned = pinned;
                dialogs_live_message_flags_.push_back(std::move(mutation));
            }
        }
    }

    const std::size_t index = canonical_index_for_peer_ref(peer);
    if (index == kNoIndex || index >= histories_.size() ||
        index >= dialog_previews_.size()) {
        require_dialog_reconciliation();
        return false;
    }
    const auto affected = [&ids](std::int32_t id) {
        return std::find(ids.begin(), ids.end(), id) != ids.end();
    };
    bool changed = false;
    for (mtproto::ApiMessage& message : histories_[index]) {
        if (affected(message.id) && message.pinned != pinned) {
            message.pinned = pinned;
            changed = true;
        }
    }
    mtproto::ApiMessage& preview = dialog_previews_[index];
    if (affected(preview.id) && preview.pinned != pinned) {
        preview.pinned = pinned;
        changed = true;
    }
    return changed;
}

bool AppController::apply_folder_peers(
    const std::vector<mtproto::ApiFolderPeer>& folder_peers) {
    if (folder_peers.empty()) return false;

    bool changed = false;
    for (const mtproto::ApiFolderPeer& folder_peer : folder_peers) {
        if (folder_peer.peer.type == mtproto::ApiPeerType::None ||
            folder_peer.folder_id < 0) {
            continue;
        }
        const std::size_t index =
            canonical_index_for_peer_ref(folder_peer.peer);
        if (index == kNoIndex || index == 0 || index - 1 >= contacts_.size()) {
            require_dialog_reconciliation();
            continue;
        }
        const mtproto::ApiInputPeer peer = contacts_[index - 1].peer;

        if (dialogs_loading_) {
            DialogLivePinUpdate pin_reset;
            pin_reset.folder_id = dialogs_loading_folder_id_;
            pin_reset.peer = folder_peer.peer;
            pin_reset.pinned = false;
            dialogs_live_pin_updates_.push_back(std::move(pin_reset));
            const auto hidden = std::find_if(
                dialogs_live_hidden_peers_.begin(),
                dialogs_live_hidden_peers_.end(),
                [&folder_peer](const mtproto::ApiPeerRef& candidate) {
                    return peer_refs_equal(candidate, folder_peer.peer);
                });
            const auto promotion = std::find_if(
                dialogs_live_promotions_.begin(),
                dialogs_live_promotions_.end(),
                [&peer](const mtproto::ApiInputPeer& candidate) {
                    return peers_equal(candidate, peer);
                });
            if (folder_peer.folder_id == dialogs_loading_folder_id_) {
                if (hidden != dialogs_live_hidden_peers_.end()) {
                    dialogs_live_hidden_peers_.erase(hidden);
                }
                if (promotion != dialogs_live_promotions_.end()) {
                    dialogs_live_promotions_.erase(promotion);
                }
                dialogs_live_promotions_.insert(
                    dialogs_live_promotions_.begin(), peer);
            } else {
                if (hidden == dialogs_live_hidden_peers_.end()) {
                    dialogs_live_hidden_peers_.push_back(folder_peer.peer);
                }
                if (promotion != dialogs_live_promotions_.end()) {
                    dialogs_live_promotions_.erase(promotion);
                }
            }
        }

        const auto remove_from = [&peer](
                                     std::vector<mtproto::ApiInputPeer>& peers,
                                     std::size_t& confirmed) {
            const auto existing = std::find_if(
                peers.begin(), peers.end(),
                [&peer](const mtproto::ApiInputPeer& candidate) {
                    return peers_equal(candidate, peer);
                });
            if (existing == peers.end()) return false;
            const std::size_t position = static_cast<std::size_t>(
                std::distance(peers.begin(), existing));
            peers.erase(existing);
            if (position < confirmed && confirmed > 0) --confirmed;
            return true;
        };
        const bool was_main = remove_from(recent_dialog_peers_,
                                          dialogs_confirmed_peers_);
        const bool was_archived = remove_from(archived_dialog_peers_,
                                              archive_confirmed_peers_);
        const auto remove_pin = [&peer](
                                    std::vector<mtproto::ApiInputPeer>& pins) {
            const std::size_t before = pins.size();
            pins.erase(
                std::remove_if(
                    pins.begin(), pins.end(),
                    [&peer](const mtproto::ApiInputPeer& candidate) {
                        return peers_equal(candidate, peer);
                    }),
                pins.end());
            return before != pins.size();
        };
        const bool was_main_pinned = remove_pin(recent_pinned_peers_);
        const bool was_archived_pinned = remove_pin(archived_pinned_peers_);

        if (folder_peer.folder_id == 0) {
            const std::size_t insertion = std::min(
                recent_pinned_peers_.size(), recent_dialog_peers_.size());
            recent_dialog_peers_.insert(
                recent_dialog_peers_.begin() +
                    static_cast<std::ptrdiff_t>(insertion),
                peer);
            dialogs_confirmed_peers_ = std::min(
                dialogs_confirmed_peers_ + 1, recent_dialog_peers_.size());
            changed = true;
        } else if (folder_peer.folder_id == 1) {
            const std::size_t insertion = std::min(
                archived_pinned_peers_.size(), archived_dialog_peers_.size());
            archived_dialog_peers_.insert(
                archived_dialog_peers_.begin() +
                    static_cast<std::ptrdiff_t>(insertion),
                peer);
            archive_confirmed_peers_ = std::min(
                archive_confirmed_peers_ + 1,
                archived_dialog_peers_.size());
            changed = true;
        } else {
            changed = was_main || was_archived || was_main_pinned ||
                      was_archived_pinned || changed;
        }
        if (recent_dialog_peers_.size() > kDialogCacheLimit) {
            recent_dialog_peers_.resize(kDialogCacheLimit);
            dialogs_confirmed_peers_ = std::min(
                dialogs_confirmed_peers_, recent_dialog_peers_.size());
        }
        if (archived_dialog_peers_.size() > kDialogCacheLimit) {
            archived_dialog_peers_.resize(kDialogCacheLimit);
            archive_confirmed_peers_ = std::min(
                archive_confirmed_peers_, archived_dialog_peers_.size());
        }
        normalize_dialog_pin_order(0);
        normalize_dialog_pin_order(1);
    }

    // Folder updates do not carry the full ordering within either
    // destination. Membership above is exact and durable; a rate-limited
    // Inbox pass restores its canonical order, while Archive refreshes when
    // opened without blocking the account pts ledger.
    require_dialog_reconciliation();
    if (model_.archive_open &&
        (!dialogs_loading_ || dialogs_loading_folder_id_ != 1)) {
        archive_refresh_wanted_ = true;
    }
    return changed;
}

std::int32_t AppController::channel_max_unavailable_id(
    std::int64_t channel_id) const {
    const auto found = std::find_if(
        channel_available_ranges_.begin(), channel_available_ranges_.end(),
        [channel_id](const ChannelAvailableRange& range) {
            return range.channel_id == channel_id;
        });
    return found == channel_available_ranges_.end()
               ? 0
               : found->max_unavailable_id;
}

bool AppController::apply_channel_available_messages(
    std::int64_t channel_id, std::int32_t max_unavailable_id) {
    if (channel_id <= 0 || max_unavailable_id <= 0) return false;

    auto range = std::find_if(
        channel_available_ranges_.begin(), channel_available_ranges_.end(),
        [channel_id](const ChannelAvailableRange& known) {
            return known.channel_id == channel_id;
        });
    if (range == channel_available_ranges_.end()) {
        channel_available_ranges_.push_back(
            {channel_id, max_unavailable_id});
    } else {
        range->max_unavailable_id =
            std::max(range->max_unavailable_id, max_unavailable_id);
        max_unavailable_id = range->max_unavailable_id;
    }

    const mtproto::ApiPeerRef peer{
        mtproto::ApiPeerType::Channel, channel_id};
    const std::size_t index = canonical_index_for_peer_ref(peer);
    if (index == kNoIndex || index >= histories_.size() ||
        index >= history_loaded_.size() ||
        index >= history_complete_.size() ||
        index >= dialog_previews_.size()) {
        require_dialog_reconciliation();
        return false;
    }

    const auto unavailable = [max_unavailable_id](
                                 const mtproto::ApiMessage& message) {
        return message.id > 0 && message.id <= max_unavailable_id;
    };
    bool changed = false;
    std::vector<std::string> media_candidates;
    const auto collect_media = [this, &media_candidates](
                                   const mtproto::ApiMessage& message) {
        const std::string path =
            media_file_path(state_path_, message.media_info);
        if (!path.empty()) media_candidates.push_back(path);
    };
    std::vector<mtproto::ApiMessage>& history = histories_[index];
    for (const mtproto::ApiMessage& message : history) {
        if (unavailable(message)) collect_media(message);
    }
    const auto first_retained =
        std::remove_if(history.begin(), history.end(), unavailable);
    if (first_retained != history.end()) {
        history.erase(first_retained, history.end());
        changed = true;
    }
    if (unavailable(dialog_previews_[index])) {
        collect_media(dialog_previews_[index]);
        dialog_previews_[index] = {};
        changed = true;
    }
    if (loading_peer_.kind == mtproto::ApiPeerKind::Channel &&
        loading_peer_.user_id == channel_id) {
        const auto retained = std::remove_if(
            pending_history_.begin(), pending_history_.end(), unavailable);
        if (retained != pending_history_.end()) {
            pending_history_.erase(retained, pending_history_.end());
            changed = true;
        }
    }
    const bool media_download_is_hidden =
        pending_media_.active && pending_media_.message_id > 0 &&
        pending_media_.message_id <= max_unavailable_id &&
        pending_media_.peer.kind == mtproto::ApiPeerKind::Channel &&
        pending_media_.peer.user_id == channel_id;
    if (media_download_is_hidden) {
        if (!pending_media_.path.empty()) {
            media_candidates.push_back(pending_media_.path);
        }
        stop_media_key_thread();
        reset_media_transport(true);
        changed = true;
    }
    if (requested_media_.active && requested_media_.message_id > 0 &&
        requested_media_.message_id <= max_unavailable_id &&
        requested_media_.peer.kind == mtproto::ApiPeerKind::Channel &&
        requested_media_.peer.user_id == channel_id) {
        requested_media_ = {};
    }
    media_failures_.erase(
        std::remove_if(
            media_failures_.begin(), media_failures_.end(),
            [channel_id, max_unavailable_id](const MediaFailure& failure) {
                return failure.message_id > 0 &&
                       failure.message_id <= max_unavailable_id &&
                       failure.peer.kind == mtproto::ApiPeerKind::Channel &&
                       failure.peer.user_id == channel_id;
            }),
        media_failures_.end());

    const auto path_is_still_referenced = [this](const std::string& path) {
        const auto same_path = [this, &path](const mtproto::ApiMessage& message) {
            return media_file_path(state_path_, message.media_info) == path;
        };
        for (const auto& known_history : histories_) {
            if (std::any_of(known_history.begin(), known_history.end(),
                            same_path)) {
                return true;
            }
        }
        return std::any_of(dialog_previews_.begin(), dialog_previews_.end(),
                           same_path) ||
               std::any_of(pending_history_.begin(), pending_history_.end(),
                           same_path);
    };
    media_candidates.erase(
        std::remove_if(media_candidates.begin(), media_candidates.end(),
                       path_is_still_referenced),
        media_candidates.end());
    std::string media_error;
    if (!remove_cached_media_paths(media_candidates, &media_error)) {
        trace("could not remove all media from hidden channel history: " +
              media_error);
    }

    // The boundary itself is exact, but this update carries neither the new
    // top message nor the canonical dialog order. Refresh those projections;
    // range tombstones above keep older in-flight RPCs from winning the race.
    require_dialog_reconciliation();
    if (model_.chat_open &&
        history_index_for_dialog(model_.selected_dialog) == index) {
        refresh_open_history_after_dialogs_ = true;
    }
    return changed;
}

std::int64_t AppController::update_channel_id(
    const mtproto::ApiUpdate& update) const {
    if (update.channel_id > 0) return update.channel_id;
    if (update.peer.type == mtproto::ApiPeerType::Channel) {
        return update.peer.id;
    }
    if (update.message.peer.type == mtproto::ApiPeerType::Channel) {
        return update.message.peer.id;
    }
    return 0;
}

bool AppController::update_target_is_known(
    const mtproto::ApiUpdate& update) const {
    switch (update.kind) {
        case mtproto::ApiUpdateKind::NewMessage:
        case mtproto::ApiUpdateKind::EditMessage:
            return update.message.id > 0 &&
                   update.message.peer.type != mtproto::ApiPeerType::None &&
                   canonical_index_for_peer_ref(update.message.peer) !=
                       kNoIndex;
        case mtproto::ApiUpdateKind::ReadDiscussionInbox:
        case mtproto::ApiUpdateKind::ReadDiscussionOutbox:
            return update.max_id > 0 && update.topic_id > 0 &&
                update.peer.type == mtproto::ApiPeerType::Channel &&
                canonical_index_for_peer_ref(update.peer) != kNoIndex;
        case mtproto::ApiUpdateKind::ReadInbox:
        case mtproto::ApiUpdateKind::ReadOutbox: {
            const std::size_t index =
                canonical_index_for_peer_ref(update.peer);
            return update.max_id > 0 &&
                   update.peer.type != mtproto::ApiPeerType::None &&
                   index != kNoIndex && index < read_inbox_max_ids_.size() &&
                   index < server_read_inbox_max_ids_.size() &&
                   index < read_outbox_max_ids_.size() &&
                   index < read_report_due_us_.size() &&
                   index < unread_counts_.size();
        }
        case mtproto::ApiUpdateKind::DeleteMessages:
            // Account-scoped delete ids do not carry a peer. Applying them to
            // every loaded non-channel history is the exact represented
            // operation and is safe even when no matching message is cached.
            return !update.message_ids.empty() &&
                   std::all_of(update.message_ids.begin(),
                               update.message_ids.end(),
                               [](std::int32_t id) { return id > 0; }) &&
                   (update.peer.type == mtproto::ApiPeerType::None ||
                    canonical_index_for_peer_ref(update.peer) != kNoIndex);
        case mtproto::ApiUpdateKind::ReadMessageContents:
            // The account form has globally unique non-channel message ids;
            // the channel form names its independent id namespace.
            return !update.message_ids.empty() &&
                   std::all_of(update.message_ids.begin(),
                               update.message_ids.end(),
                               [](std::int32_t id) { return id > 0; }) &&
                   (update.peer.type == mtproto::ApiPeerType::None ||
                    canonical_index_for_peer_ref(update.peer) != kNoIndex);
        case mtproto::ApiUpdateKind::PinnedMessages:
            return update.peer.type != mtproto::ApiPeerType::None &&
                   canonical_index_for_peer_ref(update.peer) != kNoIndex &&
                   !update.message_ids.empty() &&
                   std::all_of(update.message_ids.begin(),
                               update.message_ids.end(),
                               [](std::int32_t id) { return id > 0; });
        case mtproto::ApiUpdateKind::MessageReactions:
            return update.message_id > 0 &&
                   update.peer.type != mtproto::ApiPeerType::None &&
                   update.peer.id != 0 &&
                   canonical_index_for_peer_ref(update.peer) != kNoIndex;
        case mtproto::ApiUpdateKind::FolderPeers:
            return !update.folder_peers.empty() &&
                   std::all_of(
                       update.folder_peers.begin(),
                       update.folder_peers.end(),
                       [this](const mtproto::ApiFolderPeer& item) {
                           return item.peer.type !=
                                      mtproto::ApiPeerType::None &&
                                  item.folder_id >= 0 &&
                                  canonical_index_for_peer_ref(item.peer) !=
                                      kNoIndex &&
                                  canonical_index_for_peer_ref(item.peer) != 0;
                       });
        case mtproto::ApiUpdateKind::DialogPinned:
            return update.folder_id > 1 ||
                   (update.folder_id >= 0 &&
                    update.peer.type != mtproto::ApiPeerType::None &&
                    canonical_index_for_peer_ref(update.peer) != kNoIndex);
        case mtproto::ApiUpdateKind::PinnedDialogs:
            if (update.folder_id > 1) return true;
            if (update.folder_id < 0) return false;
            if (!update.has_dialog_order) return true;
            return std::all_of(
                update.dialog_order.begin(), update.dialog_order.end(),
                [this](const mtproto::ApiPeerRef& peer) {
                    return peer.type != mtproto::ApiPeerType::None &&
                           canonical_index_for_peer_ref(peer) != kNoIndex;
                });
        case mtproto::ApiUpdateKind::ChannelAvailableMessages:
            return update.channel_id > 0 && update.available_min_id > 0 &&
                   canonical_index_for_peer_ref(
                       {mtproto::ApiPeerType::Channel,
                        update.channel_id}) != kNoIndex;
        case mtproto::ApiUpdateKind::WebPage:
            // Link-preview internals are not part of the current local model.
            // The channel form still needs a known channel so its independent
            // pts ledger cannot be advanced against an unidentified target.
            return !update.channel_scoped ||
                   (update.channel_id > 0 &&
                    canonical_index_for_peer_ref(
                        {mtproto::ApiPeerType::Channel,
                         update.channel_id}) != kNoIndex);
        case mtproto::ApiUpdateKind::ChannelTooLong: {
            const std::int64_t channel_id = update_channel_id(update);
            const mtproto::ChannelUpdateState* state =
                channel_update_state(channel_id);
            const mtproto::ApiInputPeer peer = channel_input_peer(channel_id);
            return channel_id > 0 && state && state->valid() &&
                   peer.kind == mtproto::ApiPeerKind::Channel;
        }
        default:
            return false;
    }
}

bool AppController::update_needs_dialog_reconciliation(
    const mtproto::ApiUpdate& update) const {
    switch (update.kind) {
        case mtproto::ApiUpdateKind::NewMessage:
        case mtproto::ApiUpdateKind::EditMessage:
        case mtproto::ApiUpdateKind::DeleteMessages:
        case mtproto::ApiUpdateKind::ReadMessageContents:
        case mtproto::ApiUpdateKind::PinnedMessages:
        case mtproto::ApiUpdateKind::MessageReactions:
        case mtproto::ApiUpdateKind::FolderPeers:
        case mtproto::ApiUpdateKind::DialogPinned:
        case mtproto::ApiUpdateKind::PinnedDialogs:
        case mtproto::ApiUpdateKind::WebPage:
        case mtproto::ApiUpdateKind::ChannelAvailableMessages:
        case mtproto::ApiUpdateKind::ReadInbox:
        case mtproto::ApiUpdateKind::ReadOutbox:
        case mtproto::ApiUpdateKind::ReadDiscussionInbox:
        case mtproto::ApiUpdateKind::ReadDiscussionOutbox:
        case mtproto::ApiUpdateKind::ChannelTooLong:
            return !update_target_is_known(update);
        case mtproto::ApiUpdateKind::Draft:
        case mtproto::ApiUpdateKind::Typing:
        case mtproto::ApiUpdateKind::UserStatus:
        case mtproto::ApiUpdateKind::MessageId:
        case mtproto::ApiUpdateKind::NotifySettings:
        case mtproto::ApiUpdateKind::PhoneCall:
        case mtproto::ApiUpdateKind::PhoneSignaling:
        case mtproto::ApiUpdateKind::Other:
            return false;
    }
    return true;
}

bool AppController::apply_update_content(const mtproto::ApiUpdate& update) {
    if (update.kind == mtproto::ApiUpdateKind::Draft) { apply_cloud_draft(update); return false; }
    if(update.kind==mtproto::ApiUpdateKind::Typing||update.kind==mtproto::ApiUpdateKind::UserStatus||
       update.kind==mtproto::ApiUpdateKind::NewMessage) {
        reconcile_presence_context();
        presence_.apply(update,platform::monotonic_time_microseconds(),session_.user_id);
        refresh_presence();
        // Presence must not trigger model rebuilds or dialog-cache SD writes.
        if(update.kind!=mtproto::ApiUpdateKind::NewMessage)return false;
    }
    switch (update.kind) {
        case mtproto::ApiUpdateKind::NotifySettings:
            return apply_notify_update(update);
        case mtproto::ApiUpdateKind::NewMessage:
            return apply_new_message(update.message);
        case mtproto::ApiUpdateKind::EditMessage:
            return apply_edited_message(update.message);
        case mtproto::ApiUpdateKind::DeleteMessages:
            return apply_deleted_messages(update.message_ids, update.peer);
        case mtproto::ApiUpdateKind::ReadMessageContents:
            return apply_read_message_contents(update.message_ids,
                                               update.peer);
        case mtproto::ApiUpdateKind::PinnedMessages:
            return apply_pinned_messages(update.message_ids, update.peer,
                                         update.pinned);
        case mtproto::ApiUpdateKind::MessageReactions:
            return apply_message_reactions(update.peer, update.message_id,
                                           update.reactions);
        case mtproto::ApiUpdateKind::FolderPeers:
            return apply_folder_peers(update.folder_peers);
        case mtproto::ApiUpdateKind::DialogPinned:
            return apply_dialog_pin(update.peer, update.folder_id,
                                    update.pinned);
        case mtproto::ApiUpdateKind::PinnedDialogs:
            return apply_pinned_dialog_order(
                update.dialog_order, update.folder_id,
                update.has_dialog_order);
        case mtproto::ApiUpdateKind::WebPage:
            // We intentionally retain only the message text and the generic
            // link-preview label, so there is no represented field to mutate.
            return false;
        case mtproto::ApiUpdateKind::ChannelAvailableMessages:
            return apply_channel_available_messages(update.channel_id,
                                                    update.available_min_id);
        case mtproto::ApiUpdateKind::ReadInbox:
        case mtproto::ApiUpdateKind::ReadOutbox:
        case mtproto::ApiUpdateKind::ReadDiscussionInbox:
        case mtproto::ApiUpdateKind::ReadDiscussionOutbox:
            return apply_read_update(update);
        default:
            return false;
    }
}

bool AppController::apply_channel_update(const mtproto::ApiUpdate& update,
                                         bool enforce_ledger,
                                         bool& state_changed) {
    std::int64_t channel_id = update.channel_id;
    if (channel_id <= 0 && update.peer.type == mtproto::ApiPeerType::Channel) {
        channel_id = update.peer.id;
    }
    if (channel_id <= 0 &&
        update.message.peer.type == mtproto::ApiPeerType::Channel) {
        channel_id = update.message.peer.id;
    }
    if (channel_id <= 0) {
        require_dialog_reconciliation();
        return apply_update_content(update);
    }

    mtproto::ChannelUpdateState* state = channel_update_state(channel_id);
    if (update.kind == mtproto::ApiUpdateKind::ChannelTooLong) {
        if (state && state->valid()) {
            schedule_channel_update_sync(channel_id, "updateChannelTooLong",
                                         true);
        } else {
            // The optional pts is the remote end of an unknown range, not a
            // cursor we may accept without applying that range. Reconcile the
            // dialog (and an open history) before getDialogs establishes the
            // first trustworthy channel baseline.
            require_dialog_reconciliation();
        }
        return false;
    }
    if (!enforce_ledger || update.pts <= 0) {
        return apply_update_content(update);
    }
    if (!state) {
        // A live event is not a trustworthy baseline. An older cache format
        // may contain this channel's messages but no channel pts, and edits or
        // deletes may have happened before the event we just received. Drop
        // that stale local projection, let getDialogs establish a server
        // baseline, and make the next open replace the history in full.
        const mtproto::ApiPeerRef peer_ref{
            mtproto::ApiPeerType::Channel, channel_id};
        const std::size_t index = canonical_index_for_peer_ref(peer_ref);
        bool invalidated = false;
        if (index != kNoIndex && index < histories_.size() &&
            index < history_loaded_.size() &&
            index < history_complete_.size() &&
            index < dialog_previews_.size()) {
            invalidated = !histories_[index].empty() ||
                          history_loaded_[index] || history_complete_[index] ||
                          dialog_previews_[index].id != 0;
            histories_[index].clear();
            history_loaded_[index] = false;
            history_complete_[index] = false;
            dialog_previews_[index] = {};
        }
        require_dialog_reconciliation();
        return invalidated;
    }

    const std::int64_t expected =
        static_cast<std::int64_t>(state->pts) +
        std::max<std::int32_t>(0, update.pts_count);
    if (expected > update.pts) {
        return false;
    }
    if (expected < update.pts) {
        // Displaying the event is safe; getChannelDifference replays the
        // missing range and message-id deduplication canonicalizes the view.
        schedule_channel_update_sync(channel_id, "channel pts gap", false);
        if (!update_target_is_known(update)) {
            require_dialog_reconciliation();
            return false;
        }
        return apply_update_content(update);
    }
    if (!update_target_is_known(update)) {
        require_dialog_reconciliation();
        schedule_channel_update_sync(channel_id,
                                     "channel update target is unknown", true);
        return false;
    }
    const bool changed = apply_update_content(update);
    if (update.pts > state->pts) {
        state->pts = update.pts;
        state_changed = true;
    }
    return changed;
}

bool AppController::apply_updates(const mtproto::UpdatesResult& updates) {
    for (const mtproto::ApiUser& user : updates.users) {
        (void)ensure_user_dialog(user);
    }
    for (const mtproto::ApiChat& chat : updates.chats) {
        (void)ensure_chat_dialog(chat);
    }

    if(updates.seq==0&&!updates.too_long&&!updates.has_unhandled&&
       !updates.updates.empty()&&std::all_of(updates.updates.begin(),updates.updates.end(),
        [](const mtproto::ApiUpdate& u){return u.kind==mtproto::ApiUpdateKind::Draft||u.kind==mtproto::ApiUpdateKind::Typing||u.kind==mtproto::ApiUpdateKind::UserStatus||u.kind==mtproto::ApiUpdateKind::PhoneCall||u.kind==mtproto::ApiUpdateKind::PhoneSignaling;})) {
        const auto now=platform::unix_time_microseconds()/1000000+runtime_state_.time_offset_seconds;
        for(const auto& u:updates.updates)
            if(u.kind!=mtproto::ApiUpdateKind::Typing||updates.date<=0||now-updates.date<6)
                (void)apply_update_content(u);
        return false; // No durable pts/seq or dialog content changed.
    }

    const mtproto::UpdateState previous_update_state = update_state_;
    const std::vector<mtproto::ChannelUpdateState> previous_channel_states =
        channel_update_states_;
    const bool ledger_ready = has_update_state_ && update_state_.valid() &&
                              update_sync_phase_ == UpdateSyncPhase::Idle &&
                              updates_request_id_ == 0 && !cache_continuation_pending();
    const std::int32_t seq_start =
        updates.seq_start > 0 ? updates.seq_start : updates.seq;
    const bool stale_seq = has_update_state_ && update_state_.valid() &&
                           updates.seq > 0 && seq_start <= update_state_.seq;
    bool account_state_changed = false;
    bool channel_state_changed = false;
    std::vector<std::int64_t> touched_channels;
    const bool unhandled_stateful = std::any_of(
        updates.updates.begin(), updates.updates.end(),
        [](const mtproto::ApiUpdate& update) {
            return update.kind == mtproto::ApiUpdateKind::Other &&
                   (update.pts > 0 || update.pts_count > 0 ||
                    update.channel_scoped);
        });
    bool gap = unhandled_stateful ||
               (updates.has_unhandled && updates.seq > 0 && !stale_seq);
    if (updates.has_unhandled && !stale_seq) {
        require_dialog_reconciliation();
    }
    if (!ledger_ready &&
        (updates.seq > 0 || updates.too_long || std::any_of(updates.updates.begin(),updates.updates.end(),
            [](const mtproto::ApiUpdate& u){return u.kind!=mtproto::ApiUpdateKind::Typing&&u.kind!=mtproto::ApiUpdateKind::UserStatus;}))) {
        // A push racing getState/getDifference is still safe to display. The
        // next difference starts from the authoritative response cursor and
        // deduplicates it by message id.
        update_sync_again_ = true;
    }
    if (ledger_ready && updates.seq > 0) {
        if (!stale_seq && static_cast<std::int64_t>(seq_start) !=
                              static_cast<std::int64_t>(update_state_.seq) + 1) {
            gap = true;
        }
    }

    bool changed = false;
    for (const mtproto::ApiUpdate& update : updates.updates) {
        // Message-box pts are independent of the enclosing seq. A replayed
        // container can still fill a channel/account pts gap, but its other
        // events must not undo a newer pin, draft or notification setting.
        if (stale_seq && update.pts <= 0 && update.pts_count <= 0) continue;
        if(update.kind==mtproto::ApiUpdateKind::Typing&&updates.date>0&&
           platform::unix_time_microseconds()/1000000+runtime_state_.time_offset_seconds-updates.date>=6)
            continue; // Delayed transient events cannot restart an expired indicator.

        if (update.kind == mtproto::ApiUpdateKind::Other) {
            if (update.channel_scoped && update.channel_id > 0) {
                schedule_channel_update_sync(
                    update.channel_id, "unsupported live channel update",
                    true);
            }
            continue;
        }
        if (update.channel_scoped) {
            const std::int64_t channel_id = update_channel_id(update);
            if (channel_id > 0 &&
                std::find(touched_channels.begin(), touched_channels.end(),
                          channel_id) == touched_channels.end()) {
                touched_channels.push_back(channel_id);
            }
            if (update_needs_dialog_reconciliation(update)) {
                // Do not let the enclosing seq cursor make an unknown
                // channel event unreplayable before getDialogs supplies its
                // access hash and initial channel pts.
                require_dialog_reconciliation();
                gap = true;
                continue;
            }
            changed = apply_channel_update(update, true,
                                           channel_state_changed) || changed;
            continue;
        }
        if (update_needs_dialog_reconciliation(update)) {
            // Container seq/date and account pts must not advance past a
            // supported payload that this cache cannot actually represent.
            // getDialogs supplies the missing peer before getDifference
            // replays the same update against a known target.
            require_dialog_reconciliation();
            gap = true;
            continue;
        }
        if (update.kind == mtproto::ApiUpdateKind::MessageId) {
            // Delivery mappings are consumed by the matching send RPC. A
            // standalone replay has no presentation state to apply, but it
            // also must not manufacture a peer gap.
            continue;
        }
        bool apply = true;
        bool commit_pts = false;
        if (ledger_ready && !gap && !update.channel_scoped &&
            update.pts_count > 0 && update.pts > 0) {
            if (update.pts <= update_state_.pts) {
                apply = false;
            } else if (update.pts == update_state_.pts + update.pts_count) {
                commit_pts = true;
            } else {
                // Keep the visible update, but never jump the cursor over an
                // unseen range. getDifference will replay it canonically.
                gap = true;
            }
        }
        if (!apply) continue;
        changed = apply_update_content(update) || changed;
        if (commit_pts) {
            update_state_.pts = update.pts;
            account_state_changed = true;
        }
    }
    if (ledger_ready && !gap && !stale_seq && updates.seq > update_state_.seq) {
        update_state_.seq = updates.seq;
        account_state_changed = true;
    }
    if (ledger_ready && !gap && !stale_seq && updates.date > update_state_.date) {
        update_state_.date = updates.date;
        account_state_changed = true;
    }
    if (updates.too_long) {
        gap = true;
    }
    if (gap) {
        schedule_update_sync(updates.too_long ? "updatesTooLong"
                                             : "update cursor gap");
    }
    if (changed) {
        rebuild_model();
    }
    if (changed || account_state_changed || channel_state_changed) {
        std::string cache_error;
        if (!request_cache_checkpoint(cache_error)) {
            trace("could not persist update cache: " + cache_error);
            // Keep the process cursor at the same crash-safe position as the
            // disk snapshot. Visible content may stay in memory; replay is
            // idempotent by message id once storage becomes writable again.
            if (account_state_changed) {
                update_state_ = previous_update_state;
                schedule_update_sync("live account cursor was not saved");
            }
            if (channel_state_changed) {
                channel_update_states_ = previous_channel_states;
                for (const std::int64_t channel_id : touched_channels) {
                    schedule_channel_update_sync(
                        channel_id, "live channel cursor was not saved", false);
                }
            }
        }
    }
    return changed;
}

std::int32_t AppController::latest_known_message_id(
    std::size_t canonical_index) const {
    if (canonical_index >= histories_.size() ||
        canonical_index >= dialog_previews_.size()) {
        return 0;
    }
    std::int32_t latest =
        std::max<std::int32_t>(0, dialog_previews_[canonical_index].id);
    for (const mtproto::ApiMessage& message : histories_[canonical_index]) {
        latest = std::max(latest, message.id);
    }
    return latest;
}

void AppController::reset_notifications(bool clear_settings) {
    notify_request_id_ = 0;
    notify_retry_us_ = 0;
    notify_queries_.clear();
    notify_categories_ready_ = 0;
    notifications_caught_up_ = false;
    live_notice_context_ = false;
    notification_started_at_ = static_cast<std::int32_t>(platform::unix_time_microseconds() / 1000000LL + runtime_state_.time_offset_seconds);
    model_.incoming_notices.clear();
    model_.notification_serial = notification_sequence_;
    if (clear_settings) {
        peer_notify_settings_.clear();
        category_notify_settings_ = {};
        category_notify_revisions_ = {};
        notify_revision_ = 0;
        read_cache_dirty_ = false;
        read_cache_retry_us_ = 0;
    }
}

void AppController::enqueue_notify_query(mtproto::ApiNotifyScope scope,
    const mtproto::ApiInputPeer& peer, std::int32_t topic_id) {
    if (scope == mtproto::ApiNotifyScope::Unsupported ||
        ((scope == mtproto::ApiNotifyScope::Peer || scope == mtproto::ApiNotifyScope::ForumTopic) &&
         !input_peer_usable(peer))) return;
    if (std::any_of(notify_queries_.begin(), notify_queries_.end(), [&](const NotifyQuery& q) {
        return q.scope == scope && q.topic_id == topic_id && peers_equal(q.peer, peer);
    })) return;
    if (notify_queries_.size() < 64) notify_queries_.push_back({scope, peer, topic_id, 0});
}

void AppController::maybe_send_notify_query() {
    if (auth_mode_ || !api_initialized_ || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open || notify_request_id_ != 0) return;
    const auto now = platform::unix_time_microseconds();
    if (now < notify_retry_us_ || now < flood_wait_until_us_) return;
    const std::array<mtproto::ApiNotifyScope, 3> categories = {
        mtproto::ApiNotifyScope::Users, mtproto::ApiNotifyScope::Chats, mtproto::ApiNotifyScope::Broadcasts};
    for (std::size_t index = 0; index < categories.size(); ++index) {
        if ((notify_categories_ready_ & (1U << index)) == 0) enqueue_notify_query(categories[index]);
    }
    if (notify_queries_.empty()) return;
    auto& query = notify_queries_.front();
    query.revision = notify_revision_;
    const auto request = mtproto::make_get_notify_settings(query.scope, query.peer, query.topic_id);
    std::string error;
    if (request.empty() || !connection_->send_rpc(request, notify_request_id_, error)) {
        notify_request_id_ = 0;
        notify_retry_us_ = now + 3000000LL;
    }
}

bool AppController::store_notify_settings(mtproto::ApiNotifyScope scope,
    const mtproto::ApiInputPeer& peer, std::int32_t topic_id,
    const mtproto::ApiNotifySettings& settings, std::uint64_t response_revision) {
    if (!settings.known || settings.mute_until < 0) return false;
    mtproto::ApiNotifySettings* target = nullptr;
    std::uint64_t* revision = nullptr;
    int category = -1;
    if (scope == mtproto::ApiNotifyScope::Users) category = 0;
    if (scope == mtproto::ApiNotifyScope::Chats) category = 1;
    if (scope == mtproto::ApiNotifyScope::Broadcasts) category = 2;
    if (category >= 0) {
        target = &category_notify_settings_[category];
        revision = &category_notify_revisions_[category];
    } else if (scope == mtproto::ApiNotifyScope::Peer || scope == mtproto::ApiNotifyScope::ForumTopic) {
        if (!input_peer_usable(peer) || (scope == mtproto::ApiNotifyScope::ForumTopic &&
            (peer.kind != mtproto::ApiPeerKind::Channel || topic_id <= 0))) return false;
        if (scope == mtproto::ApiNotifyScope::Peer) topic_id = 0;
        auto found = std::find_if(peer_notify_settings_.begin(), peer_notify_settings_.end(), [&](const auto& entry) {
            return entry.topic_id == topic_id && peers_equal(entry.peer, peer);
        });
        if (found == peer_notify_settings_.end()) {
            if (peer_notify_settings_.size() >= 4096) peer_notify_settings_.erase(peer_notify_settings_.begin());
            peer_notify_settings_.push_back({peer, {}, topic_id, 0});
            found = std::prev(peer_notify_settings_.end());
        }
        target = &found->settings;
        revision = &found->revision;
    } else return false;
    // A live mute/unmute received after a request wins over that older response.
    if (*revision > response_revision) return false;
    const bool changed = target->known != settings.known ||
        target->has_mute_until != settings.has_mute_until || target->mute_until != settings.mute_until;
    *target = settings;
    *revision = ++notify_revision_;
    if (category >= 0) notify_categories_ready_ |= static_cast<std::uint8_t>(1U << category);
    if (topic_id > 0) if (auto* forum = forum_cache(peer)) for (auto& topic : forum->topics) {
        if (topic.id == topic_id) topic.notify_settings = settings;
    }
    return changed;
}

bool AppController::handle_notify_query_event(const mtproto::ConnectionEvent& event) {
    if (notify_request_id_ == 0 || event.value != notify_request_id_) return false;
    if (event.type == mtproto::ConnectionEventType::OutgoingMessageRetried) {
        notify_request_id_ = event.replacement_message_id;
        return true;
    }
    if (event.type != mtproto::ConnectionEventType::RpcResult &&
        event.type != mtproto::ConnectionEventType::RpcError) return false;
    notify_request_id_ = 0;
    if (notify_queries_.empty()) return true;
    mtproto::ApiNotifySettings settings;
    std::string error;
    if (event.type == mtproto::ConnectionEventType::RpcResult &&
        mtproto::parse_notify_settings(event.body, settings, error)) {
        const auto query = notify_queries_.front();
        notify_queries_.erase(notify_queries_.begin());
        (void)store_notify_settings(query.scope, query.peer, query.topic_id, settings, query.revision);
        if (!request_cache_checkpoint(error)) trace("could not persist notification settings: " + error);
        notify_retry_us_ = 0;
    } else {
        const auto seconds = std::max<std::int32_t>(3, parse_flood_wait_seconds(event.detail));
        notify_retry_us_ = std::max<std::int64_t>(platform::unix_time_microseconds() +
            static_cast<std::int64_t>(seconds) * 1000000LL, flood_wait_until_us_);
    }
    return true;
}

bool AppController::apply_notify_update(const mtproto::ApiUpdate& update) {
    mtproto::ApiInputPeer peer;
    if (update.notify_scope == mtproto::ApiNotifyScope::Peer ||
        update.notify_scope == mtproto::ApiNotifyScope::ForumTopic) {
        const auto index = canonical_index_for_peer_ref(update.peer);
        if (index == kNoIndex || (index > 0 && index - 1 >= contacts_.size())) return false;
        if (index > 0) peer = contacts_[index - 1].peer;
    }
    return store_notify_settings(update.notify_scope, peer, update.topic_id, update.notify_settings);
}

bool AppController::notification_is_allowed(const mtproto::ApiInputPeer& peer, std::int32_t topic_id) {
    const auto find = [&](std::int32_t topic) -> const mtproto::ApiNotifySettings* {
        const auto entry = std::find_if(peer_notify_settings_.begin(), peer_notify_settings_.end(), [&](const auto& item) {
            return item.topic_id == topic && peers_equal(item.peer, peer);
        });
        return entry == peer_notify_settings_.end() ? nullptr : &entry->settings;
    };
    const auto now = platform::unix_time_microseconds() / 1000000LL + runtime_state_.time_offset_seconds;
    if (topic_id > 0) {
        const auto* settings = find(topic_id);
        if (!settings || !settings->known) {
            enqueue_notify_query(mtproto::ApiNotifyScope::ForumTopic, peer, topic_id);
            return false;
        }
        if (settings->has_mute_until) return settings->mute_until <= now;
    }
    const auto* settings = find(0);
    if (!settings || !settings->known) {
        enqueue_notify_query(mtproto::ApiNotifyScope::Peer, peer);
        return false;
    }
    if (settings->has_mute_until) return settings->mute_until <= now;
    std::size_t category = peer.kind == mtproto::ApiPeerKind::User ? 0 : 1;
    const auto index = canonical_index_for_peer(peer);
    if (index > 0 && index - 1 < contacts_.size() && contacts_[index - 1].broadcast) category = 2;
    const auto& inherited = category_notify_settings_[category];
    // At the category root an omitted mute_until is Telegram's default unmute.
    return inherited.known && (!inherited.has_mute_until || inherited.mute_until <= now);
}

void AppController::queue_live_notice(const mtproto::ApiMessage& message) {
    if (!live_notice_context_ || !notifications_caught_up_ || notify_categories_ready_ != 7 ||
        message.id <= 0 || message.outgoing || message.silent ||
        (notification_started_at_ > 0 && message.timestamp < notification_started_at_ - 5) ||
        (message.sender.type == mtproto::ApiPeerType::User && message.sender.id == session_.user_id)) return;
    const auto index = canonical_index_for_peer_ref(message.peer);
    if (index == kNoIndex || index == 0 || index - 1 >= contacts_.size()) return;
    const auto peer = contacts_[index - 1].peer;
    if (!notification_is_allowed(peer, message.topic_id)) return;
    if (model_.incoming_notices.size() >= 32) model_.incoming_notices.erase(model_.incoming_notices.begin());
    model_.notification_serial = ++notification_sequence_;
    model_.incoming_notices.push_back({notification_sequence_, dialog_model_id(peer, session_.user_id),
                                       message.topic_id, message.id});
}

void AppController::retry_read_cache() {
    if (cache_write_) return;
    if (!read_cache_dirty_ || session_.user_id <= 0 ||
        platform::unix_time_microseconds() < read_cache_retry_us_) return;
    read_cache_retry_us_ = 0;
    std::string error;
    if (!request_cache_checkpoint(error)) read_cache_retry_us_ = platform::unix_time_microseconds() + 1000000LL;
}

void AppController::queue_topic_read_report(cache::ForumTopicHistoryCache& history,
                                            bool immediate) {
    if (history.local_read_inbox_max_id <= history.server_read_inbox_max_id) {
        history.read_report_due_us = 0;
    } else if (immediate) {
        history.read_report_due_us = 1;
    } else if (history.read_report_due_us == 0) {
        history.read_report_due_us = std::max<std::int64_t>(
            1, platform::unix_time_microseconds() + kReadReceiptDelayUs);
    }
}

void AppController::mark_visible_read(const ui::UiAction& action) {
    if (!history_action_matches(action) || action.value <= 0) return;
    const std::size_t index = history_index_for_dialog(action.dialog_index);
    if (index == kNoIndex || index >= histories_.size()) return;
    const auto has_incoming = [&action](const std::vector<mtproto::ApiMessage>& messages) {
        return std::any_of(messages.begin(), messages.end(), [&action](const auto& message) {
            return message.id == action.value && !message.outgoing;
        });
    };
    if (action.topic_id == 0) {
        if (!has_incoming(histories_[index])) return;
        const auto before = read_inbox_max_ids_[index];
        mark_read(index, action.value);
        if (before != read_inbox_max_ids_[index]) rebuild_model();
        return;
    }
    auto* history = forum_topic_history(active_forum_peer_, action.topic_id, false);
    if (!history || !has_incoming(history->messages) ||
        action.value <= history->local_read_inbox_max_id) return;
    const auto old_local = history->local_read_inbox_max_id;
    int newly_seen = 0;
    for (const auto& message : history->messages) {
        if (!message.outgoing && message.id > old_local && message.id <= action.value) ++newly_seen;
    }
    history->local_read_inbox_max_id = action.value;
    queue_topic_read_report(*history, false);
    if (auto* forum = forum_cache(active_forum_peer_)) for (auto& topic : forum->topics) {
        if (topic.id != action.topic_id) continue;
        const int old_unread = topic.unread_count;
        topic.unread_count = action.value >= topic.top_message ? 0 : std::max(0, old_unread - newly_seen);
        unread_counts_[index] = std::max(0, unread_counts_[index] -
                                         std::max(0, old_unread - static_cast<int>(topic.unread_count)));
    }
    std::string cache_error;
    if (!request_cache_checkpoint(cache_error)) {
        read_cache_dirty_ = true;
        read_cache_retry_us_ = platform::unix_time_microseconds() + 1000000LL;
        trace("could not persist local topic read state: " + cache_error);
    }
    rebuild_model();
}

void AppController::queue_read_report(std::size_t canonical_index,
                                      bool immediate) {
    if (canonical_index == kNoIndex ||
        canonical_index >= read_inbox_max_ids_.size() ||
        canonical_index >= server_read_inbox_max_ids_.size() ||
        canonical_index >= read_report_due_us_.size()) {
        return;
    }
    if (read_inbox_max_ids_[canonical_index] <=
        server_read_inbox_max_ids_[canonical_index]) {
        read_report_due_us_[canonical_index] = 0;
        return;
    }
    if (immediate) {
        read_report_due_us_[canonical_index] = 1;
        return;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    read_report_due_us_[canonical_index] =
        std::max<std::int64_t>(1, now + kReadReceiptDelayUs);
}

void AppController::maybe_send_read_report(bool force) {
    if (read_request_id_ != 0 || auth_mode_ || !api_initialized_ ||
        !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        return;
    }
    // Keep the account cursor single-writer while getDifference is being
    // applied. Channel catch-up is independent and must not starve receipts
    // when an account follows many channels.
    if (!force && (updates_request_id_ != 0 ||
                   update_sync_phase_ != UpdateSyncPhase::Idle)) {
        return;
    }

    const std::int64_t now = platform::unix_time_microseconds();
    if (flood_wait_until_us_ > now) {
        return;
    }
    for (std::size_t index = 0; index < read_inbox_max_ids_.size(); ++index) {
        if (index >= server_read_inbox_max_ids_.size() ||
            index >= read_report_due_us_.size()) {
            return;
        }
        if (read_inbox_max_ids_[index] <=
            server_read_inbox_max_ids_[index]) {
            read_report_due_us_[index] = 0;
            continue;
        }
        const std::int64_t due = read_report_due_us_[index];
        if (due == 0 || (!force && due > now)) continue;

        // AyuGram ghost mode: read locally, tell nobody — except the chat
        // markReadAfterSend has just opened up.
        if (!ayu::config().send_read_packets && index != ayu_read_index_) continue;
        mtproto::ApiInputPeer peer{};
        if (index > 0) {
            if (index - 1 >= contacts_.size()) continue;
            peer = contacts_[index - 1].peer;
        }
        const std::int32_t target = std::min(read_inbox_max_ids_[index], durable_read_limit(peer));
        if (target <= server_read_inbox_max_ids_[index]) continue;
        const std::vector<std::uint8_t> request =
            mtproto::make_read_history(peer, target);
        std::string error;
        if (request.empty() ||
            !connection_->send_rpc(request, read_request_id_, error)) {
            const std::size_t slot = std::min<std::size_t>(
                read_retry_attempt_, kReadRetryDelaysUs.size() - 1);
            read_report_due_us_[index] =
                std::max(now + kReadRetryDelaysUs[slot],
                         flood_wait_until_us_);
            if (read_retry_attempt_ <
                std::numeric_limits<std::uint8_t>::max()) {
                ++read_retry_attempt_;
            }
            trace("could not queue read receipt: " +
                  (error.empty() ? std::string("invalid request") : error));
            return;
        }
        active_read_peer_ = peer;
        active_read_max_id_ = target;
        if (index == ayu_read_index_) ayu_read_index_ = kNoIndex;
        trace_read_ledger("rpc-send", index);
        read_report_due_us_[index] = 0;
        return;
    }

    for (auto& history : forum_topic_histories_) {
        if (history.local_read_inbox_max_id <= history.server_read_inbox_max_id) {
            history.read_report_due_us = 0;
            continue;
        }
        if (history.read_report_due_us == 0 ||
            (!force && history.read_report_due_us > now)) continue;
        const auto target = std::min(history.local_read_inbox_max_id, durable_read_limit(history.peer, history.topic_id));
        if (target <= history.server_read_inbox_max_id) continue;
        const auto request = mtproto::make_read_discussion(
            history.peer, history.topic_id, target);
        std::string error;
        if (request.empty() || !connection_->send_rpc(request, read_request_id_, error)) {
            const auto slot = std::min<std::size_t>(read_retry_attempt_, kReadRetryDelaysUs.size() - 1);
            history.read_report_due_us = std::max(now + kReadRetryDelaysUs[slot], flood_wait_until_us_);
            if (read_retry_attempt_ < std::numeric_limits<std::uint8_t>::max()) ++read_retry_attempt_;
            trace("could not queue topic read receipt: " + error);
            return;
        }
        active_read_peer_ = history.peer;
        active_read_topic_id_ = history.topic_id;
        active_read_max_id_ = target;
        history.read_report_due_us = 0;
        return;
    }
}

void AppController::finish_read_report(
    const std::vector<std::uint8_t>& body) {
    const mtproto::ApiInputPeer peer = active_read_peer_;
    const std::int32_t target = active_read_max_id_;
    const std::int32_t topic_id = active_read_topic_id_;
    std::string error;
    mtproto::AffectedMessagesResult affected;
    bool accepted = false;
    if (peer.kind == mtproto::ApiPeerKind::Channel) {
        if (!mtproto::parse_bool_result(body, accepted, error) || !accepted) {
            fail_read_report(error.empty()
                                 ? "Telegram did not accept the read receipt"
                                 : error);
            return;
        }
    } else if (!mtproto::parse_affected_messages(body, affected, error)) {
        fail_read_report(error);
        return;
    }

    read_request_id_ = 0;
    active_read_peer_ = {};
    active_read_max_id_ = 0;
    active_read_topic_id_ = 0;
    read_retry_attempt_ = 0;

    if (topic_id > 0) {
        if (auto* history = forum_topic_history(peer, topic_id, false)) {
            history->server_read_inbox_max_id = std::max(history->server_read_inbox_max_id, target);
            history->local_read_inbox_max_id = std::max(history->local_read_inbox_max_id, target);
            queue_topic_read_report(*history, true);
        }
        if (auto* forum = forum_cache(peer)) for (auto& topic : forum->topics) {
            if (topic.id == topic_id) topic.read_inbox_max_id = std::max(topic.read_inbox_max_id, target);
        }
        std::string cache_error;
        if (!request_cache_checkpoint(cache_error)) {
            read_cache_dirty_ = true;
            read_cache_retry_us_ = platform::unix_time_microseconds() + 1000000LL;
            trace("could not persist topic read receipt: " + cache_error);
        }
        rebuild_model();
        return;
    }
    const mtproto::UpdateState previous_update_state = update_state_;
    bool changed = false;
    bool cursor_changed = false;
    const std::size_t index = canonical_index_for_peer(peer);
    if (index != kNoIndex && index < read_inbox_max_ids_.size() &&
        index < server_read_inbox_max_ids_.size() &&
        index < read_report_due_us_.size()) {
        const std::int32_t acknowledged = std::max<std::int32_t>(0, target);
        const std::int32_t old_server = server_read_inbox_max_ids_[index];
        read_inbox_max_ids_[index] =
            std::max(read_inbox_max_ids_[index], acknowledged);
        server_read_inbox_max_ids_[index] =
            std::max(server_read_inbox_max_ids_[index], acknowledged);
        changed = server_read_inbox_max_ids_[index] != old_server;
        if (read_inbox_max_ids_[index] >
            server_read_inbox_max_ids_[index]) {
            read_report_due_us_[index] = 1;
        } else {
            read_report_due_us_[index] = 0;
        }
    }

    if (peer.kind != mtproto::ApiPeerKind::Channel) {
        if (has_update_state_ && update_state_.valid()) {
            if (affected.pts > update_state_.pts) {
                if (affected.pts_count >= 0 &&
                    affected.pts == update_state_.pts + affected.pts_count) {
                    update_state_.pts = affected.pts;
                    changed = true;
                    cursor_changed = true;
                } else {
                    schedule_update_sync("read receipt cursor gap");
                }
            }
        } else {
            schedule_update_sync("read receipt needs update state");
        }
    }

    trace_read_ledger("rpc-ack", index);
    std::string cache_error;
    if (!request_cache_checkpoint(cache_error)) {
        trace_read_ledger("cache-fail", index);
        read_cache_dirty_ = true;
        read_cache_retry_us_ = platform::unix_time_microseconds() + 1000000LL;
        trace("could not persist read receipt: " + cache_error);
        if (cursor_changed) {
            // Telegram accepted the read receipt, so the next difference will
            // recover it. Keep the durable account cursor behind until the
            // local snapshot can be written successfully.
            update_state_ = previous_update_state;
            schedule_update_sync("read receipt cursor was not saved");
        }
    }
    if (changed) rebuild_model();
}

void AppController::fail_read_report(const std::string& detail) {
    const mtproto::ApiInputPeer peer = active_read_peer_;
    const std::int32_t target = active_read_max_id_;
    const std::int32_t topic_id = active_read_topic_id_;
    read_request_id_ = 0;
    active_read_peer_ = {};
    active_read_max_id_ = 0;
    active_read_topic_id_ = 0;

    const std::size_t index = canonical_index_for_peer(peer);
    trace_read_ledger("rpc-fail", index);
    if (topic_id > 0 && target > 0) {
        if (auto* history = forum_topic_history(peer, topic_id, false)) {
            history->local_read_inbox_max_id = std::max(history->local_read_inbox_max_id, target);
            const auto slot = std::min<std::size_t>(read_retry_attempt_, kReadRetryDelaysUs.size() - 1);
            history->read_report_due_us = std::max(platform::unix_time_microseconds() +
                                                 kReadRetryDelaysUs[slot], flood_wait_until_us_);
            if (read_retry_attempt_ < std::numeric_limits<std::uint8_t>::max()) ++read_retry_attempt_;
        }
    } else if (target > 0 && index != kNoIndex &&
        index < read_inbox_max_ids_.size() &&
        index < server_read_inbox_max_ids_.size() &&
        index < read_report_due_us_.size()) {
        read_inbox_max_ids_[index] =
            std::max(read_inbox_max_ids_[index], target);
        const std::size_t slot = std::min<std::size_t>(
            read_retry_attempt_, kReadRetryDelaysUs.size() - 1);
        const std::int64_t now = platform::unix_time_microseconds();
        read_report_due_us_[index] = std::max(
            now + kReadRetryDelaysUs[slot], flood_wait_until_us_);
        if (read_retry_attempt_ <
            std::numeric_limits<std::uint8_t>::max()) {
            ++read_retry_attempt_;
        }
    }
    trace("read receipt failed: " +
          (detail.empty() ? std::string("unknown error") : detail));
}

void AppController::requeue_active_read_report(bool immediate) {
#if defined(TG3DS_READ_LEDGER_TRACE)
    for (std::size_t index = 0; index < histories_.size(); ++index) {
        trace_read_ledger("reconnect", index);
    }
#endif
    if (active_read_topic_id_ > 0 && active_read_max_id_ > 0) {
        if (auto* history = forum_topic_history(active_read_peer_, active_read_topic_id_, false)) {
            history->local_read_inbox_max_id = std::max(history->local_read_inbox_max_id, active_read_max_id_);
            queue_topic_read_report(*history, immediate);
        }
    } else if (active_read_max_id_ > 0) {
        const std::size_t index = canonical_index_for_peer(active_read_peer_);
        if (index != kNoIndex && index < read_inbox_max_ids_.size()) {
            read_inbox_max_ids_[index] =
                std::max(read_inbox_max_ids_[index], active_read_max_id_);
            queue_read_report(index, immediate);
        }
    }
    read_request_id_ = 0;
    active_read_peer_ = {};
    active_read_max_id_ = 0;
    active_read_topic_id_ = 0;
}

bool AppController::apply_read_update(const mtproto::ApiUpdate& update) {
    if (update.max_id <= 0 || update.peer.type == mtproto::ApiPeerType::None) {
        return false;
    }
    const std::size_t index = canonical_index_for_peer_ref(update.peer);
    if (update.kind == mtproto::ApiUpdateKind::ReadDiscussionInbox ||
        update.kind == mtproto::ApiUpdateKind::ReadDiscussionOutbox) {
        if (index == kNoIndex || index == 0 || index - 1 >= contacts_.size() ||
            update.topic_id <= 0 || update.peer.type != mtproto::ApiPeerType::Channel) return false;
        const auto peer = contacts_[index - 1].peer;
        auto* history = forum_topic_history(peer, update.topic_id, true);
        if (!history) return false;
        const bool inbox = update.kind == mtproto::ApiUpdateKind::ReadDiscussionInbox;
        const auto old_server = history->server_read_inbox_max_id;
        const auto old_local = history->local_read_inbox_max_id;
        const auto old_outbox = history->read_outbox_max_id;
        if (inbox) {
            history->server_read_inbox_max_id = std::max(old_server, update.max_id);
            history->local_read_inbox_max_id = std::max(old_local, update.max_id);
            queue_topic_read_report(*history, true);
        } else {
            history->read_outbox_max_id = std::max(old_outbox, update.max_id);
        }
        bool changed = old_server != history->server_read_inbox_max_id ||
                       old_local != history->local_read_inbox_max_id || old_outbox != history->read_outbox_max_id;
        if (auto* forum = forum_cache(peer)) for (auto& topic : forum->topics) {
            if (topic.id != update.topic_id) continue;
            if (inbox) {
                topic.read_inbox_max_id = std::max(topic.read_inbox_max_id, update.max_id);
                const int old_unread = topic.unread_count;
                if (history->local_read_inbox_max_id >= topic.top_message) topic.unread_count = 0;
                else if (history->local_read_inbox_max_id > old_local) {
                    for (const auto& message : history->messages) {
                        if (!message.outgoing && message.id > old_local &&
                            message.id <= history->local_read_inbox_max_id && topic.unread_count > 0) --topic.unread_count;
                    }
                }
                if (index < unread_counts_.size()) unread_counts_[index] =
                    std::max(0, unread_counts_[index] - std::max(0, old_unread - static_cast<int>(topic.unread_count)));
                changed = changed || old_unread != topic.unread_count;
            } else topic.read_outbox_max_id = std::max(topic.read_outbox_max_id, update.max_id);
        }
        return changed;
    }
    if (index == kNoIndex || index >= read_inbox_max_ids_.size() ||
        index >= server_read_inbox_max_ids_.size() ||
        index >= read_outbox_max_ids_.size() ||
        index >= read_report_due_us_.size() ||
        index >= unread_counts_.size()) {
        require_dialog_reconciliation();
        return false;
    }

    bool changed = false;
    if (update.kind == mtproto::ApiUpdateKind::ReadInbox) {
        const std::int32_t old_local = read_inbox_max_ids_[index];
        const std::int32_t old_server = server_read_inbox_max_ids_[index];
        const int old_unread = unread_counts_[index];
        server_read_inbox_max_ids_[index] =
            std::max(server_read_inbox_max_ids_[index], update.max_id);
        read_inbox_max_ids_[index] =
            std::max(read_inbox_max_ids_[index],
                     server_read_inbox_max_ids_[index]);
        if (update.still_unread_count >= 0 && update.max_id >= old_server) {
            unread_counts_[index] = update.still_unread_count;
            for (const auto& message : histories_[index]) {
                if (!message.outgoing && message.id > update.max_id &&
                    message.id <= read_inbox_max_ids_[index] && unread_counts_[index] > 0) --unread_counts_[index];
            }
        }
        const std::int32_t latest = latest_known_message_id(index);
        if (latest > 0 && read_inbox_max_ids_[index] >= latest) {
            unread_counts_[index] = 0;
        }
        if (read_inbox_max_ids_[index] >
            server_read_inbox_max_ids_[index]) {
            if (read_report_due_us_[index] == 0) {
                read_report_due_us_[index] = 1;
            }
        } else {
            read_report_due_us_[index] = 0;
        }
        changed = old_local != read_inbox_max_ids_[index] ||
                  old_server != server_read_inbox_max_ids_[index] ||
                  old_unread != unread_counts_[index];
    } else if (update.kind == mtproto::ApiUpdateKind::ReadOutbox) {
        const std::int32_t old = read_outbox_max_ids_[index];
        read_outbox_max_ids_[index] =
            std::max(read_outbox_max_ids_[index], update.max_id);
        changed = old != read_outbox_max_ids_[index];
    }
    return changed;
}

void AppController::mark_read(std::size_t canonical_index, std::int32_t target) {
    if (canonical_index == kNoIndex ||
        canonical_index >= unread_counts_.size() ||
        canonical_index >= read_inbox_max_ids_.size() ||
        canonical_index >= server_read_inbox_max_ids_.size()) {
        return;
    }
    const int old_unread = unread_counts_[canonical_index];
    const std::int32_t old_local = read_inbox_max_ids_[canonical_index];
    if (target <= old_local) return;
    int newly_seen = 0;
    for (const auto& message : histories_[canonical_index]) {
        if (!message.outgoing && message.id > old_local && message.id <= target) ++newly_seen;
    }
    unread_counts_[canonical_index] = target >= latest_known_message_id(canonical_index)
        ? 0 : std::max(0, old_unread - newly_seen);
    if (target > read_inbox_max_ids_[canonical_index]) {
        read_inbox_max_ids_[canonical_index] = target;
        queue_read_report(canonical_index, false);
    } else if (read_inbox_max_ids_[canonical_index] >
                   server_read_inbox_max_ids_[canonical_index] &&
               canonical_index < read_report_due_us_.size() &&
               read_report_due_us_[canonical_index] == 0) {
        queue_read_report(canonical_index, false);
    }
    if (old_unread != unread_counts_[canonical_index] ||
        old_local != read_inbox_max_ids_[canonical_index]) {
        std::string cache_error;
        if (!request_cache_checkpoint(cache_error)) {
            read_cache_dirty_ = true;
            read_cache_retry_us_ = platform::unix_time_microseconds() + 1000000LL;
            trace("could not persist local read state: " + cache_error);
        }
    }
    trace_read_ledger("view", canonical_index);
}

// Opt-in acceptance evidence only: no message text, names, access hashes or
// authorization material. Normal builds never open or write this file.
// The login connection dropped. The auth key is ours and still valid, and so
// is everything Telegram knows about this sign-in (a scanned QR waiting for the
// password, a sent code) — it is bound to the key, not to the TCP connection.
// So reconnect on the same key and carry on from the same step instead of
// throwing the sign-in away. Public proxies cut idle links all the time; this
// is what keeps a minute spent typing a password from costing the login.
bool AppController::resume_auth_connection(const std::string& reason) {
    if (exit_requested_ || session_.server_address.empty() ||
        session_.port == 0 || session_.dc_id <= 0) {
        return false;
    }
    if (auth_resume_attempts_ >= 6) return false;
    ++auth_resume_attempts_;
    trace("auth connection lost (" + reason + "), resuming, attempt " +
          std::to_string(auth_resume_attempts_));
    log_diagnostic("auth-resume", reason);
    const AppPhase phase = model_.phase;
    if (connection_) {
        connection_->close();
        connection_.reset();
        ++connection_generation_;
    }
    std::int64_t session_id = 0;
    if (!make_session_id(session_id)) return false;
    runtime_state_.restart_preserving_transport_state(session_id);
    auth_request_id_ = 0;
    // The new MTProto session needs initConnection again.
    api_initialized_ = false;
    model_.connected = false;
    // The first retry is immediate (a proxy dropping an idle link is the
    // usual case); after that back off 1, 2, 4, 8 s so a proxy that is
    // restarting or a Wi-Fi blip does not burn every attempt in a second.
    if (auth_resume_attempts_ <= 1) {
        auth_resume_due_us_ = 0;
        if (!start_auth_resume_connection()) return false;
    } else {
        const std::int64_t delay =
            1000000LL << std::min(auth_resume_attempts_ - 2, 3);
        auth_resume_due_us_ = platform::monotonic_time_microseconds() + delay;
    }
    // What to do once the socket is back, by the step we were on.
    switch (phase) {
        case AppPhase::AuthPassword:
        case AppPhase::AuthPasswordLoading:
        case AppPhase::AuthSigningIn:
            auth_resume_action_ = auth_password_.has_password &&
                                          phase == AppPhase::AuthPassword
                                      ? AuthResume::KeepPassword
                                      : AuthResume::ReloadPassword;
            break;
        case AppPhase::AuthCode:
            auth_resume_action_ = AuthResume::KeepCode;
            break;
        default:
            auth_resume_action_ = auth_flow_qr_ ? AuthResume::Qr
                                                : AuthResume::None;
            break;
    }
    if (auth_resume_action_ == AuthResume::None) {
        model_.phase = AppPhase::AuthConnecting;
        model_.status = "Reconnecting";
        model_.detail = "One moment";
    } else if (auth_resume_action_ == AuthResume::Qr) {
        model_.phase = AppPhase::AuthQrLoading;
        model_.status = "Reconnecting";
        model_.detail = "Getting a new code";
    }
    // Password and code screens stay as they are: the user may be typing.
    return true;
}

bool AppController::start_auth_resume_connection() {
    std::string error;
    connection_ = std::make_unique<mtproto::Connection>(session_, runtime_state_);
    ++connection_generation_;
    if (!connection_->start(error)) {
        connection_.reset();
        trace("auth resume start failed: " + error);
        return false;
    }
    return true;
}

// Runs right after SocketConnected on a resumed login connection.
bool AppController::finish_auth_resume() {
    const AuthResume action = auth_resume_action_;
    if (action == AuthResume::None && model_.phase != AppPhase::AuthConnecting) {
        return false;
    }
    auth_resume_action_ = AuthResume::None;
    std::string error;
    switch (action) {
        case AuthResume::KeepPassword:
        case AuthResume::KeepCode:
            // The form is still up and the server still holds the state.
            // initConnection has to wrap the next request; a cheap ping-like
            // request is not needed — send_auth_request does it lazily.
            if (model_.phase == AppPhase::AuthSigningIn) {
                // The answer to the submit was lost with the connection; ask
                // for the password state again and let the user resubmit.
                auth_password_retry_notice_ = false;
                auth_password_ = {};
                model_.phase = AppPhase::AuthPasswordLoading;
                model_.status = "Finishing sign-in";
                model_.detail = "One more moment";
                if (!send_auth_request(mtproto::make_account_get_password(),
                                       error)) {
                    model_.phase = AppPhase::AuthPassword;
                    model_.status = "Could not continue sign-in";
                    model_.detail = "Please try your password again";
                }
            }
            return true;
        case AuthResume::ReloadPassword:
            auth_password_ = {};
            model_.phase = AppPhase::AuthPasswordLoading;
            model_.status = "Finishing sign-in";
            model_.detail = "One more moment";
            if (!send_auth_request(mtproto::make_account_get_password(), error)) {
                model_.phase = AppPhase::AuthPassword;
                model_.status = "Could not continue sign-in";
                model_.detail = "Please try your password again";
            }
            return true;
        case AuthResume::Qr:
            if (auth_dc_options_.empty()) {
                (void)request_auth_config();
            } else {
                (void)request_login_qr();
            }
            return true;
        case AuthResume::None:
            (void)request_auth_config();
            return true;
    }
    return false;
}

// Nothing in the sign-in may wait on a button press to make progress.
void AppController::pump_auth_watchdog() {
    const std::int64_t now = platform::monotonic_time_microseconds();
    if (auth_resume_due_us_ > 0 && now >= auth_resume_due_us_) {
        auth_resume_due_us_ = 0;
        if (auth_mode_ && !connection_ && !start_auth_resume_connection()) {
            if (!resume_auth_connection("restart failed")) {
                // Out of attempts: start the sign-in over, QR first.
                auth_mode_ = false;
                if (auth_flow_qr_) {
                    model_.phase = AppPhase::AuthQrExpired;
                    model_.status = "Login connection lost";
                    model_.detail = "Getting a new code";
                    auth_qr_auto_refresh_us_ = now + 2000000LL;
                }
            }
        }
    }
    if (auth_qr_auto_refresh_us_ > 0 && now >= auth_qr_auto_refresh_us_) {
        auth_qr_auto_refresh_us_ = 0;
        if (model_.phase == AppPhase::AuthQrExpired &&
            (auth_wait_until_us_ == 0 ||
             platform::unix_time_microseconds() >= auth_wait_until_us_)) {
            login_retry_attempt_ = 0;
            next_login_retry_us_ = 0;
            if (!auth_mode_ || !connection_ ||
                connection_->phase() != mtproto::ConnectionPhase::Open) {
                (void)begin_native_login();
            } else {
                (void)request_login_qr();
            }
        }
    }
    // A request whose answer never comes (lost on a proxy, dropped by a
    // middlebox) used to leave "Preparing…" up forever. 15 s is far beyond a
    // normal round trip, even through a proxy.
    if (auth_mode_ && auth_request_id_ != 0 && auth_request_sent_us_ > 0 &&
        now - auth_request_sent_us_ > 15000000LL &&
        (model_.phase == AppPhase::AuthQrConfig ||
         model_.phase == AppPhase::AuthQrLoading ||
         model_.phase == AppPhase::AuthPasswordLoading)) {
        trace("auth request unanswered for 15 s, reconnecting");
        auth_request_sent_us_ = 0;
        if (!resume_auth_connection("auth request unanswered")) {
            (void)begin_native_login();
        }
    }
}

void AppController::log_diagnostic(const char* category,
                                   const std::string& text) const {
    if (diagnostics_path_.empty()) return;
    // Bounded so a long-lived install cannot fill the card: once the log
    // passes the cap it starts over rather than growing without end.
    constexpr long kMaxBytes = 32 * 1024;
    if (FILE* existing = std::fopen(diagnostics_path_.c_str(), "rb")) {
        (void)std::fseek(existing, 0, SEEK_END);
        const long size = std::ftell(existing);
        std::fclose(existing);
        if (size > kMaxBytes) (void)std::remove(diagnostics_path_.c_str());
    }
    FILE* log = std::fopen(diagnostics_path_.c_str(), "ab");
    if (!log) return;
    const std::int64_t seconds = platform::unix_time_microseconds() / 1000000;
    std::fprintf(log, "%lld %s: %s\n", static_cast<long long>(seconds),
                 category, text.c_str());
    std::fclose(log);
}

void set_app_trace_sink(std::function<void(const std::string&)> sink) {
    trace_sink() = std::move(sink);
}

void AppController::trace_read_ledger(const char* event,
                                      std::size_t index) const {
#if defined(TG3DS_DETAILED_READ_LEDGER_TRACE)
    if (index >= read_inbox_max_ids_.size() ||
        index >= server_read_inbox_max_ids_.size() ||
        index >= read_outbox_max_ids_.size() ||
        (index > 0 && index - 1 >= contacts_.size())) return;
    const mtproto::ApiInputPeer peer = index == 0
        ? mtproto::ApiInputPeer{} : contacts_[index - 1].peer;
    static FILE* log = [] {
        FILE* file = std::fopen(
            "sdmc:/3ds/telegram-3ds/read-ledger.log", "ab");
        if (file) {
            static char buffer[32768];
            std::setvbuf(file, buffer, _IOFBF, sizeof(buffer));
            (void)std::fseek(file, 0, SEEK_END);
        }
        return file;
    }();
    if (!log) return;
    // Full load/reconnect snapshots remain available. Repeated cache saves
    // only record changed watermarks so idle sync cannot exhaust the trace.
    using LedgerKey = std::pair<int, std::int64_t>;
    using LedgerValue = std::array<std::int32_t, 3>;
    static std::map<LedgerKey, LedgerValue> saved_ledgers;
    const LedgerKey key{static_cast<int>(peer.kind), peer.user_id};
    const LedgerValue value{read_inbox_max_ids_[index],
                           server_read_inbox_max_ids_[index],
                           read_outbox_max_ids_[index]};
    if (std::strcmp(event, "cache-save") == 0) {
        const auto previous = saved_ledgers.find(key);
        if (previous != saved_ledgers.end() && previous->second == value) {
            if (index + 1 == histories_.size()) (void)std::fflush(log);
            return;
        }
        if (saved_ledgers.size() < 4096 || previous != saved_ledgers.end()) {
            saved_ledgers[key] = value;
        }
    }
    static long bytes = std::ftell(log);
    if (bytes >= 0 && bytes < 2 * 1024 * 1024) {
        const int written = std::fprintf(log,
            "%lld %s peer=%d:%lld inbox=%ld server=%ld outbox=%ld active=%ld rpc=%lld\n",
            static_cast<long long>(platform::unix_time_microseconds()),
            event, static_cast<int>(peer.kind),
            static_cast<long long>(peer.user_id),
            static_cast<long>(read_inbox_max_ids_[index]),
            static_cast<long>(server_read_inbox_max_ids_[index]),
            static_cast<long>(read_outbox_max_ids_[index]),
            static_cast<long>(active_read_max_id_),
            static_cast<long long>(read_request_id_));
        if (written > 0) bytes += written;
        // Flush once per snapshot or user/RPC event, never once per peer.
        if (index + 1 == histories_.size() ||
            (std::strcmp(event, "cache-load") != 0 &&
             std::strcmp(event, "cache-save") != 0 &&
             std::strcmp(event, "reconnect") != 0)) {
            (void)std::fflush(log);
        }
    }
#else
    (void)event;
    (void)index;
#endif
}

void AppController::maybe_refresh_after_updates() {
    if (!refresh_after_updates_ || !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open ||
        history_loading_ || contacts_loading_ || dialogs_loading_ ||
        top_peers_loading_ || send_request_id_ != 0 ||
        upload_request_id_ != 0) {
        return;
    }
    const std::int64_t now = platform::unix_time_microseconds();
    if (now - last_update_refresh_us_ < kUpdateCatchupCooldownUs) {
        return;
    }
    last_update_refresh_us_ = now;
    if (force_dialog_refresh_after_updates_) {
        if (begin_dialogs_load()) {
            refresh_after_updates_ = false;
            force_dialog_refresh_after_updates_ = false;
            // Also marks this as a mandatory reconciliation in flight so a
            // parse/socket failure can re-arm it. If a chat is open by the
            // time dialogs arrive, refresh that history as the second half.
            refresh_open_history_after_dialogs_ = true;
        } else {
            schedule_dialog_sync_retry(
                "unknown update target needs dialog refresh");
        }
    } else if (model_.chat_open) {
        refresh_after_updates_ = false;
        (void)begin_history_load(model_.selected_dialog, false);
    } else {
        refresh_after_updates_ = false;
        if (!begin_dialogs_load()) {
            schedule_dialog_sync_retry(
                "update catch-up dialog sync did not start");
        }
    }
}

bool AppController::queue_media_request(
    const PendingMedia& pending, std::vector<std::uint8_t> request) {
    if (pending.media.ttl_seconds != 0 || (pending.expires_at != 0 &&
        pending.expires_at <= platform::unix_time_microseconds() / 1000000LL +
                              runtime_state_.time_offset_seconds)) return false;
    if(pending.kind!=MediaRequestKind::Avatar &&
       pending.kind!=MediaRequestKind::SponsoredThumbnail)invalidate_media_files(pending.path);
    if (!pending.active || pending.media.dc_id <= 0 || request.empty() ||
        pending_media_.active || media_request_id_ != 0) {
        return false;
    }

    const std::int32_t target_dc = pending.media.dc_id;
    if (media_target_dc_id_ != 0 && media_target_dc_id_ != target_dc) {
        reset_media_transport(false);
    }
    pending_media_ = pending;
    media_request_body_ = std::move(request);
    media_target_dc_id_ = target_dc;
    media_reauth_attempted_ = false;
    media_migrate_attempted_ = false;
    if (!pending.silent) {
        model_.debug_detail =
            "media: file dc " + std::to_string(target_dc) +
            ", account dc " + std::to_string(session_.dc_id);
    }

    if (media_transport_phase_ == MediaTransportPhase::Ready &&
        media_connection_ &&
        media_connection_->phase() == mtproto::ConnectionPhase::Open) {
        return send_pending_media_request();
    }
    if (!media_dc_options_.empty()) {
        prepare_media_transport();
        return pending_media_.active;
    }
    return request_media_config();
}

bool AppController::request_media_config() {
    if (!pending_media_.active || media_target_dc_id_ <= 0) return false;
    if (media_config_request_id_ != 0 ||
        media_transport_phase_ == MediaTransportPhase::FetchingConfig) {
        return true;
    }
    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        fail_media_request("Telegram is offline. Reconnect and try again");
        return false;
    }

    std::vector<std::uint8_t> request = mtproto::make_help_get_config();
    if (!api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
        api_initialized_ = true;
    }
    std::string error;
    if (request.empty() || !connection_->send_rpc(
                               request, media_config_request_id_, error)) {
        media_config_request_id_ = 0;
        // A file from the account's own DC can still use the endpoint of the
        // authenticated chat session when config refresh is unavailable.
        if (media_target_dc_id_ == session_.dc_id) {
            media_dc_options_.clear();
            prepare_media_transport();
            return pending_media_.active;
        }
        fail_media_request(error.empty() ? "Could not prepare the photo"
                                         : error);
        return false;
    }
    media_transport_phase_ = MediaTransportPhase::FetchingConfig;
    if (!pending_media_.silent) {
        model_.status = pending_media_.kind == MediaRequestKind::Photo
                            ? "Preparing photo"
                            : (pending_media_.kind == MediaRequestKind::Sticker
                                   ? "Preparing sticker"
                                   : "Loading media");
        model_.detail = "Please wait";
        rebuild_model();
    }
    return true;
}

void AppController::prepare_media_transport() {
    if (!pending_media_.active || media_target_dc_id_ <= 0) return;

    mtproto::AuthDcOption transfer_endpoint;
    if (!select_media_endpoint(media_target_dc_id_, media_dc_options_,
                               transfer_endpoint)) {
        if (media_target_dc_id_ != session_.dc_id ||
            session_.server_address.empty() || session_.port == 0) {
            fail_media_request("Telegram returned no route to this photo");
            return;
        }
        transfer_endpoint.dc_id = session_.dc_id;
        transfer_endpoint.address = session_.server_address;
        transfer_endpoint.port = session_.port;
    }
    media_transfer_address_ = transfer_endpoint.address;
    media_transfer_port_ = transfer_endpoint.port;
    if (!pending_media_.silent) {
        model_.debug_detail +=
            ", route " + media_transfer_address_ + ":" +
            std::to_string(media_transfer_port_) +
            (transfer_endpoint.media_only ? " (media)" : "");
    }

    if (media_target_dc_id_ == session_.dc_id) {
        media_session_ = session_;
        media_session_.server_address = media_transfer_address_;
        media_session_.port = media_transfer_port_;
        std::int64_t session_id = 0;
        if (!make_session_id(session_id)) {
            fail_media_request("Could not prepare the photo");
            return;
        }
        media_runtime_state_ = {};
        media_runtime_state_.reset(session_id);
        media_runtime_state_.server_salt = runtime_state_.server_salt;
        media_runtime_state_.time_offset_seconds =
            runtime_state_.time_offset_seconds;
        (void)start_media_connection(MediaTransportPhase::ConnectingReady);
        return;
    }

    const std::string stored_path = media_session_path(
        state_path_, session_.user_id, media_target_dc_id_);
    SessionData stored_session;
    std::string error;
    if (load_session(stored_path, stored_session, error) &&
        stored_session.user_id == session_.user_id &&
        stored_session.api_id == session_.api_id &&
        stored_session.dc_id == media_target_dc_id_) {
        media_session_ = std::move(stored_session);
        media_session_.server_address = media_transfer_address_;
        media_session_.port = media_transfer_port_;
        const mtproto::SessionStateLoadStatus state_status =
            mtproto::load_session_state(
                stored_path + ".state",
                mtproto::derive_auth_key_id(media_session_.auth_key),
                media_runtime_state_, error);
        std::int64_t session_id = 0;
        if (!make_session_id(session_id)) {
            fail_media_request("Could not prepare the photo");
            return;
        }
        if (state_status != mtproto::SessionStateLoadStatus::Loaded) {
            media_runtime_state_ = {};
            media_runtime_state_.reset(session_id);
            media_runtime_state_.time_offset_seconds =
                runtime_state_.time_offset_seconds;
        } else {
            // A transfer connection never carries updates, so there is no
            // value in reviving its old session id after an app restart.
            // Keep the learned salt/clock but start a clean message-id space.
            media_runtime_state_.restart_preserving_transport_state(
                session_id);
        }
        (void)start_media_connection(MediaTransportPhase::ConnectingReady);
        return;
    }

    if (!start_media_key_exchange(media_target_dc_id_, media_dc_options_)) {
        fail_media_request("Telegram returned no route to this photo");
        return;
    }
    media_transport_phase_ = MediaTransportPhase::ExchangingKey;
    if (!pending_media_.silent) {
        model_.status = pending_media_.kind == MediaRequestKind::Photo
                            ? "Preparing photo"
                            : (pending_media_.kind == MediaRequestKind::Sticker
                                   ? "Preparing sticker"
                                   : "Loading media");
        model_.detail = "Please wait";
        rebuild_model();
    }
}

bool AppController::start_media_key_exchange(
    std::int32_t dc_id,
    const std::vector<mtproto::AuthDcOption>& endpoints) {
    if (dc_id <= 0 || media_key_thread_.joinable()) return false;
    std::vector<mtproto::AuthDcOption> candidates =
        auth_key_candidates(dc_id, endpoints);
    if (candidates.empty()) return false;
    {
        std::lock_guard<std::mutex> lock(media_key_mutex_);
        media_key_task_ = {};
    }
    media_key_cancel_ = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<std::atomic<bool>> cancellation = media_key_cancel_;
    media_key_thread_ = std::thread(
        [this, dc_id, candidates = std::move(candidates), cancellation] {
            AuthKeyTask task;
            task.dc_id = dc_id;
            for (std::size_t index = 0; index < candidates.size(); ++index) {
                if (cancellation->load(std::memory_order_relaxed)) return;
                const mtproto::AuthDcOption& endpoint = candidates[index];
                task.error.clear();
                task.auth_key = {};
                task.time_offset = 0;
                task.server_salt = 0;
                if (mtproto::create_auth_key(
                        endpoint.address, endpoint.port, dc_id, task.auth_key,
                        task.time_offset, task.server_salt, task.error,
                        cancellation.get())) {
                    task.success = true;
                    task.server_address = endpoint.address;
                    task.server_port = endpoint.port;
                    break;
                }
                if (!can_retry_auth_endpoint(task.error) ||
                    index + 1 == candidates.size()) {
                    break;
                }
            }
            {
                std::lock_guard<std::mutex> lock(media_key_mutex_);
                media_key_task_ = std::move(task);
                media_key_task_.done = true;
            }
        });
    return true;
}

void AppController::poll_media_key_exchange() {
    if (!media_key_thread_.joinable()) return;
    bool done = false;
    {
        std::lock_guard<std::mutex> lock(media_key_mutex_);
        done = media_key_task_.done;
    }
    if (!done) return;
    media_key_thread_.join();
    media_key_cancel_.reset();
    AuthKeyTask task;
    {
        std::lock_guard<std::mutex> lock(media_key_mutex_);
        task = std::move(media_key_task_);
        media_key_task_ = {};
    }
    if (media_transport_phase_ != MediaTransportPhase::ExchangingKey ||
        !pending_media_.active || task.dc_id != media_target_dc_id_) {
        return;
    }
    if (!task.success) {
        fail_media_request(task.error.empty() ? "Could not reach the photo"
                                              : task.error);
        return;
    }

    media_session_ = {};
    media_session_.dc_id = task.dc_id;
    media_session_.port = task.server_port;
    media_session_.api_id = session_.api_id;
    media_session_.user_id = session_.user_id;
    media_session_.server_address = task.server_address;
    media_session_.auth_key = task.auth_key;
    std::int64_t session_id = 0;
    if (!make_session_id(session_id)) {
        fail_media_request("Could not prepare the photo");
        return;
    }
    media_runtime_state_ = {};
    media_runtime_state_.reset(session_id);
    media_runtime_state_.server_salt = task.server_salt;
    media_runtime_state_.time_offset_seconds = task.time_offset;

    if (!connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        fail_media_request("Telegram is offline. Reconnect and try again");
        return;
    }
    const std::vector<std::uint8_t> request =
        mtproto::make_auth_export_authorization(media_target_dc_id_);
    std::string error;
    if (request.empty() || !connection_->send_rpc(
                               request, media_export_request_id_, error)) {
        media_export_request_id_ = 0;
        fail_media_request(error.empty() ? "Could not prepare the photo"
                                         : error);
        return;
    }
    media_transport_phase_ = MediaTransportPhase::ExportingAuthorization;
}

void AppController::stop_media_key_thread() {
    if (media_key_cancel_) {
        media_key_cancel_->store(true, std::memory_order_relaxed);
    }
    if (media_key_thread_.joinable()) media_key_thread_.join();
    media_key_cancel_.reset();
    std::lock_guard<std::mutex> lock(media_key_mutex_);
    media_key_task_ = {};
}

bool AppController::start_media_connection(
    MediaTransportPhase connecting_phase) {
    if (media_connection_) {
        media_connection_->close();
        media_connection_.reset();
    }
    media_request_id_ = 0;
    media_import_request_id_ = 0;
    media_api_initialized_ = false;
    std::string error;
    media_connection_ = std::make_unique<mtproto::Connection>(
        media_session_, media_runtime_state_);
    if (!media_connection_->start(error)) {
        media_connection_.reset();
        fail_media_request(error.empty() ? "Could not reach the photo" : error);
        return false;
    }
    media_transport_phase_ = connecting_phase;
    return true;
}

bool AppController::send_pending_media_request() {
    if (!pending_media_.active || media_request_body_.empty() ||
        media_request_id_ != 0 || !media_connection_ ||
        media_connection_->phase() != mtproto::ConnectionPhase::Open ||
        media_transport_phase_ != MediaTransportPhase::Ready) {
        return false;
    }
    std::vector<std::uint8_t> request = media_request_body_;
    if (!media_api_initialized_) {
        request = mtproto::make_initial_api_query(session_.api_id, request);
    }
    std::string error;
    if (request.empty() || !media_connection_->send_rpc(
                               request, media_request_id_, error)) {
        media_request_id_ = 0;
        fail_media_request(error.empty() ? "Could not request the photo"
                                         : error);
        return false;
    }
    media_api_initialized_ = true;
    if (!pending_media_.silent) {
        model_.status = pending_media_.kind == MediaRequestKind::Photo
                            ? "Downloading photo"
                            : (pending_media_.kind == MediaRequestKind::Voice
                                   ? "Downloading voice"
                                   : (pending_media_.kind ==
                                              MediaRequestKind::Sticker
                                          ? "Downloading sticker"
                                          : "Loading media"));
        model_.detail = pending_media_.offset > 0
                            ? "Resuming the download"
                            : "Receiving from Telegram";
        refresh_media_projection(pending_media_);
    }
    return true;
}

void AppController::pump_media_connection() {
    if (!media_connection_) return;
    media_connection_->pump();
    const bool state_changed = media_connection_->take_state_changed();
    const auto* source_connection = media_connection_.get();
    const auto deadline = platform::monotonic_time_microseconds() + 2000;
    mtproto::ConnectionEvent event;
    for (unsigned processed = 0; processed < 4 && media_connection_->pop_event(event); ++processed) {
        handle_media_connection_event(event);
        if (media_connection_.get() != source_connection) break;
        if (platform::monotonic_time_microseconds() >= deadline) break;
    }
    if (state_changed && media_connection_ &&
        (media_transport_phase_ == MediaTransportPhase::Ready ||
         media_transport_phase_ == MediaTransportPhase::ConnectingReady) &&
        media_session_.user_id > 0 && media_session_.dc_id > 0 &&
        media_session_.dc_id != session_.dc_id) {
        std::string error;
        if (!request_runtime_checkpoint(error, true)) {
            trace("could not persist media state: " + error);
        }
    }
}

void AppController::handle_media_connection_event(
    const mtproto::ConnectionEvent& event) {
    switch (event.type) {
        case mtproto::ConnectionEventType::SocketConnected: {
            if (media_transport_phase_ ==
                MediaTransportPhase::ConnectingImport) {
                std::vector<std::uint8_t> request =
                    mtproto::make_auth_import_authorization(
                        media_exported_authorization_.id,
                        media_exported_authorization_.bytes);
                request = mtproto::make_initial_api_query(session_.api_id,
                                                           request);
                std::string error;
                if (request.empty() || !media_connection_->send_rpc(
                                           request, media_import_request_id_,
                                           error)) {
                    media_import_request_id_ = 0;
                    fail_media_request(
                        error.empty() ? "Could not prepare the photo" : error);
                    return;
                }
                media_api_initialized_ = true;
                media_transport_phase_ =
                    MediaTransportPhase::ImportingAuthorization;
                return;
            }
            if (media_transport_phase_ ==
                MediaTransportPhase::ConnectingReady) {
                media_transport_phase_ = MediaTransportPhase::Ready;
                (void)send_pending_media_request();
            }
            return;
        }
        case mtproto::ConnectionEventType::OutgoingMessageRetried:
            if (event.value == media_import_request_id_) {
                media_import_request_id_ = event.replacement_message_id;
            }
            if (event.value == media_request_id_) {
                media_request_id_ = event.replacement_message_id;
            }
            return;
        case mtproto::ConnectionEventType::RpcResult:
            if (event.value == media_import_request_id_ &&
                media_import_request_id_ != 0) {
                media_import_request_id_ = 0;
                std::int64_t imported_user_id = 0;
                std::string error;
                if (!mtproto::parse_auth_authorization(
                        event.body, imported_user_id, error) ||
                    imported_user_id != session_.user_id) {
                    remove_media_session_cache(media_target_dc_id_,
                                               session_.user_id);
                    fail_media_request(error.empty()
                                           ? "Telegram opened the wrong account"
                                           : error);
                    return;
                }

                media_session_.server_address = media_transfer_address_;
                media_session_.port = media_transfer_port_;
                const std::string path = media_session_path(
                    state_path_, media_session_.user_id, media_session_.dc_id);
                if (!save_session(path, media_session_, error)) {
                    fail_media_request("Could not save the photo connection");
                    return;
                }
                std::int64_t session_id = 0;
                if (!make_session_id(session_id)) {
                    fail_media_request("Could not prepare the photo");
                    return;
                }
                media_runtime_state_.restart_preserving_transport_state(
                    session_id);
                (void)start_media_connection(
                    MediaTransportPhase::ConnectingReady);
                return;
            }
            if (event.value == media_request_id_ && media_request_id_ != 0) {
                finish_media_result(event);
            }
            return;
        case mtproto::ConnectionEventType::RpcError:
            if (event.value == media_import_request_id_ &&
                media_import_request_id_ != 0) {
                media_import_request_id_ = 0;
                remove_media_session_cache(media_target_dc_id_,
                                           session_.user_id);
                fail_media_request(event.detail.empty()
                                       ? "Could not prepare the photo"
                                       : event.detail);
                return;
            }
            if (event.value == media_request_id_ && media_request_id_ != 0) {
                media_request_id_ = 0;
                if (event.detail.find("FILE_REFERENCE_") == 0 &&
                    refresh_requested_media_reference()) {
                    cancel_media_completion(true);
    pending_media_ = {};
                    media_request_body_.clear();
                    rebuild_model();
                    return;
                }
                const std::int32_t migrated_dc =
                    parse_migrate_dc(event.detail);
                if (migrated_dc > 0 &&
                    migrated_dc != media_target_dc_id_ &&
                    !media_migrate_attempted_) {
                    media_migrate_attempted_ = true;
                    if (media_connection_) {
                        media_connection_->close();
                        media_connection_.reset();
                    }
                    media_session_ = {};
                    media_runtime_state_ = {};
                    media_target_dc_id_ = migrated_dc;
                    pending_media_.media.dc_id = migrated_dc;
                    media_transport_phase_ = MediaTransportPhase::Idle;
                    prepare_media_transport();
                    return;
                }
                if ((event.detail == "AUTH_KEY_UNREGISTERED" ||
                     event.detail == "SESSION_REVOKED" ||
                     event.detail == "SESSION_EXPIRED") &&
                    media_target_dc_id_ != session_.dc_id &&
                    !media_reauth_attempted_) {
                    media_reauth_attempted_ = true;
                    remove_media_session_cache(media_target_dc_id_,
                                               session_.user_id);
                    if (media_connection_) {
                        media_connection_->close();
                        media_connection_.reset();
                    }
                    media_session_ = {};
                    media_runtime_state_ = {};
                    media_transport_phase_ = MediaTransportPhase::Idle;
                    if (start_media_key_exchange(media_target_dc_id_,
                                                 media_dc_options_)) {
                        media_transport_phase_ =
                            MediaTransportPhase::ExchangingKey;
                        return;
                    }
                }
                fail_media_request(event.detail.empty()
                                       ? "Telegram did not return the file"
                                       : event.detail);
            }
            return;
        case mtproto::ConnectionEventType::Error:
        case mtproto::ConnectionEventType::Closed:
            if (pending_media_.active) {
                fail_media_request(event.detail.empty()
                                       ? "Photo connection was lost"
                                       : event.detail);
            }
            return;
        case mtproto::ConnectionEventType::Pong:
        case mtproto::ConnectionEventType::ServerSaltUpdated:
        case mtproto::ConnectionEventType::IncomingMessage:
            return;
    }
}

void AppController::defer_media_completion(mtproto::FileResult& file_result,
    const PendingMedia& pending, ui::MediaCpuJob job, unsigned stage) {
    media_completion_.active = true;
    media_completion_.account = session_.user_id;
    media_completion_.connection_generation = connection_generation_;
    media_completion_.pending = pending;
    media_completion_.file_result = std::move(file_result);
    media_completion_.job = std::move(job);
    media_completion_.stage = stage;
    // Hold the transfer slot while queue backpressure or validation is pending.
    pending_media_ = pending;
}

void AppController::cancel_media_completion(bool barrier) {
    if (media_completion_.token) {
        if (barrier) ui::cancel_media_cpu_job_and_wait(media_completion_.token);
        else ui::cancel_media_cpu_job(media_completion_.token);
    }
    media_completion_ = {};
    media_resume_stage_ = 0;
    media_resume_result_ = {};
    media_resume_file_result_ = {};
}

void AppController::pump_media_completion() {
    if (!media_completion_.active) return;
    if (media_completion_.account != session_.user_id ||
        media_completion_.connection_generation != connection_generation_ || !pending_media_.active) {
        cancel_media_completion(true); return;
    }
    if (!media_completion_.token) {
        media_completion_.token = ui::try_submit_media_cpu_job(media_completion_.job);
        if (!media_completion_.token) return;
        media_completion_.job.bytes.clear();
    }
    ui::MediaCpuResult result;
    if (!ui::take_media_cpu_result(media_completion_.token, result)) return;
    auto completion = std::move(media_completion_);
    media_completion_ = {};
    pending_media_ = completion.pending;
    media_resume_stage_ = completion.stage;
    media_resume_result_ = std::move(result);
    media_resume_file_result_ = std::move(completion.file_result);
    finish_media_result(mtproto::ConnectionEvent{});
    media_resume_stage_ = 0;
    media_resume_result_ = {};
    media_resume_file_result_ = {};
}

void AppController::finish_media_result(
    const mtproto::ConnectionEvent& event) {
    if (purge_message_privacy(true)) rebuild_model();
    if (!pending_media_.active) return;
    media_request_id_ = 0;
    const PendingMedia pending = pending_media_;
    if(pending.kind!=MediaRequestKind::Avatar &&
       pending.kind!=MediaRequestKind::SponsoredThumbnail)invalidate_media_files(pending.path);
    pending_media_ = {};
    media_request_body_.clear();
    const auto clear_explicit_request = [this, &pending] {
        if (requested_media_.active &&
            requested_media_.kind == pending.kind &&
            requested_media_.message_id == pending.message_id &&
            peers_equal(requested_media_.peer, pending.peer)) {
            requested_media_ = {};
        }
    };
    mtproto::FileResult result;
    std::string error;
    bool parsed = false;
    if (pending.active) {
        if (media_resume_stage_ != 0) {
            result = std::move(media_resume_file_result_);
            parsed = true; // Already validated by parse_file_result before deferral.
        } else {
            parsed = mtproto::parse_file_result(event.body, result, error);
        }
    }
    if(pending.kind==MediaRequestKind::SponsoredThumbnail) {
        if(!parsed||result.cdn_redirect)result.bytes.clear();
        complete_sponsored_media(pending,std::move(result.bytes));
        return;
    }
    if(pending.kind==MediaRequestKind::Avatar) {
        if(!current_avatar_request(pending.avatar)||!parsed||result.cdn_redirect||
           result.bytes.empty()||result.bytes.size()>=128U*1024U)result.bytes.clear();
        ui::complete_avatar_download(pending.avatar,std::move(result.bytes));
        return;
    }
    const bool full_download =
        pending.kind != MediaRequestKind::Thumbnail;
    const bool document_download = pending.kind == MediaRequestKind::Document;
    const bool photo_download = pending.kind == MediaRequestKind::Photo;
    const bool sticker_download = pending.kind == MediaRequestKind::Sticker;
    const bool tgs_download =
        sticker_download && is_tgs_sticker(pending.media);
#ifdef __SWITCH__
    // A video sticker is neither an image nor a Lottie document, so neither
    // validator can speak for it: decode_image_file rejects a WebM outright,
    // and the completion path then deletes the download and remembers the
    // failure — which is why video stickers never arrived at all. Its real
    // check is ffmpeg opening it, which happens when it is first drawn; here
    // the protocol boundary is trusted exactly as it is for a document.
    const bool video_sticker =
        sticker_download && pending.media.mime_type == "video/webm";
#else
    constexpr bool video_sticker = false;
#endif
    const std::int32_t response_limit =
        full_download ? media_download_chunk_size(pending.media)
                      : kMediaThumbnailChunkSize;
    const bool custom_emoji_media =
        pending.silent && pending.custom_emoji_document_id != 0;
    const bool custom_emoji_tgs = custom_emoji_media && tgs_download;
    const bool custom_emoji_thumbnail =
        custom_emoji_media && !full_download;
    const bool usable =
        parsed && !result.cdn_redirect &&
        result.bytes.size() <=
            static_cast<std::size_t>(response_limit) &&
        (!result.bytes.empty() ||
         (full_download && pending.offset > 0 &&
          existing_file_size(media_part_path(pending.path)) ==
              pending.offset));
    if (!usable) {
        if (custom_emoji_media) {
            remember_custom_emoji_thumbnail_unavailable(
                custom_emoji_tgs
                    ? custom_emoji_animation_unavailable_ids_
                    : custom_emoji_thumbnail_unavailable_ids_,
                pending.custom_emoji_document_id);
            if (!error.empty()) {
                trace(std::string(custom_emoji_tgs
                                      ? "custom emoji animation unavailable: "
                                      : "custom emoji thumbnail unavailable: ") +
                      error);
            } else if (result.cdn_redirect) {
                trace(custom_emoji_tgs
                          ? "custom emoji animation requires CDN support"
                          : "custom emoji thumbnail requires CDN support");
            }
            refresh_media_projection(pending);
            return;
        }
        clear_explicit_request();
        model_.status = photo_download
                            ? "Photo unavailable"
                            : (sticker_download
                                   ? "Sticker unavailable"
                                   : (full_download ? (document_download ? "File unavailable" : "Voice unavailable")
                                                    : "Media unavailable"));
        model_.detail = error.empty()
                            ? (result.cdn_redirect
                                   ? (sticker_download
                                          ? "This sticker needs Telegram CDN support"
                                          : "This file needs Telegram CDN support")
                                   : "Telegram did not return the file")
                            : error;
        remember_media_failure(pending.message_id, pending.peer, pending.kind, model_.detail);
        refresh_media_projection(pending);
        return;
    }
    if (custom_emoji_tgs) {
        const std::string partial_path = media_part_path(pending.path);
        const std::int64_t size_limit = sticker_download_limit(pending.media);
        const auto fail_animation =
            [this, &pending, &partial_path](const std::string& detail) {
                (void)std::remove(partial_path.c_str());
                remember_custom_emoji_thumbnail_unavailable(
                    custom_emoji_animation_unavailable_ids_,
                    pending.custom_emoji_document_id);
                if (!detail.empty()) {
                    trace("custom emoji animation unavailable: " + detail);
                }
                refresh_media_projection(pending);
            };
        if (pending.offset < 0 || pending.offset > size_limit ||
            result.bytes.size() >
                static_cast<std::size_t>(size_limit - pending.offset)) {
            fail_animation("file exceeds the TGS limit");
            return;
        }
        if (background_work_enabled_ && !result.bytes.empty() && media_resume_stage_ == 0) {
            ui::MediaCpuJob job; job.kind = ui::MediaCpuKind::AppendFile;
            job.path = partial_path; job.offset = pending.offset; job.bytes = result.bytes;
            defer_media_completion(result, pending, std::move(job), 1); return;
        }
        if (!result.bytes.empty() && (background_work_enabled_
                ? (media_resume_stage_ == 1 && !media_resume_result_.ok)
                : !append_media_chunk(partial_path, pending.offset, result.bytes))) {
            fail_animation("could not write the cache");
            return;
        }
        const std::int64_t total =
            pending.offset + static_cast<std::int64_t>(result.bytes.size());
        const bool declared_complete =
            pending.media.size > 0 && total >= pending.media.size;
        const bool short_chunk =
            result.bytes.size() < static_cast<std::size_t>(response_limit);
        if (!declared_complete && !short_chunk) {
            // The next idle media pump resumes from this aligned `.part` file.
            refresh_media_projection(pending);
            return;
        }
        std::string validation_error;
        if (background_work_enabled_ && media_resume_stage_ < 2) {
            ui::MediaCpuJob job; job.kind = ui::MediaCpuKind::ValidateTgs; job.path = partial_path;
            defer_media_completion(result, pending, std::move(job), 2); return;
        }
        const bool valid_tgs = background_work_enabled_ ? media_resume_result_.ok
            : tg3ds::ui::validate_tgs_file(partial_path, validation_error);
        if (!valid_tgs) {
            fail_animation(validation_error.empty()
                               ? "invalid TGS document"
                               : validation_error);
            return;
        }
        if (std::rename(partial_path.c_str(), pending.path.c_str()) != 0) {
            fail_animation("could not finalize the cache");
            return;
        }
        custom_emoji_animation_unavailable_ids_.erase(
            std::remove(custom_emoji_animation_unavailable_ids_.begin(),
                        custom_emoji_animation_unavailable_ids_.end(),
                        pending.custom_emoji_document_id),
            custom_emoji_animation_unavailable_ids_.end());
        ++custom_emoji_revision_;
        // Inline presentation work is intentionally silent: downloading an
        // emoji must not replace the chat status with attachment copy.
        refresh_media_projection(pending);
        return;
    }
    if (full_download) {
        const std::string partial_path = media_part_path(pending.path);
        const std::int64_t size_limit =
            photo_download
                ? kMaxPhotoBytes
                : (sticker_download ? sticker_download_limit(pending.media)
                                    : (document_download ? kMaxDocumentBytes : kMaxAutoVoiceBytes));
        if (pending.offset < 0 || pending.offset > size_limit ||
            result.bytes.size() >
                static_cast<std::size_t>(size_limit - pending.offset)) {
            (void)std::remove(partial_path.c_str());
            clear_explicit_request();

            model_.status = photo_download
                                ? "Photo is too large"
                                : (sticker_download ? "Sticker is too large"
                                                    : (document_download ? "File is too large" : "Voice is too large"));
            model_.detail = "This file is too large for this console";
            remember_media_failure(pending.message_id, pending.peer, pending.kind, model_.detail);
            refresh_media_projection(pending);
            return;
        }
        if (background_work_enabled_ && !result.bytes.empty() && media_resume_stage_ == 0) {
            ui::MediaCpuJob job; job.kind = ui::MediaCpuKind::AppendFile;
            job.path = partial_path; job.offset = pending.offset; job.bytes = result.bytes;
            defer_media_completion(result, pending, std::move(job), 1); return;
        }
        if (!result.bytes.empty() && (background_work_enabled_
                ? (media_resume_stage_ == 1 && !media_resume_result_.ok)
                : !append_media_chunk(partial_path, pending.offset, result.bytes))) {
            clear_explicit_request();

            model_.status = photo_download
                                ? "Photo unavailable"
                                : (sticker_download ? "Sticker unavailable"
                                                    : (document_download ? "File unavailable" : "Voice unavailable"));
            model_.detail = sticker_download
                                ? "Could not save the sticker"
                                : (photo_download
                                       ? "Could not write the image cache"
                                       : (document_download ? "Could not save the file to SD card" : "Could not write the audio cache"));
            remember_media_failure(pending.message_id, pending.peer, pending.kind, model_.detail);
            refresh_media_projection(pending);
            return;
        }
        const std::int64_t total =
            pending.offset + static_cast<std::int64_t>(result.bytes.size());
        const bool declared_complete =
            pending.media.size > 0 && total >= pending.media.size;
        const bool short_chunk =
            result.bytes.size() <
            static_cast<std::size_t>(response_limit);
        // upload.getFile returns fewer than `limit` bytes only for the final
        // chunk. Trust that protocol boundary even when cached PhotoSize
        // metadata is stale; retrying from a non-aligned short offset can
        // otherwise restart the same download indefinitely.
        if (declared_complete || short_chunk) {
            // A video sticker skips the worker too: every job kind it offers is
            // the wrong one for a WebM, and picking any of them fails it.
            if (background_work_enabled_ && !document_download &&
                !video_sticker && media_resume_stage_ < 2) {
                ui::MediaCpuJob job; job.path = partial_path;
                job.kind = tgs_download ? ui::MediaCpuKind::ValidateTgs :
                    (photo_download || sticker_download ? ui::MediaCpuKind::ValidateImageFile : ui::MediaCpuKind::ValidateAudioFile);
                defer_media_completion(result, pending, std::move(job), 2); return;
            }
            bool decodable = false;
            if (document_download || video_sticker) {
                decodable = total > 0 && (pending.media.size <= 0 || total >= pending.media.size);
            } else if (background_work_enabled_) {
                decodable = media_resume_result_.ok;
            } else if (tgs_download) {
                std::string validation_error;
                decodable = tg3ds::ui::validate_tgs_file(
                    partial_path, validation_error);
                if (!decodable && !validation_error.empty()) {
                    trace("TGS validation failed: " + validation_error);
                }
            } else if (photo_download || sticker_download) {
                tg3ds::ui::DecodedImage decoded;
                decodable = tg3ds::ui::decode_image_file(partial_path,
                                                          decoded);
            } else {
                decodable = valid_ogg_opus_file(partial_path);
            }
            if (!decodable) {
                (void)std::remove(partial_path.c_str());
                clear_explicit_request();

                model_.status = photo_download
                                    ? "Photo unavailable"
                                    : (sticker_download
                                           ? "Sticker unavailable"
                                           : (document_download ? "File unavailable" : "Voice unavailable"));
                model_.detail = sticker_download
                    ? "The downloaded sticker could not be opened. Press A to retry"
                    : (photo_download
                           ? "The downloaded image could not be opened. Press A to retry"
                           : (document_download ? "Download ended before the expected file size. Press A to retry" : "The downloaded audio could not be played. Press A to retry"));
                remember_media_failure(pending.message_id, pending.peer, pending.kind, model_.detail);
                refresh_media_projection(pending);
                return;
            }
            if (std::rename(partial_path.c_str(), pending.path.c_str()) != 0) {
                clear_explicit_request();

                model_.status = photo_download
                                    ? "Photo unavailable"
                                    : (sticker_download
                                           ? "Sticker unavailable"
                                           : (document_download ? "File unavailable" : "Voice unavailable"));
                model_.detail = sticker_download
                                    ? "Could not finish saving the sticker"
                                    : (photo_download
                                           ? "Could not finalize the image cache"
                                           : (document_download ? "Could not finish saving the file" : "Could not finalize the audio cache"));
                remember_media_failure(pending.message_id, pending.peer, pending.kind, model_.detail);
                refresh_media_projection(pending);
                return;
            }
            clear_explicit_request();
            model_.status = photo_download
                                ? "Photo ready"
                                : (sticker_download ? "Sticker ready"
                                                    : (document_download ? "File ready" : "Voice ready"));
            model_.detail = photo_download
                                ? "Image cached on the SD card"
                                : (sticker_download
                                       ? "Sticker cached on the SD card"
                                       : (document_download ? "File saved on the SD card" : "Audio cached on the SD card"));
        } else {
            model_.status = photo_download
                                ? "Downloading photo"
                                : (sticker_download ? "Downloading sticker"
                                                    : (document_download ? "Downloading file" : "Downloading voice"));
            model_.detail =
                (sticker_download ? "Saving sticker ("
                                  : (photo_download ? "Caching image ("
                                                    : (document_download ? "Saving file (" : "Caching audio ("))) +
                std::to_string(total) + " bytes)";
        }
        refresh_media_projection(pending);
        return;
    }

    if (custom_emoji_thumbnail) {
        tg3ds::ui::DecodedImage decoded;
        if (background_work_enabled_ && media_resume_stage_ < 2) {
            ui::MediaCpuJob job; job.kind = ui::MediaCpuKind::ValidateImageMemory; job.bytes = result.bytes;
            defer_media_completion(result, pending, std::move(job), 2); return;
        }
        if (background_work_enabled_) decoded = std::move(media_resume_result_.image);
        if (background_work_enabled_ ? !media_resume_result_.ok : !tg3ds::ui::decode_image(result.bytes, decoded)) {
            remember_custom_emoji_thumbnail_unavailable(
                custom_emoji_thumbnail_unavailable_ids_,
                pending.custom_emoji_document_id);
            trace("custom emoji thumbnail was not a supported image");
            refresh_media_projection(pending);
            return;
        }
        const auto document = std::find_if(
            custom_emoji_documents_.begin(), custom_emoji_documents_.end(),
            [&pending](const mtproto::ApiMedia& candidate) {
                return candidate.id == pending.custom_emoji_document_id &&
                       candidate.access_hash == pending.media.access_hash;
            });
        // A chat can change while its small media connection is in flight.
        // Treat that as stale presentation data, never as a failed message.
        if (document == custom_emoji_documents_.end()) {
            refresh_media_projection(pending);
            return;
        }
        document->thumbnail = std::move(result.bytes);
        document->thumbnail_size =
            static_cast<std::int32_t>(document->thumbnail.size());
        if (document->thumbnail_width == 0) {
            document->thumbnail_width = decoded.width;
        }
        if (document->thumbnail_height == 0) {
            document->thumbnail_height = decoded.height;
        }
        ++custom_emoji_revision_;
        refresh_media_projection(pending);
        return;
    }

    const std::size_t target = canonical_index_for_peer(pending.peer);
    bool changed = false;
    if (target != kNoIndex && target < histories_.size()) {
        for (mtproto::ApiMessage& message : histories_[target]) {
            if (message.id == pending.message_id &&
                message.media_info.id == pending.media.id) {
                message.media_info.thumbnail = result.bytes;
                message.media_info.thumbnail_size =
                    static_cast<std::int32_t>(result.bytes.size());
                if (message.media_info.width == 0) {
                    message.media_info.width = pending.media.width;
                }
                if (message.media_info.height == 0) {
                    message.media_info.height = pending.media.height;
                }
                changed = true;
                break;
            }
        }
        if (target < dialog_previews_.size() &&
            dialog_previews_[target].id == pending.message_id &&
            dialog_previews_[target].media_info.id == pending.media.id) {
            dialog_previews_[target].media_info.thumbnail = result.bytes;
            dialog_previews_[target].media_info.thumbnail_size =
                static_cast<std::int32_t>(result.bytes.size());
            changed = true;
        }
    }
    for (cache::ForumTopicHistoryCache& thread : forum_topic_histories_) {
        if (!peers_equal(thread.peer, pending.peer)) continue;
        for (mtproto::ApiMessage& message : thread.messages) {
            if (message.id == pending.message_id &&
                message.media_info.id == pending.media.id) {
                message.media_info.thumbnail = result.bytes;
                message.media_info.thumbnail_size =
                    static_cast<std::int32_t>(result.bytes.size());
                if (message.media_info.width == 0) {
                    message.media_info.width = pending.media.width;
                }
                if (message.media_info.height == 0) {
                    message.media_info.height = pending.media.height;
                }
                changed = true;
                break;
            }
        }
    }
    if (cache::ForumTopicsCache* topics = forum_cache(pending.peer)) {
        for (mtproto::ApiForumTopic& topic : topics->topics) {
            if (topic.preview.id == pending.message_id &&
                topic.preview.media_info.id == pending.media.id) {
                topic.preview.media_info.thumbnail = result.bytes;
                topic.preview.media_info.thumbnail_size =
                    static_cast<std::int32_t>(result.bytes.size());
                changed = true;
            }
        }
    }
    if (!changed) {

        model_.status = pending.media.kind == mtproto::ApiMediaKind::Sticker
                            ? "Sticker changed"
                            : "Photo changed";
        model_.detail = "The message is no longer in the cached window";
        remember_media_failure(pending.message_id, pending.peer, pending.kind, model_.detail);
        refresh_media_projection(pending);
        return;
    }
    std::string cache_error;
    if (!request_cache_checkpoint(cache_error)) {
        trace("could not persist photo cache: " + cache_error);
    }
    refresh_media_projection(pending);
    model_.status = pending.media.kind == mtproto::ApiMediaKind::Sticker
                        ? "Sticker loaded"
                        : "Photo loaded";
    model_.detail = pending.media.kind == mtproto::ApiMediaKind::Sticker
                        ? "Sticker preview cached locally"
                        : "Thumbnail cached locally";
}

void AppController::remember_media_failure(std::int32_t message_id,
                                          const mtproto::ApiInputPeer& peer,
                                          MediaRequestKind kind,
                                          const std::string& detail) {
    if (message_id <= 0) return;
    constexpr std::size_t kMaximumFailures = 64;
    constexpr std::size_t kMaximumDetailBytes = 240;
    std::size_t length = std::min(detail.size(), kMaximumDetailBytes);
    // Keep a UTF-8 boundary if a server reason is longer than the UI budget.
    while (length < detail.size() && length > 0 &&
           (static_cast<unsigned char>(detail[length]) & 0xc0U) == 0x80U) --length;
    std::string reason = detail.empty() ? "Download failed. Please try again" : detail.substr(0, length);
    media_failures_.erase(std::remove_if(media_failures_.begin(), media_failures_.end(),
        [&](const MediaFailure& failure) {
            return failure.message_id == message_id && failure.kind == kind && peers_equal(failure.peer, peer);
        }), media_failures_.end());
    if (media_failures_.size() >= kMaximumFailures) media_failures_.erase(media_failures_.begin());
    media_failures_.push_back({message_id, peer, kind, std::move(reason)});
}

void AppController::fail_media_request(const std::string& detail) {
    const PendingMedia pending = pending_media_;
    if(pending.kind==MediaRequestKind::SponsoredThumbnail) {
        complete_sponsored_media(pending,{});
        pending_media_={};media_request_id_=0;media_request_body_.clear();
        media_import_request_id_=0;
        if(!media_connection_||media_connection_->phase()!=mtproto::ConnectionPhase::Open)reset_media_transport(false);
        return;
    }
    if(pending.kind==MediaRequestKind::Avatar) {
        ui::complete_avatar_download(pending.avatar,{});
        pending_media_={};media_request_id_=0;media_request_body_.clear();
        if(!media_connection_||media_connection_->phase()!=mtproto::ConnectionPhase::Open)reset_media_transport(false);
        return;
    }
    media_request_id_ = 0;
    media_import_request_id_ = 0;
    const bool custom_emoji_media =
        pending.silent && pending.custom_emoji_document_id != 0;
    if (custom_emoji_media) {
        const bool animation =
            pending.kind == MediaRequestKind::Sticker &&
            is_tgs_sticker(pending.media);
        remember_custom_emoji_thumbnail_unavailable(
            animation ? custom_emoji_animation_unavailable_ids_
                      : custom_emoji_thumbnail_unavailable_ids_,
            pending.custom_emoji_document_id);
        cancel_media_completion(true);
    pending_media_ = {};
        media_request_body_.clear();
        if (!detail.empty()) {
            trace(std::string(animation
                                  ? "custom emoji animation request failed: "
                                  : "custom emoji thumbnail request failed: ") +
                  detail);
        }
        const bool transport_usable =
            media_transport_phase_ == MediaTransportPhase::Ready &&
            media_connection_ &&
            media_connection_->phase() == mtproto::ConnectionPhase::Open;
        if (!transport_usable) {
            reset_media_transport(false);
        }
        rebuild_model();
        return;
    }
    if (pending.active) {
        if (requested_media_.active &&
            requested_media_.kind == pending.kind &&
            requested_media_.message_id == pending.message_id &&
            peers_equal(requested_media_.peer, pending.peer)) {
            requested_media_ = {};
        }
        remember_media_failure(pending.message_id, pending.peer, pending.kind,
                               detail.empty() ? "Please try again" : detail);
    }
    cancel_media_completion(true);
    pending_media_ = {};
    media_request_body_.clear();
    model_.status = pending.kind == MediaRequestKind::Photo
                        ? "Photo unavailable"
                        : (pending.kind == MediaRequestKind::Voice
                               ? "Voice unavailable"
                               : (pending.kind == MediaRequestKind::Sticker
                                      ? "Sticker unavailable"
                                      : "Media unavailable"));
    model_.detail = detail.empty() ? "Please try again" : detail;
    if (!detail.empty()) {
        model_.debug_detail += " | media error: " + detail;
    }
    const bool transport_usable =
        media_transport_phase_ == MediaTransportPhase::Ready &&
        media_connection_ &&
        media_connection_->phase() == mtproto::ConnectionPhase::Open;
    if (!transport_usable) {
        reset_media_transport(false);
    }
    rebuild_model();
}

void AppController::reset_media_transport(bool clear_pending) {
    if (media_connection_) {
        if (media_session_.user_id > 0 && media_session_.dc_id > 0 &&
            media_session_.dc_id != session_.dc_id &&
            (media_transport_phase_ == MediaTransportPhase::Ready ||
             media_transport_phase_ == MediaTransportPhase::ConnectingReady)) {
            std::string error;
            (void)request_runtime_checkpoint(error, true);
        }
        media_connection_->close();
        media_connection_.reset();
    }
    media_session_ = {};
    media_runtime_state_ = {};
    media_request_id_ = 0;
    media_config_request_id_ = 0;
    media_export_request_id_ = 0;
    media_import_request_id_ = 0;
    media_transport_phase_ = MediaTransportPhase::Idle;
    media_target_dc_id_ = 0;
    media_transfer_address_.clear();
    media_transfer_port_ = 0;
    media_exported_authorization_ = {};
    media_api_initialized_ = false;
    if (clear_pending) {
        if(pending_media_.kind==MediaRequestKind::SponsoredThumbnail)complete_sponsored_media(pending_media_,{});
        if(pending_media_.kind==MediaRequestKind::Avatar)ui::complete_avatar_download(pending_media_.avatar,{});
        if(requested_avatar_.key.valid())ui::complete_avatar_download(requested_avatar_,{});
        requested_avatar_={};
        cancel_media_completion(true);
    pending_media_ = {};
        media_request_body_.clear();
        media_reauth_attempted_ = false;
        media_migrate_attempted_ = false;
    }
}

void AppController::remove_media_session_cache(std::int32_t dc_id,
                                               std::int64_t user_id) {
    if (dc_id <= 0 || user_id <= 0) return;
    drain_runtime_checkpoint(media_runtime_checkpoint_);
    const std::string path = media_session_path(state_path_, user_id, dc_id);
    std::string session_clear_error;
    if (!clear_session_files(path, session_clear_error)) {
        trace("could not clear media session generations: " +
              session_clear_error);
    }
    (void)std::remove((path + ".state").c_str());
    (void)std::remove((path + ".state.tmp").c_str());
}

bool AppController::current_avatar_request(const ui::AvatarDownloadRequest& request) const {
    if(request.key.account!=session_.user_id||!ui::avatar_download_requested(request))return false;
    for(const auto& contact:contacts_)if(dialog_model_id(contact.peer,session_.user_id)==request.key.dialog)
        return contact.photo.known&&contact.photo.id==request.key.photo&&contact.photo.dc_id>0;
    return false;
}
void AppController::maybe_request_avatar() {
    if(!requested_avatar_.key.valid())return;
    if(!ui::avatar_download_requested(requested_avatar_)){requested_avatar_={};return;}
    if(suspended_||pending_media_.active||media_request_id_||requested_media_.active||
       history_loading_||topic_history_loading_||dialogs_loading_||pending_send_.active||
       !connection_||connection_->phase()!=mtproto::ConnectionPhase::Open||flood_wait_active())return;
    const auto request=requested_avatar_;requested_avatar_={};
    if(!current_avatar_request(request)){ui::complete_avatar_download(request,{});return;}
    for(const auto& contact:contacts_)if(dialog_model_id(contact.peer,session_.user_id)==request.key.dialog) {
        PendingMedia pending;pending.active=true;pending.silent=true;pending.kind=MediaRequestKind::Avatar;
        pending.peer=contact.peer;pending.avatar=request;pending.media.kind=mtproto::ApiMediaKind::Photo;
        pending.media.id=request.key.photo;pending.media.dc_id=contact.photo.dc_id;
        if(!queue_media_request(pending,mtproto::make_get_file_for_avatar(contact.peer,request.key.photo)))
            ui::complete_avatar_download(request,{});
        return;
    }
}

void AppController::maybe_request_media() {
    if (purge_message_privacy()) { rebuild_model(); return; }
    platform::ScopedSlowTrace trace("auto-media");
#if defined(TG3DS_READ_LEDGER_TRACE)
    platform::ScopedSlowTrace stat_trace("auto-media-file-stat", &file_stat_time_us);
#endif
    if (pending_media_.active || media_request_id_ != 0 || history_loading_ || topic_history_loading_ ||
        !connection_ ||
        connection_->phase() != mtproto::ConnectionPhase::Open) {
        return;
    }
    if (flood_wait_active()) {
        return;
    }

    if (requested_media_.active) {
        const RequestedMedia requested = requested_media_;
        const bool requested_photo =
            requested.kind == MediaRequestKind::Photo;
        const bool requested_voice =
            requested.kind == MediaRequestKind::Voice;
        const bool requested_sticker =
            requested.kind == MediaRequestKind::Sticker;
        const bool requested_document = requested.kind == MediaRequestKind::Document;
        const mtproto::ApiMediaKind expected_kind = requested_photo
                                                       ? mtproto::ApiMediaKind::Photo
                                                       : (requested_voice
                                                              ? mtproto::ApiMediaKind::Voice
                                                              : mtproto::ApiMediaKind::Sticker);
        const std::vector<mtproto::ApiMessage>* requested_source = nullptr;
        if (requested.topic_id > 0) {
            const cache::ForumTopicHistoryCache* thread =
                forum_topic_history(requested.peer, requested.topic_id);
            if (thread != nullptr && thread->loaded) {
                requested_source = &thread->messages;
            }
        } else {
            const std::size_t requested_index =
                canonical_index_for_peer(requested.peer);
            if (requested_index != kNoIndex &&
                requested_index < histories_.size()) {
                requested_source = &histories_[requested_index];
            }
        }
        if (requested_source == nullptr) {
            remember_media_failure(requested.message_id, requested.peer, requested.kind,
                                   "The message is no longer in the cached window. Refresh and retry");
            requested_media_ = {};
            rebuild_model();
            return;
        }
        const auto found = std::find_if(
            requested_source->begin(), requested_source->end(),
            [&requested, expected_kind, requested_document](const mtproto::ApiMessage& message) {
                return message.id == requested.message_id &&
                       (requested.media_id == 0 || message.media_info.id == requested.media_id) &&
                       (requested_document ? is_generic_document(message.media_info.kind) : message.media_info.kind == expected_kind);
            });
        if (found != requested_source->end() &&
            (found->media_info.ttl_seconds != 0 || message_expired(*found))) {
            requested_media_ = {};
            return;
        }
        const std::int64_t size_limit =
            requested_photo
                ? kMaxPhotoBytes
                : (requested_voice
                       ? kMaxAutoVoiceBytes
                       : (requested_document ? kMaxDocumentBytes : (found == requested_source->end()
                              ? kMaxStaticStickerBytes
                              : sticker_download_limit(found->media_info))));
        if (found != requested_source->end() &&
            (!found->media_info.has_file_reference() || found->media_info.dc_id <= 0) &&
            refresh_requested_media_reference()) return;
        if (found == requested_source->end() ||
            !found->media_info.has_file_reference() ||
            found->media_info.dc_id <= 0 ||
            (requested_photo && found->media_info.full_size_type.empty()) ||
            found->media_info.size > size_limit ||
            (requested_sticker && !is_supported_sticker(found->media_info))) {
            
            requested_media_ = {};
            model_.status = requested_photo
                                ? "Photo unavailable"
                                : (requested_voice ? "Voice unavailable"
                                                   : (requested_document ? "File unavailable" : "Sticker unavailable"));
            model_.detail = "Refresh this conversation and try again";
            remember_media_failure(requested.message_id, requested.peer, requested.kind, model_.detail);
            rebuild_model();
            return;
        }
        const mtproto::ApiMedia& media = found->media_info;
        const std::string final_path = media_file_path(state_path_, media);
        const std::int64_t final_size = existing_file_size(final_path);
        // Only a completed download is renamed to the final path. A stale
        // Telegram size must not turn that atomic completion marker back into
        // a remote file and trigger another request loop.
        if (final_size > 0) {
            requested_media_ = {};
            model_.status = requested_photo
                                ? "Photo ready"
                                : (requested_voice ? "Voice ready"
                                                   : (requested_document ? "File ready" : "Sticker ready"));
            model_.detail = requested_photo
                                ? "Image cached on the SD card"
                                : (requested_voice
                                       ? "Audio cached on the SD card"
                                       : (requested_document ? "File saved on the SD card" : "Sticker cached on the SD card"));
            rebuild_model();
            return;
        }
        for (const MediaFailure& failure : media_failures_) {
            if (failure.kind == requested.kind &&
                failure.message_id == requested.message_id &&
                peers_equal(failure.peer, requested.peer)) {
                requested_media_ = {};
                return;
            }
        }
        const std::string partial_path = media_part_path(final_path);
        std::int64_t offset = existing_file_size(partial_path);
        if (offset < 0) offset = 0;
        if (offset > 0 &&
            (offset % 1024 != 0 || offset > size_limit ||
             (media.size > 0 && offset > media.size))) {
            (void)std::remove(partial_path.c_str());
            offset = 0;
        }
        const std::int32_t chunk_size = media_download_chunk_size(media);
        std::vector<std::uint8_t> request = requested_photo
            ? mtproto::make_get_file_for_photo(
                  media, media.full_size_type, offset, chunk_size)
            : mtproto::make_get_file_for_document(media, offset,
                                                   chunk_size);
        if (request.empty()) {
            
            requested_media_ = {};
            model_.status = requested_photo
                                ? "Photo unavailable"
                                : (requested_voice ? "Voice unavailable"
                                                   : (requested_document ? "File unavailable" : "Sticker unavailable"));
            model_.detail = "Telegram file request could not be prepared";
            remember_media_failure(requested.message_id, requested.peer, requested.kind, model_.detail);
            rebuild_model();
            return;
        }
        PendingMedia pending;
        pending.active = true;
        pending.message_id = requested.message_id;
        pending.expires_at = found->ttl_period == 0 ? 0 :
            static_cast<std::int64_t>(found->timestamp) + found->ttl_period;
        pending.peer = requested.peer;
        pending.media = media;
        pending.kind = requested.kind;
        pending.path = final_path;
        pending.offset = offset;
        (void)queue_media_request(pending, std::move(request));
        return;
    }

    const auto scan_now = platform::monotonic_time_microseconds();
    if (media_scan_revision_ == media_work_revision_ && scan_now < media_scan_retry_us_) return;
    media_scan_revision_ = media_work_revision_;
    media_scan_retry_us_ = scan_now + 30000000;
    if (maybe_request_sticker_preview()) return;
    if (maybe_request_custom_emoji_media()) return;

    if (!model_.chat_open) return;
    const std::size_t history_index =
        history_index_for_dialog(model_.selected_dialog);
    const bool topic_thread = model_.forum_open && active_topic_id_ > 0;
    const cache::ForumTopicHistoryCache* topic_history =
        topic_thread
            ? forum_topic_history(active_forum_peer_, active_topic_id_)
            : nullptr;
    const std::vector<mtproto::ApiMessage>* source = nullptr;
    if (topic_thread) {
        if (topic_history && topic_history->loaded) {
            source = &topic_history->messages;
        }
    } else if (history_index != kNoIndex && history_index < histories_.size() &&
               history_loaded_[history_index]) {
        source = &histories_[history_index];
    }
    if (!source) return;
    const mtproto::ApiInputPeer peer = topic_thread
                                               ? active_forum_peer_
                                               : peer_for_dialog(
                                                     model_.selected_dialog);
    for (const auto message_index : media_window_indices(*source)) {
        const auto& message = (*source)[message_index];
        const mtproto::ApiMedia& media = message.media_info;
        const bool needs_visual_thumb =
            media.kind == mtproto::ApiMediaKind::Photo ||
            media.kind == mtproto::ApiMediaKind::Sticker
#ifdef __SWITCH__
            // A clip carries a poster frame exactly as a photograph does, and
            // this interface draws it in the bubble. Without it the bubble has
            // a box and nothing to put in it — and the whole file is far too
            // large to fetch just to see what the clip is. The document
            // thumbnail path below is already the one a sticker uses.
            || media.kind == mtproto::ApiMediaKind::Video ||
            media.kind == mtproto::ApiMediaKind::VideoNote ||
            media.kind == mtproto::ApiMediaKind::Gif
#endif
            ;
        const bool is_voice = media.kind == mtproto::ApiMediaKind::Voice;
        // Telegram TGS stickers are small by contract. Cache the complete
        // animation once, while WebM remains on its lightweight preview path.
        const bool auto_tgs =
            is_tgs_sticker(media) && media.size > 0 &&
            media.size <= sticker_download_limit(media);
        const MediaRequestKind request_kind =
            auto_tgs ? MediaRequestKind::Sticker
                     : (is_voice ? MediaRequestKind::Voice
                                 : MediaRequestKind::Thumbnail);
        if (message.id <= 0 || message_expired(message) || (!needs_visual_thumb && !is_voice) ||
            !media.has_file_reference() || media.dc_id <= 0) {
            continue;
        }
        if (needs_visual_thumb && !auto_tgs && !media.thumbnail.empty()) {
            continue;
        }
        const std::string final_path = media_file_path(state_path_, media);
        const std::string partial_path = media_part_path(final_path);
        const std::int64_t final_size = (is_voice || auto_tgs)
            ? media_file_index_.size(final_path, existing_file_size) : -1;
        if (is_voice || auto_tgs) {
            if (media.size > kMaxAutoVoiceBytes) {
                continue;
            }
            if (final_size > 0) {
                continue;
            }
        }
        bool already_failed = false;
        for (const MediaFailure& failure : media_failures_) {
            if (failure.kind == request_kind &&
                failure.message_id == message.id &&
                peers_equal(failure.peer, peer)) {
                already_failed = true;
                break;
            }
        }
        if (already_failed) {
            continue;
        }
        std::int64_t offset = 0;
        if (is_voice || auto_tgs) {
            const std::int64_t partial_size = existing_file_size(partial_path);
            if (partial_size > 0 &&
                (partial_size % 1024 != 0 ||
                 (media.size > 0 && partial_size > media.size))) {
                (void)std::remove(partial_path.c_str());
            } else if (partial_size > 0) {
                offset = partial_size;
            }
        }
        std::vector<std::uint8_t> request =
            auto_tgs
                ? mtproto::make_get_file_for_document(
                      media, offset, media_download_chunk_size(media))
                : needs_visual_thumb
                ? (media.kind == mtproto::ApiMediaKind::Photo
                       ? mtproto::make_get_file_for_photo(
                             media,
                             media.thumbnail_type.empty() ? "m"
                                                          : media.thumbnail_type,
                             0, kMediaThumbnailChunkSize)
                       : mtproto::make_get_file_for_document(
                             media, 0, kMediaThumbnailChunkSize,
                             media.thumbnail_type.empty() ? "m"
                                                          : media.thumbnail_type))
                : mtproto::make_get_file_for_document(media, offset,
                                                       kMediaChunkSize);
        if (request.empty()) {
            remember_media_failure(message.id, peer, request_kind, "Telegram file request could not be prepared");
            continue;
        }
        PendingMedia pending;
        pending.active = true;
        pending.message_id = message.id;
        pending.expires_at = message.ttl_period == 0 ? 0 :
            static_cast<std::int64_t>(message.timestamp) + message.ttl_period;
        pending.peer = peer;
        pending.media = media;
        pending.kind = request_kind;
        pending.path = final_path;
        pending.offset = offset;
        (void)queue_media_request(pending, std::move(request));
        return;
    }
}

void AppController::set_error(const std::string& status, const std::string& detail) {
    // An RPC can fail while the encrypted transport remains usable. Keep the
    // connection indicator honest so Y refreshes a live session instead of
    // unnecessarily tearing it down and reconnecting.
    refresh_capabilities();
    model_.phase = AppPhase::Error;
    model_.status = status;
    model_.detail = detail;
}

}  // namespace tg3ds::app

// ── AyuGram NX ───────────────────────────────────────────────────────────────
//
// The controller-side half of AyuGram's features (include/ayu/ayu.hpp):
// keeping deleted messages and replaced texts, showing them again, filtering,
// and the read receipt markReadAfterSend allows through ghost mode. The
// online/typing half lives in outgoing_status.cpp, next to what it gates.

namespace tg3ds::app {

void AppController::ayu_open_history() {
    if (session_.user_id <= 0) return;
    const std::size_t slash = state_path_.rfind('/');
    const std::string base =
        slash == std::string::npos ? std::string(".") : state_path_.substr(0, slash);
    ayu::history().open(base + "/ayugram-history", session_.user_id);
}

std::string AppController::ayu_title_for_index(std::size_t canonical_index) const {
    if (canonical_index == 0) return "Saved Messages";
    if (canonical_index - 1 < contacts_.size()) return contacts_[canonical_index - 1].title;
    return {};
}

void AppController::ayu_record_deleted(const mtproto::ApiMessage& message,
                                       const mtproto::ApiPeerRef& peer,
                                       std::size_t canonical_index) {
    if (!ayu::config().save_deleted_messages || message.id <= 0) return;
    ayu_open_history();
    ayu::SavedMessage saved;
    saved.peer_type = static_cast<std::int32_t>(peer.type);
    saved.peer_id = peer.id;
    saved.id = message.id;
    saved.date = message.timestamp;
    saved.outgoing = message.outgoing;
    saved.author = message.outgoing ? "You"
                   : !message.sender_title.empty() ? message.sender_title
                                                   : ayu_title_for_index(canonical_index);
    saved.text = message.text;
    saved.media = message.media;
    ayu::history().record_deleted(saved);
}

void AppController::ayu_record_edit(const mtproto::ApiMessage& previous,
                                    const mtproto::ApiMessage& replacement,
                                    std::size_t canonical_index) {
    if (!ayu::config().save_messages_history || previous.id <= 0) return;
    if (previous.text == replacement.text && previous.media == replacement.media) return;
    ayu_open_history();
    ayu::SavedMessage saved;
    saved.peer_type = static_cast<std::int32_t>(replacement.peer.type);
    saved.peer_id = replacement.peer.id;
    saved.id = previous.id;
    saved.date = previous.timestamp;
    saved.outgoing = previous.outgoing;
    saved.author = previous.outgoing ? "You"
                   : !previous.sender_title.empty() ? previous.sender_title
                                                    : ayu_title_for_index(canonical_index);
    saved.text = previous.text;
    saved.media = previous.media;
    ayu::history().record_edit(saved);
}

void AppController::ayu_after_send(const mtproto::ApiInputPeer& peer) {
    const ayu::Config& config = ayu::config();
    // Sending makes Telegram mark the account online. AyuGram's
    // sendOfflinePacketAfterOnline answers with an explicit offline status;
    // forgetting what was last sent makes the next pump send it.
    if (!config.send_online_packets) online_known_ = false;
    // markReadAfterSend: replying without reading would give the reader
    // away, so the chat written in is read for real, this once.
    if (!config.send_read_packets && config.mark_read_after_send) {
        const std::size_t index = canonical_index_for_peer(peer);
        if (index != kNoIndex) {
            ayu_read_index_ = index;
            queue_read_report(index, true);
        }
    }
}

void AppController::ayu_decorate_messages(const mtproto::ApiPeerRef& peer,
                                          const std::vector<mtproto::ApiMessage>& loaded,
                                          bool complete) {
    ayu_open_history();
    const ayu::History& history = ayu::history();
    const auto type = static_cast<std::int32_t>(peer.type);
    const bool private_chat = peer.type == mtproto::ApiPeerType::User;

    for (auto it = model_.messages.begin(); it != model_.messages.end();) {
        if (!it->outgoing && !it->service && ayu::filtered(it->text, private_chat)) {
            it = model_.messages.erase(it);
            continue;
        }
        if (it->id > 0 && history.is_open() &&
            history.edit_count(type, peer.id, static_cast<std::int32_t>(it->id)) > 0) {
            for (const ayu::SavedMessage& version :
                 history.edits_of(type, peer.id, static_cast<std::int32_t>(it->id))) {
                mtproto::ApiMessage when;
                when.timestamp = version.recorded;
                std::string line = message_time(when) + "  ";
                line += version.text.empty() ? version.media : version.text;
                it->previous_versions.push_back(std::move(line));
            }
            it->edit_count = static_cast<std::int32_t>(it->previous_versions.size());
        }
        ++it;
    }

    if (!ayu::config().save_deleted_messages || !history.is_open()) return;
    // Only within the window that is loaded: a deleted message older than
    // the oldest one on screen belongs to history not yet fetched.
    const std::int32_t oldest = loaded.empty() ? 0 : loaded.front().id;
    for (const ayu::SavedMessage& saved : history.deleted_in(type, peer.id)) {
        if (!complete && saved.id < oldest) continue;
        const bool present = std::any_of(
            model_.messages.begin(), model_.messages.end(),
            [&saved](const Message& m) { return m.id == saved.id; });
        if (present) continue;
        mtproto::ApiMessage stamp;
        stamp.timestamp = saved.date;
        Message entry{saved.id, saved.author, saved.text, message_time(stamp),
                      saved.outgoing};
        entry.timestamp = saved.date;
        entry.attachment = saved.media;
        entry.deleted = true;
        entry.read = saved.outgoing;
        const auto at = std::find_if(model_.messages.begin(), model_.messages.end(),
                                     [&saved](const Message& m) {
                                         return m.id > saved.id || m.id <= 0;
                                     });
        model_.messages.insert(at, std::move(entry));
    }
}

}  // namespace tg3ds::app
