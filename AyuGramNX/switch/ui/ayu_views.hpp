// AyuGram NX — screens that belong to AyuGram's features.
#pragma once

#include <functional>

#include "tg3ds/model.hpp"

namespace sporegram::ui::ayu_views {

// The saved earlier versions of a message, oldest first, then the current
// text. Modal: B or A closes. `keep_alive` services the connection meanwhile.
void show_versions(const tg3ds::Message& message,
                   const std::function<void()>& keep_alive);

}  // namespace sporegram::ui::ayu_views
