#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tg3ds::mtproto {

constexpr std::uint32_t kMsgContainerConstructor = 0x73f1f8dc;
constexpr std::size_t kMaxContainerMessages = 64;

struct ContainerMessage {
    std::int64_t message_id = 0;
    std::int32_t sequence_number = 0;
    std::vector<std::uint8_t> body;
};

// Decodes the MTProto msg_container payload before any nested message is
// dispatched. Keeping the whole container valid first prevents a malformed
// tail from partially delivering an otherwise valid prefix.
bool parse_message_container(std::int64_t container_message_id,
                             const std::vector<std::uint8_t>& body,
                             std::vector<ContainerMessage>& messages,
                             std::string& error);

}  // namespace tg3ds::mtproto
