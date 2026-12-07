#include "tg3ds/app_identity.hpp"
#include "tg3ds/text_entity.hpp"
#include "tg3ds/mtproto/api.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "tg3ds/mtproto/compression.hpp"
#include "tg3ds/mtproto/message_parser.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"

namespace tg3ds::mtproto {
namespace {

constexpr std::uint32_t kInvokeWithLayer = 0xda9b0d0d;
constexpr std::uint32_t kInitConnection = 0xc1cd5ea9;
constexpr std::uint32_t kMessagesGetHistory = 0x4423e6c5;
constexpr std::uint32_t kMessagesGetReplies = 0x22ddd30c;
// Pinned layer 229: tools/schema/api.tl, not older web schema snapshots.
constexpr std::uint32_t kMessagesSearch = 0x29ee847a;
constexpr std::uint32_t kMessagesGetMessages = 0x63c66506;
constexpr std::uint32_t kChannelsGetMessages = 0xad8c9a23;
constexpr std::uint32_t kInputMessageID = 0xa676a322;
constexpr std::uint32_t kInputMessagesFilterEmpty = 0x57e2f66c;
constexpr std::uint32_t kMessagesReadDiscussion = 0xf731a9f4;
constexpr std::uint32_t kMessagesGetBotCallbackAnswer = 0x9342ca07;
constexpr std::uint32_t kMessagesBotCallbackAnswer = 0x36585ea4;
constexpr std::uint32_t kMessagesSendVote = 0x10ea6184;
constexpr std::uint32_t kMessagesGetForumTopics = 0x3ba47bff;
constexpr std::uint32_t kMessagesSendMessage = 0xfef48f62;
constexpr std::uint32_t kMessagesSendMedia = 0x330e77f;
constexpr std::uint32_t kMessagesForwardMessages = 0x13704a7c;
constexpr std::uint32_t kMessagesSendReaction = 0xd30d78d4;
constexpr std::uint32_t kMessagesEditMessage = 0xb106e66c;
constexpr std::uint32_t kMessagesDeleteMessages = 0xe58e95d2;
constexpr std::uint32_t kChannelsDeleteMessages = 0x84c1fd4e;
constexpr std::uint32_t kMessagesGetRecentStickers = 0x9da9403b;
constexpr std::uint32_t kMessagesGetFavedStickers = 0x04f1aaa9;
constexpr std::uint32_t kMessagesGetAllStickers = 0xb8a0a1a8;
constexpr std::uint32_t kMessagesGetEmojiStickers = 0xfbfca18f;
constexpr std::uint32_t kMessagesGetStickerSet = 0xc8a0ec74;
constexpr std::uint32_t kMessagesGetCustomEmojiDocuments = 0xd9ab0f54;
constexpr std::uint32_t kMessagesFaveSticker = 0xb9ffc55b;
constexpr std::uint32_t kMessagesGetDialogs = 0xa0f4cb4f;
constexpr std::uint32_t kMessagesToggleDialogPin = 0xa731e257;
constexpr std::uint32_t kInputDialogPeer = 0xfcaafeb7;
constexpr std::uint32_t kMessagesReadHistory = 0x0e306d3a;
constexpr std::uint32_t kChannelsReadHistory = 0xcc104937;
constexpr std::uint32_t kUploadGetFile = 0xbe5335be;
constexpr std::uint32_t kUploadSaveFilePart = 0xb304a621;
constexpr std::uint32_t kUploadSaveBigFilePart = 0xde7b673d;
constexpr std::uint32_t kInputFile = 0xf52ff27f;
constexpr std::uint32_t kInputFileBig = 0xfa4f0bb5;
constexpr std::uint32_t kInputMediaUploadedPhoto = 0x7d8375da;
constexpr std::uint32_t kInputMediaUploadedDocument = 0x037c9330;
constexpr std::uint32_t kInputMediaDocument = 0xa8763ab5;
constexpr std::uint32_t kInputDocument = 0x1abfb575;
constexpr std::uint32_t kInputReplyToMessage = 0x3bd4b7c2;
constexpr std::uint32_t kMessageEntityCustomEmoji = 0xc8cf05f8;
constexpr std::uint32_t kInputStickerSetID = 0x9de7a269;
constexpr std::uint32_t kDocumentAttributeFilename = 0x15590068;
constexpr std::uint32_t kDocumentAttributeAudio = 0x9852f9c6;
constexpr std::uint32_t kInputPhotoFileLocation = 0x40181ffe;
constexpr std::uint32_t kInputDocumentFileLocation = 0xbad07584;
constexpr std::uint32_t kUploadFile = 0x096a18d5;
constexpr std::uint32_t kUploadFileCdnRedirect = 0xf18cda44;
constexpr std::uint32_t kFileHash = 0xf39b035c;
constexpr std::uint32_t kMessagesTranscribeAudio = 0x269e9a49;
constexpr std::uint32_t kMessagesDeleteHistory = 0xb08f922a;
constexpr std::uint32_t kInputPeerSelf = 0x7da07ec9;
constexpr std::uint32_t kInputPeerUser = 0xdde8a54c;
constexpr std::uint32_t kInputPeerChat = 0x35a95cb9;
constexpr std::uint32_t kInputPeerChannel = 0x27bcbbfc;
constexpr std::uint32_t kInputChannel = 0xf35aec28;
constexpr std::uint32_t kInputPeerEmpty = 0x7f3b18ea;
constexpr std::uint32_t kReactionEmoji = 0x1b2286b8;
constexpr std::uint32_t kContactsGetContacts = 0x5dd69e12;
constexpr std::uint32_t kContactsSearch = 0x5f58d0f;
constexpr std::uint32_t kContactsGetTopPeers = 0x973478b6;
constexpr std::uint32_t kUpdatesGetState = 0xedd4882a;
constexpr std::uint32_t kUpdatesGetDifference = 0x19c2f763;
constexpr std::uint32_t kUpdatesGetChannelDifference = 0x03173d78;
constexpr std::uint32_t kChannelMessagesFilterEmpty = 0x94d42ee7;
constexpr std::uint32_t kAuthLogOut = 0x3e72ba19;
constexpr std::uint32_t kAuthLoggedOut = 0xc3a2835f;
constexpr std::uint32_t kMessages = 0x1d73e7ea;
constexpr std::uint32_t kMessagesSlice = 0x5f206716;
constexpr std::uint32_t kChannelMessages = 0xc776ba4e;
constexpr std::uint32_t kMessagesNotModified = 0x74535f21;
constexpr std::uint32_t kMessagesForumTopics = 0x367617d3;
constexpr std::uint32_t kGzipPacked = 0x3072cfa1;
constexpr std::uint32_t kVectorConstructor = 0x1cb5c415;
constexpr std::uint32_t kBoolTrue = 0x997275b5;
constexpr std::uint32_t kBoolFalse = 0xbc799737;
constexpr std::int32_t kApiLayer = tl_schema::kSchemaLayer;
constexpr std::int32_t kMaxHistoryMessages = 100;
constexpr std::int32_t kMaxForumTopics = 100;
constexpr std::size_t kMaxCustomEmojiDocuments = 32;
constexpr std::size_t kMaxContactSearchQueryBytes = 256;
// A first sync should feel like a real inbox rather than a tiny contacts
// sample. Telegram caps this method at 100, which is still a single request
// and is persisted in the cache for instant subsequent launches.
constexpr std::int32_t kMaxDialogs = 100;
constexpr std::int32_t kMaxFileRequest = 1024 * 1024;
constexpr std::size_t kMaxCustomEmojiAltBytes = 128;

struct Utf8Scalar {
    std::uint32_t value = 0;
    std::size_t width = 0;
};

bool decode_utf8_scalar(const std::string& text, std::size_t offset,
                        Utf8Scalar& scalar) {
    if (offset >= text.size()) return false;
    const unsigned char first = static_cast<unsigned char>(text[offset]);
    std::size_t width = 0;
    std::uint32_t value = 0;
    std::uint32_t minimum = 0;
    if (first < 0x80U) {
        scalar = {first, 1};
        return true;
    }
    if (first >= 0xc2U && first <= 0xdfU) {
        width = 2;
        value = first & 0x1fU;
        minimum = 0x80U;
    } else if (first >= 0xe0U && first <= 0xefU) {
        width = 3;
        value = first & 0x0fU;
        minimum = 0x800U;
    } else if (first >= 0xf0U && first <= 0xf4U) {
        width = 4;
        value = first & 0x07U;
        minimum = 0x10000U;
    } else {
        return false;
    }
    if (offset + width > text.size()) return false;
    for (std::size_t index = 1; index < width; ++index) {
        const unsigned char byte =
            static_cast<unsigned char>(text[offset + index]);
        if ((byte & 0xc0U) != 0x80U) return false;
        value = (value << 6U) | (byte & 0x3fU);
    }
    if (value < minimum || value > 0x10ffffU ||
        (value >= 0xd800U && value <= 0xdfffU)) {
        return false;
    }
    scalar = {value, width};
    return true;
}

bool utf16_byte_offset(const std::string& text, std::int32_t target,
                       std::size_t& result) {
    if (target < 0) return false;
    std::int32_t units = 0;
    std::size_t byte = 0;
    while (byte < text.size() && units < target) {
        Utf8Scalar scalar;
        if (!decode_utf8_scalar(text, byte, scalar)) return false;
        const std::int32_t width = scalar.value > 0xffffU ? 2 : 1;
        if (units > target - width) return false;
        units += width;
        byte += scalar.width;
    }
    if (units != target) return false;
    result = byte;
    return true;
}

bool valid_utf8(const std::string& text) {
    for (std::size_t byte = 0; byte < text.size();) {
        Utf8Scalar scalar;
        if (!decode_utf8_scalar(text, byte, scalar)) return false;
        byte += scalar.width;
    }
    return true;
}

bool is_storage_file_type(std::uint32_t constructor) {
    // storage.FileType is a deliberately small, zero-field sum type. Keep
    // this list local instead of sending it through the generated object
    // walker: the schema table only contains constructors needed by the
    // message/dialog path, while upload.file legitimately returns any of
    // these constructors.
    switch (constructor) {
        case 0xaa963b05U:  // storage.fileUnknown
        case 0x40bc6f52U:  // storage.filePartial
        case 0x007efe0eU:  // storage.fileJpeg
        case 0xcae1aadfU:  // storage.fileGif
        case 0x00a4f63cU:  // storage.filePng
        case 0xae1e508dU:  // storage.filePdf
        case 0x528a0677U:  // storage.fileMp3
        case 0x4b09ebbcU:  // storage.fileMov
        case 0xb3cea0e4U:  // storage.fileMp4
        case 0x1081464cU:  // storage.fileWebp
            return true;
        default:
            return false;
    }
}

bool write_input_peer(TlWriter& writer, const ApiInputPeer& peer) {
    switch (peer.kind) {
        case ApiPeerKind::Self:
            writer.put_u32(kInputPeerSelf);
            return true;
        case ApiPeerKind::User:
            if (peer.user_id == 0 || peer.access_hash == 0) return false;
            writer.put_u32(kInputPeerUser);
            writer.put_i64(peer.user_id);
            writer.put_i64(peer.access_hash);
            return true;
        case ApiPeerKind::Chat:
            if (peer.user_id == 0) return false;
            writer.put_u32(kInputPeerChat);
            writer.put_i64(peer.user_id);
            return true;
        case ApiPeerKind::Channel:
            if (peer.user_id == 0 || peer.access_hash == 0) return false;
            writer.put_u32(kInputPeerChannel);
            writer.put_i64(peer.user_id);
            writer.put_i64(peer.access_hash);
            return true;
    }
    return false;
}

bool write_input_channel(TlWriter& writer, const ApiInputPeer& peer) {
    if (peer.kind != ApiPeerKind::Channel || peer.user_id == 0 ||
        peer.access_hash == 0) {
        return false;
    }
    writer.put_u32(kInputChannel);
    writer.put_i64(peer.user_id);
    writer.put_i64(peer.access_hash);
    return true;
}

bool write_input_document(TlWriter& writer, const ApiMedia& document) {
    if (!document.has_file_reference()) return false;
    writer.put_u32(kInputDocument);
    writer.put_i64(document.id);
    writer.put_i64(document.access_hash);
    writer.put_bytes(document.file_reference);
    return true;
}

bool write_input_reply_to(TlWriter& writer, std::int32_t message_id,
                          std::int32_t topic_id) {
    if (message_id < 0 || topic_id < 0) return false;
    // A new message in a non-General forum topic is addressed as a reply to
    // the topic's root service message. A reply to another message additionally
    // carries top_msg_id so deletion of that target cannot make Telegram fall
    // back to General. Topic 1 is General and deliberately uses the ordinary
    // chat route.
    const std::int32_t effective_message_id =
        message_id > 0 ? message_id : (topic_id > 1 ? topic_id : 0);
    if (effective_message_id <= 0) return false;
    const bool include_top =
        topic_id > 1 && effective_message_id != topic_id;
    writer.put_u32(kInputReplyToMessage);
    writer.put_u32(include_top ? 1U : 0U);
    writer.put_i32(effective_message_id);
    if (include_top) writer.put_i32(topic_id);
    return true;
}

std::uint32_t edit_entity_constructor(ApiTextEntityKind kind) {
    switch (kind) {
        case ApiTextEntityKind::Url: return 0x6ed02538U;
        case ApiTextEntityKind::TextUrl: return 0x76a6d327U;
        case ApiTextEntityKind::Email: return 0x64e475c2U;
        case ApiTextEntityKind::Phone: return 0x9b69e34bU;
        case ApiTextEntityKind::Mention: return 0xfa04579dU;
        case ApiTextEntityKind::MentionName: return 0x208e68c9U;
        case ApiTextEntityKind::Hashtag: return 0x6f635b0dU;
        case ApiTextEntityKind::BotCommand: return 0x6cef8ac7U;
        case ApiTextEntityKind::Cashtag: return 0x4c4e743fU;
        case ApiTextEntityKind::Bold: return 0xbd610bc9U;
        case ApiTextEntityKind::Italic: return 0x826f8b60U;
        case ApiTextEntityKind::Underline: return 0x9c4e7e8bU;
        case ApiTextEntityKind::Strike: return 0xbf0693d4U;
        case ApiTextEntityKind::Code: return 0x28a20571U;
        case ApiTextEntityKind::Pre: return 0x73924be0U;
        case ApiTextEntityKind::Spoiler: return 0x32ca960fU;
        case ApiTextEntityKind::Blockquote: return 0xf1ccaaacU;
        case ApiTextEntityKind::CustomEmoji: return kMessageEntityCustomEmoji;
    }
    return 0;
}

bool write_edit_entities(TlWriter& writer,
                         const std::vector<ApiTextEntity>& entities,
                         const ApiInputPeer& peer, std::int32_t message_id) {
    writer.put_u32(kVectorConstructor);
    writer.put_i32(static_cast<std::int32_t>(entities.size()));
    for (const ApiTextEntity& entity : entities) {
        writer.put_u32(edit_entity_constructor(entity.kind));
        if (entity.kind == ApiTextEntityKind::Blockquote) {
            writer.put_u32(entity.collapsed ? 1U : 0U);
        }
        writer.put_i32(entity.offset);
        writer.put_i32(entity.length);
        if (entity.kind == ApiTextEntityKind::TextUrl ||
            entity.kind == ApiTextEntityKind::Pre) {
            writer.put_string(entity.data);
        } else if (entity.kind == ApiTextEntityKind::CustomEmoji) {
            writer.put_i64(entity.related_id);
        } else if (entity.kind == ApiTextEntityKind::MentionName) {
            // The received entity has only a user id. The original message
            // supplies Telegram's valid context without inventing a hash.
            writer.put_u32(0x1da448e2U);  // inputUserFromMessage
            if (!write_input_peer(writer, peer)) return false;
            writer.put_i32(message_id);
            writer.put_i64(entity.related_id);
        }
    }
    return true;
}

bool parse_messages_vector(TlReader& reader, HistoryResult& result,
                           std::string& error) {
    result.messages.clear();
    result.users.clear();
    result.chats.clear();
    bool complete = false;
    if (!parse_message_vector(reader, result.messages, kMaxHistoryMessages,
                              result.requires_single_record, complete, error)) {
        return false;
    }
    if (complete) {
        // Layer 229 inserts topics:Vector<ForumTopic> between messages and
        // chats in every messages.Messages-family constructor. Keep a small
        // compatibility probe for old deterministic fixtures that predate
        // that field, while consuming the real layer exactly on the wire.
        const auto next_vector_is_topics = [](TlReader probe) {
            std::uint32_t vector = 0;
            std::int32_t count = 0;
            if (!probe.get_u32(vector) || vector != kVectorConstructor ||
                !probe.get_i32(count) || count < 0) {
                return false;
            }
            if (count > 0) {
                std::uint32_t first = 0;
                if (!probe.get_u32(first)) return false;
                const tl_schema::Constructor* constructor =
                    find_constructor(first);
                return constructor != nullptr &&
                       constructor->type == tl_schema::type::ForumTopic;
            }
            // An empty first vector is ambiguous. Inspect the next vector:
            // Chat means the first was current-layer topics; User means the
            // first was a legacy chats vector. Two empty vectors are current
            // only when a third vector still follows.
            if (!probe.get_u32(vector) || vector != kVectorConstructor ||
                !probe.get_i32(count) || count < 0) {
                return false;
            }
            if (count > 0) {
                std::uint32_t first = 0;
                if (!probe.get_u32(first)) return false;
                const tl_schema::Constructor* constructor =
                    find_constructor(first);
                return constructor != nullptr &&
                       constructor->type == tl_schema::type::Chat;
            }
            return probe.remaining() >= 8;
        };
        if (next_vector_is_topics(reader)) {
            std::string ignored;
            if (!walk_object_vector(reader, tl_schema::type::ForumTopic,
                                    nullptr, ignored)) {
                return true;
            }
        }
        // `chats` and `users` follow the messages. Names of people outside
        // the address book come from here; a failure to read them never
        // invalidates the messages already decoded.
        std::string ignored;
        if (parse_chat_vector(reader, result.chats, ignored)) {
            if (parse_user_vector(reader, result.users, ignored)) {
                annotate_sender_titles(result.messages, result.users);
            }
        }
    }
    return true;
}

bool parse_forum_topics_result_impl(
    const std::vector<std::uint8_t>& body, ForumTopicsResult& result,
    std::string& error, int compression_depth) {
    result = {};
    if (compression_depth > 1) {
        error = "Telegram returned recursively compressed forum topics";
        return false;
    }
    TlReader reader(body);
    std::uint32_t constructor = 0;
    if (!reader.get_u32(constructor)) {
        error = "Telegram returned an empty forum topic result";
        return false;
    }
    if (constructor == kGzipPacked) {
        std::vector<std::uint8_t> packed;
        std::vector<std::uint8_t> unpacked;
        if (!reader.get_bytes(packed) || reader.remaining() != 0) {
            error = "Telegram returned malformed compressed forum topics";
            return false;
        }
        if (!unpack_gzip_packed(packed, unpacked, error)) return false;
        return parse_forum_topics_result_impl(unpacked, result, error,
                                              compression_depth + 1);
    }
    std::uint32_t flags = 0;
    if (constructor != kMessagesForumTopics || !reader.get_u32(flags) ||
        !reader.get_i32(result.total_count) || result.total_count < 0) {
        error = "Telegram returned malformed forum topics";
        return false;
    }
    (void)flags;
    if (!parse_forum_topic_vector(reader, result.topics, error)) {
        error = "Telegram returned unreadable forum topics: " + error;
        return false;
    }
    bool needs_single = false;
    bool complete = false;
    if (!parse_message_vector(reader, result.messages, kMaxHistoryMessages,
                              needs_single, complete, error) ||
        needs_single || !complete) {
        if (error.empty()) error = "Telegram returned unreadable topic previews";
        return false;
    }
    if (!parse_chat_vector(reader, result.chats, error) ||
        !parse_user_vector(reader, result.users, error) ||
        !reader.get_i32(result.pts) || reader.remaining() != 0) {
        if (error.empty()) error = "Telegram returned truncated forum topics";
        return false;
    }
    annotate_sender_titles(result.messages, result.users);
    for (ApiForumTopic& topic : result.topics) {
        const auto preview = std::find_if(
            result.messages.begin(), result.messages.end(),
            [&topic](const ApiMessage& message) {
                return message.id == topic.top_message;
            });
        if (preview != result.messages.end()) topic.preview = *preview;
    }
    return true;
}

bool parse_history_result_impl(const std::vector<std::uint8_t>& body,
                               HistoryResult& result, std::string& error,
                               int compression_depth) {
    if (compression_depth > 1) {
        error = "Telegram returned recursively compressed history";
        return false;
    }

    TlReader reader(body);
    std::uint32_t constructor = 0;
    if (!reader.get_u32(constructor)) {
        error = "Telegram returned an empty history result";
        return false;
    }

    if (constructor == kGzipPacked) {
        std::vector<std::uint8_t> packed;
        std::vector<std::uint8_t> unpacked;
        if (!reader.get_bytes(packed) || reader.remaining() != 0) {
            error = "Telegram returned a malformed compressed history";
            return false;
        }
        if (!unpack_gzip_packed(packed, unpacked, error)) {
            return false;
        }
        return parse_history_result_impl(unpacked, result, error,
                                         compression_depth + 1);
    }

    if (constructor == kMessagesNotModified) {
        std::int32_t ignored_count = 0;
        if (!reader.get_i32(ignored_count)) {
            error = "Telegram returned a truncated history result";
            return false;
        }
        return true;
    }
    if (constructor == kMessages) {
        return parse_messages_vector(reader, result, error);
    }
    if (constructor == kMessagesSlice) {
        std::uint32_t flags = 0;
        std::int32_t ignored_count = 0;
        if (!reader.get_u32(flags) || !reader.get_i32(ignored_count)) {
            error = "Telegram returned a truncated history slice";
            return false;
        }
        if (ignored_count < 0) {
            error = "Telegram returned a negative history count";
            return false;
        }
        result.total_count = ignored_count;
        result.count_inexact = (flags & 2U) != 0;
        if ((flags & 1U) != 0) {
            std::int32_t ignored = 0;
            if (!reader.get_i32(ignored)) {
                error = "Telegram returned a truncated history rate";
                return false;
            }
        }
        if ((flags & 4U) != 0) {
            std::int32_t ignored = 0;
            if (!reader.get_i32(ignored)) {
                error = "Telegram returned a truncated history offset";
                return false;
            }
        }
        if ((flags & 8U) != 0) {
            error = "Telegram returned an unsupported history filter";
            return false;
        }
        return parse_messages_vector(reader, result, error);
    }
    if (constructor == kChannelMessages) {
        std::uint32_t flags = 0;
        std::int32_t ignored = 0;
        if (!reader.get_u32(flags) || !reader.get_i32(ignored) ||
            !reader.get_i32(ignored)) {
            error = "Telegram returned a truncated channel history";
            return false;
        }
        if (ignored < 0) {
            error = "Telegram returned a negative channel history count";
            return false;
        }
        result.total_count = ignored;
        result.count_inexact = (flags & 2U) != 0;
        if ((flags & 4U) != 0 && !reader.get_i32(ignored)) {
            error = "Telegram returned a truncated channel offset";
            return false;
        }
        return parse_messages_vector(reader, result, error);
    }

    error = "Telegram returned unsupported history result " +
            std::to_string(constructor);
    return false;
}

bool parse_file_result_impl(const std::vector<std::uint8_t>& body,
                            FileResult& result, std::string& error,
                            int compression_depth) {
    if (compression_depth > 1) {
        error = "Telegram returned recursively compressed file result";
        return false;
    }

    TlReader reader(body);
    std::uint32_t constructor = 0;
    if (!reader.get_u32(constructor)) {
        error = "Telegram returned an empty file result";
        return false;
    }
    if (constructor == kGzipPacked) {
        std::vector<std::uint8_t> packed;
        std::vector<std::uint8_t> unpacked;
        if (!reader.get_bytes(packed) || reader.remaining() != 0 ||
            !unpack_gzip_packed(packed, unpacked, error)) {
            if (error.empty()) error = "Telegram returned a malformed file result";
            return false;
        }
        return parse_file_result_impl(unpacked, result, error,
                                      compression_depth + 1);
    }
    if (constructor == kUploadFile) {
        // storage.FileType is a boxed zero-field sum type. It is metadata
        // only for the caller, but the constructor still has to be consumed
        // before reading mtime/bytes. The generated walker intentionally does
        // not include this rarely-used family, so validate it explicitly.
        std::uint32_t file_type = 0;
        if (!reader.get_u32(file_type) || !is_storage_file_type(file_type)) {
            error = "Telegram returned a malformed file type";
            return false;
        }
        std::int32_t mtime = 0;
        if (!reader.get_i32(mtime) || !reader.get_bytes(result.bytes) ||
            reader.remaining() != 0) {
            error = "Telegram returned a truncated file result";
            return false;
        }
        return true;
    }
    if (constructor == kUploadFileCdnRedirect) {
        result.cdn_redirect = true;
        std::vector<std::uint8_t> ignored_bytes;
        std::int32_t dc_id = 0;
        if (!reader.get_i32(dc_id) || !reader.get_bytes(ignored_bytes) ||
            !reader.get_bytes(ignored_bytes) || !reader.get_bytes(ignored_bytes)) {
            error = "Telegram returned a truncated CDN redirect";
            return false;
        }
        result.dc_id = dc_id;
        std::uint32_t vector_constructor = 0;
        std::int32_t count = 0;
        if (!reader.get_u32(vector_constructor) ||
            vector_constructor != kVectorConstructor || !reader.get_i32(count) ||
            count < 0 || count > 64) {
            error = "Telegram returned malformed CDN file hashes";
            return false;
        }
        for (std::int32_t index = 0; index < count; ++index) {
            std::uint32_t hash_constructor = 0;
            std::int64_t offset = 0;
            std::int32_t limit = 0;
            if (!reader.get_u32(hash_constructor) || hash_constructor != kFileHash ||
                !reader.get_i64(offset) || !reader.get_i32(limit) ||
                !reader.get_bytes(ignored_bytes)) {
                error = "Telegram returned malformed CDN file hash";
                return false;
            }
        }
        if (reader.remaining() != 0) {
            error = "Telegram returned trailing CDN file data";
            return false;
        }
        return true;
    }
    error = "Telegram returned unsupported file result " +
            std::to_string(constructor);
    return false;
}

}  // namespace

bool valid_outgoing_text_entities(const std::string& text,const std::vector<ApiTextEntity>& entities) {
    if(!valid_edit_text_entities(text,entities))return false;
    std::size_t custom=0,payload_bytes=0;std::vector<MessageEntity> ranges;
    for(const auto& e:entities) {
        payload_bytes+=e.data.size();if(payload_bytes>4096)return false;
        if(e.kind==ApiTextEntityKind::MentionName)return false; // No access hash in a new draft.
        if(e.kind==ApiTextEntityKind::CustomEmoji && (++custom>32||e.data.empty()||e.data.size()>kMaxCustomEmojiAltBytes))return false;
        if(e.kind!=ApiTextEntityKind::CustomEmoji && e.related_id!=0)return false;
        if(e.kind!=ApiTextEntityKind::CustomEmoji&&e.kind!=ApiTextEntityKind::TextUrl&&e.kind!=ApiTextEntityKind::Pre&&!e.data.empty())return false;
        if(e.collapsed&&e.kind!=ApiTextEntityKind::Blockquote)return false;
        ranges.push_back({static_cast<MessageEntityKind>(e.kind),e.offset,e.length,e.data,e.related_id,e.collapsed});
    }
    return valid_entity_nesting(ranges);
}

bool valid_edit_text_entities(
    const std::string& text, const std::vector<ApiTextEntity>& entities) {
    if (text.size() > 16384 || entities.size() > 64 || !valid_utf8(text)) {
        return false;
    }
    std::size_t units = 0;
    for (std::size_t byte = 0; byte < text.size();) {
        Utf8Scalar scalar;
        if (!decode_utf8_scalar(text, byte, scalar)) return false;
        units += scalar.value > 0xffffU ? 2U : 1U;
        byte += scalar.width;
    }
    if (units > 4096) return false;
    for (const ApiTextEntity& entity : entities) {
        if (edit_entity_constructor(entity.kind) == 0 || entity.offset < 0 ||
            entity.length <= 0 || entity.offset >
                std::numeric_limits<std::int32_t>::max() - entity.length ||
            entity.data.size() > 4096 || !valid_utf8(entity.data)) return false;
        std::size_t begin = 0, end = 0;
        if (!utf16_byte_offset(text, entity.offset, begin) ||
            !utf16_byte_offset(text, entity.offset + entity.length, end) ||
            begin >= end) return false;
        if (entity.kind == ApiTextEntityKind::TextUrl && entity.data.empty()) {
            return false;
        }
        if (entity.kind == ApiTextEntityKind::MentionName && entity.related_id <= 0) {
            return false;
        }
        if (entity.kind == ApiTextEntityKind::CustomEmoji &&
            (entity.related_id == 0 || (!entity.data.empty() &&
             text.substr(begin, end - begin) != entity.data))) return false;
    }
    return true;
}

std::vector<std::uint8_t> make_get_history_for_self(std::int32_t limit,
                                                     std::int32_t offset_id) {
    ApiInputPeer peer;
    peer.kind = ApiPeerKind::Self;
    return make_get_history_for_peer(peer, limit, offset_id);
}

std::vector<std::uint8_t> make_get_history_for_peer(
    const ApiInputPeer& peer, std::int32_t limit, std::int32_t offset_id) {
    const std::int32_t safe_limit =
        std::max<std::int32_t>(1, std::min(limit, kMaxHistoryMessages));
    TlWriter writer;
    writer.put_u32(kMessagesGetHistory);
    if (!write_input_peer(writer, peer)) {
        return {};
    }
    writer.put_i32(std::max<std::int32_t>(0, offset_id));
    writer.put_i32(0);  // offset_date
    writer.put_i32(0);  // add_offset
    writer.put_i32(safe_limit);
    writer.put_i32(0);  // max_id
    writer.put_i32(0);  // min_id
    writer.put_i64(0);  // hash
    return writer.take();
}

std::vector<std::uint8_t> make_get_forum_topics(
    const ApiInputPeer& peer, std::int32_t offset_date,
    std::int32_t offset_id, std::int32_t offset_topic, std::int32_t limit) {
    if (peer.kind != ApiPeerKind::Channel || offset_date < 0 || offset_id < 0 ||
        offset_topic < 0) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kMessagesGetForumTopics);
    writer.put_u32(0);  // flags: no text search
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i32(offset_date);
    writer.put_i32(offset_id);
    writer.put_i32(offset_topic);
    writer.put_i32(std::max<std::int32_t>(
        1, std::min<std::int32_t>(limit, kMaxForumTopics)));
    return writer.take();
}

std::vector<std::uint8_t> make_get_topic_replies(
    const ApiInputPeer& peer, std::int32_t topic_id, std::int32_t limit,
    std::int32_t offset_id) {
    if (peer.kind != ApiPeerKind::Channel || topic_id <= 0 || offset_id < 0) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kMessagesGetReplies);
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i32(topic_id);
    writer.put_i32(offset_id);
    writer.put_i32(0);  // offset_date
    writer.put_i32(0);  // add_offset
    writer.put_i32(std::max<std::int32_t>(
        1, std::min<std::int32_t>(limit, kMaxHistoryMessages)));
    writer.put_i32(0);  // max_id
    writer.put_i32(0);  // min_id
    writer.put_i64(0);  // hash
    return writer.take();
}

std::vector<std::uint8_t> make_search_messages(
    const ApiInputPeer& peer, const std::string& query, std::int32_t limit,
    std::int32_t offset_id, std::int32_t topic_id, MessageSearchFilter filter) {
    constexpr std::uint32_t filters[]={kInputMessagesFilterEmpty,0x9609a51c,0x9eddf188,0x7ef0dd87,0x3751b49e,0x50f5c392};
    const auto index=static_cast<unsigned>(filter);
    if(index>=sizeof(filters)/sizeof(filters[0])) return {};
    if ((query.empty() && filter==MessageSearchFilter::Text) || query.size() > 256 || !valid_utf8(query) ||
        offset_id < 0 || topic_id < 0 ||
        (topic_id > 0 && peer.kind != ApiPeerKind::Channel)) return {};
    TlWriter writer;
    writer.put_u32(kMessagesSearch);
    writer.put_u32(topic_id > 0 ? 2U : 0U);
    if (!write_input_peer(writer, peer)) return {};
    writer.put_string(query);
    if (topic_id > 0) writer.put_i32(topic_id);
    writer.put_u32(filters[index]);
    writer.put_i32(0);  // min_date
    writer.put_i32(0);  // max_date
    writer.put_i32(offset_id);
    writer.put_i32(0);  // add_offset
    writer.put_i32(std::clamp<std::int32_t>(limit, 1, kMaxHistoryMessages));
    writer.put_i32(0);  // max_id
    writer.put_i32(0);  // min_id
    writer.put_i64(0);  // hash
    return writer.take();
}

std::vector<std::uint8_t> make_get_messages(
    const ApiInputPeer& peer, const std::vector<std::int32_t>& message_ids) {
    if (message_ids.empty() || message_ids.size() > 100 ||
        std::any_of(message_ids.begin(), message_ids.end(),
                    [](std::int32_t id) { return id <= 0; })) return {};
    TlWriter writer;
    if (peer.kind == ApiPeerKind::Channel) {
        writer.put_u32(kChannelsGetMessages);
        if (!write_input_channel(writer, peer)) return {};
    } else {
        // Ordinary ids are account-global. Validate the caller's peer anyway;
        // the caller must still verify returned Message.peer before display.
        TlWriter peer_check;
        if (!write_input_peer(peer_check, peer)) return {};
        writer.put_u32(kMessagesGetMessages);
    }
    writer.put_u32(kVectorConstructor);
    writer.put_i32(static_cast<std::int32_t>(message_ids.size()));
    for (std::int32_t id : message_ids) {
        writer.put_u32(kInputMessageID);
        writer.put_i32(id);
    }
    return writer.take();
}

std::vector<std::uint8_t> make_get_history_around_message(
    const ApiInputPeer& peer, std::int32_t message_id, std::int32_t limit,
    std::int32_t topic_id) {
    if (message_id <= 0 || topic_id < 0 ||
        (topic_id > 0 && peer.kind != ApiPeerKind::Channel)) return {};
    const std::int32_t safe_limit = std::clamp<std::int32_t>(limit, 2, kMaxHistoryMessages);
    TlWriter writer;
    writer.put_u32(topic_id > 0 ? kMessagesGetReplies : kMessagesGetHistory);
    if (!write_input_peer(writer, peer)) return {};
    if (topic_id > 0) writer.put_i32(topic_id);
    writer.put_i32(message_id);
    writer.put_i32(0);  // offset_date
    writer.put_i32(-safe_limit / 2);  // include anchor and context on both sides
    writer.put_i32(safe_limit);
    writer.put_i32(0);  // max_id
    writer.put_i32(0);  // min_id
    writer.put_i64(0);
    return writer.take();
}

std::vector<std::uint8_t> make_send_message_to_self(
    const std::string& text, std::int64_t random_id) {
    ApiInputPeer peer;
    peer.kind = ApiPeerKind::Self;
    return make_send_message_to_peer(peer, text, random_id);
}

std::vector<std::uint8_t> make_send_message_to_peer(
    const ApiInputPeer& peer, const std::string& text,
    std::int64_t random_id, std::int32_t reply_to_message_id,
    const std::vector<ApiTextEntity>& entities, std::int32_t topic_id) {
    if (reply_to_message_id < 0 || topic_id < 0 ||
        (topic_id > 0 && peer.kind != ApiPeerKind::Channel) ||
        !valid_outgoing_text_entities(text, entities)) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kMessagesSendMessage);
    const bool has_reply = reply_to_message_id > 0 || topic_id > 1;
    const std::uint32_t flags =
        (has_reply ? 1U : 0U) |
        (!entities.empty() ? (1U << 3U) : 0U);
    writer.put_u32(flags);
    if (!write_input_peer(writer, peer)) {
        return {};
    }
    if (has_reply &&
        !write_input_reply_to(writer, reply_to_message_id, topic_id)) {
        return {};
    }
    writer.put_string(text);
    writer.put_i64(random_id);
    if (!entities.empty()) {
        if(!write_edit_entities(writer, entities, peer, 0))return {};
    }
    return writer.take();
}

std::vector<std::uint8_t> make_save_file_part(
    std::int64_t file_id, std::int32_t file_part,
    std::int32_t total_parts, const std::vector<std::uint8_t>& bytes,
    bool big_file) {
    if (file_id == 0 || file_part < 0 || total_parts <= 0 ||
        file_part >= total_parts || bytes.empty() ||
        bytes.size() > 512U * 1024U) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(big_file ? kUploadSaveBigFilePart : kUploadSaveFilePart);
    writer.put_i64(file_id);
    writer.put_i32(file_part);
    if (big_file) writer.put_i32(total_parts);
    writer.put_bytes(bytes);
    return writer.take();
}

std::vector<std::uint8_t> make_send_uploaded_media(
    const ApiInputPeer& peer, ApiMediaKind kind, const std::string& caption,
    std::int64_t random_id, std::int64_t file_id, std::int32_t parts,
    const std::string& file_name, const std::string& mime_type,
    const std::string& md5_checksum, bool big_file,
    std::int32_t reply_to_message_id,
    const std::vector<ApiTextEntity>& entities, std::int32_t topic_id) {
    if ((kind != ApiMediaKind::Photo && kind != ApiMediaKind::File) ||
        random_id == 0 || file_id == 0 || parts <= 0 || file_name.empty() ||
        file_name.size() > 240 || mime_type.empty() || mime_type.size() > 128 ||
        reply_to_message_id < 0 || topic_id < 0 ||
        (topic_id > 0 && peer.kind != ApiPeerKind::Channel) ||
        !valid_outgoing_text_entities(caption, entities) ||
        (big_file ? (!md5_checksum.empty() && md5_checksum.size() != 32)
                  : md5_checksum.size() != 32)) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kMessagesSendMedia);
    const bool has_reply = reply_to_message_id > 0 || topic_id > 1;
    writer.put_u32((has_reply ? 1U : 0U) |
                   (!entities.empty() ? (1U << 3U) : 0U));
    if (!write_input_peer(writer, peer)) return {};
    if (has_reply &&
        !write_input_reply_to(writer, reply_to_message_id, topic_id)) return {};

    if (kind == ApiMediaKind::Photo) {
        writer.put_u32(kInputMediaUploadedPhoto);
        writer.put_u32(0);  // flags: no stickers/ttl/spoiler/live photo
    } else {
        writer.put_u32(kInputMediaUploadedDocument);
        writer.put_u32(1U << 4U);  // force_file
    }
    writer.put_u32(big_file ? kInputFileBig : kInputFile);
    writer.put_i64(file_id);
    writer.put_i32(parts);
    writer.put_string(file_name);
    if (!big_file) writer.put_string(md5_checksum);

    if (kind == ApiMediaKind::File) {
        writer.put_string(mime_type);
        writer.put_u32(kVectorConstructor);
        writer.put_i32(1);
        writer.put_u32(kDocumentAttributeFilename);
        writer.put_string(file_name);
    }
    writer.put_string(caption);
    writer.put_i64(random_id);
    if (!entities.empty()) {
        if(!write_edit_entities(writer, entities, peer, 0))return {};
    }
    return writer.take();
}

std::vector<std::uint8_t> make_send_uploaded_voice(
    const ApiInputPeer& peer, const std::string& caption,
    std::int64_t random_id, std::int64_t file_id, std::int32_t parts,
    const std::string& file_name, const std::string& md5_checksum,
    std::int32_t duration, const std::vector<std::uint8_t>& waveform,
    std::int32_t reply_to_message_id,
    const std::vector<ApiTextEntity>& entities, std::int32_t topic_id) {
    constexpr std::size_t kMaximumWaveformBytes = 63;
    if (random_id == 0 || file_id == 0 || parts <= 0 || file_name.empty() ||
        file_name.size() > 240 || md5_checksum.size() != 32 ||
        duration <= 0 || duration > 600 || waveform.empty() ||
        waveform.size() > kMaximumWaveformBytes ||
        reply_to_message_id < 0 || topic_id < 0 ||
        (topic_id > 0 && peer.kind != ApiPeerKind::Channel) ||
        !valid_outgoing_text_entities(caption, entities) ||
        !std::all_of(md5_checksum.begin(), md5_checksum.end(),
                     [](unsigned char value) {
                         return (value >= '0' && value <= '9') ||
                                (value >= 'a' && value <= 'f');
                     })) {
        return {};
    }

    TlWriter writer;
    writer.put_u32(kMessagesSendMedia);
    const bool has_reply = reply_to_message_id > 0 || topic_id > 1;
    writer.put_u32((has_reply ? 1U : 0U) |
                   (!entities.empty() ? (1U << 3U) : 0U));
    if (!write_input_peer(writer, peer)) return {};
    if (has_reply &&
        !write_input_reply_to(writer, reply_to_message_id, topic_id)) return {};
    writer.put_u32(kInputMediaUploadedDocument);
    writer.put_u32(0);  // flags: a voice note is not force_file
    writer.put_u32(kInputFile);
    writer.put_i64(file_id);
    writer.put_i32(parts);
    writer.put_string(file_name);
    writer.put_string(md5_checksum);
    writer.put_string("audio/ogg");
    writer.put_u32(kVectorConstructor);
    writer.put_i32(1);
    writer.put_u32(kDocumentAttributeAudio);
    writer.put_u32((1U << 10U) | (1U << 2U));  // voice + waveform
    writer.put_i32(duration);
    writer.put_bytes(waveform);
    writer.put_string(caption);
    writer.put_i64(random_id);
    if (!entities.empty()) {
        if(!write_edit_entities(writer, entities, peer, 0))return {};
    }
    return writer.take();
}

std::vector<std::uint8_t> make_send_existing_sticker(
    const ApiInputPeer& peer, const ApiMedia& sticker,
    std::int64_t random_id, std::int32_t reply_to_message_id,
    std::int32_t topic_id) {
    if (sticker.kind != ApiMediaKind::Sticker ||
        !sticker.has_file_reference() || random_id == 0 ||
        reply_to_message_id < 0 || topic_id < 0 ||
        (topic_id > 0 && peer.kind != ApiPeerKind::Channel)) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kMessagesSendMedia);
    const bool has_reply = reply_to_message_id > 0 || topic_id > 1;
    writer.put_u32(has_reply ? 1U : 0U);  // reply_to
    if (!write_input_peer(writer, peer)) return {};
    if (has_reply &&
        !write_input_reply_to(writer, reply_to_message_id, topic_id)) return {};
    writer.put_u32(kInputMediaDocument);
    writer.put_u32(0);  // flags: existing sticker, no spoiler/ttl
    if (!write_input_document(writer, sticker)) return {};
    writer.put_string("");  // Telegram stickers do not carry a caption
    writer.put_i64(random_id);
    return writer.take();
}

std::vector<std::uint8_t> make_edit_message(
    const ApiInputPeer& peer, std::int32_t message_id,
    const std::string& text, const std::vector<ApiTextEntity>& entities) {
    if (message_id <= 0 || !valid_edit_text_entities(text, entities)) return {};
    TlWriter writer;
    writer.put_u32(kMessagesEditMessage);
    // An explicit empty vector also expresses deliberate removal of styling.
    writer.put_u32((1U << 11U) | (1U << 3U));  // message, entities
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i32(message_id);
    writer.put_string(text);
    if (!write_edit_entities(writer, entities, peer, message_id)) return {};
    return writer.take();
}

std::vector<std::uint8_t> make_delete_message(
    const ApiInputPeer& peer, std::int32_t message_id, bool revoke) {
    if (message_id <= 0) return {};
    TlWriter writer;
    if (peer.kind == ApiPeerKind::Channel) {
        writer.put_u32(kChannelsDeleteMessages);
        if (!write_input_channel(writer, peer)) return {};
    } else {
        writer.put_u32(kMessagesDeleteMessages);
        writer.put_u32(revoke ? 1U : 0U);
    }
    writer.put_u32(kVectorConstructor);
    writer.put_i32(1);
    writer.put_i32(message_id);
    return writer.take();
}

std::vector<std::uint8_t> make_forward_message(
    const ApiInputPeer& from_peer, std::int32_t message_id,
    const ApiInputPeer& to_peer, std::int64_t random_id, bool drop_author) {
    if (message_id <= 0 || random_id == 0) return {};
    TlWriter writer;
    writer.put_u32(kMessagesForwardMessages);
    // flags.11 is drop_author: the message arrives without "Forwarded from",
    // as Telegram's own "Hide sender name" does. Everything else stays off —
    // attribution, captions and normal delivery are preserved.
    writer.put_u32(drop_author ? (1U << 11U) : 0U);
    if (!write_input_peer(writer, from_peer)) return {};
    writer.put_u32(kVectorConstructor);
    writer.put_i32(1);
    writer.put_i32(message_id);
    writer.put_u32(kVectorConstructor);
    writer.put_i32(1);
    writer.put_i64(random_id);
    if (!write_input_peer(writer, to_peer)) return {};
    return writer.take();
}

std::vector<std::uint8_t> make_send_reaction(
    const ApiInputPeer& peer, std::int32_t message_id,
    const std::string& emoji) {
    // A reaction is a compact input, not arbitrary message text. The UI only
    // offers a bounded list, and this guard keeps a malformed caller from
    // turning a cheap tap into an unbounded RPC payload.
    if (message_id <= 0 || emoji.size() > 64) return {};
    TlWriter writer;
    writer.put_u32(kMessagesSendReaction);
    // reaction is present only for a selection; absence removes this
    // account's current reaction. add_to_recent belongs only to a real emoji.
    writer.put_u32(emoji.empty() ? 0U : ((1U << 0U) | (1U << 2U)));
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i32(message_id);
    if (!emoji.empty()) {
        writer.put_u32(kVectorConstructor);
        writer.put_i32(1);
        writer.put_u32(kReactionEmoji);
        writer.put_string(emoji);
    }
    return writer.take();
}

std::vector<std::uint8_t> make_get_file_for_avatar(const ApiInputPeer& peer,
                                                 std::int64_t photo_id) {
    if (!photo_id) return {};
    TlWriter writer;
    writer.put_u32(kUploadGetFile);writer.put_u32(0);
    writer.put_u32(0x37257e99U); // inputPeerPhotoFileLocation
    writer.put_u32(0); // big=false: small static profile photograph
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i64(photo_id);writer.put_i64(0);writer.put_i32(128*1024);
    return writer.take();
}

std::vector<std::uint8_t> make_get_file_for_photo(
    const ApiMedia& media, const std::string& thumb_size,
    std::int64_t offset, std::int32_t limit) {
    if (media.kind != ApiMediaKind::Photo || !media.has_file_reference()) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kUploadGetFile);
    writer.put_u32(0);  // flags: precise/cdn_supported
    writer.put_u32(kInputPhotoFileLocation);
    writer.put_i64(media.id);
    writer.put_i64(media.access_hash);
    writer.put_bytes(media.file_reference);
    writer.put_string(thumb_size);
    writer.put_i64(std::max<std::int64_t>(0, offset));
    writer.put_i32(std::max<std::int32_t>(1024,
                                          std::min(limit, kMaxFileRequest)));
    return writer.take();
}

std::vector<std::uint8_t> make_get_file_for_document(
    const ApiMedia& media, std::int64_t offset, std::int32_t limit,
    const std::string& thumb_size) {
    if (media.kind != ApiMediaKind::File &&
        media.kind != ApiMediaKind::Sticker &&
        media.kind != ApiMediaKind::Voice &&
        media.kind != ApiMediaKind::Audio &&
        media.kind != ApiMediaKind::VideoNote &&
        media.kind != ApiMediaKind::Video &&
        media.kind != ApiMediaKind::Gif) {
        return {};
    }
    if (!media.has_file_reference()) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kUploadGetFile);
    writer.put_u32(0);  // flags: precise/cdn_supported
    writer.put_u32(kInputDocumentFileLocation);
    writer.put_i64(media.id);
    writer.put_i64(media.access_hash);
    writer.put_bytes(media.file_reference);
    writer.put_string(thumb_size);
    writer.put_i64(std::max<std::int64_t>(0, offset));
    writer.put_i32(std::max<std::int32_t>(1024,
                                          std::min(limit, kMaxFileRequest)));
    return writer.take();
}

std::vector<std::uint8_t> make_update_status(bool offline) {
    TlWriter w;
    w.put_u32(0x6628562cU);
    w.put_u32(offline ? kBoolTrue : kBoolFalse);
    return w.take();
}

std::vector<std::uint8_t> make_set_typing(const ApiInputPeer& peer,
    std::int32_t topic_id, ApiActivity activity) {
    if (peer.kind == ApiPeerKind::Self || topic_id < 0 ||
        (topic_id > 0 && peer.kind != ApiPeerKind::Channel)) return {};
    std::uint32_t action = 0;
    switch (activity) {
        case ApiActivity::None: action = 0xfd5ec8f5U; break;
        case ApiActivity::Typing: action = 0x16bf744eU; break;
        case ApiActivity::RecordVoice: action = 0xd52f73f7U; break;
        default: return {};
    }
    TlWriter w;
    w.put_u32(0x58943ee2U); w.put_u32(topic_id > 0 ? 1 : 0);
    if (!write_input_peer(w, peer)) return {};
    if (topic_id > 0) w.put_i32(topic_id);
    w.put_u32(action);
    return w.take();
}

std::vector<std::uint8_t> make_read_contents(const ApiInputPeer& peer,
    const std::vector<std::int32_t>& ids) {
    if (ids.empty() || ids.size() > 100 || peer.kind == ApiPeerKind::Self ||
        std::any_of(ids.begin(), ids.end(), [](auto id) { return id <= 0; })) return {};
    TlWriter w, check;
    if (!write_input_peer(check, peer)) return {};
    if (peer.kind == ApiPeerKind::Channel) {
        w.put_u32(0xeab5dc38U); w.put_u32(kInputChannel);
        w.put_i64(peer.user_id); w.put_i64(peer.access_hash);
    } else {
        w.put_u32(0x36a73f77U);
    }
    w.put_u32(kVectorConstructor); w.put_i32(static_cast<std::int32_t>(ids.size()));
    for (auto id : ids) w.put_i32(id);
    return w.take();
}

std::vector<std::uint8_t> make_read_history(const ApiInputPeer& peer,
                                            std::int32_t max_id) {
    if (max_id <= 0) return {};
    TlWriter writer;
    if (peer.kind == ApiPeerKind::Channel) {
        if (peer.user_id == 0 || peer.access_hash == 0) return {};
        writer.put_u32(kChannelsReadHistory);
        writer.put_u32(kInputChannel);
        writer.put_i64(peer.user_id);
        writer.put_i64(peer.access_hash);
        writer.put_i32(max_id);
        return writer.take();
    }
    writer.put_u32(kMessagesReadHistory);
    if (!write_input_peer(writer, peer)) {
        return {};
    }
    writer.put_i32(max_id);
    return writer.take();
}

std::vector<std::uint8_t> make_read_discussion(
    const ApiInputPeer& peer, std::int32_t topic_id, std::int32_t read_max_id) {
    if (peer.kind != ApiPeerKind::Channel || topic_id <= 0 || read_max_id <= 0) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kMessagesReadDiscussion);
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i32(topic_id);
    writer.put_i32(read_max_id);
    return writer.take();
}

std::vector<std::uint8_t> make_get_notify_settings(
    ApiNotifyScope scope, const ApiInputPeer& peer, std::int32_t topic_id) {
    TlWriter writer;
    writer.put_u32(0x12b3ad31);  // account.getNotifySettings, pinned layer 229
    switch (scope) {
        case ApiNotifyScope::Users: writer.put_u32(0x193b4417); break;
        case ApiNotifyScope::Chats: writer.put_u32(0x4a95e84e); break;
        case ApiNotifyScope::Broadcasts: writer.put_u32(0xb1db7c7e); break;
        case ApiNotifyScope::Peer:
            writer.put_u32(0xb8bc5b0c);
            if (!write_input_peer(writer, peer)) return {};
            break;
        case ApiNotifyScope::ForumTopic:
            if (topic_id <= 0 || peer.kind != ApiPeerKind::Channel) return {};
            writer.put_u32(0x5c467992);
            if (!write_input_peer(writer, peer)) return {};
            writer.put_i32(topic_id);
            break;
        default: return {};
    }
    return writer.take();
}

bool parse_notify_settings(const std::vector<std::uint8_t>& body,
                           ApiNotifySettings& result, std::string& error) {
    result = {};
    error.clear();
    if (body.size() > 32768) {
        error = "Notification settings exceed the local size limit";
        return false;
    }
    TlReader peek(body);
    std::uint32_t constructor = 0;
    if (!peek.get_u32(constructor)) { error = "Empty notification settings"; return false; }
    if (constructor == kGzipPacked) {
        std::vector<std::uint8_t> packed, unpacked;
        if (!peek.get_bytes(packed) || peek.remaining() != 0 ||
            !unpack_gzip_packed(packed, unpacked, error) || unpacked.size() > 32768) {
            if (error.empty()) error = "Invalid compressed notification settings";
            return false;
        }
        TlReader inner(unpacked);
        if (!inner.get_u32(constructor) || constructor == kGzipPacked) {
            error = "Nested or empty compressed notification settings";
            return false;
        }
        return parse_notify_settings(unpacked, result, error);
    }
    if (constructor != tl_schema::ctor::peerNotifySettings) {
        error = "Unsupported notification settings";
        return false;
    }
    struct Visitor : TlVisitor {
        ApiNotifySettings value;
        bool valid = true;
        void on_integer(std::uint32_t c, std::uint16_t f, std::int64_t v) override {
            if (c != tl_schema::ctor::peerNotifySettings) return;
            if (f == tl_schema::field::peerNotifySettings_flags) value.has_mute_until = (v & 4) != 0;
            else if (f == tl_schema::field::peerNotifySettings_mute_until) {
                if (v >= 0) value.mute_until = static_cast<std::int32_t>(v);
                else valid = false;
            }
        }
    } visitor;
    TlReader reader(body);
    if (!walk_object(reader, tl_schema::type::PeerNotifySettings, &visitor, error) ||
        reader.remaining() != 0 || !visitor.valid) {
        if (error.empty()) error = "Invalid notification settings";
        return false;
    }
    result = visitor.value;
    result.known = true;
    return true;
}

std::vector<std::uint8_t> make_get_bot_callback_answer(
    const ApiInputPeer& peer, std::int32_t message_id,
    const std::vector<std::uint8_t>& data) {
    if (message_id <= 0 || data.size() > 64) return {};
    TlWriter writer;
    writer.put_u32(kMessagesGetBotCallbackAnswer);
    writer.put_u32(1);  // data, no game/password or automatic URL navigation
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i32(message_id);
    writer.put_bytes(data);
    return writer.take();
}

std::vector<std::uint8_t> make_send_vote(
    const ApiInputPeer& peer, std::int32_t message_id,
    const std::vector<std::vector<std::uint8_t>>& options) {
    if (message_id <= 0 || options.size() > kMaxPollOptions) return {};
    for (std::size_t i = 0; i < options.size(); ++i) {
        if (options[i].empty() || options[i].size() > 100 ||
            std::find(options.begin(), options.begin() + i, options[i]) !=
                options.begin() + i) return {};
    }
    TlWriter writer;
    writer.put_u32(kMessagesSendVote);
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i32(message_id);
    writer.put_u32(kVectorConstructor);
    writer.put_i32(static_cast<std::int32_t>(options.size()));
    for (const auto& option : options) writer.put_bytes(option);
    return writer.take();
}

bool parse_bot_callback_answer(const std::vector<std::uint8_t>& body,
                               BotCallbackAnswer& result, std::string& error) {
    result = {};
    error.clear();
    if (body.size() > 32768) {
        error = "Bot answer exceeds the local size limit";
        return false;
    }
    TlReader reader(body);
    std::uint32_t constructor = 0, flags = 0;
    BotCallbackAnswer parsed;
    if (!reader.get_u32(constructor)) {
        error = "Telegram returned an empty bot callback answer";
        return false;
    }
    if (constructor == kGzipPacked) {
        std::vector<std::uint8_t> packed, unpacked;
        if (!reader.get_bytes(packed) || reader.remaining() != 0 ||
            !unpack_gzip_packed(packed, unpacked, error) || unpacked.size() > 32768) {
            if (error.empty()) error = "Invalid compressed bot callback answer";
            return false;
        }
        TlReader inner(unpacked);
        if (!inner.get_u32(constructor) || constructor == kGzipPacked) {
            error = "Nested or empty compressed bot callback answer";
            return false;
        }
        return parse_bot_callback_answer(unpacked, result, error);
    }
    if (constructor != kMessagesBotCallbackAnswer ||
        !reader.get_u32(flags) || (flags & ~31U) != 0 ||
        ((flags & 1U) && !reader.get_string(parsed.message)) ||
        ((flags & 4U) && !reader.get_string(parsed.url)) ||
        !reader.get_i32(parsed.cache_time) || reader.remaining() != 0 ||
        parsed.message.size() > 4096 || parsed.url.size() > 4096 ||
        parsed.cache_time < 0 || !valid_utf8(parsed.message) || !valid_utf8(parsed.url)) {
        error = "Telegram returned an invalid bot callback answer";
        return false;
    }
    parsed.alert = (flags & 2U) != 0;
    parsed.has_url = (flags & 8U) != 0 || !parsed.url.empty();
    result = std::move(parsed);
    return true;
}

std::vector<std::uint8_t> make_get_contacts() {
    TlWriter writer;
    writer.put_u32(kContactsGetContacts);
    writer.put_i64(0);  // hash: request a fresh snapshot.
    return writer.take();
}

std::vector<std::uint8_t> make_search_contacts(const std::string& query,
                                               std::int32_t limit) {
    if (query.empty() || query.size() > kMaxContactSearchQueryBytes ||
        !valid_utf8(query) || limit <= 0) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kContactsSearch);
    // Include channels and bots: a Telegram client search must not silently
    // hide either class of conversation.
    writer.put_u32((1U << 0U) | (1U << 1U));
    writer.put_string(query);
    writer.put_i32(std::min<std::int32_t>(limit, 50));
    return writer.take();
}

std::vector<std::uint8_t> make_get_dialogs(std::int32_t folder_id) {
    if (folder_id < 0) return {};
    TlWriter writer;
    writer.put_u32(kMessagesGetDialogs);
    writer.put_u32(1U << 1U);  // flags: folder_id follows
    writer.put_i32(folder_id);
    writer.put_i32(0);         // offset_date
    writer.put_i32(0);         // offset_id
    writer.put_u32(kInputPeerEmpty);
    writer.put_i32(kMaxDialogs);
    writer.put_i64(0);  // hash: request a fresh ordering
    return writer.take();
}

std::vector<std::uint8_t> make_get_dialogs_page(
    std::int32_t offset_date, std::int32_t offset_id,
    const ApiInputPeer& offset_peer, std::int32_t limit,
    bool exclude_pinned, std::int32_t folder_id) {
    if (offset_date <= 0 || offset_id <= 0 || limit <= 0 || folder_id < 0) {
        return {};
    }

    TlWriter writer;
    writer.put_u32(kMessagesGetDialogs);
    writer.put_u32((1U << 1U) | (exclude_pinned ? 1U : 0U));
    writer.put_i32(folder_id);
    writer.put_i32(offset_date);
    writer.put_i32(offset_id);
    if (!write_input_peer(writer, offset_peer)) return {};
    writer.put_i32(std::min(limit, kMaxDialogs));
    writer.put_i64(0);  // hash: paginated windows are always explicit
    return writer.take();
}

// Telegram's own speech-to-text, for Premium accounts. It lives here rather
// than beside its parser in `directory.cpp` because the request needs
// `write_input_peer`, which is this file's and is used by two dozen builders.
std::vector<std::uint8_t> make_transcribe_audio(const ApiInputPeer& peer,
                                                std::int32_t message_id) {
    if (message_id <= 0) return {};
    TlWriter writer;
    writer.put_u32(kMessagesTranscribeAudio);
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i32(message_id);
    return writer.take();
}

// Deletes a conversation. `revoke` removes it for the other side as well,
// which Telegram permits in a private chat; a group or channel simply leaves
// the account's own copy. `max_id` of zero means the whole history.
std::vector<std::uint8_t> make_delete_history(const ApiInputPeer& peer,
                                              bool revoke) {
    TlWriter writer;
    writer.put_u32(kMessagesDeleteHistory);
    // flags.0 just_clear — never set here: this removes the chat, not only its
    // messages. flags.1 revoke.
    writer.put_u32(revoke ? (1U << 1U) : 0U);
    if (!write_input_peer(writer, peer)) return {};
    writer.put_i32(0);
    return writer.take();
}

std::vector<std::uint8_t> make_toggle_dialog_pin(
    const ApiInputPeer& peer, bool pinned) {
    TlWriter writer;
    writer.put_u32(kMessagesToggleDialogPin);
    writer.put_u32(pinned ? 1U : 0U);
    writer.put_u32(kInputDialogPeer);
    if (!write_input_peer(writer, peer)) return {};
    return writer.take();
}

std::vector<std::uint8_t> make_get_top_peers() {
    TlWriter writer;
    writer.put_u32(kContactsGetTopPeers);
    writer.put_u32(1U);  // flags: correspondents
    writer.put_i32(0);   // offset
    writer.put_i32(12);  // enough for the 400x240 direct-contact page
    writer.put_i64(0);   // hash: request a fresh ranking
    return writer.take();
}

std::vector<std::uint8_t> make_get_recent_stickers(std::int64_t hash) {
    TlWriter writer;
    writer.put_u32(kMessagesGetRecentStickers);
    writer.put_u32(0);  // flags: regular, not attached stickers
    writer.put_i64(hash);
    return writer.take();
}

std::vector<std::uint8_t> make_get_faved_stickers(std::int64_t hash) {
    TlWriter writer;
    writer.put_u32(kMessagesGetFavedStickers);
    writer.put_i64(hash);
    return writer.take();
}

std::vector<std::uint8_t> make_get_all_stickers(std::int64_t hash) {
    TlWriter writer;
    writer.put_u32(kMessagesGetAllStickers);
    writer.put_i64(hash);
    return writer.take();
}

std::vector<std::uint8_t> make_get_emoji_stickers(std::int64_t hash) {
    TlWriter writer;
    writer.put_u32(kMessagesGetEmojiStickers);
    writer.put_i64(hash);
    return writer.take();
}

std::vector<std::uint8_t> make_get_sticker_set(
    const ApiStickerSet& set, std::int32_t hash) {
    if (!set.usable()) return {};
    TlWriter writer;
    writer.put_u32(kMessagesGetStickerSet);
    writer.put_u32(kInputStickerSetID);
    writer.put_i64(set.id);
    writer.put_i64(set.access_hash);
    writer.put_i32(hash);
    return writer.take();
}

std::vector<std::uint8_t> make_get_custom_emoji_documents(
    const std::vector<std::int64_t>& document_ids) {
    if (document_ids.empty() || document_ids.size() > kMaxCustomEmojiDocuments) {
        return {};
    }
    std::vector<std::int64_t> unique;
    unique.reserve(document_ids.size());
    for (const std::int64_t id : document_ids) {
        if (id == 0 || std::find(unique.begin(), unique.end(), id) !=
                           unique.end()) {
            return {};
        }
        unique.push_back(id);
    }

    TlWriter writer;
    writer.put_u32(kMessagesGetCustomEmojiDocuments);
    writer.put_u32(kVectorConstructor);
    writer.put_i32(static_cast<std::int32_t>(unique.size()));
    for (const std::int64_t id : unique) writer.put_i64(id);
    return writer.take();
}

std::vector<std::uint8_t> make_fave_sticker(const ApiMedia& sticker,
                                            bool unfave) {
    if (sticker.kind != ApiMediaKind::Sticker || !sticker.has_file_reference()) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kMessagesFaveSticker);
    if (!write_input_document(writer, sticker)) return {};
    writer.put_u32(unfave ? kBoolTrue : kBoolFalse);
    return writer.take();
}

std::vector<std::uint8_t> make_get_updates_state() {
    TlWriter writer;
    writer.put_u32(kUpdatesGetState);
    return writer.take();
}

std::vector<std::uint8_t> make_get_updates_difference(
    const UpdateState& state, std::int32_t pts_limit,
    std::int32_t pts_total_limit, std::int32_t qts_limit) {
    if (!state.valid()) return {};

    std::uint32_t flags = 0;
    if (pts_limit > 0) flags |= 1U << 1U;
    if (pts_total_limit > 0) flags |= 1U;
    if (qts_limit > 0) flags |= 1U << 2U;

    TlWriter writer;
    writer.put_u32(kUpdatesGetDifference);
    writer.put_u32(flags);
    writer.put_i32(state.pts);
    if ((flags & (1U << 1U)) != 0) writer.put_i32(pts_limit);
    if ((flags & 1U) != 0) writer.put_i32(pts_total_limit);
    writer.put_i32(state.date);
    writer.put_i32(state.qts);
    if ((flags & (1U << 2U)) != 0) writer.put_i32(qts_limit);
    return writer.take();
}

std::vector<std::uint8_t> make_get_channel_difference(
    const ApiInputPeer& channel, std::int32_t pts, std::int32_t limit,
    bool force) {
    if (channel.kind != ApiPeerKind::Channel || channel.user_id <= 0 ||
        channel.access_hash == 0 || pts <= 0 || limit <= 0) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kUpdatesGetChannelDifference);
    writer.put_u32(force ? 1U : 0U);
    writer.put_u32(kInputChannel);
    writer.put_i64(channel.user_id);
    writer.put_i64(channel.access_hash);
    writer.put_u32(kChannelMessagesFilterEmpty);
    writer.put_i32(pts);
    writer.put_i32(std::min<std::int32_t>(100, limit));
    return writer.take();
}

std::vector<std::uint8_t> make_auth_log_out() {
    TlWriter writer;
    writer.put_u32(kAuthLogOut);
    return writer.take();
}

bool parse_auth_logged_out(const std::vector<std::uint8_t>& body,
                           std::string& error) {
    error.clear();
    TlReader reader(body);
    std::uint32_t constructor = 0;
    std::uint32_t flags = 0;
    if (!reader.get_u32(constructor) || constructor != kAuthLoggedOut ||
        !reader.get_u32(flags) || (flags & ~1U) != 0) {
        error = "Telegram returned an invalid logout response";
        return false;
    }
    if ((flags & 1U) != 0) {
        std::vector<std::uint8_t> future_auth_token;
        if (!reader.get_bytes(future_auth_token)) {
            error = "Telegram returned a truncated logout response";
            return false;
        }
    }
    if (reader.remaining() != 0) {
        error = "Telegram returned trailing logout data";
        return false;
    }
    return true;
}

std::vector<std::uint8_t> make_initial_api_query(
    std::int32_t api_id, const std::vector<std::uint8_t>& query) {
    TlWriter writer;
    writer.put_u32(kInvokeWithLayer);
    writer.put_i32(kApiLayer);
    writer.put_u32(kInitConnection);
    writer.put_u32(0);  // flags
    writer.put_i32(api_id);
    // device_model and system_version, as Telegram shows them under
    // Settings > Devices. They should name the console the session is actually
    // running on: a user reviewing their active sessions has no other way to
    // tell which device a login belongs to.
#if defined(__SWITCH__)
    writer.put_string("Nintendo Switch");
    writer.put_string("Horizon");
#else
    writer.put_string("New Nintendo 3DS");
    writer.put_string("Nintendo 3DS");
#endif
    writer.put_string(app::kAppVersion);
    writer.put_string("en");
    writer.put_string("");
    writer.put_string("en");
    writer.put_raw(query);
    return writer.take();
}

bool parse_history_result(const std::vector<std::uint8_t>& body,
                          HistoryResult& result, std::string& error) {
    result = {};
    return parse_history_result_impl(body, result, error, 0);
}

bool parse_forum_topics_result(const std::vector<std::uint8_t>& body,
                               ForumTopicsResult& result,
                               std::string& error) {
    return parse_forum_topics_result_impl(body, result, error, 0);
}

bool parse_file_result(const std::vector<std::uint8_t>& body,
                       FileResult& result, std::string& error) {
    result = {};
    error.clear();
    return parse_file_result_impl(body, result, error, 0);
}

std::vector<std::uint8_t> make_get_all_drafts() {
    TlWriter writer; writer.put_u32(0x6a3f8d65U); return writer.take();
}
std::vector<std::uint8_t> make_save_draft(const ApiInputPeer& peer,
    const ApiDraft& draft, std::int32_t topic_id) {
    if (!draft.supported || draft.separate_scope || draft.text.size() > 16384 || !valid_utf8(draft.text) || topic_id < 0 || (topic_id > 0 && peer.kind != ApiPeerKind::Channel) || draft.reply_to_message_id < 0 ||
        !valid_outgoing_text_entities(draft.text, draft.entities)) return {};
    TlWriter writer; writer.put_u32(0xad0fa15cU);
    const bool reply = draft.reply_to_message_id > 0 || topic_id > 0;
    writer.put_u32((draft.no_webpage ? 2U : 0U) | (reply ? 16U : 0U) |
                   (draft.entities.empty() ? 0U : 8U));
    // Draft routing differs from sending: zero reply id plus an explicit
    // top_msg_id identifies a topic draft, including General (1).
    if (reply) {
        writer.put_u32(kInputReplyToMessage);writer.put_u32(topic_id > 0 ? 1U : 0U);
        writer.put_i32(draft.reply_to_message_id);if(topic_id > 0)writer.put_i32(topic_id);
    }
    if (!write_input_peer(writer, peer)) return {};
    writer.put_string(draft.text);
    if (!draft.entities.empty() && !write_edit_entities(writer,draft.entities,peer,0))return {};
    return writer.take();
}

}  // namespace tg3ds::mtproto
