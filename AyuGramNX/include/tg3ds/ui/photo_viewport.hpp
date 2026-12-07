#pragma once

namespace tg3ds::ui {

struct PhotoRect { float x, y, width, height; };

// Pan is in screen pixels. One cached full-photo texture serves every view;
// zooming never decodes the file again or allocates a texture per zoom level.
class PhotoViewport {
public:
    static constexpr float width = 392.0f;
    static constexpr float height = 214.0f;
    void reset();
    void set_image_size(int width, int height);
    void zoom_by(float factor);
    void pan_by(float dx, float dy);
    float zoom() const { return zoom_; }
    PhotoRect image_rect() const;
private:
    void clamp();
    int image_width_ = 1;
    int image_height_ = 1;
    float zoom_ = 1.0f;
    float pan_x_ = 0.0f;
    float pan_y_ = 0.0f;
};

}  // namespace tg3ds::ui
