#pragma once
#include "tg3ds/model.hpp"
namespace tg3ds::ui {
// Preserve untouched semantic entities and resize formatting around a native
// keyboard edit. Offsets are always UTF-16, including non-BMP characters.
std::vector<MessageEntity> remap_edited_entities(const std::string& original,
    const std::string& edited, const std::vector<MessageEntity>& entities);
}
