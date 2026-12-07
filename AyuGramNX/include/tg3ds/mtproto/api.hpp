#pragma once
#include "tg3ds/message_payload.hpp"
#include "tg3ds/profile_photo.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tg3ds::mtproto {

// This is intentionally a small, explicit slice of the Telegram schema.  The
// client should grow by adding well-tested constructors here, rather than
// spreading raw TL fields through the UI controller.
enum class ApiPeerType : std::uint8_t {
    None,
    User,
    Chat,
    Channel,
};

struct ApiPeerRef {
    ApiPeerType type = ApiPeerType::None;
    std::int64_t id = 0;
};

// Media is deliberately a value object at the protocol boundary. A label is
// useful for a preview, but it cannot be used to download, cache, render or
// resend anything. The optional thumbnail is bounded by the caller/parser and
// is the fast path for history: a chat can become visual before a full file
// request finishes.
enum class ApiMediaKind : std::uint8_t {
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

struct ApiMedia {
    bool spoiler = false;
    std::int32_t ttl_seconds = 0;
    ApiMediaKind kind = ApiMediaKind::None;
    std::int64_t id = 0;
    std::int64_t access_hash = 0;
    std::int32_t dc_id = 0;
    std::int64_t size = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t duration = 0;
    std::string mime_type;
    std::string file_name;
    std::string sticker_alt;
    // Telegram photos expose several PhotoSize variants. The inline/lazy
    // thumbnail and the largest displayable file are different locations;
    // conflating their type strings can turn an explicit open into another
    // tiny preview download.
    std::string full_size_type;
    std::string thumbnail_type;
    std::int32_t thumbnail_width = 0;
    std::int32_t thumbnail_height = 0;
    std::int32_t thumbnail_size = 0;
    std::vector<std::uint8_t> waveform;
    std::vector<std::uint8_t> file_reference;
    std::vector<std::uint8_t> thumbnail;

    bool has_file_reference() const {
        return ttl_seconds == 0 && id != 0 && access_hash != 0 && !file_reference.empty();
    }
};

// Telegram represents a reaction separately from a message body.  Keep the
// server count and whether this account chose it together: the UI must never
// infer either one from a local tap.  A paid reaction has no emoji/document
// payload, but is still retained so it is not silently erased from history.
enum class ApiReactionKind : std::uint8_t {
    Emoji,
    CustomEmoji,
    Paid,
};

struct ApiReaction {
    ApiReactionKind kind = ApiReactionKind::Emoji;
    std::string emoji;
    std::int64_t custom_emoji_id = 0;
    std::int32_t count = 0;
    bool chosen = false;
};

// Telegram message entity offsets are UTF-16 code-unit positions, not UTF-8
// byte offsets.  Retain the bounded semantic projection at the protocol
// boundary so a link, mention, spoiler, or custom emoji survives cache-first
// startup even while the compact renderer grows richer presentation for it.
enum class ApiTextEntityKind : std::uint8_t {
    Url,
    TextUrl,
    Email,
    Phone,
    Mention,
    MentionName,
    Hashtag,
    BotCommand,
    Cashtag,
    Bold,
    Italic,
    Underline,
    Strike,
    Code,
    Pre,
    Spoiler,
    Blockquote,
    CustomEmoji,
};

struct ApiTextEntity {
    ApiTextEntityKind kind = ApiTextEntityKind::Url;
    std::int32_t offset = 0;
    std::int32_t length = 0;
    // Explicit target for messageEntityTextUrl, or the language for a pre
    // block. Direct URL/email/phone entities derive their target from the
    // UTF-16 range in message text.
    std::string data;
    // messageEntityMentionName user id or messageEntityCustomEmoji document
    // id. It remains zero for entities that do not carry a stable id.
    std::int64_t related_id = 0;
    bool collapsed = false;  // messageEntityBlockquote
};

inline constexpr std::size_t kMaxOutgoingTextEntities = 64;

// The first outgoing rich-text slice deliberately accepts only Telegram
// custom emoji. It validates ordered UTF-16 boundaries and the exact alt text
// before an RPC or durable outbox record can be produced.
bool valid_outgoing_text_entities(
    const std::string& text, const std::vector<ApiTextEntity>& entities);

// Editing accepts the complete retained entity set, including nested spans.
// Named mentions are serialized using the original message as InputUser
// context; callers must pass the peer/id of that original message to edit.
bool valid_edit_text_entities(
    const std::string& text, const std::vector<ApiTextEntity>& entities);

using ::tg3ds::kMaxPollOptions;
using ::tg3ds::kMaxBotButtons;
using ::tg3ds::kMaxBotButtonRows;
using ApiPollOption = ::tg3ds::PollOption;
using ApiPoll = ::tg3ds::Poll;
using ApiContactCard = ::tg3ds::ContactCard;
using ApiLocation = ::tg3ds::Location;
using ApiBotButtonKind = ::tg3ds::BotButtonKind;
using ApiBotButton = ::tg3ds::BotButton;
using ApiBotButtonRow = ::tg3ds::BotButtonRow;
using ApiReplyMarkupKind = ::tg3ds::ReplyMarkupKind;
using ApiReplyMarkup = ::tg3ds::ReplyMarkup;

struct BotCallbackAnswer {
    std::string message;
    std::string url;
    std::int32_t cache_time = 0;
    bool alert = false;
    bool has_url = false;
};

struct ApiMessage {
    std::int32_t ttl_period = 0;
    std::int32_t id = 0;
    std::int32_t timestamp = 0;
    bool outgoing = false;
    bool edited = false;
    bool service = false;
    // `noforwards` is an explicit server restriction, not a UI preference.
    // Keep it with the parsed message so the forward action never promises an
    // operation Telegram has already forbidden.
    bool no_forwards = false;
    // A MessageFwdHeader was present.  The compact UI deliberately labels
    // this even when the original author cannot be resolved from the bounded
    // Users vector returned with a history page.
    bool forwarded = false;
    // Telegram tracks whether attached media has been consumed separately
    // from whether the containing chat was read. Keep both of these server
    // flags in the durable projection even before every related affordance is
    // visible in the compact 3DS conversation UI.
    bool media_unread = false;
    bool pinned = false;
    // Telegram groups the parts of an album under one id. Without it an album
    // is several unrelated messages that merely arrived together, which is
    // exactly how this client has been showing them.
    std::int64_t grouped_id = 0;
    // A regular Telegram reply is represented by the original server message
    // id. The original body can be absent from a bounded local history, so
    // keep the stable id separately from any UI preview.
    std::int32_t reply_to_message_id = 0;
    // Non-zero for a message that belongs to a forum topic. Telegram carries
    // this as MessageReplyHeader.reply_to_top_id; the topic root itself may
    // omit it and is normalized by the topic-history controller.
    std::int32_t topic_id = 0;
    // The conversation the message belongs to and, when Telegram sends it,
    // its author. In a private chat `peer` is the other person; in Saved
    // Messages it is the account itself.
    ApiPeerRef peer;
    ApiPeerRef sender;
    // Resolved from the Users vector returned alongside a message page, or
    // from Message.post_author for signed channel posts. Keeping the label on
    // the cached message makes group history readable offline too.
    std::string sender_title;
    // `media` is the readable attachment/service summary ("Photo", "Voice
    // message", "File: a.pdf"); `media_info` carries the actual Telegram
    // object needed by download/cache/render code. `text` is the body or
    // caption. Together they guarantee that nothing silently disappears from
    // a history.
    std::string media;
    ApiMedia media_info;
    std::string text;
    std::vector<ApiTextEntity> entities;
    std::vector<ApiReaction> reactions;
    ApiPoll poll;
    ApiContactCard contact;
    ApiLocation location;
    ApiReplyMarkup reply_markup;
    bool silent = false;
};

enum class ApiPresence : std::uint8_t {
    Unknown, Hidden, Online, Offline, Recently, LastWeek, LastMonth,
};
enum class ApiActivity : std::uint8_t {
    None, Typing, RecordVoice, RecordVideo, UploadVoice, UploadVideo,
    UploadPhoto, UploadFile, ChooseSticker, ChooseContact, Location, Game,
};
struct ApiUser {
    std::int64_t id = 0;
    std::int64_t access_hash = 0;
    bool has_access_hash = false;
    // A `min` record is a partial user attached to a message; it must not be
    // used to open or message the person.
    bool min = false;
    bool self = false;
    bool deleted = false;
    bool bot = false;
    bool contact = false;
    ApiPresence presence = ApiPresence::Unknown;
    std::int32_t presence_time = 0; // Online expiry or last seen, server Unix time.
    std::string first_name;
    std::string last_name;
    std::string username;
    std::string phone;

    std::string title() const;
    ProfilePhoto photo{};
};

struct ApiChat {
    ApiPeerRef peer;
    std::int64_t access_hash = 0;
    bool has_access_hash = false;
    bool min = false;
    bool left = false;
    bool deactivated = false;
    bool forbidden = false;
    bool broadcast = false;
    bool megagroup = false;
    bool forum = false;
    bool writable = true;
    std::string title;
    ProfilePhoto photo{};
};

struct ApiFolderPeer {
    ApiPeerRef peer;
    std::int32_t folder_id = 0;
};

struct HistoryResult {
    std::vector<ApiMessage> messages;
    // -1 when this constructor does not provide a total (plain messages).
    std::int32_t total_count = -1;
    bool count_inexact = false;
    // Users referenced by the page, so senders outside the address book can
    // still be named.
    std::vector<ApiUser> users;
    std::vector<ApiChat> chats;
    // True means a multi-message result contained an object the schema table
    // cannot walk. The controller retries the same window one record at a
    // time, where a partial record can be shown truthfully.
    bool requires_single_record = false;
};

// An omitted mute_until inherits the category default; it is not an explicit
// unmute. Unknown settings must not be interpreted as permission to alert.
struct ApiNotifySettings {
    bool known = false;
    bool has_mute_until = false;
    std::int32_t mute_until = 0;
};

enum class ApiNotifyScope : std::uint8_t {
    Unsupported, Peer, Users, Chats, Broadcasts, ForumTopic,
};

struct ApiDraft {
    bool separate_scope = false; // Saved/monoforum subdialog; never the ordinary peer draft.
    std::string text;
    std::vector<ApiTextEntity> entities;
    std::int32_t reply_to_message_id = 0;
    std::int32_t date = 0;
    bool no_webpage = false;
    bool supported = true;
};
struct ApiInputPeer;
std::vector<std::uint8_t> make_get_all_drafts();
std::vector<std::uint8_t> make_save_draft(const ApiInputPeer& peer,
    const ApiDraft& draft, std::int32_t topic_id = 0);

enum class ApiUpdateKind {
    Draft,
    UserStatus,
    Typing,
    NewMessage,
    MessageId,
    EditMessage,
    DeleteMessages,
    ReadMessageContents,
    PinnedMessages,
    DialogPinned,
    PinnedDialogs,
    FolderPeers,
    WebPage,
    ChannelAvailableMessages,
    ReadInbox,
    ReadOutbox,
    ChannelTooLong,
    MessageReactions,
    NotifySettings,
    ReadDiscussionInbox,
    ReadDiscussionOutbox,
    Other,
    PhoneCall,
    PhoneSignaling,
};

struct ApiUpdate {
    ApiDraft draft;
    ApiUpdateKind kind = ApiUpdateKind::Other;
    ApiPresence presence = ApiPresence::Unknown;
    std::int32_t presence_time = 0;
    ApiActivity activity = ApiActivity::None;
    ApiPeerRef actor;                         // Typing actor; peer is conversation.
    ApiMessage message;                      // NewMessage, EditMessage
    std::int32_t message_id = 0;             // MessageId
    std::int64_t random_id = 0;              // MessageId
    std::vector<std::int32_t> message_ids;   // Delete/read-content/pin updates
    std::vector<ApiFolderPeer> folder_peers; // FolderPeers
    std::vector<ApiReaction> reactions;      // MessageReactions
    ApiPeerRef peer;                         // Read/message-pin/dialog-pin updates
    // Dialog pin updates are folder-scoped. updatePinnedDialogs may omit the
    // order as a lightweight invalidation; in that case callers refresh the
    // affected folder instead of guessing an order.
    std::int32_t folder_id = 0;
    bool has_dialog_order = false;
    std::vector<ApiPeerRef> dialog_order;
    std::int32_t max_id = 0;
    // ChannelAvailableMessages. Telegram defines this as the greatest message
    // id that is no longer available, so the hidden range is <= this value.
    std::int32_t available_min_id = 0;
    // ReadInbox only. -1 means the constructor does not carry a remaining
    // unread count (for example an outbox receipt).
    std::int32_t still_unread_count = -1;
    std::int32_t pts = 0;
    std::int32_t pts_count = 0;
    std::int64_t channel_id = 0;
    // Channel pts belong to a separate per-channel ledger and must never
    // advance the account-wide updates.State cursor.
    bool channel_scoped = false;
    // PinnedMessages and DialogPinned. False is an explicit unpin operation.
    bool pinned = false;
    std::int32_t topic_id = 0;              // Forum root, never read_max_id
    ApiNotifyScope notify_scope = ApiNotifyScope::Unsupported;
    ApiNotifySettings notify_settings;
};

struct UpdatesResult {
    std::vector<ApiUpdate> updates;
    std::vector<ApiUser> users;
    std::vector<ApiChat> chats;
    std::int32_t date = 0;
    std::int32_t seq_start = 0;
    std::int32_t seq = 0;
    bool too_long = false;
    bool has_unhandled = false;
    // updateShortSentMessage: the single update confirms our own send; its
    // text is the one the client submitted.
    bool sent_confirmation = false;
    // updateLoginToken is Telegram's push notification that a QR code was
    // accepted on another device. Export again to obtain the authorization
    // result (or the DC migration required before importing it).
    bool login_token_changed = false;
};

// Telegram's update cursor is account state, not transport state. It survives
// socket reconnects and console sleep so updates.getDifference can close every
// gap before live pushes are trusted again.
struct UpdateState {
    std::int32_t pts = 0;
    std::int32_t qts = 0;
    std::int32_t date = 0;
    std::int32_t seq = 0;
    std::int32_t unread_count = 0;

    bool valid() const {
        return pts > 0 && qts >= 0 && date > 0 && seq >= 0 &&
               unread_count >= 0;
    }
};

struct AffectedMessagesResult {
    std::int32_t pts = 0;
    std::int32_t pts_count = 0;

    bool valid() const { return pts > 0 && pts_count >= 0; }
};

// Every channel/supergroup owns an independent message-box sequence. Keeping
// those cursors separate is mandatory: applying one channel's pts to another
// silently loses messages because channel message ids and pts both overlap.
struct ChannelUpdateState {
    std::int64_t channel_id = 0;
    std::int32_t pts = 0;

    bool valid() const { return channel_id > 0 && pts > 0; }
};

enum class DifferenceKind : std::uint8_t {
    Empty,
    Complete,
    Slice,
    TooLong,
};

struct DifferenceResult {
    DifferenceKind kind = DifferenceKind::Empty;
    std::vector<ApiMessage> new_messages;
    std::vector<ApiUpdate> other_updates;
    std::vector<ApiUser> users;
    std::vector<ApiChat> chats;
    // Complete/Slice carry an authoritative state. Empty only advances
    // date/seq; TooLong only reports Telegram's current pts.
    UpdateState state;
    std::int32_t date = 0;
    std::int32_t seq = 0;
    std::int32_t too_long_pts = 0;
    bool has_unhandled = false;
};

enum class ChannelDifferenceKind : std::uint8_t {
    Empty,
    Complete,
    TooLong,
};

struct ChannelDifferenceResult {
    ChannelDifferenceKind kind = ChannelDifferenceKind::Empty;
    bool final = false;
    std::int32_t pts = 0;
    std::int32_t timeout = 0;
    ApiPeerRef dialog_peer;
    std::int32_t dialog_top_message = 0;
    std::int32_t dialog_pts = 0;
    std::int32_t dialog_read_inbox_max_id = 0;
    std::int32_t dialog_read_outbox_max_id = 0;
    std::int32_t dialog_unread_count = 0;
    std::vector<ApiMessage> new_messages;
    std::vector<ApiUpdate> other_updates;
    std::vector<ApiUser> users;
    std::vector<ApiChat> chats;
    bool has_unhandled = false;
};

// The Updates RPC result can contain unrelated updates, so successful parsing
// or an equal-looking outgoing Message is not a delivery receipt. This matcher
// accepts only Telegram's exact random_id mapping or the direct
// updateShortSentMessage response.
struct SendConfirmationResult {
    bool confirmed = false;
    // An exact random-id mapping proves delivery, but Telegram may omit the
    // full Message object from that Updates container. Callers must refresh
    // history instead of inventing a text-only attachment in that case.
    bool payload_complete = false;
    ApiMessage message;
};

SendConfirmationResult match_send_confirmation(
    const UpdatesResult& updates, std::int64_t random_id,
    const ApiPeerRef& peer, const std::string& text,
    ApiMediaKind expected_media = ApiMediaKind::None);

// Telegram addresses a private peer by both its id and a server-issued access
// hash. Keeping this value inside the portable MTProto layer prevents the UI
// from ever constructing raw TL input peers itself.
enum class ApiPeerKind {
    Self,
    User,
    Chat,
    Channel,
};

struct ApiInputPeer {
    ApiPeerKind kind = ApiPeerKind::Self;
    // The field is a generic peer id despite its historical name. Renaming it
    // would needlessly break the on-SD cache/outbox layout.
    std::int64_t user_id = 0;
    std::int64_t access_hash = 0;
};

struct ApiProfileMember {
    std::int64_t id=0;
    std::string name;
    std::string role;
};
struct ApiPeerProfile {
    ApiPeerRef peer;
    std::string title,username,phone,about;
    std::int32_t members_count=-1,admins_count=-1,online_count=-1,common_chats_count=-1;
    std::int32_t status_time=0;
    // 0 unavailable, 1 online, 2 timestamp, 3 recently, 4 week, 5 month.
    int status=0;
    bool blocked=false,bot=false,broadcast=false,members_hidden=false;
    std::vector<ApiProfileMember> members;
};
std::vector<std::uint8_t> make_get_peer_profile(const ApiInputPeer& peer);
bool parse_peer_profile(const std::vector<std::uint8_t>& body,ApiPeerProfile& result,std::string& error);

// ── Three lookups the client could not make before ──────────────────────────

// Who a @username is. The reply carries the peer **and** the access hash that
// addresses it; without the second half the first is unusable, so both are
// collected and an answer missing either is a failure rather than a peer that
// cannot be opened.
struct ApiResolvedPeer {
    ApiInputPeer peer;
    std::string title;
};

// Telegram's speech-to-text. Available to Premium accounts; everyone else gets
// an ordinary RPC error, which is an answer rather than a fault. `pending`
// means the server took the job and will finish it in an update.
struct ApiTranscribedAudio {
    std::int64_t transcription_id = 0;
    std::string text;
    bool pending = false;
};
std::vector<std::uint8_t> make_transcribe_audio(const ApiInputPeer& peer,
                                                std::int32_t message_id);

// Removes a whole conversation. Irreversible, and `revoke` makes it
// irreversible for the other side too — the interface asks first.
std::vector<std::uint8_t> make_delete_history(const ApiInputPeer& peer,
                                              bool revoke);
bool parse_transcribed_audio(const std::vector<std::uint8_t>& body,
                             ApiTranscribedAudio& result, std::string& error);
// `username` is validated against Telegram's own bounds before a request is
// built: asking about something that cannot be a username spends a round trip
// against the flood limit for a guaranteed error.
std::vector<std::uint8_t> make_resolve_username(const std::string& username);
bool parse_resolved_peer(const std::vector<std::uint8_t>& body,
                         ApiResolvedPeer& result, std::string& error);

// Which reactions exist. A chat may allow a subset, but the account-wide set
// is what makes a picker honest instead of a fixed guess.
struct ApiAvailableReaction {
    std::string emoji;
    std::string title;
    bool inactive = false;
    bool premium = false;
};
// `hash` is Telegram's list hash; zero asks for the whole list. An answer of
// `availableReactionsNotModified` parses to an empty vector, which means "what
// you have is current" and not "there are none".
std::vector<std::uint8_t> make_get_available_reactions(std::int32_t hash);
bool parse_available_reactions(const std::vector<std::uint8_t>& body,
                               std::vector<ApiAvailableReaction>& result,
                               std::string& error);

// The account's chat folders. `include` and `exclude` are separate lists and
// mean opposite things; the flags name whole classes of chat a folder takes
// without listing them one by one.
struct ApiDialogFilter {
    std::int32_t id = 0;
    std::string title;
    std::string emoticon;
    std::vector<ApiInputPeer> include;
    std::vector<ApiInputPeer> exclude;
    bool contacts = false;
    bool non_contacts = false;
    bool groups = false;
    bool broadcasts = false;
    bool bots = false;
    bool exclude_muted = false;
    bool exclude_read = false;
    bool exclude_archived = false;
};
std::vector<std::uint8_t> make_get_dialog_filters();
bool parse_dialog_filters(const std::vector<std::uint8_t>& body,
                          std::vector<ApiDialogFilter>& result,
                          std::string& error);

struct ApiContact {
    ApiInputPeer peer;
    std::string title;
    bool mutual = false;
    // Learned from a dialog or an update rather than the address book. Such
    // entries survive a contacts refresh so their conversations stay listed.
    bool from_dialogs = false;
    // Broadcast channels are readable even when this account cannot post.
    bool writable = true;
    bool broadcast = false;
    // Forum-enabled supergroups open a topic list before any message history.
    bool forum = false;
    // Global contacts.search hits are process-local until the user opens the
    // conversation. This prevents arbitrary searches from bloating the
    // durable dialog cache while still giving an opened result normal cache
    // semantics.
    bool search_only = false;
    ProfilePhoto photo{};
};

struct ContactsResult {
    std::vector<ApiContact> contacts;
    std::size_t unavailable_count = 0;
    bool not_modified = false;
};

// contacts.search returns two ordered peer lists plus the User/Chat records
// needed to turn those opaque ids into safe input peers. `my_results` are
// Telegram's account-local matches and should stay ahead of global results.
struct ContactSearchResult {
    std::vector<ApiPeerRef> my_results;
    std::vector<ApiPeerRef> results;
    std::vector<ApiUser> users;
    std::vector<ApiChat> chats;
};

// Existing Telegram documents from a compact sticker list. The fields in
// ApiMedia are retained so selection is a direct send, never a fresh upload.
// Recent and favorite lists have the same useful shape; their `packs` mapping
// is deliberately left for the full pack browser rather than bloating this
// bounded, document-first picker.
struct StickerListResult {
    std::int64_t hash = 0;
    std::vector<ApiMedia> stickers;
    bool not_modified = false;
};

using RecentStickersResult = StickerListResult;
using FavedStickersResult = StickerListResult;

// `messages.getAllStickers` returns this small installed-pack index. The
// document list is deliberately fetched only through `messages.getStickerSet`
// after the user opens one row in the picker.
struct ApiStickerSet {
    std::int64_t id = 0;
    std::int64_t access_hash = 0;
    std::int32_t hash = 0;
    std::int32_t count = 0;
    std::string title;
    std::string short_name;
    bool archived = false;
    bool masks = false;
    bool emojis = false;

    bool usable() const { return id != 0 && access_hash != 0; }
};

struct AllStickersResult {
    std::int64_t hash = 0;
    std::vector<ApiStickerSet> sets;
    bool not_modified = false;
};

struct StickerSetResult {
    ApiStickerSet set;
    std::vector<ApiMedia> stickers;
    bool not_modified = false;
};

// `messages.getCustomEmojiDocuments` returns a bare Vector<Document>, unlike
// the sticker picker methods above. Keep it separate from a picker result: a
// custom emoji is resolved only because an already-visible message refers to
// its document id, never as a bulk account-wide sticker sync.
struct CustomEmojiDocumentsResult {
    std::vector<ApiMedia> documents;
};

// `contacts.getTopPeers(correspondents=true)` is deliberately used as a
// ranking hint, not as a new source of address-book truth. The UI only moves
// already-safe direct contacts to the front; peers without a retained access
// hash stay unavailable for opening or sending.
struct TopPeersResult {
    std::vector<std::int64_t> direct_user_ids;
    bool disabled = false;
    bool not_modified = false;
};

struct ApiDialog {
    ApiPeerRef peer;
    bool pinned = false;
    // Which folder Telegram says **this dialog** is in: 0 the inbox, 1 the
    // archive. Absent for the inbox, so zero is both the default and the
    // answer. The client used to file a dialog by the folder it had *asked*
    // about instead, which is a different question — and the two disagree.
    std::int32_t folder_id = 0;
    std::int32_t top_message = 0;
    std::int32_t unread_count = 0;
    std::int32_t read_inbox_max_id = 0;
    std::int32_t read_outbox_max_id = 0;
    // Present for channel/supergroup dialogs and used only to establish a
    // previously unknown channel cursor. A routine dialog refresh must never
    // jump an existing cursor over unseen updates.
    std::int32_t pts = 0;
    ApiNotifySettings notify_settings;
};

// `messages.getDialogs` supplies the server-side state of recent
// conversations: their order, unread counters, the newest message of each,
// and the users those messages reference. `direct_user_ids` keeps the
// private-chat order for callers that only need the ranking.
struct DialogsResult {
    std::vector<std::int64_t> direct_user_ids;
    std::vector<ApiDialog> dialogs;
    std::vector<ApiMessage> messages;
    std::vector<ApiChat> chats;
    std::vector<ApiUser> users;
    // `messages.dialogsSlice` means this is an incomplete page. Its count is
    // advisory; clients continue from the last dialog's top message because
    // pinned rows and concurrent updates can make a local item count drift.
    std::int32_t total_count = 0;
    bool is_slice = false;
    bool not_modified = false;
};

// A bounded projection of Telegram's ForumTopic object. `preview` is resolved
// from the companion messages vector returned by messages.getForumTopics, so
// the UI can render a useful cache-first row without opening every thread.
struct ApiForumTopic {
    std::int32_t id = 0;
    std::int32_t date = 0;
    std::int32_t top_message = 0;
    std::int32_t read_inbox_max_id = 0;
    std::int32_t read_outbox_max_id = 0;
    std::int32_t unread_count = 0;
    std::int32_t unread_mentions_count = 0;
    std::int32_t unread_reactions_count = 0;
    std::int32_t icon_color = 0;
    std::int64_t icon_emoji_id = 0;
    bool my = false;
    bool closed = false;
    bool pinned = false;
    bool hidden = false;
    std::string title;
    ApiMessage preview;
    ApiNotifySettings notify_settings;
};

struct ForumTopicsResult {
    std::int32_t total_count = 0;
    std::int32_t pts = 0;
    std::vector<ApiForumTopic> topics;
    std::vector<ApiMessage> messages;
    std::vector<ApiChat> chats;
    std::vector<ApiUser> users;
};

// `offset_id` pages strictly older than that message id, the way every
// Telegram client walks history. Telegram applies `max_id` as a filter over
// the page selected from `offset_id`, so paging with `max_id` alone returns
// an empty second page and looks like the beginning of the conversation.
// The parser accepts a window of understood messages and reports when a
// richer Message tail requires the controller to retry one record at a time.
std::vector<std::uint8_t> make_get_history_for_self(std::int32_t limit,
                                                     std::int32_t offset_id = 0);
std::vector<std::uint8_t> make_get_history_for_peer(
    const ApiInputPeer& peer, std::int32_t limit,
    std::int32_t offset_id = 0);
// Forum topics are independently paginated. Continue from the final topic's
// date/top_message/id tuple; each request is clamped to Telegram's 100-row cap.
std::vector<std::uint8_t> make_get_forum_topics(
    const ApiInputPeer& peer, std::int32_t offset_date = 0,
    std::int32_t offset_id = 0, std::int32_t offset_topic = 0,
    std::int32_t limit = 30);
// A forum thread is discussion history rooted at topic_id, not the parent
// channel's ordinary messages.getHistory stream.
std::vector<std::uint8_t> make_get_topic_replies(
    const ApiInputPeer& peer, std::int32_t topic_id, std::int32_t limit,
    std::int32_t offset_id = 0);
// Search results use parse_history_result. The returned oldest id is the
// next offset_id; topic_id=0 searches the whole peer, including a forum.
std::vector<std::uint8_t> make_search_messages(
    const ApiInputPeer& peer, const std::string& query,
    std::int32_t limit = 20, std::int32_t offset_id = 0,
    std::int32_t topic_id = 0,
    MessageSearchFilter filter = MessageSearchFilter::Text);
std::vector<std::uint8_t> make_get_messages(
    const ApiInputPeer& peer, const std::vector<std::int32_t>& message_ids);
std::vector<std::uint8_t> make_get_history_around_message(
    const ApiInputPeer& peer, std::int32_t message_id,
    std::int32_t limit = 20, std::int32_t topic_id = 0);
std::vector<std::uint8_t> make_send_message_to_self(
    const std::string& text, std::int64_t random_id);
std::vector<std::uint8_t> make_send_message_to_peer(
    const ApiInputPeer& peer, const std::string& text,
    std::int64_t random_id, std::int32_t reply_to_message_id = 0,
    const std::vector<ApiTextEntity>& entities = {},
    std::int32_t topic_id = 0);
// Uploads are deliberately split into one bounded RPC per part. Repeating a
// part with the same file_id/index is safe after reconnect; the durable
// outbox advances only after Telegram returns boolTrue.
std::vector<std::uint8_t> make_save_file_part(
    std::int64_t file_id, std::int32_t file_part,
    std::int32_t total_parts, const std::vector<std::uint8_t>& bytes,
    bool big_file);
// Builds messages.sendMedia over InputMediaUploadedPhoto/Document. `parts`
// and `file_id` must be the exact values used by saveFilePart. Small files
// carry their complete lowercase MD5; big files carry an empty checksum.
std::vector<std::uint8_t> make_send_uploaded_media(
    const ApiInputPeer& peer, ApiMediaKind kind, const std::string& caption,
    std::int64_t random_id, std::int64_t file_id, std::int32_t parts,
    const std::string& file_name, const std::string& mime_type,
    const std::string& md5_checksum, bool big_file,
    std::int32_t reply_to_message_id = 0,
    const std::vector<ApiTextEntity>& entities = {},
    std::int32_t topic_id = 0);
// Voice notes are uploaded as a regular small InputFile, but the final
// document deliberately omits force_file and carries the voice/audio
// attribute with Telegram's packed 5-bit waveform.
std::vector<std::uint8_t> make_send_uploaded_voice(
    const ApiInputPeer& peer, const std::string& caption,
    std::int64_t random_id, std::int64_t file_id, std::int32_t parts,
    const std::string& file_name, const std::string& md5_checksum,
    std::int32_t duration, const std::vector<std::uint8_t>& waveform,
    std::int32_t reply_to_message_id = 0,
    const std::vector<ApiTextEntity>& entities = {},
    std::int32_t topic_id = 0);
// Sends an existing Telegram sticker document. It is deliberately not a
// generic forwarding API: callers must supply a sticker with a live reference.
std::vector<std::uint8_t> make_send_existing_sticker(
    const ApiInputPeer& peer, const ApiMedia& sticker,
    std::int64_t random_id, std::int32_t reply_to_message_id = 0,
    std::int32_t topic_id = 0);
// Editing is deliberately text/caption-only in this client slice.  The
// method returns Updates, which lets the caller apply Telegram's canonical
// edit rather than mutating a cached bubble optimistically.
std::vector<std::uint8_t> make_edit_message(
    const ApiInputPeer& peer, std::int32_t message_id,
    const std::string& text,
    const std::vector<ApiTextEntity>& entities = {});
// Telegram uses the ordinary messages.deleteMessages method for direct
// chats, groups and Saved Messages; channels have a separate InputChannel
// endpoint.  `revoke` removes the message for both sides where Telegram
// permits it.
std::vector<std::uint8_t> make_delete_message(
    const ApiInputPeer& peer, std::int32_t message_id, bool revoke = true);
// Forwards exactly one confirmed server message.  The caller keeps the same
// random_id in its durable outbox across retries, just like a normal send.
//
// `drop_author` is Telegram's own "Hide sender name": flags.11, which strips
// the forward header so the message arrives as if written in the target chat.
// It defaults to false, so every existing caller keeps the normal attribution
// this client preserved before the flag existed. drop_media_captions is still
// deliberately absent — silently discarding a caption is not something a
// forward should be able to do by accident.
std::vector<std::uint8_t> make_forward_message(
    const ApiInputPeer& from_peer, std::int32_t message_id,
    const ApiInputPeer& to_peer, std::int64_t random_id,
    bool drop_author = false);
// Sends one normal Unicode emoji reaction.  An empty `emoji` removes this
// account's selected reaction instead of guessing which cached chip to alter.
// Custom and paid reactions stay read-only for now because their accounting
// and entitlement rules need dedicated UI/confirmation flows.
std::vector<std::uint8_t> make_send_reaction(
    const ApiInputPeer& peer, std::int32_t message_id,
    const std::string& emoji);
// Reads a thumbnail/full-size slice from Telegram's file CDN. `thumb_size`
// is the PhotoSize type (for example "m" or "x"); it is empty for a regular
// document and populated for a document thumbnail such as a sticker preview.
// The request is valid only when the media has a current file_reference.
std::vector<std::uint8_t> make_get_file_for_avatar(const ApiInputPeer& peer,
                                                  std::int64_t photo_id);
std::vector<std::uint8_t> make_get_file_for_photo(
    const ApiMedia& media, const std::string& thumb_size,
    std::int64_t offset, std::int32_t limit);
std::vector<std::uint8_t> make_get_file_for_document(
    const ApiMedia& media, std::int64_t offset, std::int32_t limit,
    const std::string& thumb_size = {});
// messages.readHistory/channels.readHistory: tells Telegram every message up
// to the positive max_id in this peer has been seen. The non-channel result
// carries the account pts cursor; the channel variant returns Bool.
std::vector<std::uint8_t> make_read_history(const ApiInputPeer& peer,
                                            std::int32_t max_id);
std::vector<std::uint8_t> make_update_status(bool offline);
std::vector<std::uint8_t> make_set_typing(const ApiInputPeer& peer,
    std::int32_t topic_id, ApiActivity activity);
std::vector<std::uint8_t> make_read_contents(const ApiInputPeer& peer,
    const std::vector<std::int32_t>& ids);
// Topic root id and last displayed message id are distinct parameters.
// Telegram returns Bool; do not clear unread until that response is true.
std::vector<std::uint8_t> make_read_discussion(
    const ApiInputPeer& peer, std::int32_t topic_id,
    std::int32_t read_max_id);
std::vector<std::uint8_t> make_get_notify_settings(
    ApiNotifyScope scope, const ApiInputPeer& peer = {},
    std::int32_t topic_id = 0);
bool parse_notify_settings(const std::vector<std::uint8_t>& body,
                           ApiNotifySettings& result, std::string& error);
std::vector<std::uint8_t> make_get_bot_callback_answer(
    const ApiInputPeer& peer, std::int32_t message_id,
    const std::vector<std::uint8_t>& data);
std::vector<std::uint8_t> make_send_vote(
    const ApiInputPeer& peer, std::int32_t message_id,
    const std::vector<std::vector<std::uint8_t>>& options);
bool parse_bot_callback_answer(const std::vector<std::uint8_t>& body,
                               BotCallbackAnswer& result, std::string& error);
std::vector<std::uint8_t> make_get_contacts();
std::vector<std::uint8_t> make_search_contacts(
    const std::string& query, std::int32_t limit = 40);
std::vector<std::uint8_t> make_get_dialogs(std::int32_t folder_id = 0);
std::vector<std::uint8_t> make_get_dialogs_page(
    std::int32_t offset_date, std::int32_t offset_id,
    const ApiInputPeer& offset_peer, std::int32_t limit = 100,
    bool exclude_pinned = true, std::int32_t folder_id = 0);
// Pins or unpins one real dialog. Saved Messages and folder rows never reach
// this protocol boundary; the peer must carry its server access data.
std::vector<std::uint8_t> make_toggle_dialog_pin(
    const ApiInputPeer& peer, bool pinned);
std::vector<std::uint8_t> make_get_top_peers();
std::vector<std::uint8_t> make_get_recent_stickers(std::int64_t hash = 0);
std::vector<std::uint8_t> make_get_faved_stickers(std::int64_t hash = 0);
std::vector<std::uint8_t> make_get_all_stickers(std::int64_t hash = 0);
// Installed custom-emoji packs have their own Telegram index. The response
// uses the same messages.AllStickers shape as regular packs, so callers can
// reuse the bounded metadata parser and still open only one selected set.
std::vector<std::uint8_t> make_get_emoji_stickers(std::int64_t hash = 0);
std::vector<std::uint8_t> make_get_sticker_set(
    const ApiStickerSet& set, std::int32_t hash = 0);
// Fetches at most one small, deduplicated viewport batch of custom emoji
// documents. `document_ids` are opaque signed TL longs: negative values are
// valid ids with the high bit set, while zero is never a document id.
std::vector<std::uint8_t> make_get_custom_emoji_documents(
    const std::vector<std::int64_t>& document_ids);
// `unfave=false` adds the document to favorites; `unfave=true` removes it.
// The server may still reject a stale file reference, so callers retain their
// existing picker cache until a refreshed list arrives.
std::vector<std::uint8_t> make_fave_sticker(const ApiMedia& sticker,
                                            bool unfave);
std::vector<std::uint8_t> make_get_updates_state();
std::vector<std::uint8_t> make_get_updates_difference(
    const UpdateState& state, std::int32_t pts_limit = 100,
    std::int32_t pts_total_limit = 1000, std::int32_t qts_limit = 100);
std::vector<std::uint8_t> make_get_channel_difference(
    const ApiInputPeer& channel, std::int32_t pts,
    std::int32_t limit = 100, bool force = false);
// A real account logout is acknowledged by Telegram before the caller removes
// the local account store. A socket failure leaves the local session intact.
std::vector<std::uint8_t> make_auth_log_out();
bool parse_auth_logged_out(const std::vector<std::uint8_t>& body,
                           std::string& error);
std::vector<std::uint8_t> make_initial_api_query(
    std::int32_t api_id, const std::vector<std::uint8_t>& query);

// Parses text messages from a messages.Messages-family result. Common service
// wrappers are skipped before text extraction. When a multi-message result
// contains an unsupported variable-size Message tail, parsing still succeeds
// with HistoryResult::requires_single_record set so callers can retry without
// trusting a desynchronized cursor.
bool parse_history_result(const std::vector<std::uint8_t>& body,
                          HistoryResult& result, std::string& error);
bool parse_forum_topics_result(const std::vector<std::uint8_t>& body,
                               ForumTopicsResult& result,
                               std::string& error);

struct FileResult {
    std::vector<std::uint8_t> bytes;
    bool cdn_redirect = false;
    std::int32_t dc_id = 0;
};

// Decodes upload.file. CDN redirects are reported explicitly so the caller
// never mistakes a token/encryption payload for media bytes.
bool parse_file_result(const std::vector<std::uint8_t>& body,
                       FileResult& result, std::string& error);

// Decodes the compact, useful part of contacts.getContacts. Contacts without
// a usable access hash stay out of the UI because the client could not safely
// open or message them.
bool parse_contacts_result(const std::vector<std::uint8_t>& body,
                           ContactsResult& result, std::string& error);
bool parse_contact_search_result(const std::vector<std::uint8_t>& body,
                                 ContactSearchResult& result,
                                 std::string& error);

bool parse_recent_stickers_result(const std::vector<std::uint8_t>& body,
                                  RecentStickersResult& result,
                                  std::string& error);
bool parse_faved_stickers_result(const std::vector<std::uint8_t>& body,
                                 FavedStickersResult& result,
                                 std::string& error);
bool parse_all_stickers_result(const std::vector<std::uint8_t>& body,
                               AllStickersResult& result,
                               std::string& error);
bool parse_sticker_set_result(const std::vector<std::uint8_t>& body,
                              StickerSetResult& result,
                              std::string& error,
                              bool custom_emoji_only = false);
// Decodes a bounded bare Vector<Document> returned for visible custom emoji
// entities. Static WebP documents retain their thumbnail/file identity;
// TGS/WebM documents are deliberately retained for their truthful alt
// fallback instead of being presented as static images.
bool parse_custom_emoji_documents_result(
    const std::vector<std::uint8_t>& body,
    CustomEmojiDocumentsResult& result, std::string& error);

// Decodes a dialogs response with the schema walker. Private chats, legacy
// groups, supergroups and channels retain their peer type and metadata so the
// controller can preserve Telegram's actual conversation order.
bool parse_dialogs_result(const std::vector<std::uint8_t>& body,
                          DialogsResult& result, std::string& error);

// Decodes only the direct-correspondent ranking. A response containing a
// Chat/Channel object is rejected instead of being skipped speculatively; the
// controller treats this optional feature as unavailable and keeps the normal
// alphabetic contact view.
bool parse_top_peers_result(const std::vector<std::uint8_t>& body,
                            TopPeersResult& result, std::string& error);

// Decodes an Updates object pushed by Telegram or returned by sendMessage.
// Every update type is walked; only the kinds in ApiUpdateKind carry data.
bool parse_updates(const std::vector<std::uint8_t>& body,
                   UpdatesResult& result, std::string& error);
bool parse_update_state(const std::vector<std::uint8_t>& body,
                        UpdateState& result, std::string& error);
bool parse_affected_messages(const std::vector<std::uint8_t>& body,
                             AffectedMessagesResult& result,
                             std::string& error);
bool parse_bool_result(const std::vector<std::uint8_t>& body, bool& result,
                       std::string& error);
bool parse_updates_difference(const std::vector<std::uint8_t>& body,
                              DifferenceResult& result,
                              std::string& error);
bool parse_channel_difference(const std::vector<std::uint8_t>& body,
                              ChannelDifferenceResult& result,
                              std::string& error);

}  // namespace tg3ds::mtproto
