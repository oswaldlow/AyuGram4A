#include "tg3ds/app/outbox.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sys/stat.h>
#include <type_traits>
#include <unistd.h>
#include <utility>

#include "tg3ds/mtproto/crypto.hpp"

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

namespace tg3ds::app::outbox {
namespace {

#if defined(TG3DS_TESTING)
FileOperationHook file_operation_hook = nullptr;
#endif
bool allow_file_operation(const char* operation, const std::string& source,
                          const std::string& target = {}) {
#if defined(TG3DS_TESTING)
    if (file_operation_hook && !file_operation_hook(operation, source.c_str(), target.c_str())) {
        errno = EIO;
        return false;
    }
#else
    (void)operation; (void)source; (void)target;
#endif
    return true;
}
int rename_outbox_file(const std::string& source, const std::string& target) {
    if (!allow_file_operation("rename", source, target)) return -1;
    return tg3ds_replace_file(source.c_str(), target.c_str());
}

constexpr std::array<std::uint8_t, 8> kMagicV1 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', '1'};
constexpr std::array<std::uint8_t, 8> kMagicV2 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', '2'};
constexpr std::array<std::uint8_t, 8> kMagicV3 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', '3'};
constexpr std::array<std::uint8_t, 8> kMagicV4 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', '4'};
constexpr std::array<std::uint8_t, 8> kMagicV5 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', '5'};
constexpr std::array<std::uint8_t, 8> kMagicV6 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', '6'};
constexpr std::array<std::uint8_t, 8> kMagicV7 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', '7'};
constexpr std::array<std::uint8_t, 8> kMagicV8 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', '8'};
constexpr std::array<std::uint8_t, 8> kMagicV9 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', '9'};
constexpr std::array<std::uint8_t, 8> kMagicV10 = {
    'T', 'G', '3', 'D', 'S', 'O', 'B', 'A'};
constexpr std::array<std::uint8_t, 8> kMagicV11 = {'T','G','3','D','S','O','B','B'};
// V12 adds one byte: the forward's drop_author. Everything else is V11.
constexpr std::array<std::uint8_t, 8> kMagicV12 = {'T','G','3','D','S','O','B','C'};
constexpr std::uint32_t kVersionV11 = 11;
constexpr std::uint32_t kVersionV12 = 12;
constexpr std::uint32_t kVersionV1 = 1;
constexpr std::uint32_t kVersionV2 = 2;
constexpr std::uint32_t kVersionV3 = 3;
constexpr std::uint32_t kVersionV4 = 4;
constexpr std::uint32_t kVersionV5 = 5;
constexpr std::uint32_t kVersionV6 = 6;
constexpr std::uint32_t kVersionV7 = 7;
constexpr std::uint32_t kVersionV8 = 8;
constexpr std::uint32_t kVersionV9 = 9;
constexpr std::uint32_t kVersionV10 = 10;
constexpr std::size_t kDigestSize = 32;
constexpr std::size_t kMaxTextBytes = 16U * 1024U;
constexpr std::size_t kMaxErrorBytes = 2048;
constexpr std::size_t kMaxPathBytes = 1024;
constexpr std::size_t kMaxNameBytes = 240;
constexpr std::size_t kMaxMimeBytes = 128;
constexpr std::size_t kMd5HexBytes = 32;
constexpr std::size_t kMaxWaveformBytes = 63;
constexpr std::size_t kMaxStickerReferenceBytes = 4096;
constexpr std::size_t kMaxStickerAltBytes = 512;
constexpr std::size_t kMaxCustomEmojiAltBytes = 128;
constexpr std::int64_t kMaxAttachmentBytes = 64LL * 1024LL * 1024LL;
constexpr std::size_t kMaxRecords = 64;
constexpr std::size_t kFixedPayloadSize =
    kMagicV1.size() + 4 + 8 + 4 + 8 + 8 + 8 + 4 + 4 + 4 + 4;
constexpr std::size_t kMaxFileSize =
    kFixedPayloadSize + kMaxTextBytes + kMaxErrorBytes + kDigestSize;
constexpr std::size_t kQueueHeaderSize = kMagicV2.size() + 4 + 8 + 4;
constexpr std::size_t kQueueRecordFixedSizeV2 =
    4 + 8 + 8 + 8 + 4 + 4 + 4 + 4;
constexpr std::size_t kQueueRecordFixedSizeV3 =
    4 + 8 + 8 + 8 + 4 + 4 + 4 + 8 + 8 + 4 + 4 + 4 + 4 + 4 + 4 + 4 + 4;
constexpr std::size_t kQueueRecordFixedSizeV4 =
    kQueueRecordFixedSizeV3 + 4;
constexpr std::size_t kQueueRecordFixedSizeV5 =
    kQueueRecordFixedSizeV4 + 4 + 4;
constexpr std::size_t kQueueRecordFixedSizeV6 =
    kQueueRecordFixedSizeV5 + 4 + 8 + 8 + 4 + 4;
constexpr std::size_t kQueueRecordFixedSizeV7 =
    kQueueRecordFixedSizeV6 + 4;
constexpr std::size_t kQueueRecordFixedSizeV8 =
    kQueueRecordFixedSizeV7 + 4 + 4 + 4 + 8 + 8 + 4;
constexpr std::size_t kQueueRecordFixedSizeV9 =
    kQueueRecordFixedSizeV8 + 4;
constexpr std::size_t kQueueRecordFixedSizeV10 =
    kQueueRecordFixedSizeV9 + 4;
constexpr std::size_t kQueueEntityFixedSize = 4 + 4 + 8 + 4 + 8;
constexpr std::size_t kMaxQueueFileSize =
    kQueueHeaderSize +
    kMaxRecords * (kQueueRecordFixedSizeV10 + kMaxTextBytes + kMaxErrorBytes +
                   2 * kMaxPathBytes + kMaxNameBytes + kMaxMimeBytes +
                   kMd5HexBytes + kMaxWaveformBytes +
                   kMaxStickerReferenceBytes + kMaxStickerAltBytes +
                   mtproto::kMaxOutgoingTextEntities * kQueueEntityFixedSize + 4096) +
    kDigestSize;

enum class FileReadResult {
    Missing,
    Read,
    Error,
};

FileReadResult read_file_limited(const std::string& path,
                                 std::size_t maximum_size,
                                 std::vector<std::uint8_t>& data,
                                 std::string& error) {
    data.clear();
    error.clear();
    struct stat metadata {};
    errno = 0;
    if (stat(path.c_str(), &metadata) != 0) {
        if (errno == ENOENT) return FileReadResult::Missing;
        error = "outbox cannot be inspected";
        return FileReadResult::Error;
    }
    if (metadata.st_size < 0 ||
        static_cast<std::uint64_t>(metadata.st_size) > maximum_size) {
        error = "outbox generation is too large";
        return FileReadResult::Error;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "outbox cannot be opened";
        return FileReadResult::Error;
    }
    data.assign(std::istreambuf_iterator<char>(input),
                std::istreambuf_iterator<char>());
    if (!input.eof() && input.fail()) {
        data.clear();
        error = "outbox cannot be read";
        return FileReadResult::Error;
    }
    return FileReadResult::Read;
}

bool write_file_durable(const std::string& path,
                        const std::vector<std::uint8_t>& data,
                        std::string& error) {
    error.clear();
    if (!allow_file_operation("write", path)) {
        error = "outbox cannot be opened for writing";
        return false;
    }
    FILE* output = std::fopen(path.c_str(), "wb");
    if (output == nullptr) {
        error = "outbox cannot be opened for writing";
        return false;
    }
    const bool wrote = data.empty() ||
        std::fwrite(data.data(), 1, data.size(), output) == data.size();
    if (!wrote || std::fflush(output) != 0) {
        (void)std::fclose(output);
        (void)std::remove(path.c_str());
        error = "outbox cannot be written";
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
        error = "outbox cannot be flushed";
        return false;
    }
    if (std::fclose(output) != 0) {
        (void)std::remove(path.c_str());
        error = "outbox cannot be closed";
        return false;
    }
    return true;
}

bool replace_file(const std::string& temporary, const std::string& target,
                  std::string& error, bool preserve_source = false) {
    if (rename_outbox_file(temporary, target) == 0) return true;

    // Some FAT/newlib combinations do not replace an existing destination.
    // Keep the old file recoverable while performing the two-renames fallback.
    const std::string previous = target + ".replace-old";
    (void)std::remove(previous.c_str());
    if (rename_outbox_file(target, previous) != 0) {
        if (!preserve_source) (void)std::remove(temporary.c_str());
        error = "outbox generation cannot be replaced";
        return false;
    }
    if (rename_outbox_file(temporary, target) != 0) {
        (void)rename_outbox_file(previous, target);
        if (!preserve_source) (void)std::remove(temporary.c_str());
        error = "outbox generation cannot be committed";
        return false;
    }
    (void)std::remove(previous.c_str());
    return true;
}

std::string unused_corrupt_path(const std::string& path) {
    const std::string base = path + ".corrupt";
    struct stat metadata {};
    if (stat(base.c_str(), &metadata) != 0 && errno == ENOENT) return base;
    for (int suffix = 1; suffix <= 8; ++suffix) {
        const std::string candidate = base + "." + std::to_string(suffix);
        errno = 0;
        if (stat(candidate.c_str(), &metadata) != 0 && errno == ENOENT) {
            return candidate;
        }
    }
    return {};
}

template <typename T>
void append_le(std::vector<std::uint8_t>& output, T value) {
    using Unsigned = std::make_unsigned_t<T>;
    const Unsigned bits = static_cast<Unsigned>(value);
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        output.push_back(static_cast<std::uint8_t>(bits >> (index * 8U)));
    }
}

template <typename T>
bool read_le(const std::vector<std::uint8_t>& data, std::size_t& offset,
             std::size_t payload_size, T& value) {
    if (offset > payload_size || sizeof(T) > payload_size - offset) {
        return false;
    }
    using Unsigned = std::make_unsigned_t<T>;
    Unsigned bits = 0;
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        bits |= static_cast<Unsigned>(data[offset + index]) << (index * 8U);
    }
    value = static_cast<T>(bits);
    offset += sizeof(T);
    return true;
}

void append_string(std::vector<std::uint8_t>& output,
                   const std::string& value) {
    append_le(output, static_cast<std::uint32_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

bool read_string(const std::vector<std::uint8_t>& data, std::size_t& offset,
                 std::size_t payload_size, std::size_t maximum,
                 std::string& value) {
    std::uint32_t length = 0;
    if (!read_le(data, offset, payload_size, length) || length > maximum ||
        offset > payload_size || length > payload_size - offset) {
        return false;
    }
    value.assign(reinterpret_cast<const char*>(data.data() + offset), length);
    offset += length;
    return true;
}

void append_bytes(std::vector<std::uint8_t>& output,
                  const std::vector<std::uint8_t>& value) {
    append_le(output, static_cast<std::uint32_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

bool read_bytes(const std::vector<std::uint8_t>& data, std::size_t& offset,
                std::size_t payload_size, std::size_t maximum,
                std::vector<std::uint8_t>& value) {
    std::uint32_t length = 0;
    if (!read_le(data, offset, payload_size, length) || length > maximum ||
        offset > payload_size || length > payload_size - offset) {
        return false;
    }
    value.assign(data.begin() + static_cast<std::ptrdiff_t>(offset),
                 data.begin() + static_cast<std::ptrdiff_t>(offset + length));
    offset += length;
    return true;
}

bool persistent_state(MessageState state) {
    return state == MessageState::Queued || state == MessageState::Sending ||
           state == MessageState::Failed || state == MessageState::Unknown;
}

bool remote_media_empty(const mtproto::ApiMedia& media) {
    return media.kind == mtproto::ApiMediaKind::None && media.id == 0 &&
           media.access_hash == 0 && media.dc_id == 0 && media.size == 0 &&
           media.width == 0 && media.height == 0 && media.duration == 0 &&
           media.mime_type.empty() && media.file_name.empty() &&
           media.sticker_alt.empty() && media.full_size_type.empty() &&
           media.thumbnail_type.empty() && media.thumbnail_width == 0 &&
           media.thumbnail_height == 0 && media.thumbnail_size == 0 &&
           media.waveform.empty() && media.file_reference.empty() &&
           media.thumbnail.empty();
}

bool valid_remote_sticker(const mtproto::ApiMedia& media) {
    return media.kind == mtproto::ApiMediaKind::Sticker &&
           media.id != 0 && media.access_hash != 0 &&
           !media.file_reference.empty() &&
           media.file_reference.size() <= kMaxStickerReferenceBytes &&
           media.sticker_alt.size() <= kMaxStickerAltBytes &&
           media.dc_id == 0 && media.size == 0 && media.width == 0 &&
           media.height == 0 && media.duration == 0 && media.mime_type.empty() &&
           media.file_name.empty() && media.full_size_type.empty() &&
           media.thumbnail_type.empty() && media.thumbnail_width == 0 &&
           media.thumbnail_height == 0 && media.thumbnail_size == 0 &&
           media.waveform.empty() && media.thumbnail.empty();
}

bool valid_input_peer(const mtproto::ApiInputPeer& peer) {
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

bool forward_fields_empty(const Record& record) {
    return !record.is_forward &&
           record.forward_from_peer.kind == mtproto::ApiPeerKind::Self &&
           record.forward_from_peer.user_id == 0 &&
           record.forward_from_peer.access_hash == 0 &&
           record.forward_message_id == 0 &&
           record.forward_media_kind == mtproto::ApiMediaKind::None;
}

bool valid(const Record& record) {
    if (!record.active) return true;
    const bool text = record.media_kind == MediaKind::None;
    const bool attachment = record.media_kind == MediaKind::Photo ||
                            record.media_kind == MediaKind::File ||
                            record.media_kind == MediaKind::Voice;
    const bool sticker = record.media_kind == MediaKind::Sticker;
    if (record.account_id <= 0 || (!text && !attachment && !sticker) ||
        (!record.is_forward && text && record.text.empty()) ||
        record.text.size() > kMaxTextBytes ||
        record.error.size() > kMaxErrorBytes || record.random_id == 0 ||
        record.reply_to_message_id < 0 || record.topic_id < 0 ||
        (record.topic_id > 0 &&
         record.peer.kind != mtproto::ApiPeerKind::Channel) ||
        !persistent_state(record.state) || !valid_input_peer(record.peer)) {
        return false;
    }
    if (!mtproto::valid_outgoing_text_entities(record.text,
                                                record.entities) ||
        (!record.entities.empty() && (record.is_forward || sticker))) {
        return false;
    }
    if (record.is_forward) {
        if (record.media_kind != MediaKind::None ||
            record.reply_to_message_id != 0 || record.topic_id != 0 ||
            record.forward_message_id <= 0 ||
            static_cast<std::uint32_t>(record.forward_media_kind) >
                static_cast<std::uint32_t>(mtproto::ApiMediaKind::Gif) ||
            !valid_input_peer(record.forward_from_peer) ||
            !record.local_path.empty() || !record.source_path.empty() ||
            !record.file_name.empty() || !record.mime_type.empty() ||
            !record.md5_checksum.empty() || record.file_size != 0 ||
            record.file_id != 0 || record.uploaded_parts != 0 ||
            record.total_parts != 0 || record.duration != 0 ||
            !record.waveform.empty() || !record.entities.empty() ||
            !remote_media_empty(record.remote_media)) {
            return false;
        }
        return true;
    }
    if (!forward_fields_empty(record)) return false;
    if (text) {
        if (!record.local_path.empty() || !record.source_path.empty() ||
            !record.file_name.empty() ||
            !record.mime_type.empty() || !record.md5_checksum.empty() ||
            record.file_size != 0 || record.file_id != 0 ||
            record.uploaded_parts != 0 || record.total_parts != 0 ||
            record.duration != 0 || !record.waveform.empty() ||
            !remote_media_empty(record.remote_media)) {
            return false;
        }
    } else if (sticker) {
        if (!record.text.empty() || !record.local_path.empty() ||
            !record.source_path.empty() || !record.file_name.empty() ||
            !record.mime_type.empty() || !record.md5_checksum.empty() ||
            record.file_size != 0 || record.file_id != 0 ||
            record.uploaded_parts != 0 || record.total_parts != 0 ||
            record.duration != 0 || !record.waveform.empty() ||
            !record.entities.empty() ||
            !valid_remote_sticker(record.remote_media)) {
            return false;
        }
    } else {
        const bool preparing = !record.source_path.empty();
        const bool voice = record.media_kind == MediaKind::Voice;
        if (record.local_path.empty() || record.local_path.size() > kMaxPathBytes ||
            record.source_path.size() > kMaxPathBytes ||
            record.file_name.empty() || record.file_name.size() > kMaxNameBytes ||
            record.mime_type.empty() || record.mime_type.size() > kMaxMimeBytes ||
            record.file_size <= 0 || record.file_size > kMaxAttachmentBytes ||
            record.file_id == 0 || record.total_parts <= 0 ||
            record.total_parts > 3000 || record.uploaded_parts < 0 ||
            record.uploaded_parts > record.total_parts ||
            (preparing && (record.uploaded_parts != 0 ||
                           !record.md5_checksum.empty() ||
                           (record.state != MessageState::Queued &&
                            record.state != MessageState::Failed))) ||
            (!preparing && record.file_size <= 10LL * 1024LL * 1024LL &&
             record.md5_checksum.size() != kMd5HexBytes) ||
            (!preparing && record.file_size > 10LL * 1024LL * 1024LL &&
             !record.md5_checksum.empty() &&
             record.md5_checksum.size() != kMd5HexBytes) ||
            (record.state == MessageState::Unknown &&
             record.uploaded_parts != record.total_parts) ||
            (voice && (record.mime_type != "audio/ogg" ||
                       record.duration <= 0 || record.duration > 600 ||
                       record.waveform.empty() ||
                       record.waveform.size() > kMaxWaveformBytes)) ||
            (!voice &&
             (record.duration != 0 || !record.waveform.empty())) ||
            !remote_media_empty(record.remote_media)) {
            return false;
        }
        if (!std::all_of(record.md5_checksum.begin(), record.md5_checksum.end(),
                         [](unsigned char value) {
                             return (value >= '0' && value <= '9') ||
                                    (value >= 'a' && value <= 'f');
                         })) {
            return false;
        }
    }
    return true;
}

void append_record_v3(std::vector<std::uint8_t>& output,
                      const Record& record) {
    append_le(output, static_cast<std::uint32_t>(record.peer.kind));
    append_le(output, record.peer.user_id);
    append_le(output, record.peer.access_hash);
    append_le(output, record.random_id);
    append_le(output, record.after_id);
    append_le(output, static_cast<std::uint32_t>(record.state));
    append_le(output, static_cast<std::uint32_t>(record.media_kind));
    append_le(output, record.file_size);
    append_le(output, record.file_id);
    append_le(output, record.uploaded_parts);
    append_le(output, record.total_parts);
    append_string(output, record.text);
    append_string(output, record.error);
    append_string(output, record.local_path);
    append_string(output, record.file_name);
    append_string(output, record.mime_type);
    append_string(output, record.md5_checksum);
}

void append_record_v4(std::vector<std::uint8_t>& output,
                      const Record& record) {
    append_record_v3(output, record);
    append_string(output, record.source_path);
}

void append_record_v5(std::vector<std::uint8_t>& output,
                      const Record& record) {
    append_record_v4(output, record);
    append_le(output, record.duration);
    append_bytes(output, record.waveform);
}

void append_record_v6(std::vector<std::uint8_t>& output,
                      const Record& record) {
    append_record_v5(output, record);
    append_le(output, static_cast<std::uint32_t>(record.remote_media.kind));
    append_le(output, record.remote_media.id);
    append_le(output, record.remote_media.access_hash);
    append_bytes(output, record.remote_media.file_reference);
    append_string(output, record.remote_media.sticker_alt);
}

void append_record_v7(std::vector<std::uint8_t>& output,
                      const Record& record) {
    append_record_v6(output, record);
    append_le(output, record.reply_to_message_id);
}

void append_record_v8(std::vector<std::uint8_t>& output,
                      const Record& record) {
    append_record_v7(output, record);
    append_le(output, static_cast<std::uint32_t>(record.is_forward ? 1 : 0));
    append_le(output, static_cast<std::uint32_t>(record.forward_media_kind));
    append_le(output, static_cast<std::uint32_t>(record.forward_from_peer.kind));
    append_le(output, record.forward_from_peer.user_id);
    append_le(output, record.forward_from_peer.access_hash);
    append_le(output, record.forward_message_id);
}

void append_record_v11(std::vector<std::uint8_t>& output,const Record& record) {
    append_record_v8(output,record);
    append_le(output,static_cast<std::uint32_t>(record.entities.size()));
    for(const auto& e:record.entities) {
        append_le(output,e.offset);append_le(output,e.length);append_le(output,e.related_id);
        append_string(output,e.data);append_le(output,static_cast<std::uint32_t>(e.kind));
        append_le(output,static_cast<std::uint32_t>(e.collapsed));
    }
    append_le(output,record.topic_id);
}

void append_record_v12(std::vector<std::uint8_t>& output, const Record& record) {
    append_record_v11(output, record);
    append_le(output,
              static_cast<std::uint32_t>(record.forward_drop_author ? 1 : 0));
}

bool read_record_v2(const std::vector<std::uint8_t>& data,
                    std::size_t& offset, std::size_t payload_size,
                    std::int64_t account_id, Record& record) {
    std::uint32_t peer_kind = 0;
    std::uint32_t state = 0;
    record = {};
    record.active = true;
    record.account_id = account_id;
    if (!read_le(data, offset, payload_size, peer_kind) ||
        peer_kind > static_cast<std::uint32_t>(mtproto::ApiPeerKind::Channel) ||
        !read_le(data, offset, payload_size, record.peer.user_id) ||
        !read_le(data, offset, payload_size, record.peer.access_hash) ||
        !read_le(data, offset, payload_size, record.random_id) ||
        !read_le(data, offset, payload_size, record.after_id) ||
        !read_le(data, offset, payload_size, state) ||
        state > static_cast<std::uint32_t>(MessageState::Unknown) ||
        !read_string(data, offset, payload_size, kMaxTextBytes, record.text) ||
        !read_string(data, offset, payload_size, kMaxErrorBytes, record.error)) {
        return false;
    }
    record.peer.kind = static_cast<mtproto::ApiPeerKind>(peer_kind);
    record.state = static_cast<MessageState>(state);
    return valid(record);
}

bool read_record_v3(const std::vector<std::uint8_t>& data,
                    std::size_t& offset, std::size_t payload_size,
                    std::int64_t account_id, Record& record) {
    std::uint32_t peer_kind = 0;
    std::uint32_t state = 0;
    std::uint32_t media_kind = 0;
    record = {};
    record.active = true;
    record.account_id = account_id;
    if (!read_le(data, offset, payload_size, peer_kind) ||
        peer_kind > static_cast<std::uint32_t>(mtproto::ApiPeerKind::Channel) ||
        !read_le(data, offset, payload_size, record.peer.user_id) ||
        !read_le(data, offset, payload_size, record.peer.access_hash) ||
        !read_le(data, offset, payload_size, record.random_id) ||
        !read_le(data, offset, payload_size, record.after_id) ||
        !read_le(data, offset, payload_size, state) ||
        state > static_cast<std::uint32_t>(MessageState::Unknown) ||
        !read_le(data, offset, payload_size, media_kind) ||
        media_kind > static_cast<std::uint32_t>(MediaKind::Gif) ||
        !read_le(data, offset, payload_size, record.file_size) ||
        !read_le(data, offset, payload_size, record.file_id) ||
        !read_le(data, offset, payload_size, record.uploaded_parts) ||
        !read_le(data, offset, payload_size, record.total_parts) ||
        !read_string(data, offset, payload_size, kMaxTextBytes, record.text) ||
        !read_string(data, offset, payload_size, kMaxErrorBytes, record.error) ||
        !read_string(data, offset, payload_size, kMaxPathBytes,
                     record.local_path) ||
        !read_string(data, offset, payload_size, kMaxNameBytes,
                     record.file_name) ||
        !read_string(data, offset, payload_size, kMaxMimeBytes,
                     record.mime_type) ||
        !read_string(data, offset, payload_size, kMd5HexBytes,
                     record.md5_checksum)) {
        return false;
    }
    record.peer.kind = static_cast<mtproto::ApiPeerKind>(peer_kind);
    record.state = static_cast<MessageState>(state);
    record.media_kind = static_cast<MediaKind>(media_kind);
    return valid(record);
}

bool read_record_v4(const std::vector<std::uint8_t>& data,
                    std::size_t& offset, std::size_t payload_size,
                    std::int64_t account_id, Record& record) {
    std::uint32_t peer_kind = 0;
    std::uint32_t state = 0;
    std::uint32_t media_kind = 0;
    record = {};
    record.active = true;
    record.account_id = account_id;
    if (!read_le(data, offset, payload_size, peer_kind) ||
        peer_kind > static_cast<std::uint32_t>(mtproto::ApiPeerKind::Channel) ||
        !read_le(data, offset, payload_size, record.peer.user_id) ||
        !read_le(data, offset, payload_size, record.peer.access_hash) ||
        !read_le(data, offset, payload_size, record.random_id) ||
        !read_le(data, offset, payload_size, record.after_id) ||
        !read_le(data, offset, payload_size, state) ||
        state > static_cast<std::uint32_t>(MessageState::Unknown) ||
        !read_le(data, offset, payload_size, media_kind) ||
        media_kind > static_cast<std::uint32_t>(MediaKind::Gif) ||
        !read_le(data, offset, payload_size, record.file_size) ||
        !read_le(data, offset, payload_size, record.file_id) ||
        !read_le(data, offset, payload_size, record.uploaded_parts) ||
        !read_le(data, offset, payload_size, record.total_parts) ||
        !read_string(data, offset, payload_size, kMaxTextBytes, record.text) ||
        !read_string(data, offset, payload_size, kMaxErrorBytes, record.error) ||
        !read_string(data, offset, payload_size, kMaxPathBytes,
                     record.local_path) ||
        !read_string(data, offset, payload_size, kMaxNameBytes,
                     record.file_name) ||
        !read_string(data, offset, payload_size, kMaxMimeBytes,
                     record.mime_type) ||
        !read_string(data, offset, payload_size, kMd5HexBytes,
                     record.md5_checksum) ||
        !read_string(data, offset, payload_size, kMaxPathBytes,
                     record.source_path)) {
        return false;
    }
    record.peer.kind = static_cast<mtproto::ApiPeerKind>(peer_kind);
    record.state = static_cast<MessageState>(state);
    record.media_kind = static_cast<MediaKind>(media_kind);
    return valid(record);
}

bool read_record_v5_fields(const std::vector<std::uint8_t>& data,
                           std::size_t& offset, std::size_t payload_size,
                           std::int64_t account_id, Record& record) {
    std::uint32_t peer_kind = 0;
    std::uint32_t state = 0;
    std::uint32_t media_kind = 0;
    record = {};
    record.active = true;
    record.account_id = account_id;
    if (!read_le(data, offset, payload_size, peer_kind) ||
        peer_kind > static_cast<std::uint32_t>(mtproto::ApiPeerKind::Channel) ||
        !read_le(data, offset, payload_size, record.peer.user_id) ||
        !read_le(data, offset, payload_size, record.peer.access_hash) ||
        !read_le(data, offset, payload_size, record.random_id) ||
        !read_le(data, offset, payload_size, record.after_id) ||
        !read_le(data, offset, payload_size, state) ||
        state > static_cast<std::uint32_t>(MessageState::Unknown) ||
        !read_le(data, offset, payload_size, media_kind) ||
        media_kind > static_cast<std::uint32_t>(MediaKind::Gif) ||
        !read_le(data, offset, payload_size, record.file_size) ||
        !read_le(data, offset, payload_size, record.file_id) ||
        !read_le(data, offset, payload_size, record.uploaded_parts) ||
        !read_le(data, offset, payload_size, record.total_parts) ||
        !read_string(data, offset, payload_size, kMaxTextBytes, record.text) ||
        !read_string(data, offset, payload_size, kMaxErrorBytes, record.error) ||
        !read_string(data, offset, payload_size, kMaxPathBytes,
                     record.local_path) ||
        !read_string(data, offset, payload_size, kMaxNameBytes,
                     record.file_name) ||
        !read_string(data, offset, payload_size, kMaxMimeBytes,
                     record.mime_type) ||
        !read_string(data, offset, payload_size, kMd5HexBytes,
                     record.md5_checksum) ||
        !read_string(data, offset, payload_size, kMaxPathBytes,
                     record.source_path) ||
        !read_le(data, offset, payload_size, record.duration) ||
        !read_bytes(data, offset, payload_size, kMaxWaveformBytes,
                    record.waveform)) {
        return false;
    }
    record.peer.kind = static_cast<mtproto::ApiPeerKind>(peer_kind);
    record.state = static_cast<MessageState>(state);
    record.media_kind = static_cast<MediaKind>(media_kind);
    return true;
}

bool read_record_v5(const std::vector<std::uint8_t>& data,
                    std::size_t& offset, std::size_t payload_size,
                    std::int64_t account_id, Record& record) {
    return read_record_v5_fields(data, offset, payload_size, account_id,
                                 record) &&
           valid(record);
}

bool read_record_v6_fields(const std::vector<std::uint8_t>& data,
                           std::size_t& offset, std::size_t payload_size,
                           std::int64_t account_id, Record& record) {
    if (!read_record_v5_fields(data, offset, payload_size, account_id,
                               record)) {
        return false;
    }
    std::uint32_t remote_kind = 0;
    if (!read_le(data, offset, payload_size, remote_kind) ||
        remote_kind > static_cast<std::uint32_t>(mtproto::ApiMediaKind::Gif) ||
        !read_le(data, offset, payload_size, record.remote_media.id) ||
        !read_le(data, offset, payload_size, record.remote_media.access_hash) ||
        !read_bytes(data, offset, payload_size, kMaxStickerReferenceBytes,
                    record.remote_media.file_reference) ||
        !read_string(data, offset, payload_size, kMaxStickerAltBytes,
                     record.remote_media.sticker_alt)) {
        return false;
    }
    record.remote_media.kind =
        static_cast<mtproto::ApiMediaKind>(remote_kind);
    return true;
}

bool read_record_v6(const std::vector<std::uint8_t>& data,
                    std::size_t& offset, std::size_t payload_size,
                    std::int64_t account_id, Record& record) {
    if (!read_record_v6_fields(data, offset, payload_size, account_id,
                               record)) {
        return false;
    }
    return valid(record);
}

bool read_record_v7_fields(const std::vector<std::uint8_t>& data,
                           std::size_t& offset, std::size_t payload_size,
                           std::int64_t account_id, Record& record) {
    if (!read_record_v6_fields(data, offset, payload_size, account_id, record) ||
        !read_le(data, offset, payload_size, record.reply_to_message_id)) {
        return false;
    }
    return true;
}

bool read_record_v7(const std::vector<std::uint8_t>& data,
                    std::size_t& offset, std::size_t payload_size,
                    std::int64_t account_id, Record& record) {
    if (!read_record_v7_fields(data, offset, payload_size, account_id,
                               record)) {
        return false;
    }
    return valid(record);
}

bool read_record_v8(const std::vector<std::uint8_t>& data,
                    std::size_t& offset, std::size_t payload_size,
                    std::int64_t account_id, Record& record) {
    std::uint32_t is_forward = 0;
    std::uint32_t forward_media_kind = 0;
    std::uint32_t forward_peer_kind = 0;
    if (!read_record_v7_fields(data, offset, payload_size, account_id,
                               record) ||
        !read_le(data, offset, payload_size, is_forward) || is_forward > 1 ||
        !read_le(data, offset, payload_size, forward_media_kind) ||
        forward_media_kind >
            static_cast<std::uint32_t>(mtproto::ApiMediaKind::Gif) ||
        !read_le(data, offset, payload_size, forward_peer_kind) ||
        forward_peer_kind >
            static_cast<std::uint32_t>(mtproto::ApiPeerKind::Channel) ||
        !read_le(data, offset, payload_size,
                 record.forward_from_peer.user_id) ||
        !read_le(data, offset, payload_size,
                 record.forward_from_peer.access_hash) ||
        !read_le(data, offset, payload_size, record.forward_message_id)) {
        return false;
    }
    record.is_forward = is_forward != 0;
    record.forward_media_kind =
        static_cast<mtproto::ApiMediaKind>(forward_media_kind);
    record.forward_from_peer.kind =
        static_cast<mtproto::ApiPeerKind>(forward_peer_kind);
    return valid(record);
}

bool read_record_v9(const std::vector<std::uint8_t>& data,
                    std::size_t& offset, std::size_t payload_size,
                    std::int64_t account_id, Record& record) {
    if (!read_record_v8(data, offset, payload_size, account_id, record)) {
        return false;
    }
    std::uint32_t count = 0;
    if (!read_le(data, offset, payload_size, count) ||
        count > mtproto::kMaxOutgoingTextEntities) {
        return false;
    }
    record.entities.clear();
    record.entities.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        mtproto::ApiTextEntity entity;
        entity.kind = mtproto::ApiTextEntityKind::CustomEmoji;
        if (!read_le(data, offset, payload_size, entity.offset) ||
            !read_le(data, offset, payload_size, entity.length) ||
            !read_le(data, offset, payload_size, entity.related_id) ||
            !read_string(data, offset, payload_size,
                         kMaxCustomEmojiAltBytes, entity.data)) {
            return false;
        }
        record.entities.push_back(std::move(entity));
    }
    return valid(record);
}

bool read_record_v10(const std::vector<std::uint8_t>& data,
                     std::size_t& offset, std::size_t payload_size,
                     std::int64_t account_id, Record& record) {
    if (!read_record_v9(data, offset, payload_size, account_id, record) ||
        !read_le(data, offset, payload_size, record.topic_id)) {
        return false;
    }
    return valid(record);
}

bool read_record_v11(const std::vector<std::uint8_t>& data,std::size_t& offset,
    std::size_t payload_size,std::int64_t account_id,Record& record) {
    if(!read_record_v8(data,offset,payload_size,account_id,record))return false;
    std::uint32_t count=0;
    if(!read_le(data,offset,payload_size,count)||count>mtproto::kMaxOutgoingTextEntities)return false;
    for(std::uint32_t i=0;i<count;++i) {
        mtproto::ApiTextEntity e;std::uint32_t kind=0,collapsed=0;
        if(!read_le(data,offset,payload_size,e.offset)||!read_le(data,offset,payload_size,e.length)||
           !read_le(data,offset,payload_size,e.related_id)||!read_string(data,offset,payload_size,4096,e.data)||
           !read_le(data,offset,payload_size,kind)||kind>static_cast<unsigned>(mtproto::ApiTextEntityKind::CustomEmoji)||
           !read_le(data,offset,payload_size,collapsed)||collapsed>1)return false;
        e.kind=static_cast<mtproto::ApiTextEntityKind>(kind);e.collapsed=collapsed;record.entities.push_back(e);
    }
    return read_le(data,offset,payload_size,record.topic_id)&&valid(record);
}

bool read_record_v12(const std::vector<std::uint8_t>& data,
                     std::size_t& offset, std::size_t payload_size,
                     std::int64_t account_id, Record& record) {
    if (!read_record_v11(data, offset, payload_size, account_id, record)) {
        return false;
    }
    std::uint32_t drop_author = 0;
    if (!read_le(data, offset, payload_size, drop_author) || drop_author > 1) {
        return false;
    }
    record.forward_drop_author = drop_author != 0;
    // Only a forward may carry it. A plain send with the flag set is a record
    // from somewhere else, and this format has never accepted one of those.
    if (record.forward_drop_author && !record.is_forward) return false;
    return valid(record);
}

bool queue_valid(const Records& records) {
    if (records.empty() || records.size() > kMaxRecords) return false;
    const std::int64_t account_id = records.front().account_id;
    if (account_id <= 0) return false;
    std::vector<std::int64_t> random_ids;
    random_ids.reserve(records.size());
    for (const Record& record : records) {
        if (!record.active || record.account_id != account_id ||
            !valid(record) ||
            std::find(random_ids.begin(), random_ids.end(), record.random_id) !=
                random_ids.end()) {
            return false;
        }
        random_ids.push_back(record.random_id);
    }
    return true;
}

}  // namespace

std::vector<std::uint8_t> serialize(const Record& record) {
    if (!record.active || record.media_kind != MediaKind::None ||
        record.reply_to_message_id != 0 || record.topic_id != 0 ||
        record.is_forward ||
        !record.entities.empty() ||
        !valid(record)) return {};
    std::vector<std::uint8_t> data;
    data.reserve(kFixedPayloadSize + record.text.size() + record.error.size() +
                 kDigestSize);
    data.insert(data.end(), kMagicV1.begin(), kMagicV1.end());
    append_le(data, kVersionV1);
    append_le(data, record.account_id);
    append_le(data, static_cast<std::uint32_t>(record.peer.kind));
    append_le(data, record.peer.user_id);
    append_le(data, record.peer.access_hash);
    append_le(data, record.random_id);
    append_le(data, record.after_id);
    append_le(data, static_cast<std::uint32_t>(record.state));
    append_string(data, record.text);
    append_string(data, record.error);
    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), data.size(), digest)) return {};
    data.insert(data.end(), digest.begin(), digest.end());
    return data;
}

bool parse(const std::vector<std::uint8_t>& data,
           std::int64_t expected_account_id, Record& record,
           std::string& error) {
    record = {};
    error.clear();
    if (expected_account_id <= 0 ||
        data.size() < kFixedPayloadSize + kDigestSize ||
        data.size() > kMaxFileSize ||
        !std::equal(kMagicV1.begin(), kMagicV1.end(), data.begin())) {
        error = "outbox header is invalid";
        return false;
    }
    const std::size_t payload_size = data.size() - kDigestSize;
    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), payload_size, digest) ||
        !std::equal(digest.begin(), digest.end(), data.begin() + payload_size)) {
        error = "outbox digest mismatch";
        return false;
    }

    std::size_t offset = kMagicV1.size();
    std::uint32_t version = 0;
    std::uint32_t peer_kind = 0;
    std::uint32_t state = 0;
    Record parsed;
    parsed.active = true;
    if (!read_le(data, offset, payload_size, version) ||
        !read_le(data, offset, payload_size, parsed.account_id) ||
        !read_le(data, offset, payload_size, peer_kind) ||
        peer_kind > static_cast<std::uint32_t>(mtproto::ApiPeerKind::Channel) ||
        !read_le(data, offset, payload_size, parsed.peer.user_id) ||
        !read_le(data, offset, payload_size, parsed.peer.access_hash) ||
        !read_le(data, offset, payload_size, parsed.random_id) ||
        !read_le(data, offset, payload_size, parsed.after_id) ||
        !read_le(data, offset, payload_size, state) ||
        state > static_cast<std::uint32_t>(MessageState::Unknown) ||
        !read_string(data, offset, payload_size, kMaxTextBytes, parsed.text) ||
        !read_string(data, offset, payload_size, kMaxErrorBytes, parsed.error) ||
        offset != payload_size || version != kVersionV1 ||
        parsed.account_id != expected_account_id) {
        error = "outbox record is invalid or belongs to another account";
        return false;
    }
    parsed.peer.kind = static_cast<mtproto::ApiPeerKind>(peer_kind);
    parsed.state = static_cast<MessageState>(state);
    if (!valid(parsed)) {
        error = "outbox values are invalid";
        return false;
    }
    record = std::move(parsed);
    return true;
}

std::vector<std::uint8_t> serialize(const Records& records) {
    if (!queue_valid(records)) return {};
    std::size_t capacity = kQueueHeaderSize + kDigestSize;
    for (const Record& record : records) {
        capacity += kQueueRecordFixedSizeV10 + record.text.size() +
                    record.error.size() + record.local_path.size() +
                    record.source_path.size() +
                    record.file_name.size() + record.mime_type.size() +
                    record.md5_checksum.size() + record.waveform.size() +
                    record.remote_media.file_reference.size() +
                    record.remote_media.sticker_alt.size();
        for (const mtproto::ApiTextEntity& entity : record.entities) {
            capacity += kQueueEntityFixedSize + entity.data.size();
        }
    }
    std::vector<std::uint8_t> data;
    data.reserve(capacity);
    data.insert(data.end(), kMagicV12.begin(), kMagicV12.end());
    append_le(data, kVersionV12);
    append_le(data, records.front().account_id);
    append_le(data, static_cast<std::uint32_t>(records.size()));
    for (const Record& record : records) {
        append_record_v12(data, record);
    }
    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), data.size(), digest)) return {};
    data.insert(data.end(), digest.begin(), digest.end());
    return data;
}

bool parse(const std::vector<std::uint8_t>& data,
           std::int64_t expected_account_id, Records& records,
           std::string& error) {
    records.clear();
    error.clear();
    if (data.size() >= kMagicV1.size() &&
        std::equal(kMagicV1.begin(), kMagicV1.end(), data.begin())) {
        Record migrated;
        if (!parse(data, expected_account_id, migrated, error)) return false;
        records.push_back(std::move(migrated));
        return true;
    }
    const bool version2 = data.size() >= kMagicV2.size() &&
                          std::equal(kMagicV2.begin(), kMagicV2.end(),
                                     data.begin());
    const bool version3 = data.size() >= kMagicV3.size() &&
                          std::equal(kMagicV3.begin(), kMagicV3.end(),
                                     data.begin());
    const bool version4 = data.size() >= kMagicV4.size() &&
                          std::equal(kMagicV4.begin(), kMagicV4.end(),
                                     data.begin());
    const bool version5 = data.size() >= kMagicV5.size() &&
                          std::equal(kMagicV5.begin(), kMagicV5.end(),
                                     data.begin());
    const bool version6 = data.size() >= kMagicV6.size() &&
                          std::equal(kMagicV6.begin(), kMagicV6.end(),
                                     data.begin());
    const bool version7 = data.size() >= kMagicV7.size() &&
                          std::equal(kMagicV7.begin(), kMagicV7.end(),
                                     data.begin());
    const bool version8 = data.size() >= kMagicV8.size() &&
                          std::equal(kMagicV8.begin(), kMagicV8.end(),
                                     data.begin());
    const bool version9 = data.size() >= kMagicV9.size() &&
                          std::equal(kMagicV9.begin(), kMagicV9.end(),
                                     data.begin());
    const bool version10 = data.size() >= kMagicV10.size() &&
                           std::equal(kMagicV10.begin(), kMagicV10.end(),
                                      data.begin());
    const bool version11=data.size()>=8&&std::equal(kMagicV11.begin(),kMagicV11.end(),data.begin());
    const bool version12=data.size()>=8&&std::equal(kMagicV12.begin(),kMagicV12.end(),data.begin());
    std::size_t minimum_record = kQueueRecordFixedSizeV10;
    if (version2) {
        minimum_record = kQueueRecordFixedSizeV2;
    } else if (version3) {
        minimum_record = kQueueRecordFixedSizeV3;
    } else if (version4) {
        minimum_record = kQueueRecordFixedSizeV4;
    } else if (version5) {
        minimum_record = kQueueRecordFixedSizeV5;
    } else if (version6) {
        minimum_record = kQueueRecordFixedSizeV6;
    } else if (version7) {
        minimum_record = kQueueRecordFixedSizeV7;
    } else if (version8) {
        minimum_record = kQueueRecordFixedSizeV8;
    } else if (version9) {
        minimum_record = kQueueRecordFixedSizeV9;
    }
    if (expected_account_id <= 0 ||
        // Every recognised version, and a new one has to join this list or
        // its own file is rejected before a single record is read.
        (!version2 && !version3 && !version4 && !version5 && !version6 &&
         !version7 && !version8 && !version9 && !version10 && !version11 &&
         !version12) ||
        data.size() < kQueueHeaderSize + minimum_record + kDigestSize ||
        data.size() > kMaxQueueFileSize) {
        error = "outbox queue header is invalid";
        return false;
    }
    const std::size_t payload_size = data.size() - kDigestSize;
    mtproto::Sha256Digest digest{};
    if (!mtproto::sha256_digest(data.data(), payload_size, digest) ||
        !std::equal(digest.begin(), digest.end(), data.begin() + payload_size)) {
        error = "outbox queue digest mismatch";
        return false;
    }

    std::size_t offset = kMagicV2.size();
    std::uint32_t version = 0;
    std::int64_t account_id = 0;
    std::uint32_t count = 0;
    // The header carries both a magic and a number, and a file is only
    // accepted when the two agree — which is what stops a V11 body being read
    // through the V12 parser and vice versa.
    std::uint32_t expected_version = version12   ? kVersionV12
                                     : version11 ? kVersionV11
                                                 : kVersionV10;
    if (version2) expected_version = kVersionV2;
    else if (version3) expected_version = kVersionV3;
    else if (version4) expected_version = kVersionV4;
    else if (version5) expected_version = kVersionV5;
    else if (version6) expected_version = kVersionV6;
    else if (version7) expected_version = kVersionV7;
    else if (version8) expected_version = kVersionV8;
    else if (version9) expected_version = kVersionV9;
    if (!read_le(data, offset, payload_size, version) ||
        !read_le(data, offset, payload_size, account_id) ||
        !read_le(data, offset, payload_size, count) ||
        version != expected_version ||
        account_id != expected_account_id ||
        count == 0 || count > kMaxRecords) {
        error = "outbox queue is invalid or belongs to another account";
        return false;
    }
    Records parsed;
    parsed.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        Record record;
        const bool read = version12 ? read_record_v12(data,offset,payload_size,account_id,record) :
            version11 ? read_record_v11(data,offset,payload_size,account_id,record) :
            version2
                ? read_record_v2(data, offset, payload_size, account_id,
                                 record)
                : (version3
                       ? read_record_v3(data, offset, payload_size, account_id,
                                        record)
                       : (version4
                              ? read_record_v4(data, offset, payload_size,
                                               account_id, record)
                              : (version5
                                     ? read_record_v5(data, offset,
                                                      payload_size, account_id,
                                                      record)
                                     : (version6
                                            ? read_record_v6(
                                                  data, offset, payload_size,
                                                  account_id, record)
                                            : (version7
                                                   ? read_record_v7(
                                                         data, offset,
                                                         payload_size,
                                                         account_id, record)
                                                   : (version8
                                                          ? read_record_v8(
                                                                data, offset,
                                                                payload_size,
                                                                account_id,
                                                                record)
                                                          : (version9
                                                                 ? read_record_v9(
                                                                       data, offset,
                                                                       payload_size,
                                                                       account_id,
                                                                       record)
                                                                 : read_record_v10(
                                                                       data, offset,
                                                                       payload_size,
                                                                       account_id,
                                                                       record))))))));
        if (!read) {
            error = "outbox queue record is invalid";
            return false;
        }
        const auto duplicate = std::find_if(
            parsed.begin(), parsed.end(), [&record](const Record& existing) {
                return existing.random_id == record.random_id;
            });
        if (duplicate != parsed.end()) {
            error = "outbox queue contains duplicate messages";
            return false;
        }
        parsed.push_back(std::move(record));
    }
    if (offset != payload_size) {
        error = "outbox queue has trailing data";
        return false;
    }
    records = std::move(parsed);
    return true;
}

namespace {

template <typename Value, typename Parser>
bool load_recovering(const std::string& path, std::size_t maximum_size,
                     std::int64_t expected_account_id, Value& value,
                     std::string& error, LoadStatus* status, Parser parser) {
    value = {};
    error.clear();
    if (status != nullptr) *status = LoadStatus::Unrecoverable;

    std::vector<std::uint8_t> primary_data;
    std::string primary_error;
    const FileReadResult primary = read_file_limited(
        path, maximum_size, primary_data, primary_error);
    if (primary == FileReadResult::Read) {
        Value parsed;
        std::string parse_error;
        if (parser(primary_data, expected_account_id, parsed, parse_error)) {
            value = std::move(parsed);
            if (status != nullptr) *status = LoadStatus::Loaded;
            return true;
        }
        primary_error = std::move(parse_error);
    }

    const std::string backup_path = path + ".bak";
    std::vector<std::uint8_t> backup_data;
    std::string backup_error;
    const FileReadResult backup = read_file_limited(
        backup_path, maximum_size, backup_data, backup_error);
    if (primary == FileReadResult::Missing &&
        backup == FileReadResult::Missing) {
        if (status != nullptr) *status = LoadStatus::Missing;
        return true;
    }
    if (backup != FileReadResult::Read) {
        error = primary_error.empty() ? "outbox has no usable generation"
                                      : primary_error;
        if (!backup_error.empty()) error += "; " + backup_error;
        return false;
    }

    Value recovered;
    std::string parse_error;
    if (!parser(backup_data, expected_account_id, recovered, parse_error)) {
        error = primary_error.empty() ? "outbox live generation is unavailable"
                                      : primary_error;
        error += "; backup: " + parse_error;
        return false;
    }

    // Repair the live generation before exposing recovered records. That
    // guarantees the controller can persist its next state without ever
    // rotating a corrupt file over the known-good backup.
    const std::string recovery_path = path + ".recover.tmp";
    if (!write_file_durable(recovery_path, backup_data, error)) return false;
    std::string corrupt_path;
    bool moved_primary = false;
    if (primary != FileReadResult::Missing) {
        corrupt_path = unused_corrupt_path(path);
        if (corrupt_path.empty()) {
            (void)std::remove(recovery_path.c_str());
            error = "outbox has too many preserved corrupt generations";
            return false;
        }
        if (std::rename(path.c_str(), corrupt_path.c_str()) != 0) {
            (void)std::remove(recovery_path.c_str());
            error = "outbox corrupt generation cannot be preserved";
            return false;
        }
        moved_primary = true;
    }
    if (!replace_file(recovery_path, path, error)) {
        if (moved_primary) {
            (void)std::rename(corrupt_path.c_str(), path.c_str());
        }
        return false;
    }
    value = std::move(recovered);
    if (status != nullptr) *status = LoadStatus::Recovered;
    error.clear();
    return true;
}

bool save_generation(const std::string& path,
                     const std::vector<std::uint8_t>& data,
                     std::int64_t account_id, std::string& error) {
    std::vector<std::uint8_t> current_data;
    std::string read_error;
    const FileReadResult current = read_file_limited(
        path, kMaxQueueFileSize, current_data, read_error);
    if (current == FileReadResult::Error) {
        error = std::move(read_error);
        return false;
    }

    if (current == FileReadResult::Read) {
        Records validated;
        std::string validation_error;
        if (!parse(current_data, account_id, validated, validation_error)) {
            error = "existing outbox is invalid and was kept: " +
                    validation_error;
            return false;
        }
    } else {
        // A lone backup is evidence that a previous commit or manual repair
        // was interrupted. Never overwrite it with an unrelated generation.
        std::vector<std::uint8_t> backup_data;
        std::string backup_error;
        const FileReadResult backup = read_file_limited(
            path + ".bak", kMaxQueueFileSize, backup_data, backup_error);
        if (backup == FileReadResult::Error) {
            error = std::move(backup_error);
            return false;
        }
        if (backup == FileReadResult::Read) {
            Records validated;
            std::string validation_error;
            if (!parse(backup_data, account_id, validated,
                       validation_error)) {
                error = "existing outbox backup is invalid and was kept: " +
                        validation_error;
                return false;
            }
        }
    }

    const std::string temporary = path + ".tmp";
    if (!write_file_durable(temporary, data, error)) return false;

    if (current == FileReadResult::Read) {
        // The validated primary is already durable. Rotate it instead of
        // writing its entire payload a second time. Until the final rename,
        // recovery finds that generation at primary or .bak. A failed FAT
        // rename must never delete the still-live source generation.
        if (!replace_file(path, path + ".bak", error, true)) {
            (void)std::remove(temporary.c_str());
            return false;
        }
    }
    if (!replace_file(temporary, path, error)) return false;
    return true;
}

}  // namespace

#if defined(TG3DS_TESTING)
void set_file_operation_hook(FileOperationHook hook) {
    file_operation_hook = hook;
}
#endif

bool load(const std::string& path, std::int64_t expected_account_id,
          Record& record, std::string& error, LoadStatus* status) {
    return load_recovering(
        path, kMaxFileSize, expected_account_id, record, error, status,
        [](const std::vector<std::uint8_t>& data, std::int64_t account_id,
           Record& parsed, std::string& parse_error) {
            return parse(data, account_id, parsed, parse_error);
        });
}

bool load(const std::string& path, std::int64_t expected_account_id,
          Records& records, std::string& error, LoadStatus* status) {
    return load_recovering(
        path, kMaxQueueFileSize, expected_account_id, records, error, status,
        [](const std::vector<std::uint8_t>& data, std::int64_t account_id,
           Records& parsed, std::string& parse_error) {
            return parse(data, account_id, parsed, parse_error);
        });
}

bool clear(const std::string& path, std::string& error) {
    error.clear();
    if (path.empty()) return true;
    bool cleared = true;
    const auto remove_generation = [&error, &cleared](
                                       const std::string& generation) {
        errno = 0;
        if (std::remove(generation.c_str()) != 0 && errno != ENOENT) {
            if (error.empty()) error = "outbox generation cannot be removed";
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
    remove_generation(path + ".corrupt");
    for (int suffix = 1; suffix <= 8; ++suffix) {
        remove_generation(path + ".corrupt." + std::to_string(suffix));
    }
    return cleared;
}

bool save(const std::string& path, const Record& record, std::string& error) {
    error.clear();
    if (path.empty()) {
        error = "outbox path is empty";
        return false;
    }
    if (!record.active) return clear(path, error);
    const std::vector<std::uint8_t> data = serialize(record);
    if (data.empty()) {
        error = "outbox record cannot be serialized";
        return false;
    }
    return save_generation(path, data, record.account_id, error);
}

bool save(const std::string& path, const Records& records,
          std::string& error) {
    error.clear();
    if (path.empty()) {
        error = "outbox path is empty";
        return false;
    }
    if (records.empty()) return clear(path, error);
    const std::vector<std::uint8_t> data = serialize(records);
    if (data.empty()) {
        error = "outbox queue cannot be serialized";
        return false;
    }
    return save_generation(path, data, records.front().account_id, error);
}

}  // namespace tg3ds::app::outbox
