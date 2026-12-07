#include "tg3ds/ui/photo_viewport.hpp"
#include <algorithm>
#include <cmath>

namespace tg3ds::ui {
void PhotoViewport::reset() { zoom_ = 1.0f; pan_x_ = pan_y_ = 0.0f; }
void PhotoViewport::set_image_size(int w, int h) {
    image_width_ = std::max(1, w);
    image_height_ = std::max(1, h);
    clamp();
}
PhotoRect PhotoViewport::image_rect() const {
    const float scale = std::min(width / image_width_, height / image_height_) * zoom_;
    const float w = image_width_ * scale, h = image_height_ * scale;
    return {(width - w) * 0.5f + pan_x_, (height - h) * 0.5f + pan_y_, w, h};
}
void PhotoViewport::clamp() {
    const PhotoRect r = image_rect();
    const float x = std::max(0.0f, (r.width - width) * 0.5f);
    const float y = std::max(0.0f, (r.height - height) * 0.5f);
    pan_x_ = std::clamp(pan_x_, -x, x);
    pan_y_ = std::clamp(pan_y_, -y, y);
}
void PhotoViewport::zoom_by(float factor) {
    if (!std::isfinite(factor) || factor <= 0) return;
    const float next = std::clamp(zoom_ * factor, 1.0f, 8.0f);
    pan_x_ *= next / zoom_;
    pan_y_ *= next / zoom_;
    zoom_ = next;
    clamp();
}
void PhotoViewport::pan_by(float dx, float dy) {
    if (!std::isfinite(dx) || !std::isfinite(dy)) return;
    pan_x_ += dx;
    pan_y_ += dy;
    clamp();
}
}  // namespace tg3ds::ui
