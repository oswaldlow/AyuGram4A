#pragma once
#include "tg3ds/model.hpp"
#include <cstddef>
namespace tg3ds::ui {
std::size_t peer_profile_line_count(const AppModel& model);
void draw_peer_profile_top(const AppModel& model,std::size_t scroll);
void draw_peer_profile_bottom(const AppModel& model);
}
