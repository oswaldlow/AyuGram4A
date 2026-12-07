#pragma once

#include "tg3ds/model.hpp"
#include "tg3ds/ui/photo_viewport.hpp"

namespace tg3ds::ui {
// Call inside C3D_FrameBegin, once per UI frame. Cold media is queued to the CPU
// worker; at most one static texture upload and one TGS submission per frame.
void begin_media_frame();
#if defined(TG3DS_AUDIT_ACCEPTANCE)
struct AnimationStats { unsigned renders=0, loads=0; int frame=-1; std::uint64_t load_us=0,render_us=0,max_render_us=0,json_bytes=0; unsigned cache_hits=0,cached_frames=0,total_cached_frames=0,cache_bytes=0; bool scene_loaded=false; };
void set_media_animation_test_time(std::uint64_t now);
AnimationStats media_animation_stats(const std::string& path,int dimension);
#endif

// Media geometry is kept outside the conversation renderer so pagination and
// drawing use the same height for a photo, a voice placeholder, or an
// unsupported attachment.
float media_preview_height(const Message& message, float max_width);

// Draws an already downloaded thumbnail. JPEG decoding and the small VRAM
// texture cache are lazy; a missing/unsupported payload returns false so the
// caller can render the honest media placeholder from the design spec.
bool draw_media_thumbnail(const Message& message, float x, float y, float width,
                          float height, bool animate = true);

// Full photos are decoded from the SD-backed file through the same bounded
// stb_image/PICA200 conversion used by conversation previews.
bool media_file_available(const std::string& path);
bool draw_media_full(const Message& message, float x, float y, float width,
                     float height, PhotoViewport* viewport = nullptr);
bool media_full_loading();
void close_media_full();

// File viewer preview: static JPEG/PNG/WebP and incremental real GIF data.
// MP4 animations are deliberately not presented as a supported GIF codec.
bool draw_media_document_preview(const Message& message, float x, float y,
                                  float width, float height);
const std::string& media_document_preview_error();
bool media_document_preview_loading();
void restart_media_document_preview();
void close_media_document_preview();

void shutdown_media_renderer();

}  // namespace tg3ds::ui
