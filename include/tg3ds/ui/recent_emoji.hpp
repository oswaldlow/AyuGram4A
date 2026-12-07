#pragma once
#include <string>
#include <vector>
namespace tg3ds::ui {
using RecentEmoji = std::vector<std::string>;
constexpr std::size_t kRecentEmojiLimit = 8;
bool remember_emoji(RecentEmoji& recent, const std::string& emoji);
bool load_recent_emoji(const std::string& path, RecentEmoji& recent);
bool save_recent_emoji(const std::string& path, const RecentEmoji& recent);
}
