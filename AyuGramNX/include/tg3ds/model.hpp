#pragma once
#include "tg3ds/calls/state.hpp"
#include "tg3ds/message_payload.hpp"
#include "tg3ds/cloud_draft.hpp"
#include "tg3ds/profile_photo.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace tg3ds {

enum class MessageState {
    Confirmed,
    Queued,
    Sending,
    Failed,
    Unknown,
};

enum class DialogKind : std::uint8_t {
    Saved,
    Folder,
    Direct,
    Group,
    Channel,
};

enum class DialogSection : std::uint8_t { All, Private, Groups, Channels };
bool dialog_in_section(DialogKind kind, DialogSection section);
const char* dialog_section_label(DialogSection section);

struct Dialog {
    std::int64_t id = 0;
    std::string title;
    std::string preview;
    std::string time;
    int unread = 0;
    // The newest message was written by this account ("You:" prefix), and
    // its delivery state when it is still local.
    bool preview_outgoing = false;
    MessageState preview_state = MessageState::Confirmed;
    DialogKind kind = DialogKind::Direct;
    bool writable = true;
    bool forum = false;
    bool pinned = false;
    bool pin_pending = false;
    // The server may match a username even when the visible title does not
    // contain the query. Preserve that explicit match through the UI's
    // frame-local filtering pass.
    bool server_search_match = false;
    ProfilePhoto photo{};
};

struct ForumTopic {
    std::int32_t id = 0;
    std::string title;
    std::string preview;
    std::string time;
    int unread = 0;
    bool pinned = false;
    bool closed = false;
};

enum class MediaKind : std::uint8_t {
    None,
    Photo,
    File,
    Sticker,
    Voice,
    Audio,
    VideoNote,
    Video,
    Gif,
};

enum class MediaTransferState : std::uint8_t {
    Remote,
    Queued,
    Preparing,
    Uploading,
    Paused,
    Downloading,
    Ready,
    Failed,
};

// The picker starts from recently used stickers and can switch to the
// account's Telegram-managed favorites without making either list part of the
// conversation cache or inbox refresh loop.
enum class StickerPickerTab : std::int32_t {
    Recent = 0,
    Favorites = 1,
    Packs = 2,
    // A bounded recent-in-chat surface. These are already-resolved Telegram
    // custom emoji documents; selecting one inserts its alt text plus the
    // corresponding MessageEntityCustomEmoji into the composer.
    CustomEmoji = 3,
};

// `messages.getAllStickers` is an index of installed packs, not a list of
// every document in every pack. Keep that distinction in the UI model so the
// picker can load one chosen pack lazily instead of turning an ordinary chat
// refresh into hundreds of sticker-document requests.
struct StickerPack {
    std::int64_t id = 0;
    std::int64_t access_hash = 0;
    std::int32_t hash = 0;
    std::int32_t count = 0;
    std::string title;
    std::string short_name;
    bool archived = false;
    bool masks = false;
    bool emojis = false;
};

struct MessageMedia {
    bool spoiler = false;
    std::int32_t ttl_seconds = 0;
    MediaKind kind = MediaKind::None;
    std::int64_t id = 0;
    std::int64_t access_hash = 0;
    std::int32_t dc_id = 0;
    std::int64_t size = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t duration = 0;
    std::string mime_type;
    std::string file_name;
    std::string alt;
    std::string thumbnail_type;
    std::vector<std::uint8_t> waveform;
    std::vector<std::uint8_t> thumbnail;
    // Computed when projecting immutable thumbnail bytes, never per draw.
    std::uint64_t thumbnail_fingerprint = 0;
    // Deterministic SD-card path for media downloaded by the controller. It
    // is deliberately UI-facing only; Telegram identity and cache metadata
    // remain in the MTProto model above.
    std::string local_path;
    MediaTransferState transfer_state = MediaTransferState::Remote;
    std::int64_t transfer_bytes = 0;
    std::int64_t transfer_total = 0;
    // Stable per-message reason, separate from transient application status.
    std::string transfer_error;
};

// Presentation-safe mirror of Telegram's reaction counts. Custom emoji keeps
// its document id and an honest alt fallback while media resolves; a paid
// reaction likewise remains visible as a distinct kind.
enum class MessageReactionKind : std::uint8_t {
    Emoji,
    CustomEmoji,
    Paid,
};

struct MessageReaction {
    MessageReactionKind kind = MessageReactionKind::Emoji;
    std::string emoji;
    std::int64_t custom_emoji_id = 0;
    int count = 0;
    bool chosen = false;
};

// A custom emoji document is resolved separately from the message that uses
// it.  It is deliberately scoped to the visible conversation: Telegram's
// `messages.getCustomEmojiDocuments` accepts only explicit document ids, so
// this compact cache never turns opening a chat into an account-wide sticker
// sync.
struct CustomEmojiAsset {
    std::int64_t document_id = 0;
    MessageMedia media;
};

// Ephemeral advertising metadata. It is never written to the message cache,
// outbox, unread ledger or drafts.
struct SponsoredMessageInfo {
    std::vector<std::uint8_t> random_id;
    std::string url, title, button_text, sponsor_info, additional_info;
    bool recommended = false, can_report = false;
    MessageMedia photo;
    std::int32_t color = -1;
};

struct Message {
    Message() = default;
    Message(std::int64_t message_id, std::string message_author,
            std::string message_text, std::string message_time,
            bool is_outgoing)
        : id(message_id),
          author(std::move(message_author)),
          text(std::move(message_text)),
          time(std::move(message_time)),
          outgoing(is_outgoing) {}

    std::int64_t id = 0;
    std::string author;
    std::string text;
    std::string time;
    bool outgoing = false;
    MessageState state = MessageState::Confirmed;
    // Telegram has reported that the peer read this outgoing server message.
    // Pending/local messages never set it because they have no server id.
    bool read = false;
    bool edited = false;
    // AyuGram NX: deleted on Telegram, kept on this console; and how many
    // earlier versions of the text this console has saved.
    bool deleted = false;
    std::int32_t edit_count = 0;
    // The saved earlier versions, oldest first: "HH:MM  text".
    std::vector<std::string> previous_versions;
    // Telegram exposes a forwarding restriction separately from a forward
    // header.  The former gates the action menu; the latter preserves the
    // semantic label when the message is rendered or queued locally.
    bool no_forwards = false;
    bool forwarded = false;
    // The album this message is one part of, as Telegram numbers it. Zero for
    // an ordinary message. Several messages sharing it were sent together and
    // are meant to be read as one thing.
    std::int64_t grouped_id = 0;
    // Reply metadata is intentionally compact: the controller resolves the
    // author/preview from the bounded local history when it is available.
    std::int32_t reply_to_message_id = 0;
    std::string reply_author;
    std::string reply_preview;
    // Attachment or service summary ("Photo", "Voice message"); the bubble
    // shows it above the caption. `media` is the actual retained media
    // metadata/thumbnail; the text label remains for cheap previews and
    // unsupported media.
    std::string attachment;
    MessageMedia media;
    std::vector<MessageEntity> entities;
    std::vector<MessageReaction> reactions;
    bool service = false;
    std::string error;
    std::int32_t timestamp = 0;
    std::int32_t ttl_period = 0;
    Poll poll;
    ContactCard contact;
    Location location;
    ReplyMarkup reply_markup;
    std::shared_ptr<SponsoredMessageInfo> sponsored;
};

enum class AppPhase {
    Starting,
    SessionUnavailable,
    SessionRevoked,
    NetworkUnavailable,
    Connecting,
    Connected,
    SyncingDialogs,
    Ready,
    AuthConnecting,
    AuthQrConfig,
    AuthQrLoading,
    AuthQr,
    AuthQrExpired,
    AuthQrImporting,
    AuthPhone,
    AuthSendingCode,
    AuthCode,
    AuthPasswordLoading,
    AuthPassword,
    AuthSigningIn,
    Error,
};

struct IncomingNotice {
    std::uint64_t serial = 0;
    std::int64_t dialog_id = 0;
    std::int32_t topic_id = 0;
    std::int32_t message_id = 0;
};

struct PeerProfileInfo {
    std::int64_t dialog_id=0;
    bool loaded=false,loading=false;
    std::string title,kind,username,phone,about,status,error;
    int members_count=-1,admins_count=-1,online_count=-1,common_chats_count=-1;
    bool blocked=false,members_hidden=false;
    std::vector<std::string> members;
};

struct AppModel {
    struct SponsoredReport {
        std::vector<std::uint8_t> random_id;
        std::vector<std::pair<std::string, std::vector<std::uint8_t>>> options;
        std::string title, feedback;
        bool pending = false;
        std::uint64_t revision = 0;
    } sponsored_report;
    calls::CallView call;
    // Nonzero in the controller; fixtures with zero retain content-based checks.
    std::uint64_t message_layout_revision = 0;
    // Live peer status, independent of this client's connection indicator.
    std::string active_presence;
    PeerProfileInfo peer_profile;
    std::uint64_t peer_profile_serial=0;
    // Which reactions this account may send, from the server rather than a
    // guess. Empty until asked for; a chat can still refuse one of them, and
    // that refusal arrives in `status`.
    std::vector<std::string> available_reactions;
    std::uint64_t available_reactions_serial = 0;

    // The answer to the last `ResolveUsername`, with the name it answers so a
    // reply arriving after the user has moved on is not mistaken for the
    // question they are asking now. `dialog_id` is zero while it is in flight
    // and negative-free afterwards; `error` explains a name that resolved to
    // nothing.
    // Telegram's speech-to-text for the last voice message it was asked
    // about. `pending` is the server saying it took the job and will finish it
    // in an update; `error` carries its refusal, which for a non-Premium
    // account is the usual answer and not a fault.
    std::int64_t transcription_message_id = 0;
    std::string transcription_text;
    std::string transcription_error;
    bool transcription_pending = false;
    std::uint64_t transcription_serial = 0;

    std::string resolved_username;
    std::int64_t resolved_dialog_id = 0;
    std::string resolved_title;
    std::string resolved_error;
    // True between the question and the answer. The serial moves when the
    // question is **asked** as well as when it is answered — the old answer
    // has to be cleared or it would be read as this one's — so the serial
    // alone cannot tell a reader that anything came back.
    bool resolved_pending = false;
    std::uint64_t resolved_serial = 0;

    // The account's chat folders, in Telegram's order. `include` names chats
    // outright; the flags take whole classes of chat without naming any.
    struct DialogFolder {
        std::int32_t id = 0;
        std::string title;
        std::string emoticon;
        // Dialog ids this folder shows, resolved from the filter's peers.
        std::vector<std::int64_t> include;
        std::vector<std::int64_t> exclude;
        bool contacts = false;
        bool non_contacts = false;
        bool groups = false;
        bool broadcasts = false;
        bool bots = false;
        bool exclude_muted = false;
        bool exclude_read = false;
        bool exclude_archived = false;
    };
    std::vector<DialogFolder> dialog_folders;
    std::uint64_t dialog_folders_serial = 0;

    std::uint64_t notification_serial = 0;
    std::vector<IncomingNotice> incoming_notices;
    std::vector<Dialog> dialogs;
    std::vector<Message> messages;
    std::vector<ForumTopic> forum_topics;
    // Sticker documents are picker-local caches. They are refreshed only on
    // an explicit tab open, never as part of inbox polling.
    std::vector<MessageMedia> recent_stickers;
    std::vector<MessageMedia> favorite_stickers;
    std::vector<StickerPack> installed_sticker_packs;
    // Telegram exposes installed custom-emoji packs through a separate
    // hash-aware index. Keeping it separate prevents the ordinary Packs tab
    // from mixing stickers and inline custom emoji.
    std::vector<StickerPack> installed_custom_emoji_packs;
    // Only the currently opened installed pack is expanded into documents.
    // Its cache stays visible while the controller makes a hash-aware refresh.
    std::vector<MessageMedia> opened_sticker_pack;
    std::string opened_sticker_pack_title;
    std::int64_t opened_sticker_pack_id = 0;
    // Resolved only for custom-emoji entities in the currently open cached
    // history. Static WebP renders inline; TGS/WebM uses Telegram's separate
    // static thumbnail when available and otherwise keeps a truthful alt
    // fallback until an animation renderer exists.
    std::vector<CustomEmojiAsset> custom_emoji_documents;
    bool custom_emoji_loading = false;
    // Lets presentation caches discard a stale text layout when an inline
    // document arrives, without tying UI invalidation to unrelated syncs.
    std::uint64_t custom_emoji_revision = 0;
    bool stickers_loading = false;
    bool favorite_stickers_loading = false;
    bool sticker_packs_loading = false;
    bool custom_emoji_packs_loading = false;
    bool opened_sticker_pack_loading = false;
    std::size_t selected_dialog = 0;
    // Local list filter; independent of Telegram's Inbox/Archive folders.
    DialogSection dialog_section = DialogSection::All;
    // Folder 1 is Telegram's built-in Archive. It is a real, independently
    // paginated dialog surface; this flag lets the renderer distinguish an
    // empty archive from first-run boot and gives B its normal "back" role.
    bool archive_open = false;
    bool archive_loading = false;
    bool archive_more_available = false;
    // A forum supergroup has an intermediate topic list. Opening a topic keeps
    // this breadcrumb true while chat_open selects its separate thread history.
    bool forum_open = false;
    bool forum_loading = false;
    bool forum_more_available = false;
    std::size_t selected_forum_topic = 0;
    std::int32_t active_topic_id = 0;
    std::string active_topic_title;
    // Kept in the UI model so the bottom screen can make an active contact
    // filter obvious without reaching into the MTProto/controller layer.
    std::string contact_filter;
    bool contact_search_loading = false;
    // Outgoing messages stay in a peer-bound SD queue until Telegram confirms
    // them. The UI mirrors those records so Wi-Fi loss, an RPC failure, or an
    // app restart cannot discard or retarget typed text.
    std::string compose_draft;
    std::vector<CloudDraftRecord> cloud_drafts;
    std::string cloud_draft_status;
    std::uint64_t cloud_draft_serial = 0;
    // Incremented only after a new submission is durably accepted locally.
    std::uint64_t durable_submission_serial = 0;
    // Ephemeral tools are scoped to a stable peer/topic and never cached as history.
    std::string message_search_query;
    MessageSearchFilter message_search_filter = MessageSearchFilter::Text;
    std::vector<Message> message_search_results;
    bool message_search_loading = false;
    bool message_search_more = false;
    std::string message_search_error;
    std::int64_t history_focus_message_id = 0;
    std::uint64_t history_navigation_serial = 0;
    std::int32_t edited_message_id = 0;
    std::uint64_t confirmed_edit_serial = 0;
    bool confirmed_edit_pending = false;
    std::string message_tool_feedback;
    std::uint64_t message_tool_feedback_serial = 0;
    bool message_tool_pending = false;
    bool chat_open = false;
    // History pagination for the open conversation. `history_complete` means
    // Telegram returned no messages older than the first loaded one.
    bool history_loading = false;
    bool history_complete = false;
    bool connected = false;
    bool can_compose = false;
    // Forwarding may be available even when the source is a read-only
    // channel, because only the destination has to be writable.
    bool can_forward = false;
    // Reactions are a direct, server-confirmed mutation and are deliberately
    // not queued with outgoing messages. Telegram may allow them in a
    // broadcast channel even when ordinary posting is disabled, so this is
    // separate from `can_compose`.
    bool can_react = false;
    AppPhase phase = AppPhase::Starting;
    std::string status = "Starting Telegram";
    std::string detail;
    // Safe-to-show-only-in-debug transport evidence. The normal UI must not
    // expose errno, endpoint addresses, or implementation details while a
    // login is in progress, but a physical 3DS needs a way to distinguish a
    // local socket refusal from a Telegram protocol response.
    std::string debug_detail;
    // Retained only for the first-run phone form so a network retry does not
    // discard the number the user already entered.
    std::string auth_phone;
    // Short-lived Telegram login token encoded as the official tg:// URL.
    // It is never persisted and is cleared on cancel or success.
    std::string auth_qr_url;
    std::int32_t auth_qr_expires = 0;

    // Account/settings data is intentionally presentation-safe. Authentication
    // material never reaches the UI model; Settings only receives the public
    // account label, a masked phone source when Telegram supplied it, and
    // aggregate local-storage counters.
    std::int64_t account_id = 0;
    std::string avatar_cache_prefix;
    std::uint64_t avatar_epoch=0;
    std::string account_name;
    std::string account_phone;
    std::string last_sync;
    std::size_t cached_message_count = 0;
    std::int64_t dialog_cache_bytes = 0;
    std::int64_t media_cache_bytes = 0;
    std::int64_t outbox_bytes = 0;
    bool pending_outbox = false;
    std::size_t pending_outbox_count = 0;
    // A damaged live and backup generation is preserved for recovery. Sending
    // stays disabled until that local condition is explicitly resolved, so a
    // new message can never overwrite older unsent data.
    bool outbox_recovery_required = false;
    bool logout_pending = false;
    // A rejected account store never destroys its cache. The explicit
    // read-only choice keeps cached browsing separate from starting a new
    // login, so A cannot accidentally open a chat when it means sign in.
    bool cached_read_only = false;
};

AppModel make_initial_model();

// A deliberately small, deterministic case fold for the scripts the native
// composer can enter and the address book is expected to contain. It keeps
// contact filtering and contact sorting consistent without pulling a Unicode
// runtime into the 3DS binary.
std::string fold_contact_search(const std::string& value);
bool matches_contact_filter(const std::string& title,
                            const std::string& filter);

}  // namespace tg3ds
