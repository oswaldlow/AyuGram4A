#pragma once
#include <cstddef>
#include <string>
#include "tg3ds/model.hpp"

namespace tg3ds::ui {
enum class MediaViewAction { None, Download, PlayAudio, RestartAnimation };
constexpr std::size_t kMediaViewVisibleLines = 7;
// A or touch x12..308/y176..212 executes this action. Download is dispatched
// through the controller; PlayAudio uses toggle_audio_player(local_path),
// RestartAnimation uses restart_media_document_preview().
MediaViewAction media_view_primary_action(const Message& message);
void draw_media_view_top(const Message& message, const std::string& status = {});
void draw_media_view_bottom(const Message& message, std::size_t first_line = 0);
std::size_t media_view_line_count(const Message& message);
// Call on close or chat switch to release the animation canvases/texture.
void close_media_view();
}  // namespace tg3ds::ui
