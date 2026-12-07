#pragma once

#include <cstddef>
#include <vector>

#include "tg3ds/model.hpp"

namespace tg3ds::ui {

// A compact destination picker. `targets` contains indexes into model.dialogs
// that have already been screened by TelegramUi for write capability and for
// not being the source conversation.
void draw_forward_picker_bottom(const AppModel& model, const Message& source,
                                const std::vector<std::size_t>& targets,
                                std::size_t selected);

}  // namespace tg3ds::ui
