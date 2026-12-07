#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tg3ds/mtproto/api.hpp"
#include "tg3ds/mtproto/tl.hpp"

namespace tg3ds::mtproto {

bool parse_media_object(TlReader& reader, ApiMedia& media, std::string& error);
bool parse_photo_object(TlReader& reader, ApiMedia& media, std::string& error);
bool parse_text_entity_vector(TlReader& reader, const std::string& text,
                              std::vector<ApiTextEntity>& entities,
                              std::string& error);

// Reads a boxed Vector<Message> with the schema walker. A message the table
// cannot walk aborts the vector: when the vector holds a single record the
// fields captured before the failure become a placeholder message, otherwise
// `needs_single_record` asks the caller to re-read one record at a time.
// `complete` reports whether the reader is still positioned right after the
// vector, i.e. whether the objects that follow it can be read.
bool parse_message_vector(TlReader& reader, std::vector<ApiMessage>& messages,
                          std::int32_t max_count, bool& needs_single_record,
                          bool& complete, std::string& error);

bool parse_user_vector(TlReader& reader, std::vector<ApiUser>& users,
                       std::string& error);
bool parse_chat_vector(TlReader& reader, std::vector<ApiChat>& chats,
                       std::string& error);
bool parse_forum_topic_vector(TlReader& reader,
                              std::vector<ApiForumTopic>& topics,
                              std::string& error);
void annotate_sender_titles(std::vector<ApiMessage>& messages,
                            const std::vector<ApiUser>& users);

// True when a raw MTProto body starts with an Updates constructor (or a
// gzip wrapper), i.e. it is something the controller should interpret.
bool is_updates_constructor(std::uint32_t constructor);

}  // namespace tg3ds::mtproto
