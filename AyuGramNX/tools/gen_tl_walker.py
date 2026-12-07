#!/usr/bin/env python3
"""Emit the constructor table that lets the MTProto layer walk any Telegram API
object reachable from the types this client decodes.

Input:  tools/schema/api.tl  (provenance in tools/schema/SOURCE.md)
Output: include/tg3ds/mtproto/tl_schema_table.hpp

The table is data, not code: one generic walker in source/mtproto/tl_walker.cpp
interprets it. Only the transitive closure of ROOTS is emitted, so the 3DS
binary carries a few hundred constructors instead of the whole schema.
"""

from __future__ import annotations

import re
import sys
from collections import OrderedDict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCHEMA = ROOT / "tools" / "schema" / "api.tl"
OUTPUT = ROOT / "include" / "tg3ds" / "mtproto" / "tl_schema_table.hpp"

ROOTS = [
    "phone.PhoneCall", "messages.DhConfig", "InputPhoneCall", "InputUser",
    "users.UserFull", "messages.ChatFull",
    "Message", "Updates", "Update", "Dialog", "messages.Dialogs",
    "messages.Messages", "messages.ForumTopics", "User", "Chat",
    "updates.Difference", "updates.State",
    "updates.ChannelDifference",
    "messages.AffectedMessages", "messages.RecentStickers", "messages.FavedStickers",
    "messages.AllStickers", "messages.StickerSet",
    "contacts.Contacts", "contacts.TopPeers", "contacts.Found",
    "MessageMedia", "Peer",
    "contacts.ResolvedPeer", "messages.AvailableReactions",
    "messages.DialogFilters", "messages.TranscribedAudio",
    "auth.SentCode", "auth.Authorization", "account.Password",
    "PasswordKdfAlgo", "auth.LoginToken", "Config", "DcOption",
]

# Constructors whose ids and field indexes the C++ side addresses by name.
EXPORTS: dict[str, list[str]] = {
    'inputPeerSelf': [],
    'inputPeerChat': ['chat_id'],
    'inputPeerUser': ['user_id', 'access_hash'],
    'inputPeerChannel': ['channel_id', 'access_hash'],
    'contacts.resolvedPeer': ['peer', 'chats', 'users'],
    'messages.availableReactions': ['hash', 'reactions'],
    'messages.availableReactionsNotModified': [],
    'availableReaction': ['flags', 'reaction', 'title'],
    'messages.transcribedAudio': ['flags', 'transcription_id', 'text'],
    'messages.dialogFilters': ['flags', 'filters'],
    'dialogFilter': ['flags', 'id', 'title', 'emoticon', 'pinned_peers',
                     'include_peers', 'exclude_peers'],
    'dialogFilterChatlist': ['flags', 'id', 'title', 'emoticon',
                             'pinned_peers', 'include_peers'],

    'inputPhoneCall': [],
    'inputUser': [],
    'phone.phoneCall': ['phone_call'],
    'messages.dhConfig': [],
    'phoneCallEmpty': ['id'],
    'phoneCallWaiting': ['id', 'access_hash', 'admin_id', 'participant_id', 'date', 'video', 'receive_date'],
    'phoneCallRequested': ['id', 'access_hash', 'admin_id', 'participant_id', 'date', 'video', 'g_a_hash'],
    'phoneCallAccepted': ['id', 'access_hash', 'admin_id', 'participant_id', 'date', 'video', 'g_b'],
    'phoneCall': ['id', 'access_hash', 'admin_id', 'participant_id', 'date', 'video', 'g_a_or_b', 'key_fingerprint', 'start_date'],
    'phoneCallDiscarded': ['id'],
    'phoneConnection': ['id', 'tcp', 'port', 'ip', 'peer_tag'],
    'phoneConnectionWebrtc': ['id'],
    'phoneCallProtocol': ['min_layer', 'max_layer', 'udp_reflector', 'library_versions'],
    'updatePhoneCall': ['phone_call'],
    'updatePhoneCallSignalingData': ['phone_call_id', 'data'],
    'phoneCallDiscardReasonBusy': [],
    'phoneCallDiscardReasonMissed': [],
    'phoneCallDiscardReasonDisconnect': [],
    'phoneCallDiscardReasonHangup': [],

    'updateDraftMessage': ['flags', 'peer', 'top_msg_id', 'draft'],
    'draftMessage': ['flags', 'reply_to', 'message', 'entities', 'date'],
    'draftMessageEmpty': ['flags', 'date'],
    'inputReplyToMessage': ['flags', 'reply_to_msg_id', 'top_msg_id'],
    'updateUserTyping': ['user_id', 'top_msg_id', 'action'],
    'updateChatUserTyping': ['chat_id', 'from_id', 'action'],
    'updateChannelUserTyping': ['channel_id', 'top_msg_id', 'from_id', 'action'],
    'updateUserStatus': ['user_id', 'status'],
    'userStatusEmpty': [],
    'sendMessageTypingAction': [],
    'sendMessageCancelAction': [],
    'sendMessageRecordVideoAction': [],
    'sendMessageUploadVideoAction': [],
    'sendMessageRecordAudioAction': [],
    'sendMessageUploadAudioAction': [],
    'sendMessageUploadPhotoAction': [],
    'sendMessageUploadDocumentAction': [],
    'sendMessageGeoLocationAction': [],
    'sendMessageChooseContactAction': [],
    'sendMessageGamePlayAction': [],
    'sendMessageRecordRoundAction': [],
    'sendMessageUploadRoundAction': [],
    'sendMessageChooseStickerAction': [],
    'users.userFull': ['full_user', 'chats', 'users'],
    'messages.chatFull': ['full_chat', 'chats', 'users'],
    'userFull': ['id', 'about', 'flags', 'common_chats_count'],
    'chatFull': ['id', 'about'],
    'channelFull': ['id', 'about', 'participants_count', 'admins_count', 'online_count', 'flags', 'flags2'],
    'chatParticipant': ['user_id'],
    'chatParticipantCreator': ['user_id'],
    'chatParticipantAdmin': ['user_id'],
    'chatParticipantsForbidden': [],
    'chatParticipants': [],
    'userStatusOnline': ['expires'],
    'userStatusOffline': ['was_online'],
    'userStatusRecently': [],
    'userStatusLastWeek': [],
    'userStatusLastMonth': [],
    'poll': ['id', 'flags', 'question', 'answers'],
    'pollAnswer': ['flags', 'text', 'option'],
    'pollResults': ['flags', 'results', 'total_voters'],
    'pollAnswerVoters': ['flags', 'option', 'voters'],
    'textWithEntities': ['text'],
    'geoPoint': ['long', 'lat'],
    'replyInlineMarkup': ['flags', 'rows'],
    'replyKeyboardMarkup': ['flags', 'rows', 'placeholder'],
    'replyKeyboardForceReply': ['flags', 'placeholder'],
    'replyKeyboardHide': ['flags'],
    'keyboardButtonRow': ['buttons'],
    'keyboardInlineButtonRow': ['buttons'],
    'keyboardButton': ['text', 'type'],
    'keyboardInlineButton': ['text', 'type'],
    'buttonTypeDefault': [],
    'buttonTypeRequestPhone': [],
    'buttonTypeRequestGeoLocation': [],
    'buttonTypeSimpleWebView': ['url'],
    'inlineButtonTypeUrl': ['url'],
    'inlineButtonTypeUrlAuth': ['url'],
    'inlineButtonTypeWebView': ['url'],
    'inlineButtonTypeCallback': ['flags', 'data'],
    'inlineButtonTypeCopy': ['copy_text'],
    'inlineButtonTypeSwitchInline': ['query'],
    'inlineButtonTypeUserProfile': ['user_id'],
    'inlineButtonTypeGame': [],
    'inlineButtonTypeBuy': [],
    'inlineButtonTypeDisabled': [],
    "message": ["flags", "id", "from_id", "peer_id", "reply_to", "date", "message",
                "media", "entities", "edit_date", "post_author", "reply_markup",
                "grouped_id"],
    "messageService": ["flags", "id", "from_id", "peer_id", "reply_to", "date", "action"],
    "messageReplyHeader": ["reply_to_msg_id", "reply_to_top_id"],
    "messageEmpty": ["id"],
    "peerUser": ["user_id"],
    "peerChat": ["chat_id"],
    "peerChannel": ["channel_id"],
    "user": ["flags", "id", "access_hash", "first_name", "last_name",
             "username", "phone", "status"],
    "userEmpty": ["id"],
    "chatEmpty": ["id"],
    "chat": ["flags", "id", "title", "participants_count"],
    "chatForbidden": ["id", "title"],
    "channel": ["flags", "flags2", "id", "access_hash", "title", "username", "participants_count"],
    "channelForbidden": ["flags", "id", "access_hash", "title"],
    "community": ["flags", "flags2", "id", "access_hash", "title"],
    "communityForbidden": ["flags", "id", "access_hash", "title"],
    "dialog": ["flags", "peer", "top_message", "read_inbox_max_id",
               "read_outbox_max_id", "unread_count", "pts", "notify_settings",
               "folder_id"],
    "peerNotifySettings": ["flags", "mute_until"],
    "updateNotifySettings": ["peer", "notify_settings"],
    "notifyPeer": ["peer"],
    "notifyUsers": [],
    "notifyChats": [],
    "notifyBroadcasts": [],
    "notifyForumTopic": ["peer", "top_msg_id"],
    "updateReadChannelDiscussionInbox": ["channel_id", "top_msg_id", "read_max_id"],
    "updateReadChannelDiscussionOutbox": ["channel_id", "top_msg_id", "read_max_id"],
    "dialogPeer": ["peer"],
    "dialogFolder": [],
    "forumTopic": ["flags", "id", "date", "title", "icon_color",
                   "icon_emoji_id", "top_message", "read_inbox_max_id",
                   "read_outbox_max_id", "unread_count",
                   "unread_mentions_count", "unread_reactions_count", "notify_settings"],
    "folderPeer": ["peer", "folder_id"],
    "updateShortMessage": ["flags", "id", "user_id", "reply_to", "message", "pts",
                           "pts_count", "date"],
    "updateShortChatMessage": ["flags", "id", "from_id", "chat_id",
                               "reply_to", "message", "pts", "pts_count", "date"],
    "updateShortSentMessage": ["flags", "id", "pts", "pts_count", "date"],
    "updateShort": ["update", "date"],
    "updates": ["updates", "users", "chats", "date", "seq"],
    "updatesCombined": ["updates", "users", "chats", "date", "seq_start",
                        "seq"],
    "updatesTooLong": [],
    "updateNewMessage": ["message", "pts", "pts_count"],
    "updateMessageID": ["id", "random_id"],
    "updateEditMessage": ["message", "pts", "pts_count"],
    "updateNewChannelMessage": ["message", "pts", "pts_count"],
    "updateEditChannelMessage": ["message", "pts", "pts_count"],
    "updateChannelTooLong": ["flags", "channel_id", "pts"],
    "updateReadChannelInbox": ["flags", "channel_id", "max_id",
                                "still_unread_count", "pts"],
    "updateReadChannelOutbox": ["channel_id", "max_id"],
    "updateDeleteChannelMessages": ["channel_id", "messages", "pts",
                                     "pts_count"],
    "updateChannelWebPage": ["channel_id", "pts", "pts_count"],
    "updateChannelReadMessagesContents": ["flags", "channel_id", "messages"],
    "updateChannelAvailableMessages": ["channel_id", "available_min_id"],
    "updatePinnedChannelMessages": ["flags", "channel_id", "messages",
                                     "pts", "pts_count"],
    "updateDeleteMessages": ["messages", "pts", "pts_count"],
    "updateWebPage": ["pts", "pts_count"],
    "updateReadMessagesContents": ["messages", "pts", "pts_count"],
    "updateFolderPeers": ["folder_peers", "pts", "pts_count"],
    "updateDialogPinned": ["flags", "folder_id", "peer"],
    "updatePinnedDialogs": ["flags", "folder_id", "order"],
    "updatePinnedMessages": ["flags", "peer", "messages", "pts",
                             "pts_count"],
    "updateReadHistoryInbox": ["peer", "max_id", "still_unread_count", "pts",
                               "pts_count"],
    "updateReadHistoryOutbox": ["peer", "max_id", "pts", "pts_count"],
    "updateUserName": ["user_id", "first_name", "last_name"],
    "updates.state": ["pts", "qts", "date", "seq", "unread_count"],
    "updates.differenceEmpty": ["date", "seq"],
    "updates.difference": ["new_messages", "other_updates", "users", "chats",
                           "state"],
    "updates.differenceSlice": ["new_messages", "other_updates", "users",
                                "chats", "intermediate_state"],
    "updates.differenceTooLong": ["pts"],
    "updates.channelDifferenceEmpty": ["flags", "pts", "timeout"],
    "updates.channelDifferenceTooLong": ["flags", "timeout", "dialog",
                                          "messages", "chats", "users"],
    "updates.channelDifference": ["flags", "pts", "timeout",
                                   "new_messages", "other_updates", "chats",
                                   "users"],
    "messages.affectedMessages": ["pts", "pts_count"],
    "messages.dialogs": ["dialogs", "messages", "chats", "users"],
    "messages.dialogsSlice": ["count", "dialogs", "messages", "chats",
                              "users"],
    "messages.dialogsNotModified": ["count"],
    "messages.messages": ["messages", "chats", "users"],
    "messages.messagesSlice": ["flags", "count", "messages", "chats", "users"],
    "messages.channelMessages": ["flags", "pts", "count", "messages", "chats",
                                 "users"],
    "messages.messagesNotModified": ["count"],
    "messages.forumTopics": ["flags", "count", "topics", "messages",
                              "chats", "users", "pts"],
    "messages.recentStickers": ["hash", "stickers"],
    "messages.recentStickersNotModified": [],
    "messages.favedStickers": ["hash", "stickers"],
    "messages.favedStickersNotModified": [],
    "messages.allStickers": ["hash", "sets"],
    "messages.allStickersNotModified": [],
    "stickerSet": ["flags", "id", "access_hash", "title", "short_name",
                   "count", "hash"],
    "messages.stickerSet": ["set", "documents"],
    "messages.stickerSetNotModified": [],
    "document": ["id", "access_hash", "file_reference", "mime_type",
                 "size", "thumbs", "dc_id", "attributes"],
    "photoSize": ["type", "w", "h", "size"],
    "photoCachedSize": ["type", "w", "h", "bytes"],
    "documentAttributeFilename": ["file_name"],
    "documentAttributeSticker": ["alt"],
    "documentAttributeAudio": ["flags", "duration", "title", "performer"],
    "documentAttributeVideo": ["flags"],
    "documentAttributeAnimated": [],
    "documentAttributeCustomEmoji": ["alt"],
    "contacts.contacts": ["contacts", "saved_count", "users"],
    "contacts.contactsNotModified": [],
    "contact": ["user_id", "mutual"],
    "contacts.found": ["my_results", "results", "chats", "users"],
    "contacts.topPeers": ["categories", "chats", "users"],
    "contacts.topPeersDisabled": [], "contacts.topPeersNotModified": [],
    "topPeerCategoryPeers": ["category", "count", "peers"],
    "topPeer": ["peer", "rating"],
    "topPeerCategoryCorrespondents": [],
    "messageMediaPhoto": [], "messageMediaDocument": ["document"],
    "messageMediaGeo": ["geo"],
    "messageMediaContact": ["phone_number", "first_name", "last_name", "user_id"], "messageMediaWebPage": [],
    "messageMediaPoll": ["poll", "results"],
    "messageMediaGeoLive": ["geo", "period"],
    "messageMediaVenue": ["geo", "title", "address"],
    "messageMediaGame": [], "messageMediaInvoice": ["title"],
    "messageMediaDice": ["emoticon"], "messageMediaStory": [],
    "messageMediaGiveaway": [], "messageMediaGiveawayResults": [],
    "messageMediaPaidMedia": [], "messageMediaUnsupported": [],
    "messageMediaEmpty": [],
    "messageActionPinMessage": [], "messageActionContactSignUp": [],
    "messageActionPhoneCall": ["flags"], "messageActionHistoryClear": [],
    "messageActionChatAddUser": [], "messageActionChatCreate": ["title"],
    "messageActionGiftPremium": [], "messageActionSetMessagesTTL": [],
    "auth.sentCode": ["flags", "type", "phone_code_hash", "next_type",
                       "timeout"],
    "auth.sentCodeSuccess": ["authorization"],
    "auth.sentCodePaymentRequired": ["phone_code_hash"],
    "auth.authorization": ["flags", "user"],
    "auth.authorizationSignUpRequired": ["flags"],
    "auth.loginToken": ["expires", "token"],
    "auth.loginTokenMigrateTo": ["dc_id", "token"],
    "auth.loginTokenSuccess": ["authorization"],
    "config": ["flags", "date", "expires", "test_mode", "this_dc",
               "dc_options"],
    "dcOption": ["flags", "id", "ip_address", "port", "secret"],
    "updateLoginToken": [],
    "updateFavedStickers": [],
    "passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow":
        ["salt1", "salt2", "g", "p"],
    "passwordKdfAlgoUnknown": [],
    "account.password": ["flags", "current_algo", "srp_B", "srp_id",
                          "hint"],
}

KIND = {
    "int": 1, "long": 2, "double": 3, "int128": 4, "int256": 5, "string": 6,
    "bytes": 6, "Bool": 7, "true": 8, "#": 9, "Vector": 10, "Object": 11,
    "bare_vector": 12, "any": 13,
}
PRIMITIVE_ELEMS = {"int", "long", "double", "string", "bytes", "Bool"}


class Field:
    def __init__(self, name: str, spec: str):
        self.name = name
        self.cond_flags: str | None = None
        self.cond_bit = 0
        self.kind = 0
        self.elem_kind = 0
        self.type_name: str | None = None
        self.elem_type_name: str | None = None
        match = re.fullmatch(r"(flags\d*)\.(\d+)\?(.+)", spec)
        if match:
            self.cond_flags = match.group(1)
            self.cond_bit = int(match.group(2))
            spec = match.group(3)
        self.parse(spec)

    def parse(self, spec: str) -> None:
        if spec in ("int", "long", "double", "int128", "int256", "string",
                    "bytes", "Bool", "true", "#"):
            self.kind = KIND[spec]
            return
        if spec in ("Object", "!X", "X"):
            self.kind = KIND["any"]
            return
        vector = re.fullmatch(r"(Vector|vector)<(.+)>", spec)
        if vector:
            self.kind = KIND["Vector"] if vector.group(1) == "Vector" \
                else KIND["bare_vector"]
            elem = vector.group(2)
            if elem in PRIMITIVE_ELEMS:
                self.elem_kind = KIND[elem]
            elif elem.startswith("%") or "<" in elem:
                raise SystemExit(f"unsupported vector element {spec}")
            else:
                self.elem_kind = KIND["Object"]
                self.elem_type_name = elem
            return
        if spec.startswith("%"):
            raise SystemExit(f"bare type reference not supported: {spec}")
        self.kind = KIND["Object"]
        self.type_name = spec


class Constructor:
    def __init__(self, name: str, ident: int, fields: list[Field],
                 result: str):
        self.name = name
        self.id = ident
        self.fields = fields
        self.result = result


SCHEMA_LAYER = 0


def parse_schema(path: Path) -> tuple[dict[str, Constructor], dict[str, list[Constructor]]]:
    global SCHEMA_LAYER
    constructors: dict[str, Constructor] = OrderedDict()
    by_type: dict[str, list[Constructor]] = OrderedDict()
    text = path.read_text(encoding="utf-8")
    # The layer marker sits at the very end, after the functions section.
    layer = re.search(r"//\s*LAYER\s+(\d+)", text)
    if layer:
        SCHEMA_LAYER = int(layer.group(1))
    for raw in text.splitlines():
        line = raw.split("//", 1)[0].strip()
        if not line:
            continue
        if line.startswith("---functions---"):
            break
        if line.startswith("---"):
            continue
        if not line.endswith(";") or "=" not in line:
            continue
        lhs, result = line[:-1].rsplit("=", 1)
        result = result.strip()
        tokens = lhs.split()
        head = tokens[0]
        if "#" not in head:
            continue  # builtins such as `int ? = Int;`
        name, hex_id = head.split("#", 1)
        if any(token.startswith("{") for token in tokens[1:]):
            continue  # generic definitions (vector) are handled natively
        fields = []
        for token in tokens[1:]:
            if ":" not in token:
                raise SystemExit(f"unexpected token {token!r} in {line}")
            field_name, spec = token.split(":", 1)
            fields.append(Field(field_name, spec))
        constructor = Constructor(name, int(hex_id, 16), fields, result)
        constructors[name] = constructor
        by_type.setdefault(result, []).append(constructor)
    return constructors, by_type


def closure(by_type: dict[str, list[Constructor]]) -> list[str]:
    wanted: list[str] = []
    pending = list(ROOTS)
    seen = set()
    while pending:
        type_name = pending.pop()
        if type_name in seen:
            continue
        if type_name not in by_type:
            raise SystemExit(f"type {type_name} is not in the schema")
        seen.add(type_name)
        wanted.append(type_name)
        for constructor in by_type[type_name]:
            for field in constructor.fields:
                for reference in (field.type_name, field.elem_type_name):
                    if reference and reference not in seen:
                        pending.append(reference)
    return sorted(wanted)


def cxx_name(name: str) -> str:
    return name.replace(".", "_")


def main() -> None:
    constructors, by_type = parse_schema(SCHEMA)
    if SCHEMA_LAYER == 0:
        raise SystemExit("schema has no // LAYER line")
    types = closure(by_type)
    type_index = {name: index for index, name in enumerate(types)}

    fields_out: list[str] = []
    ctors: list[tuple[int, int, int, int, str]] = []
    for type_name in types:
        for constructor in by_type[type_name]:
            first = len(fields_out)
            flag_names: list[str] = []
            for field in constructor.fields:
                cond = 0
                if field.cond_flags is not None:
                    if field.cond_flags not in flag_names:
                        raise SystemExit(
                            f"{constructor.name}: {field.name} refers to "
                            f"{field.cond_flags} before it is declared")
                    cond = flag_names.index(field.cond_flags) + 1
                if field.kind == KIND["#"]:
                    flag_names.append(field.name)
                ftype = 0xFFFF
                if field.type_name:
                    ftype = type_index[field.type_name]
                etype = 0xFFFF
                if field.elem_type_name:
                    etype = type_index[field.elem_type_name]
                fields_out.append(
                    f"    {{{field.kind}, {cond}, {field.cond_bit}, "
                    f"{field.elem_kind}, {ftype}, {etype}}},  "
                    f"// {constructor.name}.{field.name}")
            ctors.append((constructor.id, type_index[type_name], first,
                          len(constructor.fields), constructor.name))
    ctors.sort(key=lambda entry: entry[0])
    ids = [entry[0] for entry in ctors]
    if len(ids) != len(set(ids)):
        raise SystemExit("duplicate constructor ids in closure")

    lines = [
        "// Generated by tools/gen_tl_walker.py from tools/schema/api.tl.",
        "// Do not edit by hand; rerun the generator after refreshing the schema.",
        "#pragma once",
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        "namespace tg3ds::mtproto::tl_schema {",
        "",
        "struct Field {",
        "    std::uint8_t kind;",
        "    std::uint8_t cond;       // 0: unconditional, else 1-based flags field",
        "    std::uint8_t bit;",
        "    std::uint8_t elem_kind;  // vectors only",
        "    std::uint16_t type;      // Object fields: expected result type",
        "    std::uint16_t elem_type; // vectors of objects: expected element type",
        "};",
        "",
        "struct Constructor {",
        "    std::uint32_t id;",
        "    std::uint16_t type;",
        "    std::uint16_t first_field;",
        "    std::uint16_t field_count;",
        "};",
        "",
        "constexpr std::uint16_t kAnyType = 0xffffU;",
        f"constexpr std::int32_t kSchemaLayer = {SCHEMA_LAYER};",
        f"constexpr std::size_t kTypeCount = {len(types)};",
        f"constexpr std::size_t kFieldCount = {len(fields_out)};",
        f"constexpr std::size_t kConstructorCount = {len(ctors)};",
        "",
        "namespace type {",
    ]
    for name in types:
        lines.append(f"constexpr std::uint16_t {cxx_name(name)} = {type_index[name]};")
    lines += ["}  // namespace type", "", "namespace ctor {"]
    for name, spec in EXPORTS.items():
        if name not in constructors:
            raise SystemExit(f"export {name} is not in the schema")
        constructor = constructors[name]
        if constructor.result not in type_index:
            raise SystemExit(f"export {name} is outside the closure")
        lines.append(f"constexpr std::uint32_t {cxx_name(name)} = 0x{constructor.id:08x}U;")
    lines += ["}  // namespace ctor", "", "namespace field {"]
    for name, spec in EXPORTS.items():
        constructor = constructors[name]
        names = [field.name for field in constructor.fields]
        for field_name in spec:
            if field_name not in names:
                raise SystemExit(f"{name} has no field {field_name}")
            lines.append(
                f"constexpr std::uint16_t {cxx_name(name)}_{field_name} = "
                f"{names.index(field_name)};")
    lines += ["}  // namespace field", "",
              "inline constexpr Field kFields[] = {"]
    lines += fields_out
    lines += ["};", "", "inline constexpr Constructor kConstructors[] = {"]
    for ident, tindex, first, count, name in ctors:
        lines.append(f"    {{0x{ident:08x}U, {tindex}, {first}, {count}}},  // {name}")
    lines += ["};", "", "}  // namespace tg3ds::mtproto::tl_schema", ""]
    OUTPUT.write_text("\n".join(lines), encoding="utf-8")
    print(f"types={len(types)} constructors={len(ctors)} fields={len(fields_out)}")
    print(f"wrote {OUTPUT.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
