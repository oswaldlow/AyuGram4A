#include "tg3ds/mtproto/message_parser.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "tg3ds/mtproto/compression.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"

namespace tg3ds::mtproto {
namespace {

namespace schema = tl_schema;
namespace ctor = tl_schema::ctor;
namespace field = tl_schema::field;

constexpr std::uint32_t kVectorConstructor = 0x1cb5c415U;
constexpr std::uint32_t kGzipPacked = 0x3072cfa1U;
constexpr std::uint32_t kBoolTrue = 0x997275b5U;
constexpr std::uint32_t kBoolFalse = 0xbc799737U;
constexpr std::size_t kMaxForumTopics = 100;

// These constructors are present in the generated walker table, but are not
// emitted into its small public `ctor` convenience namespace. Keep the ids
// local and explicit until the media API grows into its own generated layer.
constexpr std::uint32_t kUserProfilePhoto = 0x82d1f706U;
constexpr std::uint32_t kUserProfilePhotoEmpty = 0x4f11bae1U;
constexpr std::uint32_t kChatPhoto = 0x1c6e1c11U;
constexpr std::uint32_t kPhoto = 0xfb197a65U;
constexpr std::uint32_t kPhotoSize = 0x75c78e60U;
constexpr std::uint32_t kPhotoCachedSize = 0x021e1ad6U;
constexpr std::uint32_t kPhotoSizeProgressive = 0xfa3efb95U;
constexpr std::uint32_t kDocument = 0x8fd4c4d8U;
constexpr std::uint32_t kDocumentAttributeImageSize = 0x6c37c15cU;
constexpr std::uint32_t kMessageReactions = 0x0a339f0bU;
constexpr std::uint32_t kReactionCount = 0xa3d1cb80U;
constexpr std::uint32_t kReactionEmoji = 0x1b2286b8U;
constexpr std::uint32_t kReactionCustomEmoji = 0x8935fc73U;
constexpr std::uint32_t kReactionPaid = 0x523da4ebU;
constexpr std::uint32_t kUpdateMessageReactions = 0x1e297bfaU;
constexpr std::uint32_t kMessageEntityMention = 0xfa04579dU;
constexpr std::uint32_t kMessageEntityHashtag = 0x6f635b0dU;
constexpr std::uint32_t kMessageEntityBotCommand = 0x6cef8ac7U;
constexpr std::uint32_t kMessageEntityUrl = 0x6ed02538U;
constexpr std::uint32_t kMessageEntityEmail = 0x64e475c2U;
constexpr std::uint32_t kMessageEntityBold = 0xbd610bc9U;
constexpr std::uint32_t kMessageEntityItalic = 0x826f8b60U;
constexpr std::uint32_t kMessageEntityCode = 0x28a20571U;
constexpr std::uint32_t kMessageEntityPre = 0x73924be0U;
constexpr std::uint32_t kMessageEntityTextUrl = 0x76a6d327U;
constexpr std::uint32_t kMessageEntityMentionName = 0xdc7b1140U;
constexpr std::uint32_t kMessageEntityPhone = 0x9b69e34bU;
constexpr std::uint32_t kMessageEntityCashtag = 0x4c4e743fU;
constexpr std::uint32_t kMessageEntityUnderline = 0x9c4e7e8bU;
constexpr std::uint32_t kMessageEntityStrike = 0xbf0693d4U;
constexpr std::uint32_t kMessageEntitySpoiler = 0x32ca960fU;
constexpr std::uint32_t kMessageEntityCustomEmoji = 0xc8cf05f8U;
constexpr std::uint32_t kMessageEntityBlockquote = 0xf1ccaaacU;

constexpr std::uint16_t kMessageMediaPhotoPhoto = 3;
constexpr std::uint16_t kPhotoId = 2;
constexpr std::uint16_t kPhotoAccessHash = 3;
constexpr std::uint16_t kPhotoFileReference = 4;
constexpr std::uint16_t kPhotoSizes = 6;
constexpr std::uint16_t kPhotoDcId = 8;
constexpr std::uint16_t kPhotoSizeType = 0;
constexpr std::uint16_t kPhotoSizeWidth = 1;
constexpr std::uint16_t kPhotoSizeHeight = 2;
constexpr std::uint16_t kPhotoSizeBytesOrSize = 3;
constexpr std::uint16_t kDocumentId = 1;
constexpr std::uint16_t kDocumentAccessHash = 2;
constexpr std::uint16_t kDocumentFileReference = 3;
constexpr std::uint16_t kDocumentMimeType = 5;
constexpr std::uint16_t kDocumentSize = 6;
constexpr std::uint16_t kDocumentThumbs = 7;
constexpr std::uint16_t kDocumentDcId = 9;
constexpr std::uint16_t kAudioWaveform = 5;
// The generated convenience namespace intentionally exposes only the fields
// used by the original compact parser.  `message.fwd_from` is physical field
// 23 in the current pinned schema (after flags and their Bool projections).
constexpr std::uint16_t kMessageFwdFrom = 23;
constexpr std::uint16_t kMessageReactionsField = 39;
constexpr std::uint16_t kMessageServiceReactionsField = 15;
constexpr std::uint16_t kMessageReactionsResults = 4;
constexpr std::uint16_t kReactionCountFlags = 0;
constexpr std::uint16_t kReactionCountReaction = 2;
constexpr std::uint16_t kReactionCountCount = 3;
constexpr std::uint16_t kUpdateMessageReactionsPeer = 1;
constexpr std::uint16_t kUpdateMessageReactionsMessageId = 2;
constexpr std::uint16_t kUpdateMessageReactionsReactions = 5;
// The generated schema table exposes MessageFwdHeader as a result type but
// deliberately has no convenience constructor namespace entry for it. Keep
// the pinned TL constructor here alongside its physical parent field.
constexpr std::uint32_t kMessageFwdHeader = 0x4e4df4bbU;
constexpr std::size_t kMaxCachedThumbnailBytes = 128 * 1024;

ApiPeerType peer_type_for(std::uint32_t constructor) {
    switch (constructor) {
        case ctor::peerUser: return ApiPeerType::User;
        case ctor::peerChat: return ApiPeerType::Chat;
        case ctor::peerChannel: return ApiPeerType::Channel;
        default: return ApiPeerType::None;
    }
}

// The generated walker already understands every current MessageEntity. This
// collector deliberately keeps only the compact semantic fields needed by
// the UI: UTF-16 range, optional explicit target, and optional stable id.
// It never converts Telegram's UTF-16 offsets to UTF-8 bytes while parsing;
// doing so would split astral emoji and make a cached link point elsewhere.
class EntityCapture {
public:
    void on_begin(std::uint32_t constructor, std::size_t depth,
                  std::uint32_t parent, std::uint16_t parent_field,
                  std::uint32_t message_constructor,
                  std::size_t message_depth) {
        if (parent != message_constructor ||
            parent_field != field::message_entities ||
            depth != message_depth + 1) {
            return;
        }
        commit_current();
        current_ = {};
        current_constructor_ = constructor;
        current_depth_ = depth;
        current_active_ = kind_for(constructor, current_.kind);
    }

    void on_end(std::size_t depth) {
        if (current_active_ && depth == current_depth_) commit_current();
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) {
        if (!current_active_ || constructor != current_constructor_) return;
        if (current_constructor_ == kMessageEntityBlockquote && field_index == 0) {
            current_.collapsed = (value & 1) != 0;
        }
        const std::uint16_t offset_field =
            current_constructor_ == kMessageEntityBlockquote ? 2U : 0U;
        const std::uint16_t length_field =
            current_constructor_ == kMessageEntityBlockquote ? 3U : 1U;
        if (field_index == offset_field && value >= 0 &&
            value <= std::numeric_limits<std::int32_t>::max()) {
            current_.offset = static_cast<std::int32_t>(value);
        } else if (field_index == length_field && value > 0 &&
                   value <= std::numeric_limits<std::int32_t>::max()) {
            current_.length = static_cast<std::int32_t>(value);
        } else if (field_index == 2 &&
                   (current_.kind == ApiTextEntityKind::MentionName ||
                    current_.kind == ApiTextEntityKind::CustomEmoji) &&
                   value != 0) {
            current_.related_id = value;
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) {
        if (!current_active_ || constructor != current_constructor_ ||
            field_index != 2 || value.size() > kMaxEntityDataBytes) {
            return;
        }
        if (current_.kind == ApiTextEntityKind::TextUrl ||
            current_.kind == ApiTextEntityKind::Pre) {
            current_.data = value;
        }
    }

    std::vector<ApiTextEntity> finish(const std::string& text) const {
        std::vector<ApiTextEntity> result;
        result.reserve(entities_.size());
        for (const ApiTextEntity& entity : entities_) {
            if (valid_range(text, entity.offset, entity.length)) {
                result.push_back(entity);
            }
        }
        return result;
    }

private:
    static constexpr std::size_t kMaxEntities = 64;
    static constexpr std::size_t kMaxEntityDataBytes = 4096;

public:
    static bool kind_for(std::uint32_t constructor, ApiTextEntityKind& kind) {
        switch (constructor) {
            case kMessageEntityUrl: kind = ApiTextEntityKind::Url; return true;
            case kMessageEntityTextUrl:
                kind = ApiTextEntityKind::TextUrl;
                return true;
            case kMessageEntityEmail:
                kind = ApiTextEntityKind::Email;
                return true;
            case kMessageEntityPhone: kind = ApiTextEntityKind::Phone; return true;
            case kMessageEntityMention:
                kind = ApiTextEntityKind::Mention;
                return true;
            case kMessageEntityMentionName:
                kind = ApiTextEntityKind::MentionName;
                return true;
            case kMessageEntityHashtag:
                kind = ApiTextEntityKind::Hashtag;
                return true;
            case kMessageEntityBotCommand:
                kind = ApiTextEntityKind::BotCommand;
                return true;
            case kMessageEntityCashtag:
                kind = ApiTextEntityKind::Cashtag;
                return true;
            case kMessageEntityBold: kind = ApiTextEntityKind::Bold; return true;
            case kMessageEntityItalic:
                kind = ApiTextEntityKind::Italic;
                return true;
            case kMessageEntityUnderline:
                kind = ApiTextEntityKind::Underline;
                return true;
            case kMessageEntityStrike:
                kind = ApiTextEntityKind::Strike;
                return true;
            case kMessageEntityCode: kind = ApiTextEntityKind::Code; return true;
            case kMessageEntityPre: kind = ApiTextEntityKind::Pre; return true;
            case kMessageEntitySpoiler:
                kind = ApiTextEntityKind::Spoiler;
                return true;
            case kMessageEntityBlockquote:
                kind = ApiTextEntityKind::Blockquote;
                return true;
            case kMessageEntityCustomEmoji:
                kind = ApiTextEntityKind::CustomEmoji;
                return true;
            default:
                return false;
        }
    }

    static bool next_utf8(const std::string& value, std::size_t& offset,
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

    static bool valid_range(const std::string& text, std::int32_t offset,
                            std::int32_t length) {
        if (offset < 0 || length <= 0) return false;
        const std::int64_t end = static_cast<std::int64_t>(offset) + length;
        if (end > std::numeric_limits<std::int32_t>::max()) return false;
        std::int64_t utf16_units = 0;
        bool starts_on_boundary = offset == 0;
        bool ends_on_boundary = end == 0;
        std::size_t byte_offset = 0;
        while (byte_offset < text.size()) {
            std::uint32_t scalar = 0;
            if (!next_utf8(text, byte_offset, scalar)) return false;
            utf16_units += scalar > 0xffffU ? 2 : 1;
            if (utf16_units == offset) starts_on_boundary = true;
            if (utf16_units == end) ends_on_boundary = true;
            if (utf16_units > std::numeric_limits<std::int32_t>::max()) {
                return false;
            }
        }
        return end <= utf16_units && starts_on_boundary && ends_on_boundary;
    }

    bool valid_current() const {
        if (!current_active_ || current_.length <= 0 ||
            current_.data.size() > kMaxEntityDataBytes) {
            return false;
        }
        if (current_.kind == ApiTextEntityKind::TextUrl &&
            current_.data.empty()) {
            return false;
        }
        if ((current_.kind == ApiTextEntityKind::MentionName ||
             current_.kind == ApiTextEntityKind::CustomEmoji) &&
            current_.related_id == 0) {
            return false;
        }
        return true;
    }

    void commit_current() {
        if (valid_current() && entities_.size() < kMaxEntities) {
            entities_.push_back(current_);
        }
        current_ = {};
        current_constructor_ = 0;
        current_depth_ = 0;
        current_active_ = false;
    }

    std::vector<ApiTextEntity> entities_;
    ApiTextEntity current_;
    std::uint32_t current_constructor_ = 0;
    std::size_t current_depth_ = 0;
    bool current_active_ = false;
};

// Captures the bounded `results` projection of MessageReactions. Recent
// reactor identities and custom-emoji documents are intentionally not pulled
// into the chat cache: they are much larger, do not change the chip count, and
// need dedicated viewer UI. The actual count/selection is still canonical
// server data, never a local prediction.
class ReactionCapture {
public:
    void begin(std::size_t depth) {
        *this = ReactionCapture();
        active_ = true;
        root_depth_ = depth;
    }

    bool active() const { return active_; }
    bool complete() const { return complete_; }
    std::vector<ApiReaction> finish() const { return reactions_; }

    void on_begin(std::uint32_t constructor, std::size_t depth,
                  std::uint32_t parent, std::uint16_t parent_field) {
        if (!active_) return;
        if (constructor == kReactionCount &&
            depth == root_depth_ + 1 && parent == kMessageReactions &&
            parent_field == kMessageReactionsResults) {
            in_reaction_count_ = true;
            reaction_count_depth_ = depth;
            current_ = ApiReaction{};
            current_valid_ = false;
            return;
        }
        if (!in_reaction_count_ || depth != reaction_count_depth_ + 1 ||
            parent != kReactionCount ||
            parent_field != kReactionCountReaction) {
            return;
        }
        switch (constructor) {
            case kReactionEmoji:
                current_.kind = ApiReactionKind::Emoji;
                current_valid_ = true;
                break;
            case kReactionCustomEmoji:
                current_.kind = ApiReactionKind::CustomEmoji;
                current_valid_ = true;
                break;
            case kReactionPaid:
                current_.kind = ApiReactionKind::Paid;
                current_valid_ = true;
                break;
            default:
                break;
        }
    }

    void on_end(std::uint32_t, std::size_t depth) {
        if (!active_) return;
        if (in_reaction_count_ && depth == reaction_count_depth_) {
            commit_current();
            in_reaction_count_ = false;
            current_ = {};
            current_valid_ = false;
        }
        if (depth == root_depth_) {
            active_ = false;
            complete_ = true;
        }
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) {
        if (!active_ || !in_reaction_count_) return;
        if (constructor == kReactionCount) {
            if (field_index == kReactionCountFlags) {
                current_.chosen = (value & 1) != 0;
            } else if (field_index == kReactionCountCount && value > 0 &&
                       value <= std::numeric_limits<std::int32_t>::max()) {
                current_.count = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (constructor == kReactionCustomEmoji && field_index == 0 &&
            value != 0) {
            current_.custom_emoji_id = value;
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) {
        if (!active_ || !in_reaction_count_) return;
        if (constructor == kReactionEmoji && field_index == 0 &&
            value.size() <= 64) {
            current_.emoji = value;
        }
    }

private:
    bool valid_current() const {
        if (!current_valid_ || current_.count <= 0) return false;
        switch (current_.kind) {
            case ApiReactionKind::Emoji:
                return !current_.emoji.empty() &&
                       current_.custom_emoji_id == 0;
            case ApiReactionKind::CustomEmoji:
                return current_.emoji.empty() &&
                       current_.custom_emoji_id != 0;
            case ApiReactionKind::Paid:
                return current_.emoji.empty() &&
                       current_.custom_emoji_id == 0;
        }
        return false;
    }

    bool same_reaction(const ApiReaction& left,
                       const ApiReaction& right) const {
        return left.kind == right.kind && left.emoji == right.emoji &&
               left.custom_emoji_id == right.custom_emoji_id;
    }

    void commit_current() {
        if (!valid_current()) return;
        const auto existing = std::find_if(
            reactions_.begin(), reactions_.end(),
            [this](const ApiReaction& reaction) {
                return same_reaction(reaction, current_);
            });
        if (existing != reactions_.end()) {
            // Telegram emits each kind only once. If a malformed payload
            // repeats one, retaining the largest count is safer than letting
            // it produce duplicate chips or an accidental count decrease.
            existing->count = std::max(existing->count, current_.count);
            existing->chosen = existing->chosen || current_.chosen;
        } else if (reactions_.size() < 12) {
            reactions_.push_back(current_);
        }
    }

    bool active_ = false;
    bool complete_ = false;
    std::size_t root_depth_ = 0;
    bool in_reaction_count_ = false;
    std::size_t reaction_count_depth_ = 0;
    ApiReaction current_;
    bool current_valid_ = false;
    std::vector<ApiReaction> reactions_;
};

// Presentation payloads are captured only below this message's own media and
// reply markup roots. Nested poll/media/button-style objects cannot overwrite
// the outer message. Unsupported button kinds stay explicitly non-actionable.
class StructuredCapture {
public:
    void on_begin(std::uint32_t c, std::size_t depth, std::uint32_t parent,
                  std::uint16_t f, std::uint32_t message_ctor,
                  std::size_t message_depth) {
        object_depths_.push_back(depth);
        current_depth_ = depth;
        if (parent == message_ctor && depth == message_depth + 1) {
            if (message_ctor == ctor::message && f == field::message_media) {
                media_ctor_ = c;
                media_depth_ = depth;
                contact_.present = c == ctor::messageMediaContact;
                location_.live = c == ctor::messageMediaGeoLive;
            } else if (message_ctor == ctor::message &&
                       f == field::message_reply_markup) {
                markup_ctor_ = c;
                markup_depth_ = depth;
                if (c == ctor::replyInlineMarkup) markup_.kind = ApiReplyMarkupKind::Inline;
                else if (c == ctor::replyKeyboardMarkup) markup_.kind = ApiReplyMarkupKind::Keyboard;
                else if (c == ctor::replyKeyboardForceReply) markup_.kind = ApiReplyMarkupKind::ForceReply;
                else if (c == ctor::replyKeyboardHide) markup_.kind = ApiReplyMarkupKind::Hide;
            }
        }
        if (media_ctor_ == ctor::messageMediaPoll) {
            if (parent == media_ctor_ && depth == media_depth_ + 1 &&
                c == ctor::poll && f == field::messageMediaPoll_poll) {
                poll_depth_ = depth;
                in_poll_ = true;
            } else if (parent == media_ctor_ && depth == media_depth_ + 1 &&
                       c == ctor::pollResults && f == field::messageMediaPoll_results) {
                results_depth_ = depth;
                in_results_ = true;
            }
            if (in_poll_ && parent == ctor::poll && depth == poll_depth_ + 1) {
                if (c == ctor::pollAnswer && f == field::poll_answers) {
                    option_ = {};
                    option_depth_ = depth;
                    in_option_ = true;
                    option_valid_ = true;
                } else if (c == ctor::textWithEntities && f == field::poll_question) {
                    text_depth_ = depth;
                    text_target_ = 1;
                }
            }
            if (in_option_ && parent == ctor::pollAnswer &&
                depth == option_depth_ + 1 && c == ctor::textWithEntities &&
                f == field::pollAnswer_text) {
                text_depth_ = depth;
                text_target_ = 2;
            }
            if (in_results_ && parent == ctor::pollResults &&
                depth == results_depth_ + 1 && c == ctor::pollAnswerVoters &&
                f == field::pollResults_results) {
                vote_ = {};
                vote_depth_ = depth;
                in_vote_ = true;
            }
        }
        if ((media_ctor_ == ctor::messageMediaGeo ||
             media_ctor_ == ctor::messageMediaGeoLive ||
             media_ctor_ == ctor::messageMediaVenue) && parent == media_ctor_ &&
            depth == media_depth_ + 1 && c == ctor::geoPoint) {
            geo_depth_ = depth;
            in_geo_ = true;
        }
        if ((markup_.kind == ApiReplyMarkupKind::Inline ||
             markup_.kind == ApiReplyMarkupKind::Keyboard) &&
            depth == markup_depth_ + 1 && parent == markup_ctor_ &&
            (c == ctor::keyboardButtonRow || c == ctor::keyboardInlineButtonRow)) {
            row_depth_ = depth;
            row_ctor_ = c;
            in_row_ = true;
            row_ = {};
        }
        if (in_row_ && depth == row_depth_ + 1 && parent == row_ctor_ &&
            (c == ctor::keyboardButton || c == ctor::keyboardInlineButton)) {
            in_button_ = true;
            button_depth_ = depth;
            button_ctor_ = c;
            button_ = {};
        }
        if (in_button_ && depth == button_depth_ + 1 && parent == button_ctor_ &&
            ((button_ctor_ == ctor::keyboardButton && f == field::keyboardButton_type) ||
             (button_ctor_ == ctor::keyboardInlineButton && f == field::keyboardInlineButton_type))) {
            button_type_ctor_ = c;
            button_type_depth_ = depth;
            in_button_type_ = true;
            if (c == ctor::buttonTypeDefault) button_.kind = ApiBotButtonKind::Text;
            else if (c == ctor::inlineButtonTypeCallback) button_.kind = ApiBotButtonKind::Callback;
            else if (c == ctor::inlineButtonTypeUrl) button_.kind = ApiBotButtonKind::Url;
            else if (c == ctor::inlineButtonTypeCopy) button_.kind = ApiBotButtonKind::Copy;
            else if (c == ctor::buttonTypeRequestPhone) button_.kind = ApiBotButtonKind::RequestPhone;
            else if (c == ctor::buttonTypeRequestGeoLocation) button_.kind = ApiBotButtonKind::RequestLocation;
            else if (c == ctor::inlineButtonTypeSwitchInline) button_.kind = ApiBotButtonKind::SwitchInline;
            else if (c == ctor::inlineButtonTypeUserProfile) button_.kind = ApiBotButtonKind::UserProfile;
            else if (c == ctor::inlineButtonTypeGame) button_.kind = ApiBotButtonKind::Game;
            else if (c == ctor::inlineButtonTypeBuy) button_.kind = ApiBotButtonKind::Buy;
            else if (c == ctor::inlineButtonTypeWebView || c == ctor::buttonTypeSimpleWebView) button_.kind = ApiBotButtonKind::WebView;
            // URL authorization needs its own authorization flow. Do not turn
            // it into a regular URL button or issue that authorization here.
        }
    }

    void on_end(std::size_t depth) {
        if (!object_depths_.empty() && object_depths_.back() == depth) {
            object_depths_.pop_back();
            current_depth_ = object_depths_.empty() ? 0 : object_depths_.back();
        }
        if (text_target_ && depth == text_depth_) text_target_ = 0;
        if (in_option_ && depth == option_depth_) {
            if (option_valid_ && !option_.text.empty() && !option_.option.empty() &&
                poll_.options.size() < kMaxPollOptions) poll_.options.push_back(option_);
            else poll_.truncated = true;
            in_option_ = false;
        }
        if (in_vote_ && depth == vote_depth_) {
            if (!vote_.option.empty() && votes_.size() < kMaxPollOptions) votes_.push_back(vote_);
            in_vote_ = false;
        }
        if (in_poll_ && depth == poll_depth_) in_poll_ = false;
        if (in_results_ && depth == results_depth_) in_results_ = false;
        if (in_geo_ && depth == geo_depth_) in_geo_ = false;
        if (in_button_type_ && depth == button_type_depth_) in_button_type_ = false;
        if (in_button_ && depth == button_depth_) {
            if (buttons_ < kMaxBotButtons && row_.buttons.size() < 8) {
                if (button_.kind == ApiBotButtonKind::Url && button_.url.empty())
                    button_.kind = ApiBotButtonKind::Unsupported;
                row_.buttons.push_back(button_);
                ++buttons_;
            } else markup_.truncated = true;
            in_button_ = false;
        }
        if (in_row_ && depth == row_depth_) {
            if (!row_.buttons.empty()) {
                if (markup_.rows.size() < kMaxBotButtonRows) markup_.rows.push_back(row_);
                else markup_.truncated = true;
            }
            in_row_ = false;
        }
    }

    void on_integer(std::uint32_t c, std::uint16_t f, std::int64_t v) {
        if (in_poll_ && current_depth_ == poll_depth_ && c == ctor::poll) {
            if (f == field::poll_id) poll_.id = v;
            else if (f == field::poll_flags) {
                poll_.closed = (v & 1) != 0;
                poll_.public_voters = (v & 2) != 0;
                poll_.multiple_choice = (v & 4) != 0;
                poll_.quiz = (v & 8) != 0;
                poll_.revoting_disabled = (v & 128) != 0;
            }
        }
        if (in_results_ && current_depth_ == results_depth_ && c == ctor::pollResults) {
            if (f == field::pollResults_total_voters) poll_.total_voters = count(v);
            else if (f == field::pollResults_flags) {
                poll_.results_min = (v & 1) != 0;
                poll_.has_results = (v & 2) != 0;
                poll_.has_total_voters = (v & 4) != 0;
            }
        }
        if (in_vote_ && current_depth_ == vote_depth_ && c == ctor::pollAnswerVoters) {
            if (f == field::pollAnswerVoters_flags) {
                vote_.chosen = (v & 1) != 0;
                vote_.correct = (v & 2) != 0;
                vote_.has_voters = (v & 4) != 0;
            } else if (f == field::pollAnswerVoters_voters) vote_.voters = count(v);
        }
        if (media_ctor_ == ctor::messageMediaContact && current_depth_ == media_depth_ && c == media_ctor_ &&
            f == field::messageMediaContact_user_id) contact_.user_id = v;
        if (media_ctor_ == ctor::messageMediaGeoLive && current_depth_ == media_depth_ && c == media_ctor_ &&
            f == field::messageMediaGeoLive_period) location_.period = count(v);
        if (current_depth_ == markup_depth_ && c == markup_ctor_ && markup_.kind != ApiReplyMarkupKind::None && f == 0) {
            markup_.single_use = (v & 2) != 0;
            markup_.selective = (v & 4) != 0;
            markup_.persistent = (v & 16) != 0;
        }
        if (in_button_type_ && current_depth_ == button_type_depth_ && c == button_type_ctor_) {
            if (c == ctor::inlineButtonTypeCallback && f == field::inlineButtonTypeCallback_flags)
                button_.requires_password = (v & 1) != 0;
            else if (c == ctor::inlineButtonTypeUserProfile && f == field::inlineButtonTypeUserProfile_user_id)
                button_.user_id = v;
        }
    }

    void on_double(std::uint32_t c, std::uint16_t f, double value) {
        if (!in_geo_ || current_depth_ != geo_depth_ || c != ctor::geoPoint) return;
        if (f == field::geoPoint_lat) {
            latitude_valid_ = std::isfinite(value) && value >= -90 && value <= 90;
            if (latitude_valid_) location_.latitude = value;
        } else if (f == field::geoPoint_long) {
            longitude_valid_ = std::isfinite(value) && value >= -180 && value <= 180;
            if (longitude_valid_) location_.longitude = value;
        }
    }

    void on_string(std::uint32_t c, std::uint16_t f, const std::string& v) {
        if (text_target_ && current_depth_ == text_depth_ && c == ctor::textWithEntities && f == field::textWithEntities_text) {
            if (text_target_ == 1) {
                if (v.size() <= 4096) poll_.question = v;
                else poll_.truncated = true;
            } else if (v.size() <= 1024) option_.text = v;
            else option_valid_ = false;
        }
        if (in_option_ && current_depth_ == option_depth_ && c == ctor::pollAnswer && f == field::pollAnswer_option) {
            if (!v.empty() && v.size() <= 100) option_.option.assign(v.begin(), v.end());
            else option_valid_ = false;
        }
        if (in_vote_ && current_depth_ == vote_depth_ && c == ctor::pollAnswerVoters && f == field::pollAnswerVoters_option && v.size() <= 100)
            vote_.option.assign(v.begin(), v.end());
        if (media_ctor_ == ctor::messageMediaContact && current_depth_ == media_depth_ && c == media_ctor_) {
            if (f == field::messageMediaContact_phone_number && v.size() <= 128) contact_.phone_number = v;
            else if (f == field::messageMediaContact_first_name && v.size() <= 256) contact_.first_name = v;
            else if (f == field::messageMediaContact_last_name && v.size() <= 256) contact_.last_name = v;
        }
        if (media_ctor_ == ctor::messageMediaVenue && current_depth_ == media_depth_ && c == media_ctor_) {
            if (f == field::messageMediaVenue_title && v.size() <= 1024) location_.title = v;
            else if (f == field::messageMediaVenue_address && v.size() <= 2048) location_.address = v;
        }
        if (current_depth_ == markup_depth_ && c == markup_ctor_ && v.size() <= 256 &&
            ((c == ctor::replyKeyboardMarkup && f == field::replyKeyboardMarkup_placeholder) ||
             (c == ctor::replyKeyboardForceReply && f == field::replyKeyboardForceReply_placeholder))) markup_.placeholder = v;
        if (in_button_ && current_depth_ == button_depth_ && c == button_ctor_ &&
            ((c == ctor::keyboardButton && f == field::keyboardButton_text) ||
             (c == ctor::keyboardInlineButton && f == field::keyboardInlineButton_text))) {
            button_.text = v.size() <= 256 ? v : std::string{};
        }
        if (!in_button_type_ || current_depth_ != button_type_depth_ || c != button_type_ctor_) return;
        if (c == ctor::inlineButtonTypeCallback && f == field::inlineButtonTypeCallback_data) {
            if (v.size() <= 64) button_.data.assign(v.begin(), v.end());
            else button_.kind = ApiBotButtonKind::Unsupported;
        } else if ((c == ctor::inlineButtonTypeUrl && f == field::inlineButtonTypeUrl_url) ||
                   (c == ctor::inlineButtonTypeWebView && f == field::inlineButtonTypeWebView_url) ||
                   (c == ctor::buttonTypeSimpleWebView && f == field::buttonTypeSimpleWebView_url)) {
            if (v.size() <= 4096) button_.url = v;
            else button_.kind = ApiBotButtonKind::Unsupported;
        } else if ((c == ctor::inlineButtonTypeCopy && f == field::inlineButtonTypeCopy_copy_text) ||
                   (c == ctor::inlineButtonTypeSwitchInline && f == field::inlineButtonTypeSwitchInline_query)) {
            if (v.size() <= 1024) button_.value = v;
            else button_.kind = ApiBotButtonKind::Unsupported;
        }
    }

    void apply(ApiMessage& message) const {
        message.poll = poll_;
        for (auto& option : message.poll.options) {
            const auto found = std::find_if(votes_.begin(), votes_.end(),
                [&option](const ApiPollOption& vote) { return vote.option == option.option; });
            if (found != votes_.end()) {
                option.voters = found->voters;
                option.chosen = found->chosen;
                option.correct = found->correct;
                option.has_voters = found->has_voters;
            }
        }
        message.contact = contact_;
        message.location = location_;
        message.location.present = latitude_valid_ && longitude_valid_;
        message.reply_markup = markup_;
    }
private:
    static std::int32_t count(std::int64_t value) {
        return value >= 0 && value <= std::numeric_limits<std::int32_t>::max()
            ? static_cast<std::int32_t>(value) : 0;
    }
    std::vector<std::size_t> object_depths_;
    std::size_t current_depth_ = 0;
    ApiPoll poll_;
    ApiPollOption option_, vote_;
    std::vector<ApiPollOption> votes_;
    ApiContactCard contact_;
    ApiLocation location_;
    ApiReplyMarkup markup_;
    ApiBotButtonRow row_;
    ApiBotButton button_;
    std::uint32_t media_ctor_ = 0, markup_ctor_ = 0, row_ctor_ = 0,
                  button_ctor_ = 0, button_type_ctor_ = 0;
    std::size_t media_depth_ = 0, markup_depth_ = 0, row_depth_ = 0,
                button_depth_ = 0, button_type_depth_ = 0, poll_depth_ = 0,
                option_depth_ = 0, results_depth_ = 0, vote_depth_ = 0,
                text_depth_ = 0, geo_depth_ = 0, buttons_ = 0;
    int text_target_ = 0;
    bool in_poll_ = false, in_results_ = false, in_option_ = false,
         in_vote_ = false, in_geo_ = false, in_row_ = false,
         in_button_ = false, in_button_type_ = false, option_valid_ = false,
         latitude_valid_ = false, longitude_valid_ = false;
};

// Collects one Message object and a summary of its media from walker events.
// The walker reports fields in schema order, so identity (id, date, text)
// is known before any media object that might turn out to be unreadable.
class MessageCapture {
public:
    void begin_message(std::uint32_t constructor, std::size_t depth) {
        *this = MessageCapture();
        base_constructor_ = constructor;
        base_depth_ = depth;
        active_ = true;
        message_.service = constructor == ctor::messageService;
    }

    bool active() const { return active_; }
    bool complete() const { return complete_; }
    bool has_identity() const { return message_.id != 0; }
    std::uint32_t constructor() const { return base_constructor_; }

    void on_begin(std::uint32_t constructor, std::size_t depth,
                  std::uint32_t parent, std::uint16_t parent_field) {
        if (!active_) return;
        structured_.on_begin(constructor, depth, parent, parent_field, base_constructor_, base_depth_);
        entity_capture_.on_begin(constructor, depth, parent, parent_field,
                                 base_constructor_, base_depth_);
        if (reaction_capture_.active()) {
            reaction_capture_.on_begin(constructor, depth, parent,
                                       parent_field);
            return;
        }
        if (depth == base_depth_ + 1 && parent == base_constructor_) {
            if (base_constructor_ == ctor::message) {
                if (parent_field == field::message_media) {
                    media_constructor_ = constructor;
                } else if (parent_field == field::message_peer_id) {
                    peer_slot_ = PeerSlot::Peer;
                } else if (parent_field == field::message_from_id) {
                    peer_slot_ = PeerSlot::Sender;
                } else if (parent_field == kMessageFwdFrom &&
                           constructor == kMessageFwdHeader) {
                    // Preserve the fact of a normal Telegram forward even
                    // when that header's author peer is not part of this
                    // bounded page's Users vector.
                    message_.forwarded = true;
                } else if (parent_field == field::message_reply_to &&
                           constructor == ctor::messageReplyHeader) {
                    in_reply_header_ = true;
                    reply_header_depth_ = depth;
                } else if (parent_field == kMessageReactionsField &&
                           constructor == kMessageReactions) {
                    reaction_capture_.begin(depth);
                    return;
                }
            } else if (base_constructor_ == ctor::messageService) {
                if (parent_field == field::messageService_action) {
                    action_constructor_ = constructor;
                } else if (parent_field == field::messageService_peer_id) {
                    peer_slot_ = PeerSlot::Peer;
                } else if (parent_field == field::messageService_from_id) {
                    peer_slot_ = PeerSlot::Sender;
                } else if (parent_field == field::messageService_reply_to &&
                           constructor == ctor::messageReplyHeader) {
                    in_reply_header_ = true;
                    reply_header_depth_ = depth;
                } else if (parent_field == kMessageServiceReactionsField &&
                           constructor == kMessageReactions) {
                    reaction_capture_.begin(depth);
                    return;
                }
            }
            if (peer_slot_ != PeerSlot::None) {
                peer_constructor_ = constructor;
            }
            return;
        }
        if (media_constructor_ == ctor::messageMediaPhoto &&
            parent == ctor::messageMediaPhoto &&
            parent_field == kMessageMediaPhotoPhoto &&
            depth == base_depth_ + 2 && constructor == kPhoto) {
            in_photo_ = true;
            photo_depth_ = depth;
            return;
        }
        if (in_photo_ && depth == photo_depth_ + 1 && parent == kPhoto &&
            parent_field == kPhotoSizes &&
            (constructor == kPhotoSize || constructor == kPhotoCachedSize ||
             constructor == kPhotoSizeProgressive)) {
            in_photo_size_ = true;
            photo_size_from_document_ = false;
            photo_size_depth_ = depth;
            photo_size_constructor_ = constructor;
            photo_size_type_.clear();
            photo_size_bytes_.clear();
            photo_size_width_ = 0;
            photo_size_height_ = 0;
            photo_size_size_ = 0;
            return;
        }
        if (parent == ctor::messageMediaDocument &&
            parent_field == field::messageMediaDocument_document &&
            depth == base_depth_ + 2) {
            in_main_document_ = true;
            document_depth_ = depth;
            return;
        }
        if (in_main_document_ && depth == document_depth_ + 1 &&
            parent == kDocument && parent_field == kDocumentThumbs &&
            (constructor == kPhotoSize || constructor == kPhotoCachedSize ||
             constructor == kPhotoSizeProgressive)) {
            in_photo_size_ = true;
            photo_size_from_document_ = true;
            photo_size_depth_ = depth;
            photo_size_constructor_ = constructor;
            photo_size_type_.clear();
            photo_size_bytes_.clear();
            photo_size_width_ = 0;
            photo_size_height_ = 0;
            photo_size_size_ = 0;
            return;
        }
        if (in_main_document_) {
            switch (constructor) {
                case ctor::documentAttributeSticker: sticker_ = true; break;
                case ctor::documentAttributeCustomEmoji: sticker_ = true; break;
                case ctor::documentAttributeAnimated: animated_ = true; break;
                case ctor::documentAttributeVideo: video_ = true; break;
                case ctor::documentAttributeAudio: audio_ = true; break;
                default: break;
            }
        }
    }

    void on_end(std::uint32_t, std::size_t depth) {
        if (!active_) return;
        structured_.on_end(depth);
        entity_capture_.on_end(depth);
        if (reaction_capture_.active()) {
            reaction_capture_.on_end(0, depth);
            if (reaction_capture_.complete()) {
                message_.reactions = reaction_capture_.finish();
            }
            return;
        }
        if (in_reply_header_ && depth == reply_header_depth_) {
            in_reply_header_ = false;
        }
        if (in_photo_size_ && depth == photo_size_depth_) {
            finish_photo_size();
        }
        if (in_photo_ && depth == photo_depth_) {
            in_photo_ = false;
        }
        if (in_main_document_ && depth == document_depth_) {
            in_main_document_ = false;
        }
        if (depth == base_depth_) {
            complete_ = true;
            active_ = false;
        }
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) {
        if (!active_) return;
        structured_.on_integer(constructor, field_index, value);
        entity_capture_.on_integer(constructor, field_index, value);
        if (reaction_capture_.active()) {
            reaction_capture_.on_integer(constructor, field_index, value);
            return;
        }
        if (in_reply_header_ && constructor == ctor::messageReplyHeader &&
            field_index == field::messageReplyHeader_reply_to_msg_id) {
            if (value > 0 &&
                value <= std::numeric_limits<std::int32_t>::max()) {
                message_.reply_to_message_id =
                    static_cast<std::int32_t>(value);
            }
            return;
        }
        if (in_reply_header_ && constructor == ctor::messageReplyHeader &&
            field_index == field::messageReplyHeader_reply_to_top_id) {
            if (value > 0 &&
                value <= std::numeric_limits<std::int32_t>::max()) {
                message_.topic_id = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (peer_slot_ != PeerSlot::None && constructor == peer_constructor_ &&
            field_index == 0) {
            ApiPeerRef& slot = peer_slot_ == PeerSlot::Peer ? message_.peer
                                                             : message_.sender;
            slot.type = peer_type_for(constructor);
            slot.id = value;
            peer_slot_ = PeerSlot::None;
            return;
        }
        if (in_photo_size_ && constructor == photo_size_constructor_) {
            if (field_index == kPhotoSizeWidth) {
                photo_size_width_ = static_cast<std::int32_t>(value);
            } else if (field_index == kPhotoSizeHeight) {
                photo_size_height_ = static_cast<std::int32_t>(value);
            } else if (field_index == kPhotoSizeBytesOrSize) {
                // photoSizeProgressive.sizes is a vector of cumulative byte
                // lengths. The walker reports every element through this
                // field; the largest one is the complete JPEG size.
                photo_size_size_ = std::max(
                    photo_size_size_, static_cast<std::int32_t>(value));
            }
            return;
        }
        if (constructor == ctor::messageMediaPhoto &&
            media_constructor_ == constructor) {
            // Record presence before walking the nested file. A partial
            // fallback must not turn an unread TTL tail into ordinary media.
            if (field_index == 0 && (value & (1 << 2))) media_info_.ttl_seconds = 1;
            if (field_index == 1) media_info_.spoiler = value != 0;
            if (field_index == 4) media_info_.ttl_seconds = std::max<std::int32_t>(1, static_cast<std::int32_t>(value));
            return;
        }
        if (media_constructor_ == ctor::messageMediaDocument &&
            constructor == ctor::messageMediaDocument) {
            // messageMediaDocument repeats these three bits even when a
            // server omits the matching DocumentAttribute. The attribute is
            // still the usual source of duration/waveform, but the media
            // flags are the authoritative fallback for kind classification.
            if (field_index == 0 && (value & (1 << 2))) {
                media_info_.ttl_seconds = 1;
            } else if (field_index == 3) {
                video_flag_ = value != 0;
            } else if (field_index == 4) {
                round_flag_ = value != 0;
            } else if (field_index == 5) {
                voice_flag_ = value != 0;
            } else if (field_index == 2) {
                media_info_.spoiler = value != 0;
            } else if (field_index == 10) {
                media_info_.ttl_seconds = std::max<std::int32_t>(1, static_cast<std::int32_t>(value));
            }
            return;
        }
        if (in_photo_ && constructor == kPhoto) {
            if (field_index == kPhotoId) {
                media_info_.id = value;
            } else if (field_index == kPhotoAccessHash) {
                media_info_.access_hash = value;
            } else if (field_index == kPhotoDcId) {
                media_info_.dc_id = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (constructor == base_constructor_) {
            if (constructor == ctor::message) {
                if (field_index == field::message_flags) {
                    message_.outgoing = (value & 2) != 0;
                    message_.silent = (value & (1 << 13)) != 0;
                    message_.media_unread = (value & (1 << 5)) != 0;
                    message_.pinned = (value & (1 << 24)) != 0;
                    message_.no_forwards = (value & (1 << 26)) != 0;
                    if (value & (1 << 25)) message_.ttl_period = 1;
                } else if (field_index == field::message_id) {
                    message_.id = static_cast<std::int32_t>(value);
                } else if (field_index == field::message_date) {
                    message_.timestamp = static_cast<std::int32_t>(value);
                } else if (field_index == field::message_grouped_id) {
                    message_.grouped_id = value;
                } else if (field_index == field::message_edit_date) {
                    message_.edited = true;
                } else if (field_index == 41) { // message.ttl_period, layer 229
                    message_.ttl_period = std::max<std::int32_t>(1, static_cast<std::int32_t>(value));
                }
            } else if (constructor == ctor::messageService) {
                if (field_index == field::messageService_flags) {
                    message_.outgoing = (value & 2) != 0;
                    message_.silent = (value & (1 << 13)) != 0;
                    message_.media_unread = (value & (1 << 5)) != 0;
                    if (value & (1 << 25)) message_.ttl_period = 1;
                } else if (field_index == field::messageService_id) {
                    message_.id = static_cast<std::int32_t>(value);
                } else if (field_index == field::messageService_date) {
                    message_.timestamp = static_cast<std::int32_t>(value);
                } else if (field_index == 16) { // messageService.ttl_period
                    message_.ttl_period = std::max<std::int32_t>(1, static_cast<std::int32_t>(value));
                }
            } else if (constructor == ctor::messageEmpty &&
                       field_index == field::messageEmpty_id) {
                message_.id = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (in_main_document_) {
            if (constructor == kDocument) {
                if (field_index == kDocumentId) {
                    media_info_.id = value;
                } else if (field_index == kDocumentAccessHash) {
                    media_info_.access_hash = value;
                } else if (field_index == kDocumentSize) {
                    media_info_.size = value;
                } else if (field_index == kDocumentDcId) {
                    media_info_.dc_id = static_cast<std::int32_t>(value);
                }
            } else if (constructor == ctor::documentAttributeAudio &&
                field_index == field::documentAttributeAudio_flags) {
                voice_ = (value & (1 << 10)) != 0;
            } else if (constructor == ctor::documentAttributeAudio &&
                       field_index == field::documentAttributeAudio_duration) {
                duration_ = static_cast<std::int32_t>(value);
            } else if (constructor == ctor::documentAttributeVideo &&
                       field_index == field::documentAttributeVideo_flags) {
                round_ = (value & 1) != 0;
            } else if (constructor == ctor::documentAttributeVideo &&
                       field_index == 5) {
                media_info_.width = static_cast<std::int32_t>(value);
            } else if (constructor == ctor::documentAttributeVideo &&
                       field_index == 6) {
                media_info_.height = static_cast<std::int32_t>(value);
            } else if (constructor == kDocumentAttributeImageSize &&
                       field_index == 0) {
                media_info_.width = static_cast<std::int32_t>(value);
            } else if (constructor == kDocumentAttributeImageSize &&
                       field_index == 1) {
                media_info_.height = static_cast<std::int32_t>(value);
            }
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) {
        if (!active_) return;
        structured_.on_string(constructor, field_index, value);
        entity_capture_.on_string(constructor, field_index, value);
        if (reaction_capture_.active()) {
            reaction_capture_.on_string(constructor, field_index, value);
            return;
        }
        if (in_photo_size_ && constructor == photo_size_constructor_) {
            if (field_index == kPhotoSizeType) {
                photo_size_type_ = value;
            } else if (constructor == kPhotoCachedSize &&
                       field_index == kPhotoSizeBytesOrSize &&
                       value.size() <= kMaxCachedThumbnailBytes) {
                photo_size_bytes_.assign(value.begin(), value.end());
            }
            return;
        }
        if (in_photo_ && constructor == kPhoto) {
            if (field_index == kPhotoFileReference) {
                media_info_.file_reference.assign(value.begin(), value.end());
            }
            return;
        }
        if (constructor == base_constructor_) {
            if (constructor == ctor::message &&
                field_index == field::message_message) {
                body_ = value;
            } else if (constructor == ctor::message &&
                       field_index == field::message_post_author) {
                sender_title_ = value;
            }
            return;
        }
        if (in_main_document_) {
            if (constructor == kDocument && field_index == kDocumentFileReference) {
                media_info_.file_reference.assign(value.begin(), value.end());
            } else if (constructor == kDocument &&
                       field_index == kDocumentMimeType) {
                media_info_.mime_type = value;
            } else if (constructor == ctor::documentAttributeFilename &&
                field_index == field::documentAttributeFilename_file_name) {
                file_name_ = value;
            } else if (constructor == ctor::documentAttributeSticker &&
                       field_index == field::documentAttributeSticker_alt) {
                sticker_alt_ = value;
            } else if (constructor == ctor::documentAttributeCustomEmoji &&
                       field_index == field::documentAttributeCustomEmoji_alt) {
                sticker_alt_ = value;
            } else if (constructor == ctor::documentAttributeAudio &&
                       field_index == field::documentAttributeAudio_title) {
                audio_title_ = value;
            } else if (constructor == ctor::documentAttributeAudio &&
                       field_index == kAudioWaveform) {
                waveform_.assign(value.begin(), value.end());
            }
            return;
        }
        if (constructor == ctor::messageMediaContact &&
            field_index == field::messageMediaContact_first_name) {
            detail_ = value;
        } else if (constructor == ctor::messageMediaInvoice &&
                   field_index == field::messageMediaInvoice_title) {
            detail_ = value;
        } else if (constructor == ctor::messageMediaDice &&
                   field_index == field::messageMediaDice_emoticon) {
            detail_ = value;
        } else if (constructor == ctor::messageActionChatCreate &&
                   field_index == field::messageActionChatCreate_title) {
            detail_ = value;
        }
    }

    void on_double(std::uint32_t c, std::uint16_t f, double v) {
        if (active_) structured_.on_double(c, f, v);
        if (active_ && in_main_document_ && c == ctor::documentAttributeVideo && f == 4) {
            duration_ = std::isfinite(v) && v > 0 &&
                        v <= static_cast<double>(std::numeric_limits<std::int32_t>::max())
                ? static_cast<std::int32_t>(std::ceil(v)) : 0;
        }
    }

    ApiMessage finish(bool partial) const {
        ApiMessage result = message_;
        result.sender_title = sender_title_;
        result.media = message_.service ? service_label() : media_label();
        result.media_info = media_info_;
        result.media_info.kind = media_kind();
        result.media_info.file_name = file_name_;
        result.media_info.sticker_alt = sticker_alt_;
        result.media_info.duration = duration_;
        result.media_info.thumbnail = thumbnail_;
        const bool has_inline_thumbnail = !thumbnail_.empty();
        result.media_info.thumbnail_type =
            has_inline_thumbnail ? thumbnail_type_
                                 : remote_thumbnail_type_;
        result.media_info.thumbnail_width =
            has_inline_thumbnail ? thumbnail_width_
                                 : remote_thumbnail_width_;
        result.media_info.thumbnail_height =
            has_inline_thumbnail ? thumbnail_height_
                                 : remote_thumbnail_height_;
        result.media_info.thumbnail_size =
            has_inline_thumbnail ? thumbnail_size_
                                 : remote_thumbnail_size_;
        result.media_info.waveform = waveform_;
        if (partial && result.media.empty()) {
            result.media = "Unsupported content";
        }
        result.text = body_;
        result.entities = entity_capture_.finish(result.text);
        structured_.apply(result);
        if (partial && result.ttl_period > 0) {
            // Keep identity so an edit can replace/purge an earlier copy, but
            // never retain content whose actual expiration could not be read.
            ApiMessage expired;
            expired.id = result.id;
            expired.peer = result.peer;
            expired.sender = result.sender;
            expired.outgoing = result.outgoing;
            expired.timestamp = 1;
            expired.ttl_period = 1;
            expired.no_forwards = true;
            return expired;
        }
        // Until we implement the server's consume/timer protocol, retaining
        // a self-destructing file as an ordinary SD attachment is unsafe.
        if (result.media_info.ttl_seconds != 0) {
            const auto ttl = result.media_info.ttl_seconds;
            const auto kind = result.media_info.kind;
            const auto id = result.media_info.id;
            result.media_info = {};
            result.media_info.kind = kind;
            result.media_info.id = id;
            result.media_info.ttl_seconds = ttl;
            result.media = "Self-destructing media — open on your phone";
            result.no_forwards = true;
        }
        return result;
    }

private:
    enum class PeerSlot { None, Peer, Sender };

    std::string media_label() const {
        switch (media_constructor_) {
            case 0:
            case ctor::messageMediaEmpty:
            case ctor::messageMediaWebPage:
                return "";
            case ctor::messageMediaPhoto:
                return "Photo";
            case ctor::messageMediaDocument:
                if (sticker_) {
                    return sticker_alt_.empty() ? "Sticker"
                                                : "Sticker " + sticker_alt_;
                }
                if (voice_ || voice_flag_) return "Voice message";
                if (round_ || round_flag_) return "Video message";
                if (animated_) return "GIF";
                if (video_ || video_flag_) return "Video";
                if (audio_) {
                    return audio_title_.empty() ? "Audio"
                                                : "Audio: " + audio_title_;
                }
                return file_name_.empty() ? "File" : "File: " + file_name_;
            case ctor::messageMediaGeo:
            case ctor::messageMediaGeoLive:
                return "Location";
            case ctor::messageMediaVenue:
                return "Venue";
            case ctor::messageMediaContact:
                return detail_.empty() ? "Contact" : "Contact: " + detail_;
            case ctor::messageMediaPoll:
                return "Poll";
            case ctor::messageMediaGame:
                return "Game";
            case ctor::messageMediaInvoice:
                return detail_.empty() ? "Invoice" : "Invoice: " + detail_;
            case ctor::messageMediaDice:
                return detail_.empty() ? "Dice" : detail_;
            case ctor::messageMediaStory:
                return "Story";
            case ctor::messageMediaGiveaway:
            case ctor::messageMediaGiveawayResults:
                return "Giveaway";
            case ctor::messageMediaPaidMedia:
                return "Paid media";
            case ctor::messageMediaUnsupported:
                return "Unsupported media";
            default:
                return "Media";
        }
    }

    std::string service_label() const {
        switch (action_constructor_) {
            case ctor::messageActionPinMessage: return "Pinned a message";
            case ctor::messageActionContactSignUp: return "Joined Telegram";
            case ctor::messageActionPhoneCall: return "Call";
            case ctor::messageActionHistoryClear: return "History cleared";
            case ctor::messageActionChatAddUser: return "Added to the chat";
            case ctor::messageActionChatCreate:
                return detail_.empty() ? "Chat created"
                                       : "Chat created: " + detail_;
            case ctor::messageActionGiftPremium: return "Gift: Telegram Premium";
            case ctor::messageActionSetMessagesTTL:
                return "Auto-delete timer changed";
            default: return "Service message";
        }
    }

    bool active_ = false;
    bool complete_ = false;
    std::uint32_t base_constructor_ = 0;
    std::size_t base_depth_ = 0;
    ApiMessage message_;
    std::string body_;
    std::string sender_title_;
    std::uint32_t media_constructor_ = 0;
    std::uint32_t action_constructor_ = 0;
    PeerSlot peer_slot_ = PeerSlot::None;
    std::uint32_t peer_constructor_ = 0;
    bool in_reply_header_ = false;
    std::size_t reply_header_depth_ = 0;
    bool in_main_document_ = false;
    std::size_t document_depth_ = 0;
    bool sticker_ = false;
    bool voice_ = false;
    bool voice_flag_ = false;
    bool round_ = false;
    bool round_flag_ = false;
    bool video_ = false;
    bool video_flag_ = false;
    bool animated_ = false;
    bool audio_ = false;
    std::string file_name_;
    std::string sticker_alt_;
    std::string audio_title_;
    std::string detail_;
    ApiMedia media_info_;
    bool in_photo_ = false;
    std::size_t photo_depth_ = 0;
    bool in_photo_size_ = false;
    std::size_t photo_size_depth_ = 0;
    std::uint32_t photo_size_constructor_ = 0;
    bool photo_size_from_document_ = false;
    std::string photo_size_type_;
    std::int32_t photo_size_width_ = 0;
    std::int32_t photo_size_height_ = 0;
    std::int32_t photo_size_size_ = 0;
    std::vector<std::uint8_t> photo_size_bytes_;
    std::int64_t best_photo_size_area_ = 0;
    bool best_photo_size_set_ = false;
    bool best_photo_size_fits_ = false;
    std::int64_t best_cached_photo_size_area_ = 0;
    std::int64_t remote_thumbnail_area_ = 0;
    bool remote_thumbnail_set_ = false;
    bool remote_thumbnail_fits_ = false;
    std::string remote_thumbnail_type_;
    std::int32_t remote_thumbnail_width_ = 0;
    std::int32_t remote_thumbnail_height_ = 0;
    std::int32_t remote_thumbnail_size_ = 0;
    std::vector<std::uint8_t> thumbnail_;
    std::string thumbnail_type_;
    std::int32_t thumbnail_width_ = 0;
    std::int32_t thumbnail_height_ = 0;
    std::int32_t thumbnail_size_ = 0;
    std::int32_t duration_ = 0;
    std::vector<std::uint8_t> waveform_;
    StructuredCapture structured_;
    EntityCapture entity_capture_;
    ReactionCapture reaction_capture_;

    ApiMediaKind media_kind() const {
        if (media_constructor_ == ctor::messageMediaPhoto) {
            return ApiMediaKind::Photo;
        }
        if (media_constructor_ != ctor::messageMediaDocument) {
            return ApiMediaKind::None;
        }
        if (sticker_) return ApiMediaKind::Sticker;
        if (voice_ || voice_flag_) return ApiMediaKind::Voice;
        if (round_ || round_flag_) return ApiMediaKind::VideoNote;
        if (animated_) return ApiMediaKind::Gif;
        if (video_ || video_flag_) return ApiMediaKind::Video;
        if (audio_) return ApiMediaKind::Audio;
        return ApiMediaKind::File;
    }

    void finish_photo_size() {
        if (!in_photo_size_) return;
        const std::int64_t area =
            static_cast<std::int64_t>(
                std::max<std::int32_t>(0, photo_size_width_)) *
            static_cast<std::int64_t>(
                std::max<std::int32_t>(0, photo_size_height_));
        const bool downloadable =
            photo_size_constructor_ == kPhotoSize ||
            photo_size_constructor_ == kPhotoSizeProgressive;
        if (downloadable && !photo_size_from_document_ &&
            !photo_size_type_.empty() && area > 0) {
            // A 400x240 client gains nothing from Telegram's original
            // multi-megapixel variant. Prefer the largest size whose axes fit
            // 1280, falling back to the smallest available variant. This
            // bounds stb_image's temporary RGBA allocation on Old 3DS.
            constexpr std::int32_t kDisplayPhotoDimension = 1280;
            const bool fits =
                photo_size_width_ <= kDisplayPhotoDimension &&
                photo_size_height_ <= kDisplayPhotoDimension;
            const bool better =
                !best_photo_size_set_ ||
                (fits && !best_photo_size_fits_) ||
                (fits == best_photo_size_fits_ &&
                 (fits ? area > best_photo_size_area_
                       : area < best_photo_size_area_));
            if (better) {
                best_photo_size_set_ = true;
                best_photo_size_fits_ = fits;
                best_photo_size_area_ = area;
                media_info_.full_size_type = photo_size_type_;
                media_info_.width = photo_size_width_;
                media_info_.height = photo_size_height_;
                if (photo_size_size_ > 0) {
                    media_info_.size = photo_size_size_;
                }
            }
        }
        if (downloadable && !photo_size_type_.empty() && area > 0) {
            // The bubble preview is drawn at roughly 780 physical pixels on a
            // docked 1080p screen, so a 320px variant is visibly soft. Telegram
            // offers no size between its 320px "m" and 800px "x", and the
            // larger one needs the wider thumbnail chunk that controller.cpp
            // takes on this platform for exactly this reason.
#ifdef __SWITCH__
            constexpr std::int32_t kPreviewDimension = 800;
#else
            constexpr std::int32_t kPreviewDimension = 320;
#endif
            const bool fits = photo_size_width_ <= kPreviewDimension &&
                              photo_size_height_ <= kPreviewDimension;
            const bool better =
                !remote_thumbnail_set_ ||
                (fits && !remote_thumbnail_fits_) ||
                (fits == remote_thumbnail_fits_ &&
                 (fits ? area > remote_thumbnail_area_
                       : area < remote_thumbnail_area_));
            if (better) {
                remote_thumbnail_set_ = true;
                remote_thumbnail_fits_ = fits;
                remote_thumbnail_area_ = area;
                remote_thumbnail_type_ = photo_size_type_;
                remote_thumbnail_width_ = photo_size_width_;
                remote_thumbnail_height_ = photo_size_height_;
                remote_thumbnail_size_ = photo_size_size_;
            }
        }
        if (!photo_size_bytes_.empty() &&
            area >= best_cached_photo_size_area_) {
            best_cached_photo_size_area_ = area;
            thumbnail_ = photo_size_bytes_;
            thumbnail_type_ = photo_size_type_;
            thumbnail_width_ = photo_size_width_;
            thumbnail_height_ = photo_size_height_;
            thumbnail_size_ = static_cast<std::int32_t>(photo_size_bytes_.size());
        }
        in_photo_size_ = false;
    }
};

ApiPresence presence_for(std::uint32_t c) {
    switch (c) {
        case ctor::userStatusEmpty: return ApiPresence::Hidden;
        case ctor::userStatusOnline: return ApiPresence::Online;
        case ctor::userStatusOffline: return ApiPresence::Offline;
        case ctor::userStatusRecently: return ApiPresence::Recently;
        case ctor::userStatusLastWeek: return ApiPresence::LastWeek;
        case ctor::userStatusLastMonth: return ApiPresence::LastMonth;
        default: return ApiPresence::Unknown;
    }
}
ApiActivity activity_for(std::uint32_t c) {
    switch (c) {
        case ctor::sendMessageTypingAction: return ApiActivity::Typing;
        case ctor::sendMessageRecordAudioAction: return ApiActivity::RecordVoice;
        case ctor::sendMessageRecordVideoAction:
        case ctor::sendMessageRecordRoundAction: return ApiActivity::RecordVideo;
        case ctor::sendMessageUploadAudioAction: return ApiActivity::UploadVoice;
        case ctor::sendMessageUploadVideoAction:
        case ctor::sendMessageUploadRoundAction: return ApiActivity::UploadVideo;
        case ctor::sendMessageUploadPhotoAction: return ApiActivity::UploadPhoto;
        case ctor::sendMessageUploadDocumentAction: return ApiActivity::UploadFile;
        case ctor::sendMessageChooseStickerAction: return ApiActivity::ChooseSticker;
        case ctor::sendMessageChooseContactAction: return ApiActivity::ChooseContact;
        case ctor::sendMessageGeoLocationAction: return ApiActivity::Location;
        case ctor::sendMessageGamePlayAction: return ApiActivity::Game;
        // Cancel and unrepresented actions clear this actor's previous label.
        default: return ApiActivity::None;
    }
}

class UserCapture {
public:
    void begin(std::uint32_t constructor, std::size_t depth) {
        *this = UserCapture();
        constructor_ = constructor;
        depth_ = depth;
        user_.deleted = constructor == ctor::userEmpty;
    }
    std::size_t depth() const { return depth_; }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) {
        if (constructor == kUserProfilePhoto) {
            user_.photo.known = true;
            if(field_index == 3) user_.photo.id = value;
            else if(field_index == 5) user_.photo.dc_id = static_cast<std::int32_t>(value);
        }
        if ((constructor == ctor::userStatusOnline || constructor == ctor::userStatusOffline) && field_index == 0)
            user_.presence_time = static_cast<std::int32_t>(value);
        if (constructor == ctor::user && constructor_ == ctor::user) {
            if (field_index == field::user_flags) {
                user_.has_access_hash = (value & 1) != 0;
                user_.self = (value & (1 << 10)) != 0;
                user_.contact = (value & (1 << 11)) != 0;
                user_.deleted = (value & (1 << 13)) != 0;
                user_.bot = (value & (1 << 14)) != 0;
                user_.min = (value & (1 << 20)) != 0;
            } else if (field_index == field::user_id) {
                user_.id = value;
            } else if (field_index == field::user_access_hash) {
                user_.access_hash = value;
            }
        } else if (constructor == ctor::userEmpty &&
                   field_index == field::userEmpty_id) {
            user_.id = value;
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) {
        if (constructor == kUserProfilePhoto && field_index == 4 &&
            !value.empty() && value.size() <= ProfilePhoto::kMaxPreviewBytes) {
            user_.photo.preview = std::make_shared<const std::vector<std::uint8_t>>(value.begin(), value.end());
        }
        if (constructor != ctor::user) return;
        if (field_index == field::user_first_name) user_.first_name = value;
        else if (field_index == field::user_last_name) user_.last_name = value;
        else if (field_index == field::user_username) user_.username = value;
        else if (field_index == field::user_phone) user_.phone = value;
    }

    void on_begin(std::uint32_t c) {
        if(c==kUserProfilePhotoEmpty) user_.photo.known=true;
        const auto status = presence_for(c);
        if (status != ApiPresence::Unknown) user_.presence = status;
    }
    ApiUser finish() const {
        ApiUser result=user_;
        if(!result.min) result.photo.known=true;
        if(result.deleted) { result.photo={}; result.photo.known=true; }
        return result;
    }

private:
    std::uint32_t constructor_ = 0;
    std::size_t depth_ = 0;
    ApiUser user_;
};

class ChatCapture {
public:
    void begin(std::uint32_t constructor, std::size_t depth) {
        *this = ChatCapture();
        constructor_ = constructor;
        depth_ = depth;
        chat_.forbidden = constructor == ctor::chatEmpty ||
                          constructor == ctor::chatForbidden ||
                          constructor == ctor::channelForbidden ||
                          constructor == ctor::communityForbidden;
        chat_.peer.type = constructor == ctor::chat ||
                                  constructor == ctor::chatEmpty ||
                                  constructor == ctor::chatForbidden
                              ? ApiPeerType::Chat
                              : ApiPeerType::Channel;
    }

    void on_begin(std::uint32_t c) { if(c==0x37c1011cU) chat_.photo.known=true; }
    std::size_t depth() const { return depth_; }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) {
        if (constructor == kChatPhoto) {
            chat_.photo.known=true;
            if(field_index==2) chat_.photo.id=value;
            else if(field_index==4) chat_.photo.dc_id=static_cast<std::int32_t>(value);
        }
        if (constructor != constructor_) return;
        if (constructor == ctor::chat) {
            if (field_index == field::chat_flags) {
                flags_ = static_cast<std::uint32_t>(value);
            } else if (field_index == field::chat_id) {
                chat_.peer.id = value;
            }
        } else if (constructor == ctor::chatEmpty) {
            if (field_index == field::chatEmpty_id) chat_.peer.id = value;
        } else if (constructor == ctor::chatForbidden) {
            if (field_index == field::chatForbidden_id) chat_.peer.id = value;
        } else if (constructor == ctor::channel) {
            if (field_index == field::channel_flags) {
                flags_ = static_cast<std::uint32_t>(value);
            } else if (field_index == field::channel_flags2) {
                flags2_ = static_cast<std::uint32_t>(value);
            } else if (field_index == field::channel_id) {
                chat_.peer.id = value;
            } else if (field_index == field::channel_access_hash) {
                chat_.access_hash = value;
                chat_.has_access_hash = true;
            }
        } else if (constructor == ctor::channelForbidden) {
            if (field_index == field::channelForbidden_flags) {
                flags_ = static_cast<std::uint32_t>(value);
            } else if (field_index == field::channelForbidden_id) {
                chat_.peer.id = value;
            } else if (field_index == field::channelForbidden_access_hash) {
                chat_.access_hash = value;
                chat_.has_access_hash = true;
            }
        } else if (constructor == ctor::community) {
            if (field_index == field::community_flags) {
                flags_ = static_cast<std::uint32_t>(value);
            } else if (field_index == field::community_flags2) {
                flags2_ = static_cast<std::uint32_t>(value);
            } else if (field_index == field::community_id) {
                chat_.peer.id = value;
            } else if (field_index == field::community_access_hash) {
                chat_.access_hash = value;
                chat_.has_access_hash = true;
            }
        } else if (constructor == ctor::communityForbidden) {
            if (field_index == field::communityForbidden_flags) {
                flags_ = static_cast<std::uint32_t>(value);
            } else if (field_index == field::communityForbidden_id) {
                chat_.peer.id = value;
            } else if (field_index == field::communityForbidden_access_hash) {
                chat_.access_hash = value;
                chat_.has_access_hash = true;
            }
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) {
        if(constructor==kChatPhoto && field_index==3 &&
            !value.empty() && value.size()<=ProfilePhoto::kMaxPreviewBytes) {
            chat_.photo.preview=std::make_shared<const std::vector<std::uint8_t>>(value.begin(),value.end());
        }
        if (constructor == ctor::chat && field_index == field::chat_title) {
            chat_.title = value;
        } else if (constructor == ctor::chatForbidden &&
                   field_index == field::chatForbidden_title) {
            chat_.title = value;
        } else if (constructor == ctor::channel &&
                   field_index == field::channel_title) {
            chat_.title = value;
        } else if (constructor == ctor::channelForbidden &&
                   field_index == field::channelForbidden_title) {
            chat_.title = value;
        } else if (constructor == ctor::community &&
                   field_index == field::community_title) {
            chat_.title = value;
        } else if (constructor == ctor::communityForbidden &&
                   field_index == field::communityForbidden_title) {
            chat_.title = value;
        }
    }

    ApiChat finish() const {
        ApiChat result = chat_;
        result.left = (flags_ & (1U << 2U)) != 0;
        result.deactivated = constructor_ == ctor::chat &&
                             (flags_ & (1U << 5U)) != 0;
        result.min = (constructor_ == ctor::channel ||
                      constructor_ == ctor::community) &&
                     (flags_ & (1U << 12U)) != 0;
        result.broadcast = (constructor_ == ctor::channel ||
                            constructor_ == ctor::channelForbidden) &&
                           (flags_ & (1U << 5U)) != 0;
        result.megagroup = (constructor_ == ctor::channel ||
                            constructor_ == ctor::channelForbidden) &&
                           (flags_ & (1U << 8U)) != 0;
        result.forum = constructor_ == ctor::channel &&
                       (flags_ & (1U << 30U)) != 0;
        const bool creator = (flags_ & 1U) != 0;
        const bool has_admin_rights = (flags_ & (1U << 14U)) != 0;
        const bool broadcast_messages_allowed =
            (flags2_ & (1U << 16U)) != 0;
        if (result.forbidden || result.left || result.deactivated) {
            result.writable = false;
        } else if (constructor_ == ctor::community) {
            result.writable = false;
        } else if (result.broadcast) {
            result.writable = creator || has_admin_rights ||
                              broadcast_messages_allowed;
        } else {
            result.writable = true;
        }
        if(!result.min) result.photo.known=true;
        if(result.forbidden) { result.photo={};result.photo.known=true; }
        return result;
    }

private:
    std::uint32_t constructor_ = 0;
    std::size_t depth_ = 0;
    std::uint32_t flags_ = 0;
    std::uint32_t flags2_ = 0;
    ApiChat chat_;
};

class ChatVectorVisitor : public TlVisitor {
public:
    std::vector<ApiChat> chats;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t, std::uint16_t) override {
        if (depth == 1) capture_.begin(constructor, depth);
        return true;
    }
    void end_object(std::uint32_t, std::size_t depth) override {
        if (depth == 1) chats.push_back(capture_.finish());
    }
    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        capture_.on_integer(constructor, field_index, value);
    }
    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        capture_.on_string(constructor, field_index, value);
    }

private:
    ChatCapture capture_;
};

class NotifySettingsCapture {
public:
    void begin(std::size_t depth) {
        depth_ = depth;
        active_ = true;
        value_ = {};
        value_.known = true;
    }
    bool active() const { return active_; }
    std::size_t depth() const { return depth_; }
    void on_integer(std::uint32_t c, std::uint16_t f, std::int64_t v) {
        if (c != ctor::peerNotifySettings) return;
        if (f == field::peerNotifySettings_flags) value_.has_mute_until = (v & 4) != 0;
        else if (f == field::peerNotifySettings_mute_until) {
            if (v >= 0 && v <= std::numeric_limits<std::int32_t>::max())
                value_.mute_until = static_cast<std::int32_t>(v);
            else value_.known = false;
        }
    }
    ApiNotifySettings finish() { active_ = false; return value_; }
private:
    bool active_ = false;
    std::size_t depth_ = 0;
    ApiNotifySettings value_;
};

class ForumTopicCapture {
public:
    void begin(std::uint32_t constructor, std::size_t depth) {
        *this = ForumTopicCapture();
        constructor_ = constructor;
        depth_ = depth;
    }

    std::size_t depth() const { return depth_; }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) {
        if (constructor != constructor_ || constructor != ctor::forumTopic) {
            return;
        }
        if (field_index == field::forumTopic_flags) {
            flags_ = static_cast<std::uint32_t>(value);
        } else if (field_index == field::forumTopic_id) {
            topic_.id = static_cast<std::int32_t>(value);
        } else if (field_index == field::forumTopic_date) {
            topic_.date = static_cast<std::int32_t>(value);
        } else if (field_index == field::forumTopic_icon_color) {
            topic_.icon_color = static_cast<std::int32_t>(value);
        } else if (field_index == field::forumTopic_icon_emoji_id) {
            topic_.icon_emoji_id = value;
        } else if (field_index == field::forumTopic_top_message) {
            topic_.top_message = static_cast<std::int32_t>(value);
        } else if (field_index == field::forumTopic_read_inbox_max_id) {
            topic_.read_inbox_max_id = static_cast<std::int32_t>(value);
        } else if (field_index == field::forumTopic_read_outbox_max_id) {
            topic_.read_outbox_max_id = static_cast<std::int32_t>(value);
        } else if (field_index == field::forumTopic_unread_count) {
            topic_.unread_count = static_cast<std::int32_t>(value);
        } else if (field_index == field::forumTopic_unread_mentions_count) {
            topic_.unread_mentions_count = static_cast<std::int32_t>(value);
        } else if (field_index == field::forumTopic_unread_reactions_count) {
            topic_.unread_reactions_count = static_cast<std::int32_t>(value);
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) {
        if (constructor == ctor::forumTopic &&
            field_index == field::forumTopic_title) {
            topic_.title = value;
        }
    }

    ApiForumTopic finish() const {
        ApiForumTopic result = topic_;
        result.my = (flags_ & (1U << 1U)) != 0;
        result.closed = (flags_ & (1U << 2U)) != 0;
        result.pinned = (flags_ & (1U << 3U)) != 0;
        result.hidden = (flags_ & (1U << 6U)) != 0;
        return result;
    }

private:
    std::uint32_t constructor_ = 0;
    std::size_t depth_ = 0;
    std::uint32_t flags_ = 0;
    ApiForumTopic topic_;
};

class ForumTopicVectorVisitor : public TlVisitor {
public:
    std::vector<ApiForumTopic> topics;
    bool overflow = false;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t parent_field) override {
        if (depth == 1) { capture_.begin(constructor, depth); settings_ = {}; }
        if (depth == 2 && parent == ctor::forumTopic &&
            parent_field == field::forumTopic_notify_settings && constructor == ctor::peerNotifySettings)
            notify_capture_.begin(depth);
        return true;
    }

    void end_object(std::uint32_t, std::size_t depth) override {
        if (notify_capture_.active()) {
            if (depth == notify_capture_.depth()) settings_ = notify_capture_.finish();
            return;
        }
        if (depth != capture_.depth()) return;
        ++objects_;
        if (objects_ > kMaxForumTopics) {
            overflow = true;
            return;
        }
        ApiForumTopic topic = capture_.finish();
        topic.notify_settings = settings_;
        if (topic.id > 0) topics.push_back(std::move(topic));
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        if (notify_capture_.active()) {
            notify_capture_.on_integer(constructor, field_index, value);
            return;
        }
        capture_.on_integer(constructor, field_index, value);
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        capture_.on_string(constructor, field_index, value);
    }

private:
    ForumTopicCapture capture_;
    NotifySettingsCapture notify_capture_;
    ApiNotifySettings settings_;
    std::size_t objects_ = 0;
};

// One Message walked at depth 0.
class MessageVisitor : public TlVisitor {
public:
    void on_double(std::uint32_t c, std::uint16_t f, double v) override {
        if (capture.active()) capture.on_double(c, f, v);
    }
    MessageCapture capture;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t parent_field) override {
        if (depth == 0) {
            capture.begin_message(constructor, 0);
        } else {
            capture.on_begin(constructor, depth, parent, parent_field);
        }
        return true;
    }
    void end_object(std::uint32_t constructor, std::size_t depth) override {
        capture.on_end(constructor, depth);
    }
    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        capture.on_integer(constructor, field_index, value);
    }
    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        capture.on_string(constructor, field_index, value);
    }
};

class UserVectorVisitor : public TlVisitor {
public:
    std::vector<ApiUser> users;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t, std::uint16_t) override {
        if (depth == 1) capture_.begin(constructor, depth);
        else capture_.on_begin(constructor);
        return true;
    }
    void end_object(std::uint32_t, std::size_t depth) override {
        if (depth == 1) users.push_back(capture_.finish());
    }
    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        capture_.on_integer(constructor, field_index, value);
    }
    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        capture_.on_string(constructor, field_index, value);
    }

private:
    UserCapture capture_;
};

class UpdatesVisitor : public TlVisitor {
public:
    void on_double(std::uint32_t c, std::uint16_t f, double v) override {
        if (capture_.active()) capture_.on_double(c, f, v);
    }
    UpdatesResult result;
    DifferenceResult difference;
    ChannelDifferenceResult channel_difference;
    AffectedMessagesResult affected_messages;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t parent_field) override {
        if (in_user_) { user_.on_begin(constructor); return true; }
        if (in_chat_) { chat_.on_begin(constructor); return true; }
        if (notify_capture_.active()) return true;
        if (capture_.active()) {
            capture_.on_begin(constructor, depth, parent, parent_field);
            return true;
        }
        if (reaction_capture_.active()) {
            reaction_capture_.on_begin(constructor, depth, parent,
                                       parent_field);
            return true;
        }
        if (depth == 0) {
            switch (constructor) {
                case ctor::updateShortMessage:
                    begin_update(constructor, depth, ApiUpdateKind::NewMessage);
                    break;
                case ctor::updateShortChatMessage:
                    begin_update(constructor, depth, ApiUpdateKind::NewMessage);
                    break;
                case ctor::updateShortSentMessage:
                    begin_update(constructor, depth, ApiUpdateKind::NewMessage);
                    current_.message.outgoing = true;
                    result.sent_confirmation = true;
                    break;
                case ctor::updatesTooLong:
                    result.too_long = true;
                    break;
                case ctor::updates_differenceEmpty:
                    difference.kind = DifferenceKind::Empty;
                    break;
                case ctor::updates_difference:
                    difference.kind = DifferenceKind::Complete;
                    break;
                case ctor::updates_differenceSlice:
                    difference.kind = DifferenceKind::Slice;
                    break;
                case ctor::updates_differenceTooLong:
                    difference.kind = DifferenceKind::TooLong;
                    break;
                case ctor::updates_channelDifferenceEmpty:
                    channel_difference.kind = ChannelDifferenceKind::Empty;
                    break;
                case ctor::updates_channelDifference:
                    channel_difference.kind = ChannelDifferenceKind::Complete;
                    break;
                case ctor::updates_channelDifferenceTooLong:
                    channel_difference.kind = ChannelDifferenceKind::TooLong;
                    break;
                default:
                    break;
            }
            return true;
        }
        if (in_update_ && current_.kind == ApiUpdateKind::Draft) {
            if (parent == ctor::draftMessage && parent_field == field::draftMessage_reply_to &&
                constructor != ctor::inputReplyToMessage) current_.draft.supported = false;
            if (parent == ctor::draftMessage && parent_field == field::draftMessage_entities) {
                ApiTextEntityKind kind;
                if(!EntityCapture::kind_for(constructor,kind) || kind==ApiTextEntityKind::MentionName || current_.draft.entities.size()>=64)
                    current_.draft.supported=false;
                else {ApiTextEntity e;e.kind=kind;current_.draft.entities.push_back(e);}
            }
        }
        if (in_update_ && depth == update_depth_ + 1) {
            if (current_.kind == ApiUpdateKind::UserStatus && parent == ctor::updateUserStatus && parent_field == field::updateUserStatus_status)
                current_.presence = presence_for(constructor);
            if (current_.kind == ApiUpdateKind::Typing) {
                const bool action =
                    (parent == ctor::updateUserTyping && parent_field == field::updateUserTyping_action) ||
                    (parent == ctor::updateChatUserTyping && parent_field == field::updateChatUserTyping_action) ||
                    (parent == ctor::updateChannelUserTyping && parent_field == field::updateChannelUserTyping_action);
                if (action) current_.activity = activity_for(constructor);
                const bool actor =
                    (parent == ctor::updateChatUserTyping && parent_field == field::updateChatUserTyping_from_id) ||
                    (parent == ctor::updateChannelUserTyping && parent_field == field::updateChannelUserTyping_from_id);
                if (actor) { awaiting_actor_ = true; actor_constructor_ = constructor; }
            }
        }
        const bool difference_full = parent == ctor::updates_difference;
        const bool difference_slice = parent == ctor::updates_differenceSlice;
        const bool channel_difference_full =
            parent == ctor::updates_channelDifference;
        const bool channel_difference_too_long =
            parent == ctor::updates_channelDifferenceTooLong;
        const bool difference_message =
            (difference_full &&
             parent_field == field::updates_difference_new_messages) ||
            (difference_slice &&
             parent_field == field::updates_differenceSlice_new_messages) ||
            (channel_difference_full &&
             parent_field ==
                 field::updates_channelDifference_new_messages) ||
            (channel_difference_too_long &&
             parent_field ==
                 field::updates_channelDifferenceTooLong_messages);
        if (difference_message) {
            capture_.begin_message(constructor, depth);
            capture_target_difference_ =
                difference_full || difference_slice;
            capture_target_channel_difference_ =
                channel_difference_full || channel_difference_too_long;
            return true;
        }
        const bool update_element =
            (parent == ctor::updateShort && parent_field == field::updateShort_update) ||
            (parent == ctor::updates && parent_field == field::updates_updates) ||
            (parent == ctor::updatesCombined &&
             parent_field == field::updatesCombined_updates) ||
            (difference_full &&
             parent_field == field::updates_difference_other_updates) ||
            (difference_slice &&
             parent_field == field::updates_differenceSlice_other_updates) ||
            (channel_difference_full &&
             parent_field ==
                 field::updates_channelDifference_other_updates);
        if (update_element) {
            if (constructor == ctor::updateLoginToken) {
                result.login_token_changed = true;
            }
            begin_update(constructor, depth, kind_for(constructor));
            return true;
        }
        const bool user_element =
            (parent == ctor::updates && parent_field == field::updates_users) ||
            (parent == ctor::updatesCombined &&
             parent_field == field::updatesCombined_users) ||
            (difference_full &&
             parent_field == field::updates_difference_users) ||
            (difference_slice &&
             parent_field == field::updates_differenceSlice_users) ||
            (channel_difference_full &&
             parent_field == field::updates_channelDifference_users) ||
            (channel_difference_too_long &&
             parent_field ==
                 field::updates_channelDifferenceTooLong_users);
        if (user_element) {
            user_.begin(constructor, depth);
            in_user_ = true;
            return true;
        }
        const bool chat_element =
            (parent == ctor::updates && parent_field == field::updates_chats) ||
            (parent == ctor::updatesCombined &&
             parent_field == field::updatesCombined_chats) ||
            (difference_full &&
             parent_field == field::updates_difference_chats) ||
            (difference_slice &&
             parent_field == field::updates_differenceSlice_chats) ||
            (channel_difference_full &&
             parent_field == field::updates_channelDifference_chats) ||
            (channel_difference_too_long &&
             parent_field ==
                 field::updates_channelDifferenceTooLong_chats);
        if (chat_element) {
            chat_.begin(constructor, depth);
            in_chat_ = true;
            return true;
        }
        if (channel_difference_too_long &&
            parent_field == field::updates_channelDifferenceTooLong_dialog) {
            channel_dialog_constructor_ = constructor;
            channel_dialog_depth_ = depth;
            in_channel_dialog_ = constructor == ctor::dialog;
            awaiting_channel_dialog_peer_ = false;
            return true;
        }
        if (in_channel_dialog_ && depth == channel_dialog_depth_ + 1 &&
            parent == ctor::dialog && parent_field == field::dialog_peer) {
            channel_dialog_peer_constructor_ = constructor;
            awaiting_channel_dialog_peer_ = true;
            return true;
        }
        if (in_update_ &&
            constructor == ctor::folderPeer &&
            depth == update_depth_ + 1 &&
            parent == ctor::updateFolderPeers &&
            parent_field == field::updateFolderPeers_folder_peers) {
            folder_peer_ = {};
            folder_peer_depth_ = depth;
            in_folder_peer_ = true;
            awaiting_folder_peer_ref_ = false;
            return true;
        }
        if (in_folder_peer_ && depth == folder_peer_depth_ + 1 &&
            parent == ctor::folderPeer &&
            parent_field == field::folderPeer_peer) {
            folder_peer_constructor_ = constructor;
            awaiting_folder_peer_ref_ = true;
            return true;
        }
        const bool dialog_pin_peer =
            in_update_ && constructor == ctor::dialogPeer &&
            depth == update_depth_ + 1 &&
            ((parent == ctor::updateDialogPinned &&
              parent_field == field::updateDialogPinned_peer) ||
             (parent == ctor::updatePinnedDialogs &&
              parent_field == field::updatePinnedDialogs_order));
        if (dialog_pin_peer) {
            dialog_peer_ = {};
            dialog_peer_depth_ = depth;
            in_dialog_peer_ = true;
            awaiting_dialog_peer_ref_ = false;
            return true;
        }
        if (in_dialog_peer_ && depth == dialog_peer_depth_ + 1 &&
            parent == ctor::dialogPeer &&
            parent_field == field::dialogPeer_peer) {
            dialog_peer_constructor_ = constructor;
            awaiting_dialog_peer_ref_ = true;
            return true;
        }
        if (in_update_ && depth == update_depth_ + 1 &&
            parent == update_constructor_ &&
            constructor == ctor::messageReplyHeader) {
            const bool short_reply =
                (update_constructor_ == ctor::updateShortMessage &&
                 parent_field == field::updateShortMessage_reply_to) ||
                (update_constructor_ == ctor::updateShortChatMessage &&
                 parent_field == field::updateShortChatMessage_reply_to);
            if (short_reply) {
                in_short_reply_header_ = true;
                short_reply_header_depth_ = depth;
                return true;
            }
        }
        if (in_update_ && depth == update_depth_ + 1 && parent == update_constructor_) {
            if (parent == ctor::updateNotifySettings) {
                if (parent_field == field::updateNotifySettings_notify_settings &&
                    constructor == ctor::peerNotifySettings) notify_capture_.begin(depth);
                else if (parent_field == field::updateNotifySettings_peer) {
                    if (constructor == ctor::notifyPeer) current_.notify_scope = ApiNotifyScope::Peer;
                    else if (constructor == ctor::notifyUsers) current_.notify_scope = ApiNotifyScope::Users;
                    else if (constructor == ctor::notifyChats) current_.notify_scope = ApiNotifyScope::Chats;
                    else if (constructor == ctor::notifyBroadcasts) current_.notify_scope = ApiNotifyScope::Broadcasts;
                    else if (constructor == ctor::notifyForumTopic) current_.notify_scope = ApiNotifyScope::ForumTopic;
                }
                return true;
            }
            if (update_constructor_ == kUpdateMessageReactions &&
                parent_field == kUpdateMessageReactionsReactions &&
                constructor == kMessageReactions) {
                reaction_capture_.begin(depth);
                return true;
            }
            const bool message_field =
                (parent == ctor::updateNewMessage &&
                 parent_field == field::updateNewMessage_message) ||
                (parent == ctor::updateEditMessage &&
                 parent_field == field::updateEditMessage_message) ||
                (parent == ctor::updateNewChannelMessage &&
                 parent_field == field::updateNewChannelMessage_message) ||
                (parent == ctor::updateEditChannelMessage &&
                 parent_field == field::updateEditChannelMessage_message);
            if (message_field) {
                capture_.begin_message(constructor, depth);
                return true;
            }
            const bool peer_field =
                (parent == ctor::updateDraftMessage && parent_field == field::updateDraftMessage_peer) ||
                (parent == ctor::updateReadHistoryInbox &&
                 parent_field == field::updateReadHistoryInbox_peer) ||
                (parent == ctor::updateReadHistoryOutbox &&
                 parent_field == field::updateReadHistoryOutbox_peer) ||
                (parent == ctor::updatePinnedMessages &&
                 parent_field == field::updatePinnedMessages_peer) ||
                (parent == kUpdateMessageReactions &&
                 parent_field == kUpdateMessageReactionsPeer);
            if (peer_field) {
                peer_constructor_ = constructor;
                awaiting_peer_ = true;
            }
        }
        if (in_update_ && update_constructor_ == ctor::updateNotifySettings &&
            depth == update_depth_ + 2 &&
            ((parent == ctor::notifyPeer && parent_field == field::notifyPeer_peer) ||
             (parent == ctor::notifyForumTopic && parent_field == field::notifyForumTopic_peer))) {
            peer_constructor_ = constructor;
            awaiting_peer_ = true;
        }
        return true;
    }

    void end_object(std::uint32_t constructor, std::size_t depth) override {
        if (notify_capture_.active()) {
            if (depth == notify_capture_.depth()) current_.notify_settings = notify_capture_.finish();
            return;
        }
        if (capture_.active()) {
            capture_.on_end(constructor, depth);
            if (capture_.complete()) {
                if (capture_target_difference_) {
                    if (capture_.constructor() != ctor::messageEmpty &&
                        capture_.has_identity()) {
                        difference.new_messages.push_back(
                            capture_.finish(false));
                    }
                    capture_target_difference_ = false;
                } else if (capture_target_channel_difference_) {
                    if (capture_.constructor() != ctor::messageEmpty &&
                        capture_.has_identity()) {
                        channel_difference.new_messages.push_back(
                            capture_.finish(false));
                    }
                    capture_target_channel_difference_ = false;
                } else {
                    current_.message = capture_.finish(false);
                }
            }
            return;
        }
        if (reaction_capture_.active()) {
            reaction_capture_.on_end(constructor, depth);
            if (reaction_capture_.complete()) {
                current_.reactions = reaction_capture_.finish();
            }
            return;
        }
        if (in_user_ && depth == user_.depth()) {
            result.users.push_back(user_.finish());
            in_user_ = false;
            return;
        }
        if (in_chat_ && depth == chat_.depth()) {
            result.chats.push_back(chat_.finish());
            in_chat_ = false;
            return;
        }
        if (in_channel_dialog_ && depth == channel_dialog_depth_) {
            in_channel_dialog_ = false;
            return;
        }
        if (in_folder_peer_ && depth == folder_peer_depth_) {
            current_.folder_peers.push_back(folder_peer_);
            folder_peer_ = {};
            in_folder_peer_ = false;
            awaiting_folder_peer_ref_ = false;
            return;
        }
        if (in_dialog_peer_ && depth == dialog_peer_depth_) {
            if (dialog_peer_.type != ApiPeerType::None && dialog_peer_.id != 0) {
                if (update_constructor_ == ctor::updateDialogPinned) {
                    current_.peer = dialog_peer_;
                } else if (update_constructor_ == ctor::updatePinnedDialogs) {
                    current_.dialog_order.push_back(dialog_peer_);
                }
            }
            dialog_peer_ = {};
            in_dialog_peer_ = false;
            awaiting_dialog_peer_ref_ = false;
            return;
        }
        if (in_short_reply_header_ && depth == short_reply_header_depth_) {
            in_short_reply_header_ = false;
            return;
        }
        if (in_update_ && depth == update_depth_) {
            finish_update();
        }
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        if (notify_capture_.active()) {
            notify_capture_.on_integer(constructor, field_index, value);
            return;
        }
        if (in_update_ && update_constructor_ == ctor::updateNotifySettings &&
            constructor == ctor::notifyForumTopic && field_index == field::notifyForumTopic_top_msg_id) {
            if (value > 0) current_.topic_id = static_cast<std::int32_t>(value);
            return;
        }
        if (capture_.active()) {
            capture_.on_integer(constructor, field_index, value);
            return;
        }
        if (reaction_capture_.active()) {
            reaction_capture_.on_integer(constructor, field_index, value);
            return;
        }
        if (in_user_) {
            user_.on_integer(constructor, field_index, value);
            return;
        }
        if (in_chat_) {
            chat_.on_integer(constructor, field_index, value);
            return;
        }
        if (in_update_ && current_.kind == ApiUpdateKind::Draft) {
            auto& d = current_.draft;
            if (constructor == ctor::updateDraftMessage) {
                if (field_index == field::updateDraftMessage_flags && (value & ~1LL)) {d.supported = false; d.separate_scope = true;}
                if (field_index == field::updateDraftMessage_top_msg_id) current_.topic_id = static_cast<std::int32_t>(value);
            }
            if (constructor == ctor::draftMessage) {
                if (field_index == field::draftMessage_flags) {
                    d.no_webpage = (value & 2) != 0;
                    if (value & ~((1LL<<1)|(1LL<<3)|(1LL<<4))) d.supported = false;
                }
                if (field_index == field::draftMessage_date) d.date = static_cast<std::int32_t>(value);
            }
            if (constructor == ctor::draftMessageEmpty && field_index == field::draftMessageEmpty_date)
                d.date = static_cast<std::int32_t>(value);
            if (constructor == ctor::inputReplyToMessage) {
                if (field_index == field::inputReplyToMessage_flags && (value & ~1LL)) d.supported = false;
                if (field_index == field::inputReplyToMessage_reply_to_msg_id) d.reply_to_message_id = static_cast<std::int32_t>(value);
            }
            ApiTextEntityKind kind;
            if(EntityCapture::kind_for(constructor,kind)&&!d.entities.empty()&&d.entities.back().kind==kind) {
                auto& e=d.entities.back();const bool quote=kind==ApiTextEntityKind::Blockquote;
                if(quote&&field_index==0)e.collapsed=(value&1)!=0;
                if(field_index==(quote?2:0))e.offset=static_cast<std::int32_t>(value);
                if(field_index==(quote?3:1))e.length=static_cast<std::int32_t>(value);
                if(kind==ApiTextEntityKind::CustomEmoji&&field_index==2)e.related_id=value;
            }
        }
        if (in_update_ && current_.kind == ApiUpdateKind::UserStatus) {
            if (constructor == ctor::updateUserStatus && field_index == field::updateUserStatus_user_id)
                current_.peer = {ApiPeerType::User, value};
            if ((constructor == ctor::userStatusOnline || constructor == ctor::userStatusOffline) && field_index == 0)
                current_.presence_time = static_cast<std::int32_t>(value);
        }
        if (in_update_ && current_.kind == ApiUpdateKind::Typing) {
            if (constructor == ctor::updateUserTyping && field_index == field::updateUserTyping_user_id) {
                current_.peer = {ApiPeerType::User, value}; current_.actor = current_.peer;
            }
            if (constructor == ctor::updateChatUserTyping && field_index == field::updateChatUserTyping_chat_id)
                current_.peer = {ApiPeerType::Chat, value};
            if (constructor == ctor::updateChannelUserTyping && field_index == field::updateChannelUserTyping_channel_id)
                current_.peer = {ApiPeerType::Channel, value};
            if ((constructor == ctor::updateUserTyping && field_index == field::updateUserTyping_top_msg_id) ||
                (constructor == ctor::updateChannelUserTyping && field_index == field::updateChannelUserTyping_top_msg_id))
                current_.topic_id = static_cast<std::int32_t>(value);
            if (awaiting_actor_ && constructor == actor_constructor_ && field_index == 0) {
                current_.actor = {peer_type_for(constructor), value}; awaiting_actor_ = false;
            }
        }
        if (in_short_reply_header_ && constructor == ctor::messageReplyHeader &&
            field_index == field::messageReplyHeader_reply_to_msg_id) {
            if (value > 0 &&
                value <= std::numeric_limits<std::int32_t>::max()) {
                current_.message.reply_to_message_id =
                    static_cast<std::int32_t>(value);
            }
            return;
        }
        if (in_short_reply_header_ && constructor == ctor::messageReplyHeader &&
            field_index == field::messageReplyHeader_reply_to_top_id) {
            if (value > 0 &&
                value <= std::numeric_limits<std::int32_t>::max()) {
                current_.message.topic_id = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (awaiting_folder_peer_ref_ &&
            constructor == folder_peer_constructor_ && field_index == 0) {
            folder_peer_.peer.type = peer_type_for(constructor);
            folder_peer_.peer.id = value;
            awaiting_folder_peer_ref_ = false;
            return;
        }
        if (in_folder_peer_ && constructor == ctor::folderPeer &&
            field_index == field::folderPeer_folder_id) {
            folder_peer_.folder_id = static_cast<std::int32_t>(value);
            return;
        }
        if (awaiting_dialog_peer_ref_ &&
            constructor == dialog_peer_constructor_ && field_index == 0) {
            dialog_peer_.type = peer_type_for(constructor);
            dialog_peer_.id = value;
            awaiting_dialog_peer_ref_ = false;
            return;
        }
        if (awaiting_peer_ && constructor == peer_constructor_ && field_index == 0) {
            current_.peer.type = peer_type_for(constructor);
            current_.peer.id = value;
            awaiting_peer_ = false;
            return;
        }
        if (awaiting_channel_dialog_peer_ &&
            constructor == channel_dialog_peer_constructor_ &&
            field_index == 0) {
            channel_difference.dialog_peer.type = peer_type_for(constructor);
            channel_difference.dialog_peer.id = value;
            awaiting_channel_dialog_peer_ = false;
            return;
        }
        if (constructor == ctor::updates) {
            if (field_index == field::updates_date) result.date = static_cast<std::int32_t>(value);
            else if (field_index == field::updates_seq) result.seq = static_cast<std::int32_t>(value);
            return;
        }
        if (constructor == ctor::updatesCombined) {
            if (field_index == field::updatesCombined_date) result.date = static_cast<std::int32_t>(value);
            else if (field_index == field::updatesCombined_seq_start) result.seq_start = static_cast<std::int32_t>(value);
            else if (field_index == field::updatesCombined_seq) result.seq = static_cast<std::int32_t>(value);
            return;
        }
        if (constructor == ctor::updateShort && field_index == field::updateShort_date) {
            result.date = static_cast<std::int32_t>(value);
            return;
        }
        if (constructor == ctor::updates_differenceEmpty) {
            if (field_index == field::updates_differenceEmpty_date) {
                difference.date = static_cast<std::int32_t>(value);
            } else if (field_index == field::updates_differenceEmpty_seq) {
                difference.seq = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (constructor == ctor::updates_differenceTooLong &&
            field_index == field::updates_differenceTooLong_pts) {
            difference.too_long_pts = static_cast<std::int32_t>(value);
            return;
        }
        if (constructor == ctor::updates_state) {
            if (field_index == field::updates_state_pts) {
                difference.state.pts = static_cast<std::int32_t>(value);
            } else if (field_index == field::updates_state_qts) {
                difference.state.qts = static_cast<std::int32_t>(value);
            } else if (field_index == field::updates_state_date) {
                difference.state.date = static_cast<std::int32_t>(value);
            } else if (field_index == field::updates_state_seq) {
                difference.state.seq = static_cast<std::int32_t>(value);
            } else if (field_index == field::updates_state_unread_count) {
                difference.state.unread_count = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (constructor == ctor::messages_affectedMessages) {
            if (field_index == field::messages_affectedMessages_pts) {
                affected_messages.pts = static_cast<std::int32_t>(value);
            } else if (field_index ==
                       field::messages_affectedMessages_pts_count) {
                affected_messages.pts_count =
                    static_cast<std::int32_t>(value);
            }
            return;
        }
        if (constructor == ctor::updates_channelDifferenceEmpty) {
            if (field_index == field::updates_channelDifferenceEmpty_flags) {
                channel_difference.final = (value & 1) != 0;
            } else if (field_index ==
                       field::updates_channelDifferenceEmpty_pts) {
                channel_difference.pts = static_cast<std::int32_t>(value);
            } else if (field_index ==
                       field::updates_channelDifferenceEmpty_timeout) {
                channel_difference.timeout = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (constructor == ctor::updates_channelDifference) {
            if (field_index == field::updates_channelDifference_flags) {
                channel_difference.final = (value & 1) != 0;
            } else if (field_index == field::updates_channelDifference_pts) {
                channel_difference.pts = static_cast<std::int32_t>(value);
            } else if (field_index ==
                       field::updates_channelDifference_timeout) {
                channel_difference.timeout = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (constructor == ctor::updates_channelDifferenceTooLong) {
            if (field_index ==
                field::updates_channelDifferenceTooLong_flags) {
                channel_difference.final = (value & 1) != 0;
            } else if (field_index ==
                       field::updates_channelDifferenceTooLong_timeout) {
                channel_difference.timeout = static_cast<std::int32_t>(value);
            }
            return;
        }
        if (in_channel_dialog_ && constructor == ctor::dialog) {
            if (field_index == field::dialog_top_message) {
                channel_difference.dialog_top_message =
                    static_cast<std::int32_t>(value);
            } else if (field_index == field::dialog_pts) {
                channel_difference.dialog_pts =
                    static_cast<std::int32_t>(value);
            } else if (field_index == field::dialog_read_inbox_max_id) {
                channel_difference.dialog_read_inbox_max_id =
                    static_cast<std::int32_t>(value);
            } else if (field_index == field::dialog_read_outbox_max_id) {
                channel_difference.dialog_read_outbox_max_id =
                    static_cast<std::int32_t>(value);
            } else if (field_index == field::dialog_unread_count) {
                channel_difference.dialog_unread_count =
                    static_cast<std::int32_t>(value);
            }
            return;
        }
        if (!in_update_ || constructor != update_constructor_) return;
        switch (constructor) {
            case ctor::updateReadChannelDiscussionInbox:
            case ctor::updateReadChannelDiscussionOutbox: {
                const bool inbox = constructor == ctor::updateReadChannelDiscussionInbox;
                const auto channel_field = inbox ? field::updateReadChannelDiscussionInbox_channel_id : field::updateReadChannelDiscussionOutbox_channel_id;
                const auto topic_field = inbox ? field::updateReadChannelDiscussionInbox_top_msg_id : field::updateReadChannelDiscussionOutbox_top_msg_id;
                const auto max_field = inbox ? field::updateReadChannelDiscussionInbox_read_max_id : field::updateReadChannelDiscussionOutbox_read_max_id;
                if (field_index == channel_field && value > 0) {
                    current_.channel_id = value;
                    current_.peer = {ApiPeerType::Channel, value};
                } else if (field_index == topic_field && value > 0) current_.topic_id = static_cast<std::int32_t>(value);
                else if (field_index == max_field && value > 0) current_.max_id = static_cast<std::int32_t>(value);
                break;
            }
            case ctor::updateMessageID:
                if (field_index == field::updateMessageID_id) {
                    current_.message_id = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateMessageID_random_id) {
                    current_.random_id = value;
                }
                break;
            case ctor::updateShortMessage:
                if (field_index == field::updateShortMessage_flags) {
                    current_.message.outgoing = (value & 2) != 0;
                    current_.message.silent = (value & (1 << 13)) != 0;
                    current_.message.media_unread =
                        (value & (1 << 5)) != 0;
                } else if (field_index == field::updateShortMessage_id) {
                    current_.message.id = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateShortMessage_user_id) {
                    short_user_id_ = value;
                } else if (field_index == field::updateShortMessage_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateShortMessage_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateShortMessage_date) {
                    current_.message.timestamp = static_cast<std::int32_t>(value);
                } else if (field_index == 15) { // updateShortMessage.ttl_period
                    current_.message.ttl_period = std::max<std::int32_t>(1, static_cast<std::int32_t>(value));
                }
                break;
            case ctor::updateShortChatMessage:
                if (field_index == field::updateShortChatMessage_flags) {
                    current_.message.outgoing = (value & 2) != 0;
                    current_.message.silent = (value & (1 << 13)) != 0;
                    current_.message.media_unread =
                        (value & (1 << 5)) != 0;
                } else if (field_index == field::updateShortChatMessage_id) {
                    current_.message.id = static_cast<std::int32_t>(value);
                } else if (field_index ==
                           field::updateShortChatMessage_from_id) {
                    short_sender_id_ = value;
                } else if (field_index ==
                           field::updateShortChatMessage_chat_id) {
                    short_chat_id_ = value;
                } else if (field_index ==
                           field::updateShortChatMessage_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index ==
                           field::updateShortChatMessage_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                } else if (field_index ==
                           field::updateShortChatMessage_date) {
                    current_.message.timestamp =
                        static_cast<std::int32_t>(value);
                } else if (field_index == 16) { // updateShortChatMessage.ttl_period
                    current_.message.ttl_period = std::max<std::int32_t>(1, static_cast<std::int32_t>(value));
                }
                break;
            case ctor::updateShortSentMessage:
                if (field_index == field::updateShortSentMessage_id) {
                    current_.message.id = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateShortSentMessage_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateShortSentMessage_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateShortSentMessage_date) {
                    current_.message.timestamp = static_cast<std::int32_t>(value);
                } else if (field_index == 8) { // updateShortSentMessage.ttl_period
                    current_.message.ttl_period = std::max<std::int32_t>(1, static_cast<std::int32_t>(value));
                }
                break;
            case ctor::updateNewMessage:
            case ctor::updateNewChannelMessage:
                if (field_index == field::updateNewMessage_pts) current_.pts = static_cast<std::int32_t>(value);
                else if (field_index == field::updateNewMessage_pts_count) current_.pts_count = static_cast<std::int32_t>(value);
                break;
            case ctor::updateEditMessage:
            case ctor::updateEditChannelMessage:
                if (field_index == field::updateEditMessage_pts) current_.pts = static_cast<std::int32_t>(value);
                else if (field_index == field::updateEditMessage_pts_count) current_.pts_count = static_cast<std::int32_t>(value);
                break;
            case ctor::updateDeleteMessages:
                if (field_index == field::updateDeleteMessages_messages) {
                    current_.message_ids.push_back(static_cast<std::int32_t>(value));
                } else if (field_index == field::updateDeleteMessages_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateDeleteMessages_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateChannelTooLong:
                if (field_index == field::updateChannelTooLong_channel_id) {
                    current_.channel_id = value;
                } else if (field_index == field::updateChannelTooLong_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateDeleteChannelMessages:
                if (field_index ==
                    field::updateDeleteChannelMessages_channel_id) {
                    current_.channel_id = value;
                    current_.peer = {ApiPeerType::Channel, value};
                } else if (field_index ==
                           field::updateDeleteChannelMessages_messages) {
                    current_.message_ids.push_back(
                        static_cast<std::int32_t>(value));
                } else if (field_index ==
                           field::updateDeleteChannelMessages_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index ==
                           field::updateDeleteChannelMessages_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateReadChannelInbox:
                if (field_index == field::updateReadChannelInbox_channel_id) {
                    current_.channel_id = value;
                    current_.peer = {ApiPeerType::Channel, value};
                } else if (field_index ==
                           field::updateReadChannelInbox_max_id) {
                    current_.max_id = static_cast<std::int32_t>(value);
                } else if (field_index ==
                           field::updateReadChannelInbox_still_unread_count) {
                    current_.still_unread_count =
                        static_cast<std::int32_t>(value);
                } else if (field_index == field::updateReadChannelInbox_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateReadChannelOutbox:
                if (field_index ==
                    field::updateReadChannelOutbox_channel_id) {
                    current_.channel_id = value;
                    current_.peer = {ApiPeerType::Channel, value};
                } else if (field_index ==
                           field::updateReadChannelOutbox_max_id) {
                    current_.max_id = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateChannelWebPage:
                if (field_index == field::updateChannelWebPage_channel_id) {
                    current_.channel_id = value;
                    current_.peer = {ApiPeerType::Channel, value};
                } else if (field_index == field::updateChannelWebPage_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index ==
                           field::updateChannelWebPage_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateChannelReadMessagesContents:
                if (field_index ==
                    field::updateChannelReadMessagesContents_channel_id) {
                    current_.channel_id = value;
                    current_.peer = {ApiPeerType::Channel, value};
                } else if (field_index ==
                           field::updateChannelReadMessagesContents_messages) {
                    current_.message_ids.push_back(
                        static_cast<std::int32_t>(value));
                }
                break;
            case ctor::updateChannelAvailableMessages:
                if (field_index ==
                    field::updateChannelAvailableMessages_channel_id) {
                    current_.channel_id = value;
                    current_.peer = {ApiPeerType::Channel, value};
                } else if (field_index ==
                           field::updateChannelAvailableMessages_available_min_id) {
                    current_.available_min_id =
                        static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updatePinnedChannelMessages:
                if (field_index ==
                    field::updatePinnedChannelMessages_flags) {
                    current_.pinned = (value & 1) != 0;
                } else if (field_index ==
                    field::updatePinnedChannelMessages_channel_id) {
                    current_.channel_id = value;
                    current_.peer = {ApiPeerType::Channel, value};
                } else if (field_index ==
                           field::updatePinnedChannelMessages_messages) {
                    current_.message_ids.push_back(
                        static_cast<std::int32_t>(value));
                } else if (field_index ==
                           field::updatePinnedChannelMessages_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index ==
                           field::updatePinnedChannelMessages_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateReadHistoryInbox:
                if (field_index == field::updateReadHistoryInbox_max_id) current_.max_id = static_cast<std::int32_t>(value);
                else if (field_index == field::updateReadHistoryInbox_still_unread_count) current_.still_unread_count = static_cast<std::int32_t>(value);
                else if (field_index == field::updateReadHistoryInbox_pts) current_.pts = static_cast<std::int32_t>(value);
                else if (field_index == field::updateReadHistoryInbox_pts_count) current_.pts_count = static_cast<std::int32_t>(value);
                break;
            case ctor::updateReadHistoryOutbox:
                if (field_index == field::updateReadHistoryOutbox_max_id) current_.max_id = static_cast<std::int32_t>(value);
                else if (field_index == field::updateReadHistoryOutbox_pts) current_.pts = static_cast<std::int32_t>(value);
                else if (field_index == field::updateReadHistoryOutbox_pts_count) current_.pts_count = static_cast<std::int32_t>(value);
                break;
            case ctor::updateWebPage:
                if (field_index == field::updateWebPage_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateWebPage_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateReadMessagesContents:
                if (field_index ==
                    field::updateReadMessagesContents_messages) {
                    current_.message_ids.push_back(
                        static_cast<std::int32_t>(value));
                } else if (field_index ==
                           field::updateReadMessagesContents_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index ==
                           field::updateReadMessagesContents_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateFolderPeers:
                if (field_index == field::updateFolderPeers_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index == field::updateFolderPeers_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updateDialogPinned:
                if (field_index == field::updateDialogPinned_flags) {
                    current_.pinned = (value & 1) != 0;
                } else if (field_index ==
                           field::updateDialogPinned_folder_id) {
                    current_.folder_id = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updatePinnedDialogs:
                if (field_index == field::updatePinnedDialogs_flags) {
                    current_.has_dialog_order = (value & 1) != 0;
                } else if (field_index ==
                           field::updatePinnedDialogs_folder_id) {
                    current_.folder_id = static_cast<std::int32_t>(value);
                }
                break;
            case ctor::updatePinnedMessages:
                if (field_index == field::updatePinnedMessages_flags) {
                    current_.pinned = (value & 1) != 0;
                } else if (field_index ==
                           field::updatePinnedMessages_messages) {
                    current_.message_ids.push_back(
                        static_cast<std::int32_t>(value));
                } else if (field_index == field::updatePinnedMessages_pts) {
                    current_.pts = static_cast<std::int32_t>(value);
                } else if (field_index ==
                           field::updatePinnedMessages_pts_count) {
                    current_.pts_count = static_cast<std::int32_t>(value);
                }
                break;
            case kUpdateMessageReactions:
                if (field_index == kUpdateMessageReactionsMessageId) {
                    current_.message_id = static_cast<std::int32_t>(value);
                }
                break;
            default:
                break;
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        if(in_update_&&current_.kind==ApiUpdateKind::Draft&&field_index==2 &&
           (constructor==kMessageEntityTextUrl||constructor==kMessageEntityPre)&&!current_.draft.entities.empty()) {
            if(value.size()>4096)current_.draft.supported=false;
            else current_.draft.entities.back().data=value;
        }
        if (in_update_ && current_.kind == ApiUpdateKind::Draft &&
            constructor == ctor::draftMessage && field_index == field::draftMessage_message) {
            current_.draft.text = value; return;
        }
        if (capture_.active()) {
            capture_.on_string(constructor, field_index, value);
            return;
        }
        if (reaction_capture_.active()) {
            reaction_capture_.on_string(constructor, field_index, value);
            return;
        }
        if (in_user_) {
            user_.on_string(constructor, field_index, value);
            return;
        }
        if (in_chat_) {
            chat_.on_string(constructor, field_index, value);
            return;
        }
        if (in_update_) {
            if (constructor == ctor::updateShortMessage &&
                field_index == field::updateShortMessage_message) {
                current_.message.text = value;
            } else if (constructor == ctor::updateShortChatMessage &&
                       field_index ==
                           field::updateShortChatMessage_message) {
                current_.message.text = value;
            }
        }
    }

private:
    static ApiUpdateKind kind_for(std::uint32_t constructor) {
        switch (constructor) {
            case ctor::updatePhoneCall: return ApiUpdateKind::PhoneCall;
            case ctor::updatePhoneCallSignalingData: return ApiUpdateKind::PhoneSignaling;
            case ctor::updateDraftMessage: return ApiUpdateKind::Draft;
            case ctor::updateUserStatus: return ApiUpdateKind::UserStatus;
            case ctor::updateUserTyping:
            case ctor::updateChatUserTyping:
            case ctor::updateChannelUserTyping: return ApiUpdateKind::Typing;
            case ctor::updateNewMessage: return ApiUpdateKind::NewMessage;
            case ctor::updateNewChannelMessage: return ApiUpdateKind::NewMessage;
            case ctor::updateMessageID: return ApiUpdateKind::MessageId;
            case ctor::updateEditMessage: return ApiUpdateKind::EditMessage;
            case ctor::updateEditChannelMessage: return ApiUpdateKind::EditMessage;
            case ctor::updateDeleteMessages: return ApiUpdateKind::DeleteMessages;
            case ctor::updateDeleteChannelMessages:
                return ApiUpdateKind::DeleteMessages;
            case ctor::updateReadHistoryInbox: return ApiUpdateKind::ReadInbox;
            case ctor::updateReadHistoryOutbox: return ApiUpdateKind::ReadOutbox;
            case ctor::updateReadChannelInbox: return ApiUpdateKind::ReadInbox;
            case ctor::updateReadChannelOutbox: return ApiUpdateKind::ReadOutbox;
            case ctor::updateReadChannelDiscussionInbox: return ApiUpdateKind::ReadDiscussionInbox;
            case ctor::updateReadChannelDiscussionOutbox: return ApiUpdateKind::ReadDiscussionOutbox;
            case ctor::updateNotifySettings: return ApiUpdateKind::NotifySettings;
            case ctor::updateReadMessagesContents:
            case ctor::updateChannelReadMessagesContents:
                return ApiUpdateKind::ReadMessageContents;
            case ctor::updatePinnedMessages:
            case ctor::updatePinnedChannelMessages:
                return ApiUpdateKind::PinnedMessages;
            case ctor::updateFolderPeers:
                return ApiUpdateKind::FolderPeers;
            case ctor::updateDialogPinned:
                return ApiUpdateKind::DialogPinned;
            case ctor::updatePinnedDialogs:
                return ApiUpdateKind::PinnedDialogs;
            case ctor::updateWebPage:
            case ctor::updateChannelWebPage:
                return ApiUpdateKind::WebPage;
            case ctor::updateChannelAvailableMessages:
                return ApiUpdateKind::ChannelAvailableMessages;
            case ctor::updateChannelTooLong:
                return ApiUpdateKind::ChannelTooLong;
            case kUpdateMessageReactions:
                return ApiUpdateKind::MessageReactions;
            default: return ApiUpdateKind::Other;
        }
    }

    void begin_update(std::uint32_t constructor, std::size_t depth,
                      ApiUpdateKind kind) {
        current_ = ApiUpdate{};
        awaiting_actor_ = false;
        current_.kind = kind;
        in_update_ = true;
        update_depth_ = depth;
        update_constructor_ = constructor;
        current_.channel_scoped =
            constructor == ctor::updateNewChannelMessage ||
            constructor == ctor::updateEditChannelMessage ||
            constructor == ctor::updateChannelTooLong ||
            constructor == ctor::updateReadChannelInbox ||
            constructor == ctor::updateReadChannelOutbox ||
            constructor == ctor::updateReadChannelDiscussionInbox ||
            constructor == ctor::updateReadChannelDiscussionOutbox ||
            constructor == ctor::updateDeleteChannelMessages ||
            constructor == ctor::updateChannelWebPage ||
            constructor == ctor::updateChannelReadMessagesContents ||
            constructor == ctor::updatePinnedChannelMessages ||
            constructor == ctor::updateChannelAvailableMessages;
        if (kind == ApiUpdateKind::Other) result.has_unhandled = true;
        short_user_id_ = 0;
        short_sender_id_ = 0;
        short_chat_id_ = 0;
        in_short_reply_header_ = false;
        short_reply_header_depth_ = 0;
        awaiting_peer_ = false;
        reaction_capture_ = ReactionCapture{};
        folder_peer_ = {};
        in_folder_peer_ = false;
        awaiting_folder_peer_ref_ = false;
        dialog_peer_ = {};
        in_dialog_peer_ = false;
        awaiting_dialog_peer_ref_ = false;
    }

    void finish_update() {
        if (current_.kind == ApiUpdateKind::NotifySettings &&
            current_.notify_scope == ApiNotifyScope::Unsupported) result.has_unhandled = true;
        if (update_constructor_ == ctor::updateShortMessage) {
            // A short update names the other person only; the sender is the
            // account itself when the message is outgoing.
            current_.message.peer = {ApiPeerType::User, short_user_id_};
            if (!current_.message.outgoing) {
                current_.message.sender = current_.message.peer;
            }
        } else if (update_constructor_ == ctor::updateShortChatMessage) {
            current_.message.peer = {ApiPeerType::Chat, short_chat_id_};
            current_.message.sender = {ApiPeerType::User, short_sender_id_};
        }
        if ((update_constructor_ == ctor::updateNewChannelMessage ||
             update_constructor_ == ctor::updateEditChannelMessage) &&
            current_.message.peer.type == ApiPeerType::Channel) {
            current_.channel_id = current_.message.peer.id;
            current_.peer = current_.message.peer;
        }
        result.updates.push_back(std::move(current_));
        current_ = ApiUpdate{};
        in_update_ = false;
    }

    bool awaiting_actor_ = false;
    std::uint32_t actor_constructor_ = 0;
    MessageCapture capture_;
    NotifySettingsCapture notify_capture_;
    ReactionCapture reaction_capture_;
    UserCapture user_;
    ChatCapture chat_;
    ApiUpdate current_;
    bool in_update_ = false;
    std::size_t update_depth_ = 0;
    std::uint32_t update_constructor_ = 0;
    std::int64_t short_user_id_ = 0;
    std::int64_t short_sender_id_ = 0;
    std::int64_t short_chat_id_ = 0;
    bool in_short_reply_header_ = false;
    std::size_t short_reply_header_depth_ = 0;
    bool in_user_ = false;
    bool in_chat_ = false;
    bool awaiting_peer_ = false;
    std::uint32_t peer_constructor_ = 0;
    ApiFolderPeer folder_peer_;
    bool in_folder_peer_ = false;
    std::size_t folder_peer_depth_ = 0;
    bool awaiting_folder_peer_ref_ = false;
    std::uint32_t folder_peer_constructor_ = 0;
    ApiPeerRef dialog_peer_;
    bool in_dialog_peer_ = false;
    std::size_t dialog_peer_depth_ = 0;
    bool awaiting_dialog_peer_ref_ = false;
    std::uint32_t dialog_peer_constructor_ = 0;
    bool capture_target_difference_ = false;
    bool capture_target_channel_difference_ = false;
    bool in_channel_dialog_ = false;
    std::uint32_t channel_dialog_constructor_ = 0;
    std::size_t channel_dialog_depth_ = 0;
    bool awaiting_channel_dialog_peer_ = false;
    std::uint32_t channel_dialog_peer_constructor_ = 0;
};

class DialogsVisitor : public TlVisitor {
public:
    void on_double(std::uint32_t c, std::uint16_t f, double v) override {
        if (capture_.active()) capture_.on_double(c, f, v);
    }
    DialogsResult result;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t parent_field) override {
        if (in_user_) { user_.on_begin(constructor); return true; }
        if (in_chat_) { chat_.on_begin(constructor); return true; }
        if (notify_capture_.active()) return true;
        if (capture_.active()) {
            capture_.on_begin(constructor, depth, parent, parent_field);
            return true;
        }
        if (depth == 0) {
            result.not_modified = constructor == ctor::messages_dialogsNotModified;
            result.is_slice = constructor == ctor::messages_dialogsSlice;
            return true;
        }
        const bool full = parent == ctor::messages_dialogs;
        const bool slice = parent == ctor::messages_dialogsSlice;
        if (full || slice) {
            const std::uint16_t dialogs_field = full ? field::messages_dialogs_dialogs
                                                     : field::messages_dialogsSlice_dialogs;
            const std::uint16_t messages_field = full ? field::messages_dialogs_messages
                                                      : field::messages_dialogsSlice_messages;
            const std::uint16_t chats_field = full ? field::messages_dialogs_chats
                                                   : field::messages_dialogsSlice_chats;
            const std::uint16_t users_field = full ? field::messages_dialogs_users
                                                   : field::messages_dialogsSlice_users;
            if (parent_field == dialogs_field) {
                current_ = ApiDialog{};
                dialog_constructor_ = constructor;
                dialog_depth_ = depth;
                in_dialog_ = true;
                awaiting_peer_ = false;
            } else if (parent_field == messages_field) {
                capture_.begin_message(constructor, depth);
            } else if (parent_field == chats_field) {
                chat_.begin(constructor, depth);
                in_chat_ = true;
            } else if (parent_field == users_field) {
                user_.begin(constructor, depth);
                in_user_ = true;
            }
            return true;
        }
        if (in_dialog_ && depth == dialog_depth_ + 1 && parent == ctor::dialog &&
            parent_field == field::dialog_peer) {
            awaiting_peer_ = true;
            peer_constructor_ = constructor;
        }
        if (in_dialog_ && depth == dialog_depth_ + 1 && parent == ctor::dialog &&
            parent_field == field::dialog_notify_settings && constructor == ctor::peerNotifySettings) {
            notify_capture_.begin(depth);
        }
        return true;
    }

    void end_object(std::uint32_t constructor, std::size_t depth) override {
        if (notify_capture_.active()) {
            if (depth == notify_capture_.depth()) current_.notify_settings = notify_capture_.finish();
            return;
        }
        if (capture_.active()) {
            capture_.on_end(constructor, depth);
            if (capture_.complete() && constructor != ctor::messageEmpty &&
                capture_.has_identity()) {
                result.messages.push_back(capture_.finish(false));
            }
            return;
        }
        if (in_user_ && depth == user_.depth()) {
            result.users.push_back(user_.finish());
            in_user_ = false;
            return;
        }
        if (in_chat_ && depth == chat_.depth()) {
            result.chats.push_back(chat_.finish());
            in_chat_ = false;
            return;
        }
        if (in_dialog_ && depth == dialog_depth_) {
            if (dialog_constructor_ == ctor::dialog) {
                result.dialogs.push_back(current_);
                if (current_.peer.type == ApiPeerType::User) {
                    result.direct_user_ids.push_back(current_.peer.id);
                }
            }
            in_dialog_ = false;
        }
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        if (notify_capture_.active()) {
            notify_capture_.on_integer(constructor, field_index, value);
            return;
        }
        if (constructor == ctor::messages_dialogsSlice &&
            field_index == field::messages_dialogsSlice_count) {
            result.total_count = static_cast<std::int32_t>(value);
            return;
        }
        if (constructor == ctor::messages_dialogsNotModified &&
            field_index == field::messages_dialogsNotModified_count) {
            result.total_count = static_cast<std::int32_t>(value);
            return;
        }
        if (capture_.active()) {
            capture_.on_integer(constructor, field_index, value);
            return;
        }
        if (in_user_) {
            user_.on_integer(constructor, field_index, value);
            return;
        }
        if (in_chat_) {
            chat_.on_integer(constructor, field_index, value);
            return;
        }
        if (awaiting_peer_ && constructor == peer_constructor_ && field_index == 0) {
            current_.peer.type = peer_type_for(constructor);
            current_.peer.id = value;
            awaiting_peer_ = false;
            return;
        }
        if (in_dialog_ && constructor == ctor::dialog) {
            if (field_index == field::dialog_flags) {
                current_.pinned = (value & (1 << 2)) != 0;
            } else if (field_index == field::dialog_folder_id) {
                current_.folder_id = static_cast<std::int32_t>(value);
            } else if (field_index == field::dialog_top_message) {
                current_.top_message = static_cast<std::int32_t>(value);
            } else if (field_index == field::dialog_unread_count) {
                current_.unread_count = static_cast<std::int32_t>(value);
            } else if (field_index == field::dialog_read_inbox_max_id) {
                current_.read_inbox_max_id = static_cast<std::int32_t>(value);
            } else if (field_index == field::dialog_read_outbox_max_id) {
                current_.read_outbox_max_id = static_cast<std::int32_t>(value);
            } else if (field_index == field::dialog_pts) {
                current_.pts = static_cast<std::int32_t>(value);
            }
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        if (capture_.active()) {
            capture_.on_string(constructor, field_index, value);
        } else if (in_user_) {
            user_.on_string(constructor, field_index, value);
        } else if (in_chat_) {
            chat_.on_string(constructor, field_index, value);
        }
    }

private:
    MessageCapture capture_;
    NotifySettingsCapture notify_capture_;
    UserCapture user_;
    ChatCapture chat_;
    ApiDialog current_;
    std::uint32_t dialog_constructor_ = 0;
    std::size_t dialog_depth_ = 0;
    bool in_dialog_ = false;
    bool in_user_ = false;
    bool in_chat_ = false;
    bool awaiting_peer_ = false;
    std::uint32_t peer_constructor_ = 0;
};

class ContactsVisitor : public TlVisitor {
public:
    struct Reference {
        std::int64_t user_id = 0;
        bool mutual = false;
    };
    std::vector<Reference> references;
    std::vector<ApiUser> users;
    bool not_modified = false;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t parent_field) override {
        if (in_user_) { user_.on_begin(constructor); return true; }
        if (depth == 0) {
            not_modified = constructor == ctor::contacts_contactsNotModified;
            return true;
        }
        if (parent == ctor::contacts_contacts) {
            if (parent_field == field::contacts_contacts_contacts) {
                current_ = Reference{};
                in_contact_ = true;
                contact_depth_ = depth;
            } else if (parent_field == field::contacts_contacts_users) {
                user_.begin(constructor, depth);
                in_user_ = true;
            }
        }
        return true;
    }
    void end_object(std::uint32_t, std::size_t depth) override {
        if (in_user_ && depth == user_.depth()) {
            users.push_back(user_.finish());
            in_user_ = false;
        } else if (in_contact_ && depth == contact_depth_) {
            references.push_back(current_);
            in_contact_ = false;
        }
    }
    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        if (in_user_) {
            user_.on_integer(constructor, field_index, value);
        } else if (in_contact_ && constructor == ctor::contact) {
            if (field_index == field::contact_user_id) current_.user_id = value;
            else if (field_index == field::contact_mutual) current_.mutual = value != 0;
        }
    }
    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        if (in_user_) user_.on_string(constructor, field_index, value);
    }

private:
    UserCapture user_;
    Reference current_;
    bool in_contact_ = false;
    std::size_t contact_depth_ = 0;
    bool in_user_ = false;
};

class ContactSearchVisitor : public TlVisitor {
public:
    ContactSearchResult result;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent,
                      std::uint16_t parent_field) override {
        if (in_user_) { user_.on_begin(constructor); return true; }
        if (in_chat_) { chat_.on_begin(constructor); return true; }
        if (parent == ctor::contacts_found && depth == 1) {
            if (parent_field == field::contacts_found_my_results ||
                parent_field == field::contacts_found_results) {
                peer_ = {};
                peer_.type = peer_type_for(constructor);
                peer_depth_ = depth;
                peer_target_ = parent_field == field::contacts_found_my_results
                                   ? PeerTarget::Mine
                                   : PeerTarget::Global;
            } else if (parent_field == field::contacts_found_chats) {
                chat_.begin(constructor, depth);
                in_chat_ = true;
            } else if (parent_field == field::contacts_found_users) {
                user_.begin(constructor, depth);
                in_user_ = true;
            }
        }
        return true;
    }

    void end_object(std::uint32_t, std::size_t depth) override {
        if (in_user_ && depth == user_.depth()) {
            result.users.push_back(user_.finish());
            in_user_ = false;
            return;
        }
        if (in_chat_ && depth == chat_.depth()) {
            result.chats.push_back(chat_.finish());
            in_chat_ = false;
            return;
        }
        if (peer_target_ != PeerTarget::None && depth == peer_depth_) {
            if (peer_.type != ApiPeerType::None && peer_.id != 0) {
                if (peer_target_ == PeerTarget::Mine) {
                    result.my_results.push_back(peer_);
                } else {
                    result.results.push_back(peer_);
                }
            }
            peer_target_ = PeerTarget::None;
        }
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        if (in_user_) {
            user_.on_integer(constructor, field_index, value);
        } else if (in_chat_) {
            chat_.on_integer(constructor, field_index, value);
        } else if (peer_target_ != PeerTarget::None &&
                   constructor != ctor::contacts_found && field_index == 0) {
            peer_.id = value;
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        if (in_user_) {
            user_.on_string(constructor, field_index, value);
        } else if (in_chat_) {
            chat_.on_string(constructor, field_index, value);
        }
    }

private:
    enum class PeerTarget : std::uint8_t { None, Mine, Global };
    UserCapture user_;
    ChatCapture chat_;
    ApiPeerRef peer_;
    std::size_t peer_depth_ = 0;
    PeerTarget peer_target_ = PeerTarget::None;
    bool in_user_ = false;
    bool in_chat_ = false;
};

class TopPeersVisitor : public TlVisitor {
public:
    TopPeersResult result;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t parent_field) override {
        if (depth == 0) {
            result.disabled = constructor == ctor::contacts_topPeersDisabled;
            result.not_modified = constructor == ctor::contacts_topPeersNotModified;
            return true;
        }
        if (parent == ctor::contacts_topPeers &&
            parent_field == field::contacts_topPeers_categories) {
            correspondents_ = false;
        } else if (parent == ctor::topPeerCategoryPeers &&
                   parent_field == field::topPeerCategoryPeers_category) {
            correspondents_ = constructor == ctor::topPeerCategoryCorrespondents;
        } else if (parent == ctor::topPeer && parent_field == field::topPeer_peer) {
            awaiting_peer_ = true;
            peer_constructor_ = constructor;
        }
        return true;
    }
    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        if (awaiting_peer_ && constructor == peer_constructor_ && field_index == 0) {
            awaiting_peer_ = false;
            if (correspondents_ && constructor == ctor::peerUser && value != 0 &&
                std::find(result.direct_user_ids.begin(),
                          result.direct_user_ids.end(),
                          value) == result.direct_user_ids.end()) {
                result.direct_user_ids.push_back(value);
            }
        }
    }

private:
    bool correspondents_ = false;
    bool awaiting_peer_ = false;
    std::uint32_t peer_constructor_ = 0;
};

void apply_sticker_set_integer(ApiStickerSet& set, std::uint16_t field_index,
                               std::int64_t value) {
    if (field_index == field::stickerSet_flags) {
        const std::uint32_t flags = static_cast<std::uint32_t>(value);
        set.archived = (flags & (1U << 1U)) != 0;
        set.masks = (flags & (1U << 3U)) != 0;
        set.emojis = (flags & (1U << 7U)) != 0;
    } else if (field_index == field::stickerSet_id) {
        set.id = value;
    } else if (field_index == field::stickerSet_access_hash) {
        set.access_hash = value;
    } else if (field_index == field::stickerSet_count) {
        set.count = std::max<std::int32_t>(0, static_cast<std::int32_t>(value));
    } else if (field_index == field::stickerSet_hash) {
        set.hash = static_cast<std::int32_t>(value);
    }
}

void apply_sticker_set_string(ApiStickerSet& set, std::uint16_t field_index,
                              const std::string& value) {
    if (field_index == field::stickerSet_title) {
        set.title = value;
    } else if (field_index == field::stickerSet_short_name) {
        set.short_name = value;
    }
}

// Compact sticker lists are Document vectors rather than MessageMediaDocument
// wrappers. Keep a small dedicated capture instead of pretending they are
// messages: that preserves the live file_reference used by inputMediaDocument
// and makes both picker tabs independent from an open conversation.
class StickerDocumentsVisitor : public TlVisitor {
public:
    StickerDocumentsVisitor(std::uint32_t root_constructor,
                            std::uint16_t hash_field,
                            std::uint16_t stickers_field,
                            std::uint32_t not_modified_constructor,
                            bool capture_sticker_set = false,
                            std::uint16_t sticker_set_field = 0,
                            bool root_documents = false,
                            bool custom_emoji_only = false)
        : root_constructor_(root_constructor),
          hash_field_(hash_field),
          stickers_field_(stickers_field),
          not_modified_constructor_(not_modified_constructor),
          capture_sticker_set_(capture_sticker_set),
          sticker_set_field_(sticker_set_field),
          root_documents_(root_documents),
          custom_emoji_only_(custom_emoji_only) {}

    StickerListResult result;
    ApiStickerSet sticker_set;
    bool has_sticker_set = false;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent,
                      std::uint16_t parent_field) override {
        if (root_documents_ && depth == 0 && constructor == kDocument) {
            begin_document(depth);
            return true;
        }
        if (depth == 0) {
            result.not_modified = constructor == not_modified_constructor_;
            return true;
        }
        if (parent == root_constructor_ && parent_field == stickers_field_ &&
            constructor == kDocument) {
            begin_document(depth);
            return true;
        }
        if (capture_sticker_set_ && parent == root_constructor_ &&
            parent_field == sticker_set_field_ &&
            constructor == ctor::stickerSet) {
            current_sticker_set_ = ApiStickerSet{};
            sticker_set_depth_ = depth;
            in_sticker_set_ = true;
            return true;
        }
        if (!in_document_) return true;
        if (parent == kDocument && parent_field == field::document_thumbs &&
            depth == document_depth_ + 1 &&
            (constructor == kPhotoSize || constructor == kPhotoCachedSize ||
             constructor == kPhotoSizeProgressive)) {
            in_thumbnail_ = true;
            thumbnail_depth_ = depth;
            thumbnail_constructor_ = constructor;
            thumbnail_type_.clear();
            thumbnail_bytes_.clear();
            thumbnail_width_ = 0;
            thumbnail_height_ = 0;
            thumbnail_size_ = 0;
        } else if (constructor == ctor::documentAttributeSticker ||
                   constructor == ctor::documentAttributeCustomEmoji) {
            sticker_ = true;
            if (constructor == ctor::documentAttributeCustomEmoji) {
                custom_emoji_ = true;
            }
        }
        return true;
    }

    void end_object(std::uint32_t, std::size_t depth) override {
        if (in_sticker_set_ && depth == sticker_set_depth_) {
            sticker_set = std::move(current_sticker_set_);
            has_sticker_set = true;
            current_sticker_set_ = ApiStickerSet{};
            in_sticker_set_ = false;
        }
        if (in_thumbnail_ && depth == thumbnail_depth_) {
            finish_thumbnail();
        }
        if (in_document_ && depth == document_depth_) {
            const bool usable_document = root_documents_
                                             ? current_.id != 0
                                             : current_.has_file_reference();
            if (sticker_ && (!custom_emoji_only_ || custom_emoji_) &&
                usable_document &&
                result.stickers.size() < kMaxPickerStickers) {
                result.stickers.push_back(std::move(current_));
            }
            current_ = ApiMedia{};
            in_document_ = false;
            sticker_ = false;
            custom_emoji_ = false;
        }
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        if (constructor == root_constructor_ && field_index == hash_field_) {
            result.hash = value;
            return;
        }
        if (in_sticker_set_ && constructor == ctor::stickerSet) {
            apply_sticker_set_integer(current_sticker_set_, field_index, value);
            return;
        }
        if (!in_document_) return;
        if (in_thumbnail_ && constructor == thumbnail_constructor_) {
            if (field_index == kPhotoSizeWidth) {
                thumbnail_width_ = static_cast<std::int32_t>(value);
            } else if (field_index == kPhotoSizeHeight) {
                thumbnail_height_ = static_cast<std::int32_t>(value);
            } else if (field_index == kPhotoSizeBytesOrSize) {
                thumbnail_size_ = std::max(
                    thumbnail_size_, static_cast<std::int32_t>(value));
            }
            return;
        }
        if (constructor != kDocument) return;
        if (field_index == field::document_id) {
            current_.id = value;
        } else if (field_index == field::document_access_hash) {
            current_.access_hash = value;
        } else if (field_index == field::document_size) {
            current_.size = value;
        } else if (field_index == field::document_dc_id) {
            current_.dc_id = static_cast<std::int32_t>(value);
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        if (in_sticker_set_ && constructor == ctor::stickerSet) {
            apply_sticker_set_string(current_sticker_set_, field_index, value);
            return;
        }
        if (!in_document_) return;
        if (in_thumbnail_ && constructor == thumbnail_constructor_) {
            if (field_index == kPhotoSizeType) {
                thumbnail_type_ = value;
            } else if (constructor == kPhotoCachedSize &&
                       field_index == kPhotoSizeBytesOrSize &&
                       value.size() <= kMaxCachedThumbnailBytes) {
                thumbnail_bytes_.assign(value.begin(), value.end());
            }
            return;
        }
        if (constructor == kDocument) {
            if (field_index == field::document_file_reference) {
                if (value.size() <= kMaxFileReferenceBytes) {
                    current_.file_reference.assign(value.begin(), value.end());
                }
            } else if (field_index == field::document_mime_type) {
                current_.mime_type = value;
            }
        } else if (constructor == ctor::documentAttributeSticker &&
                   field_index == field::documentAttributeSticker_alt) {
            current_.sticker_alt = value;
        } else if (constructor == ctor::documentAttributeCustomEmoji &&
                   field_index == field::documentAttributeCustomEmoji_alt) {
            current_.sticker_alt = value;
        }
    }

private:
    // Telegram's ordinary packs currently fit in this bound. It avoids a
    // hostile response turning the picker into an unbounded SD/RAM consumer
    // while still keeping a whole normal pack available without another page
    // request.
    static constexpr std::size_t kMaxPickerStickers = 128;
    static constexpr std::size_t kMaxFileReferenceBytes = 4096;

    void begin_document(std::size_t depth) {
        current_ = ApiMedia{};
        current_.kind = ApiMediaKind::Sticker;
        document_depth_ = depth;
        in_document_ = true;
        sticker_ = false;
        custom_emoji_ = false;
        best_thumbnail_area_ = -1;
        best_remote_thumbnail_area_ = -1;
    }

    void finish_thumbnail() {
        const std::int64_t area =
            static_cast<std::int64_t>(std::max<std::int32_t>(0, thumbnail_width_)) *
            static_cast<std::int64_t>(std::max<std::int32_t>(0, thumbnail_height_));
        if (!thumbnail_bytes_.empty() && area >= best_thumbnail_area_) {
            best_thumbnail_area_ = area;
            current_.thumbnail = thumbnail_bytes_;
            current_.thumbnail_type = thumbnail_type_;
            current_.thumbnail_width = thumbnail_width_;
            current_.thumbnail_height = thumbnail_height_;
            current_.thumbnail_size =
                static_cast<std::int32_t>(thumbnail_bytes_.size());
        } else if (thumbnail_bytes_.empty() && !thumbnail_type_.empty() &&
                   area >= best_remote_thumbnail_area_) {
            best_remote_thumbnail_area_ = area;
            current_.thumbnail_type = thumbnail_type_;
            current_.thumbnail_width = thumbnail_width_;
            current_.thumbnail_height = thumbnail_height_;
            current_.thumbnail_size = thumbnail_size_;
        }
        in_thumbnail_ = false;
    }

    ApiMedia current_;
    std::uint32_t root_constructor_ = 0;
    std::uint16_t hash_field_ = 0;
    std::uint16_t stickers_field_ = 0;
    std::uint32_t not_modified_constructor_ = 0;
    bool capture_sticker_set_ = false;
    std::uint16_t sticker_set_field_ = 0;
    bool root_documents_ = false;
    bool custom_emoji_only_ = false;
    bool in_sticker_set_ = false;
    std::size_t sticker_set_depth_ = 0;
    ApiStickerSet current_sticker_set_;
    bool in_document_ = false;
    bool sticker_ = false;
    bool custom_emoji_ = false;
    std::size_t document_depth_ = 0;
    bool in_thumbnail_ = false;
    std::size_t thumbnail_depth_ = 0;
    std::uint32_t thumbnail_constructor_ = 0;
    std::string thumbnail_type_;
    std::vector<std::uint8_t> thumbnail_bytes_;
    std::int32_t thumbnail_width_ = 0;
    std::int32_t thumbnail_height_ = 0;
    std::int32_t thumbnail_size_ = 0;
    std::int64_t best_thumbnail_area_ = -1;
    std::int64_t best_remote_thumbnail_area_ = -1;
};

// The installed-pack index contains only StickerSet metadata. It is kept
// separate from StickerDocumentsVisitor because opening every pack just to
// learn its title/count would be wasteful on a 3DS connection.
class AllStickersVisitor : public TlVisitor {
public:
    AllStickersResult result;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent,
                      std::uint16_t parent_field) override {
        if (depth == 0) {
            result.not_modified =
                constructor == ctor::messages_allStickersNotModified;
            return true;
        }
        if (parent == ctor::messages_allStickers &&
            parent_field == field::messages_allStickers_sets &&
            constructor == ctor::stickerSet) {
            current_ = ApiStickerSet{};
            set_depth_ = depth;
            in_set_ = true;
        }
        return true;
    }

    void end_object(std::uint32_t, std::size_t depth) override {
        if (!in_set_ || depth != set_depth_) return;
        if (current_.usable() && result.sets.size() < kMaxStickerPacks) {
            result.sets.push_back(std::move(current_));
        }
        current_ = ApiStickerSet{};
        in_set_ = false;
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field_index,
                    std::int64_t value) override {
        if (constructor == ctor::messages_allStickers &&
            field_index == field::messages_allStickers_hash) {
            result.hash = value;
            return;
        }
        if (in_set_ && constructor == ctor::stickerSet) {
            apply_sticker_set_integer(current_, field_index, value);
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field_index,
                   const std::string& value) override {
        if (in_set_ && constructor == ctor::stickerSet) {
            apply_sticker_set_string(current_, field_index, value);
        }
    }

private:
    static constexpr std::size_t kMaxStickerPacks = 256;

    ApiStickerSet current_;
    bool in_set_ = false;
    std::size_t set_depth_ = 0;
};

// Peels one gzip_packed layer. Returns false with `error` set on a broken
// archive; `unwrapped` tells whether `out` now holds the payload.
bool unwrap_gzip(const std::vector<std::uint8_t>& body,
                 std::vector<std::uint8_t>& out, bool& unwrapped,
                 std::string& error) {
    unwrapped = false;
    TlReader peek(body);
    std::uint32_t constructor = 0;
    if (!peek.get_u32(constructor)) {
        error = "Telegram returned an empty result";
        return false;
    }
    if (constructor != kGzipPacked) {
        return true;
    }
    std::vector<std::uint8_t> packed;
    if (!peek.get_bytes(packed) || !unpack_gzip_packed(packed, out, error)) {
        return false;
    }
    TlReader inner(out);
    if (!inner.get_u32(constructor) || constructor == kGzipPacked) {
        error = "Telegram returned a recursively compressed result";
        return false;
    }
    unwrapped = true;
    return true;
}

template <typename Visitor>
bool walk_result(const std::vector<std::uint8_t>& body, std::uint16_t type,
                 Visitor& visitor, std::string& error) {
    std::vector<std::uint8_t> unpacked;
    bool unwrapped = false;
    if (!unwrap_gzip(body, unpacked, unwrapped, error)) {
        return false;
    }
    TlReader reader(unwrapped ? unpacked : body);
    return walk_object(reader, type, &visitor, error);
}

bool read_vector_header(TlReader& reader, std::int32_t max_count,
                        std::int32_t& count, std::string& error) {
    std::uint32_t constructor = 0;
    if (!reader.get_u32(constructor) || constructor != kVectorConstructor ||
        !reader.get_i32(count) || count < 0 || count > max_count) {
        error = "Telegram returned an invalid object list";
        return false;
    }
    return true;
}

}  // namespace

std::string ApiUser::title() const {
    std::string name = first_name;
    if (!last_name.empty()) {
        if (!name.empty()) name += ' ';
        name += last_name;
    }
    if (name.empty()) {
        if (!username.empty()) return "@" + username;
        return deleted ? "Deleted account" : "Unknown user";
    }
    return name;
}

namespace {
class StandaloneMediaVisitor final : public TlVisitor {
public:
    explicit StandaloneMediaVisitor(bool photo) : photo_(photo) {
        capture_.begin_message(ctor::message, 0);
        if (photo_) capture_.on_begin(ctor::messageMediaPhoto, 1, ctor::message,
                                     field::message_media);
    }
    bool begin_object(std::uint32_t c, std::size_t depth,
                      std::uint32_t parent, std::uint16_t f) override {
        if (depth == 0) {
            parent = photo_ ? ctor::messageMediaPhoto : ctor::message;
            f = photo_ ? kMessageMediaPhotoPhoto : field::message_media;
        }
        capture_.on_begin(c, depth + (photo_ ? 2 : 1), parent, f);
        return true;
    }
    void end_object(std::uint32_t c, std::size_t depth) override {
        capture_.on_end(c, depth + (photo_ ? 2 : 1));
    }
    void on_integer(std::uint32_t c, std::uint16_t f, std::int64_t v) override {
        capture_.on_integer(c, f, v);
    }
    void on_double(std::uint32_t c, std::uint16_t f, double v) override {
        capture_.on_double(c, f, v);
    }
    void on_string(std::uint32_t c, std::uint16_t f, const std::string& v) override {
        capture_.on_string(c, f, v);
    }
    ApiMedia media() const { return capture_.finish(false).media_info; }
private:
    bool photo_;
    MessageCapture capture_;
};
}

bool parse_media_object(TlReader& reader, ApiMedia& media, std::string& error) {
    media = {};
    StandaloneMediaVisitor visitor(false);
    if (!walk_object(reader, schema::type::MessageMedia, &visitor, error)) return false;
    media = visitor.media();
    return true;
}
bool parse_photo_object(TlReader& reader, ApiMedia& media, std::string& error) {
    media = {};
    StandaloneMediaVisitor visitor(true);
    if (!walk_object(reader, schema::type::Photo, &visitor, error)) return false;
    media = visitor.media();
    return true;
}
bool parse_text_entity_vector(TlReader& reader, const std::string& text,
                              std::vector<ApiTextEntity>& entities,
                              std::string& error) {
    class Visitor final : public TlVisitor {
    public:
        EntityCapture capture;
        bool begin_object(std::uint32_t c, std::size_t depth,
                          std::uint32_t, std::uint16_t) override {
            capture.on_begin(c, depth, ctor::message, field::message_entities,
                             ctor::message, 0);
            return true;
        }
        void end_object(std::uint32_t, std::size_t depth) override { capture.on_end(depth); }
        void on_integer(std::uint32_t c, std::uint16_t f, std::int64_t v) override { capture.on_integer(c,f,v); }
        void on_string(std::uint32_t c, std::uint16_t f, const std::string& v) override { capture.on_string(c,f,v); }
    } visitor;
    entities.clear();
    if (!walk_object_vector(reader, schema::type::MessageEntity, &visitor, error)) return false;
    entities = visitor.capture.finish(text);
    return true;
}

bool parse_message_vector(TlReader& reader, std::vector<ApiMessage>& messages,
                          std::int32_t max_count, bool& needs_single_record,
                          bool& complete, std::string& error) {
    messages.clear();
    needs_single_record = false;
    complete = false;
    std::int32_t count = 0;
    if (!read_vector_header(reader, max_count, count, error)) {
        return false;
    }
    for (std::int32_t index = 0; index < count; ++index) {
        MessageVisitor visitor;
        std::string walk_error;
        if (!walk_object(reader, schema::type::Message, &visitor, walk_error)) {
            if (count == 1 && visitor.capture.has_identity()) {
                // The only record has an unreadable tail. Its identity and
                // text were captured before the failure, so show that rather
                // than hiding the message. Nothing after it can be read.
                messages.push_back(visitor.capture.finish(true));
                return true;
            }
            if (count > 1) {
                messages.clear();
                needs_single_record = true;
                error.clear();
                return true;
            }
            error = "Telegram returned an unreadable message: " + walk_error;
            return false;
        }
        if (visitor.capture.constructor() != ctor::messageEmpty &&
            visitor.capture.has_identity()) {
            messages.push_back(visitor.capture.finish(false));
        }
    }
    complete = true;
    return true;
}

bool parse_user_vector(TlReader& reader, std::vector<ApiUser>& users,
                       std::string& error) {
    UserVectorVisitor visitor;
    if (!walk_object_vector(reader, schema::type::User, &visitor, error)) {
        return false;
    }
    users = std::move(visitor.users);
    return true;
}

bool parse_chat_vector(TlReader& reader, std::vector<ApiChat>& chats,
                       std::string& error) {
    ChatVectorVisitor visitor;
    if (!walk_object_vector(reader, schema::type::Chat, &visitor, error)) {
        return false;
    }
    chats = std::move(visitor.chats);
    return true;
}

bool parse_forum_topic_vector(TlReader& reader,
                              std::vector<ApiForumTopic>& topics,
                              std::string& error) {
    ForumTopicVectorVisitor visitor;
    if (!walk_object_vector(reader, schema::type::ForumTopic, &visitor, error)) {
        return false;
    }
    if (visitor.overflow) {
        error = "forum topic page exceeds the protocol limit";
        return false;
    }
    topics = std::move(visitor.topics);
    return true;
}

void annotate_sender_titles(std::vector<ApiMessage>& messages,
                            const std::vector<ApiUser>& users) {
    for (ApiMessage& message : messages) {
        if (!message.sender_title.empty() ||
            message.sender.type != ApiPeerType::User) {
            continue;
        }
        const auto found = std::find_if(
            users.begin(), users.end(), [&message](const ApiUser& user) {
                return user.id == message.sender.id;
            });
        if (found != users.end()) message.sender_title = found->title();
    }
}

bool parse_updates(const std::vector<std::uint8_t>& body,
                   UpdatesResult& result, std::string& error) {
    result = UpdatesResult{};
    UpdatesVisitor visitor;
    if (!walk_result(body, schema::type::Updates, visitor, error)) {
        return false;
    }
    result = std::move(visitor.result);
    std::vector<ApiMessage> messages;
    messages.reserve(result.updates.size());
    for (ApiUpdate& update : result.updates) {
        if (update.kind == ApiUpdateKind::NewMessage ||
            update.kind == ApiUpdateKind::EditMessage) {
            messages.push_back(update.message);
        }
    }
    annotate_sender_titles(messages, result.users);
    std::size_t message_index = 0;
    for (ApiUpdate& update : result.updates) {
        if (update.kind == ApiUpdateKind::NewMessage ||
            update.kind == ApiUpdateKind::EditMessage) {
            update.message = std::move(messages[message_index++]);
        }
    }
    if (result.seq_start == 0 && result.seq != 0) {
        result.seq_start = result.seq;
    }
    return true;
}

bool parse_update_state(const std::vector<std::uint8_t>& body,
                        UpdateState& result, std::string& error) {
    result = {};
    UpdatesVisitor visitor;
    if (!walk_result(body, schema::type::updates_State, visitor, error)) {
        return false;
    }
    result = visitor.difference.state;
    if (!result.valid()) {
        error = "Telegram returned an invalid update state";
        result = {};
        return false;
    }
    return true;
}

bool parse_affected_messages(const std::vector<std::uint8_t>& body,
                             AffectedMessagesResult& result,
                             std::string& error) {
    result = {};
    UpdatesVisitor visitor;
    if (!walk_result(body, schema::type::messages_AffectedMessages, visitor,
                     error)) {
        return false;
    }
    result = visitor.affected_messages;
    if (!result.valid()) {
        error = "Telegram returned an invalid affected-messages cursor";
        result = {};
        return false;
    }
    return true;
}

bool parse_bool_result(const std::vector<std::uint8_t>& body, bool& result,
                       std::string& error) {
    result = false;
    std::vector<std::uint8_t> unpacked;
    bool unwrapped = false;
    if (!unwrap_gzip(body, unpacked, unwrapped, error)) return false;
    TlReader reader(unwrapped ? unpacked : body);
    std::uint32_t constructor = 0;
    if (!reader.get_u32(constructor) || reader.remaining() != 0 ||
        (constructor != kBoolTrue && constructor != kBoolFalse)) {
        error = "Telegram returned an invalid Bool result";
        return false;
    }
    result = constructor == kBoolTrue;
    return true;
}

bool parse_updates_difference(const std::vector<std::uint8_t>& body,
                              DifferenceResult& result,
                              std::string& error) {
    result = {};
    UpdatesVisitor visitor;
    if (!walk_result(body, schema::type::updates_Difference, visitor, error)) {
        return false;
    }
    result = std::move(visitor.difference);
    result.other_updates = std::move(visitor.result.updates);
    result.users = std::move(visitor.result.users);
    result.chats = std::move(visitor.result.chats);
    result.has_unhandled = visitor.result.has_unhandled;

    annotate_sender_titles(result.new_messages, result.users);
    std::vector<ApiMessage> update_messages;
    for (const ApiUpdate& update : result.other_updates) {
        if (update.kind == ApiUpdateKind::NewMessage ||
            update.kind == ApiUpdateKind::EditMessage) {
            update_messages.push_back(update.message);
        }
    }
    annotate_sender_titles(update_messages, result.users);
    std::size_t message_index = 0;
    for (ApiUpdate& update : result.other_updates) {
        if (update.kind == ApiUpdateKind::NewMessage ||
            update.kind == ApiUpdateKind::EditMessage) {
            update.message = std::move(update_messages[message_index++]);
        }
    }

    switch (result.kind) {
        case DifferenceKind::Empty:
            if (result.date <= 0 || result.seq < 0) {
                error = "Telegram returned an invalid empty difference";
                return false;
            }
            break;
        case DifferenceKind::Complete:
        case DifferenceKind::Slice:
            if (!result.state.valid()) {
                error = "Telegram returned an invalid difference state";
                return false;
            }
            break;
        case DifferenceKind::TooLong:
            if (result.too_long_pts <= 0) {
                error = "Telegram returned an invalid long difference";
                return false;
            }
            break;
    }
    return true;
}

bool parse_channel_difference(const std::vector<std::uint8_t>& body,
                              ChannelDifferenceResult& result,
                              std::string& error) {
    result = {};
    UpdatesVisitor visitor;
    if (!walk_result(body, schema::type::updates_ChannelDifference, visitor,
                     error)) {
        return false;
    }
    result = std::move(visitor.channel_difference);
    result.other_updates = std::move(visitor.result.updates);
    result.users = std::move(visitor.result.users);
    result.chats = std::move(visitor.result.chats);
    result.has_unhandled = visitor.result.has_unhandled;

    annotate_sender_titles(result.new_messages, result.users);
    std::vector<ApiMessage> update_messages;
    for (const ApiUpdate& update : result.other_updates) {
        if (update.kind == ApiUpdateKind::NewMessage ||
            update.kind == ApiUpdateKind::EditMessage) {
            update_messages.push_back(update.message);
        }
    }
    annotate_sender_titles(update_messages, result.users);
    std::size_t message_index = 0;
    for (ApiUpdate& update : result.other_updates) {
        if (update.kind == ApiUpdateKind::NewMessage ||
            update.kind == ApiUpdateKind::EditMessage) {
            update.message = std::move(update_messages[message_index++]);
        }
    }

    switch (result.kind) {
        case ChannelDifferenceKind::Empty:
        case ChannelDifferenceKind::Complete:
            if (result.pts <= 0) {
                error = "Telegram returned an invalid channel difference";
                return false;
            }
            break;
        case ChannelDifferenceKind::TooLong:
            if (result.dialog_peer.type != ApiPeerType::Channel ||
                result.dialog_peer.id <= 0 || result.dialog_pts <= 0) {
                error = "Telegram returned an invalid long channel difference";
                return false;
            }
            break;
    }
    return true;
}

SendConfirmationResult match_send_confirmation(
    const UpdatesResult& updates, std::int64_t random_id,
    const ApiPeerRef& peer, const std::string& text,
    ApiMediaKind expected_media) {
    std::int32_t mapped_message_id = 0;
    for (const ApiUpdate& update : updates.updates) {
        if (update.kind == ApiUpdateKind::MessageId &&
            update.random_id == random_id && update.message_id > 0) {
            mapped_message_id = update.message_id;
            break;
        }
    }

    for (const ApiUpdate& update : updates.updates) {
        if (update.kind != ApiUpdateKind::NewMessage ||
            update.message.id <= 0) {
            continue;
        }
        ApiMessage message = update.message;
        const bool short_confirmation = updates.sent_confirmation;
        const bool mapped_confirmation =
            mapped_message_id > 0 && message.id == mapped_message_id;
        if (!short_confirmation && !mapped_confirmation) {
            continue;
        }
        if (short_confirmation || mapped_confirmation) {
            message.outgoing = true;
            if (message.peer.type == ApiPeerType::None) message.peer = peer;
            if (message.text.empty()) message.text = text;
        }
        if (message.timestamp == 0) message.timestamp = updates.date;
        const bool payload_complete =
            expected_media == ApiMediaKind::None ||
            message.media_info.kind == expected_media;
        return {true, payload_complete, std::move(message)};
    }

    if (mapped_message_id > 0) {
        ApiMessage message;
        message.id = mapped_message_id;
        message.outgoing = true;
        message.peer = peer;
        message.text = text;
        message.timestamp = updates.date;
        return {true, expected_media == ApiMediaKind::None,
                std::move(message)};
    }
    return {};
}

bool is_updates_constructor(std::uint32_t constructor) {
    const schema::Constructor* entry = find_constructor(constructor);
    return constructor == kGzipPacked ||
           (entry != nullptr && entry->type == schema::type::Updates);
}

bool parse_dialogs_result(const std::vector<std::uint8_t>& body,
                          DialogsResult& result, std::string& error) {
    result = DialogsResult{};
    DialogsVisitor visitor;
    if (!walk_result(body, schema::type::messages_Dialogs, visitor, error)) {
        return false;
    }
    result = std::move(visitor.result);
    annotate_sender_titles(result.messages, result.users);
    return true;
}

bool parse_contacts_result(const std::vector<std::uint8_t>& body,
                           ContactsResult& result, std::string& error) {
    result = ContactsResult{};
    ContactsVisitor visitor;
    if (!walk_result(body, schema::type::contacts_Contacts, visitor, error)) {
        return false;
    }
    result.not_modified = visitor.not_modified;
    for (const ContactsVisitor::Reference& reference : visitor.references) {
        const ApiUser* user = nullptr;
        for (const ApiUser& candidate : visitor.users) {
            if (candidate.id == reference.user_id) {
                user = &candidate;
                break;
            }
        }
        // Without an access hash the client could neither open nor message
        // the person; such entries stay out rather than becoming fake peers.
        if (user == nullptr || user->self || user->min || user->deleted ||
            !user->has_access_hash || user->access_hash == 0) {
            ++result.unavailable_count;
            continue;
        }
        ApiContact contact;
        contact.peer = {ApiPeerKind::User, user->id, user->access_hash};
        contact.photo = user->photo;
        contact.title = user->title();
        contact.mutual = reference.mutual;
        result.contacts.push_back(std::move(contact));
    }
    return true;
}

bool parse_contact_search_result(const std::vector<std::uint8_t>& body,
                                 ContactSearchResult& result,
                                 std::string& error) {
    result = ContactSearchResult{};
    ContactSearchVisitor visitor;
    if (!walk_result(body, schema::type::contacts_Found, visitor, error)) {
        return false;
    }
    result = std::move(visitor.result);
    return true;
}

bool parse_recent_stickers_result(const std::vector<std::uint8_t>& body,
                                  RecentStickersResult& result,
                                  std::string& error) {
    result = RecentStickersResult{};
    StickerDocumentsVisitor visitor(
        ctor::messages_recentStickers,
        field::messages_recentStickers_hash,
        field::messages_recentStickers_stickers,
        ctor::messages_recentStickersNotModified);
    if (!walk_result(body, schema::type::messages_RecentStickers, visitor,
                     error)) {
        return false;
    }
    result = std::move(visitor.result);
    return true;
}

bool parse_faved_stickers_result(const std::vector<std::uint8_t>& body,
                                 FavedStickersResult& result,
                                 std::string& error) {
    result = FavedStickersResult{};
    StickerDocumentsVisitor visitor(
        ctor::messages_favedStickers,
        field::messages_favedStickers_hash,
        field::messages_favedStickers_stickers,
        ctor::messages_favedStickersNotModified);
    if (!walk_result(body, schema::type::messages_FavedStickers, visitor,
                     error)) {
        return false;
    }
    result = std::move(visitor.result);
    return true;
}

bool parse_all_stickers_result(const std::vector<std::uint8_t>& body,
                               AllStickersResult& result,
                               std::string& error) {
    result = AllStickersResult{};
    AllStickersVisitor visitor;
    if (!walk_result(body, schema::type::messages_AllStickers, visitor,
                     error)) {
        return false;
    }
    result = std::move(visitor.result);
    return true;
}

bool parse_sticker_set_result(const std::vector<std::uint8_t>& body,
                              StickerSetResult& result,
                              std::string& error,
                              bool custom_emoji_only) {
    result = StickerSetResult{};
    StickerDocumentsVisitor visitor(
        ctor::messages_stickerSet,
        0,  // messages.stickerSet has no root hash field
        field::messages_stickerSet_documents,
        ctor::messages_stickerSetNotModified,
        true, field::messages_stickerSet_set, false, custom_emoji_only);
    if (!walk_result(body, schema::type::messages_StickerSet, visitor,
                     error)) {
        return false;
    }
    if (!visitor.result.not_modified && !visitor.has_sticker_set) {
        error = "sticker set response has no set metadata";
        return false;
    }
    result.not_modified = visitor.result.not_modified;
    result.set = std::move(visitor.sticker_set);
    result.stickers = std::move(visitor.result.stickers);
    return true;
}

bool parse_custom_emoji_documents_result(
    const std::vector<std::uint8_t>& body,
    CustomEmojiDocumentsResult& result, std::string& error) {
    result = {};
    std::vector<std::uint8_t> unpacked;
    bool unwrapped = false;
    if (!unwrap_gzip(body, unpacked, unwrapped, error)) return false;
    TlReader reader(unwrapped ? unpacked : body);
    constexpr std::int32_t kMaxDocuments = 32;
    std::int32_t count = 0;
    if (!read_vector_header(reader, kMaxDocuments, count, error)) {
        return false;
    }
    StickerDocumentsVisitor visitor(0, 0, 0, 0, false, 0, true, true);
    for (std::int32_t index = 0; index < count; ++index) {
        if (!walk_object(reader, schema::type::Document, &visitor, error)) {
            return false;
        }
    }
    if (reader.remaining() != 0) {
        error = "Telegram returned trailing custom emoji data";
        return false;
    }
    result.documents = std::move(visitor.result.stickers);
    return true;
}

bool parse_top_peers_result(const std::vector<std::uint8_t>& body,
                            TopPeersResult& result, std::string& error) {
    result = TopPeersResult{};
    TopPeersVisitor visitor;
    if (!walk_result(body, schema::type::contacts_TopPeers, visitor, error)) {
        return false;
    }
    result = std::move(visitor.result);
    return true;
}

}  // namespace tg3ds::mtproto
