#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "tg3ds/ui/draft_editor.hpp"
#include "tg3ds/model.hpp"

namespace tg3ds::ui {

enum class UiActionType {
    None,
    LoadAvatar,
    StartCall,
    AcceptCall,
    HangupCall,
    MuteCall,
    CloseCall,
    Exit,
    SelectPrevious,
    SelectNext,
    SelectPagePrevious,
    SelectPageNext,
    SetDialogSection,
    OpenDialog,
    OpenDialogAt,
    SelectForumTopicPrevious,
    SelectForumTopicNext,
    SelectForumTopicPagePrevious,
    SelectForumTopicPageNext,
    OpenForumTopic,
    BackToForumTopics,
    LoadMoreForumTopics,
    ToggleDialogPin,
    BackToDialogs,
    BackToInbox,
    // Opens the archive without needing its row. The row is only in the list
    // while the section is "All" — `dialog_in_section` puts a folder in no
    // other — so an interface that reaches the archive from a strip of chips
    // cannot go through `OpenDialogAt` on it.
    OpenArchive,
    LoadOlderMessages,
    LoadLatestMessages,
    SetHistoryAnchor,
    MarkVisibleRead,
    SetMediaViewport,
    RequestStorageStats,
    UserActivity,
    ReadMediaContents,
    ViewSponsoredMessage,
    ClickSponsoredMessage,
    ReportSponsoredMessage,
    OpenSponsoredLink,
    LoadSponsoredMedia,
    LoadPeerProfile,
    ClearPeerProfile,
    SearchMessages,
    LoadMoreMessageSearch,
    ClearMessageSearch,
    JumpToMessage,
    VoteInPoll,
    ActivateBotButton,
    BeginDraft,
    UpdateDraft,
    EndDraft,
    ResolveDraft,
    Compose,
    ComposeAttachment,
    ComposeVoice,
    PreviewSticker,
    LoadRecentStickers,
    LoadFavedStickers,
    LoadStickerPacks,
    LoadCustomEmojiPacks,
    OpenStickerPack,
    ComposeSticker,
    ToggleStickerFavorite,
    DownloadMedia,
    RetryMessage,
    EditMessage,
    DeleteMessage,
    // These act on a confirmed Telegram message.  EditMessage/DeleteMessage
    // above remain local-outbox recovery operations and must never mutate a
    // server message by accident.
    EditConfirmedMessage,
    DeleteConfirmedMessage,
    // Preserves Telegram's native forward header instead of duplicating a
    // text body. `dialog_index` is the source and `target_dialog_index` is
    // the destination selected by the forward picker.
    ForwardConfirmedMessage,
    // Sends one standard reaction or an empty selection to remove this
    // account's reaction. Unlike messages, reactions are never put in the
    // durable outbox: the UI changes only after Telegram confirms Updates.
    ReactToMessage,
    FilterContacts,
    ClearContactFilter,
    Refresh,
    Reconnect,
    StartLogin,
    RefreshLoginQr,
    UsePhoneLogin,
    ReadCachedChats,
    SubmitLogin,
    CancelLogin,
    // Who a @username is. The name travels in `draft`; the answer lands in
    // `resolved_peer_*` on the model, keyed by that same name so a late reply
    // for a different name cannot be mistaken for this one.
    ResolveUsername,
    // Which reactions the account may send, and the account's chat folders.
    LoadAvailableReactions,
    LoadDialogFilters,
    // Telegram's speech-to-text for one voice message. The message travels in
    // `value`, like a reaction, and the whole history contract applies.
    TranscribeAudio,
    // Removes a conversation. `dialog_index` and `dialog_id` name it, and
    // `value` non-zero asks Telegram to remove it for the other side too —
    // which it permits only in a private chat. Irreversible; the interface is
    // expected to have asked.
    DeleteChat,
    ClearCachedHistory,
    SetHistoryRetention,
    Logout,
    // AyuGram NX: a setting changed that alters how the open chat is
    // projected (filters, saved history, marks). Rebuilds the model only.
    AyuSettingsChanged,
};

struct UiAction {
    MessageSearchFilter search_filter = MessageSearchFilter::Text;
    UiActionType type = UiActionType::None;
    std::size_t dialog_index = 0;
    std::size_t target_dialog_index = 0;
    std::int64_t target_dialog_id = 0;
    std::int64_t dialog_id = 0;
    std::string draft;
    std::vector<DraftEntity> entities;
    std::vector<MessageEntity> message_entities;
    std::vector<std::size_t> choices;
    std::vector<std::int64_t> message_ids;
    std::vector<std::uint8_t> random_id;
    std::vector<std::uint8_t> report_option;
    std::int32_t value = 0;
    // A positive server message id means this compose action is a reply. It
    // travels with every payload type so a picker cannot silently drop it.
    std::int32_t reply_to_message_id = 0;
    // Captured when the user submits, rather than inferred later when the
    // queued action is dispatched. Positive values bind the payload to that
    // forum topic; zero is an ordinary conversation.
    std::int32_t topic_id = 0;
    std::string path;
    std::int32_t media_duration = 0;
    std::vector<std::uint8_t> media_waveform;
    std::string media_checksum;
    std::int64_t document_id = 0;
    std::int64_t account_id = 0;
    std::uint64_t avatar_ticket = 0;
    std::uint64_t draft_revision = 0;

    UiAction() = default;
    UiAction(UiActionType next_type, std::size_t next_dialog_index = 0,
             std::string next_draft = {}, std::int32_t next_value = 0,
             std::string next_path = {})
        : type(next_type),
          dialog_index(next_dialog_index),
          draft(std::move(next_draft)),
          value(next_value),
          path(std::move(next_path)) {}
};

}  // namespace tg3ds::ui
