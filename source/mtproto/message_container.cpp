#include "tg3ds/mtproto/message_container.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "tg3ds/mtproto/tl.hpp"

namespace tg3ds::mtproto {

bool parse_message_container(std::int64_t container_message_id,
                             const std::vector<std::uint8_t>& body,
                             std::vector<ContainerMessage>& messages,
                             std::string& error) {
    messages.clear();
    if (container_message_id <= 0 || (container_message_id & 1) == 0) {
        error = "invalid msg_container id";
        return false;
    }

    TlReader reader(body);
    std::uint32_t constructor = 0;
    std::int32_t count = 0;
    if (!reader.get_u32(constructor) || constructor != kMsgContainerConstructor ||
        !reader.get_i32(count) || count < 0 ||
        count > static_cast<std::int32_t>(kMaxContainerMessages)) {
        error = "malformed msg_container";
        return false;
    }

    std::vector<ContainerMessage> parsed;
    parsed.reserve(static_cast<std::size_t>(count));
    for (std::int32_t index = 0; index < count; ++index) {
        ContainerMessage nested;
        std::int32_t nested_size = 0;
        if (!reader.get_i64(nested.message_id) ||
            !reader.get_i32(nested.sequence_number) ||
            !reader.get_i32(nested_size) || nested.message_id <= 0 ||
            (nested.message_id & 1) == 0 ||
            nested.message_id >= container_message_id ||
            nested.sequence_number < 0 || nested_size < 0 ||
            nested_size % 4 != 0 ||
            static_cast<std::size_t>(nested_size) > reader.remaining() ||
            !reader.get_raw(nested.body,
                            static_cast<std::size_t>(nested_size))) {
            error = "malformed nested MTProto message";
            return false;
        }
        if (std::any_of(parsed.begin(), parsed.end(),
                        [&nested](const ContainerMessage& prior) {
                            return prior.message_id == nested.message_id;
                        })) {
            error = "duplicate nested MTProto message";
            return false;
        }
        parsed.push_back(std::move(nested));
    }
    if (reader.remaining() != 0 || !reader.ok()) {
        error = "malformed msg_container";
        return false;
    }

    messages = std::move(parsed);
    error.clear();
    return true;
}

}  // namespace tg3ds::mtproto
