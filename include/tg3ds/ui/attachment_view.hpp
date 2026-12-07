#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "tg3ds/app/upload.hpp"

namespace tg3ds::ui {

void draw_attachment_picker_top(
    const std::vector<app::upload::SourceFile>& sources,
    const std::vector<std::size_t>& visible, std::size_t selected,
    bool photos);
void draw_attachment_picker_bottom(
    const std::vector<app::upload::SourceFile>& sources,
    const std::vector<std::size_t>& visible, std::size_t selected,
    bool photos, const std::string& error);
void draw_attachment_preview_top(const app::upload::SourceFile& source,
                                 bool as_photo);
void draw_attachment_preview_bottom(const app::upload::SourceFile& source,
                                    bool as_photo,
                                    const std::string& caption);

}  // namespace tg3ds::ui
