// Sporegram — pictures in the conversation.
//
// Two sources, in order of what is available:
//
//   1. `MessageMedia::thumbnail` — a small JPEG that arrives **inside the
//      message**. The controller fetches it by itself for everything named in
//      `SetMediaViewport`, so a picture appears without anyone pressing
//      anything.
//   2. `MessageMedia::local_path` — the full image, once `DownloadMedia` has
//      put it on the card. Only the viewer asks for this; a bubble is a few
//      hundred pixels wide and has no use for it.
//
// Textures live in a fixed set of slots keyed on what the picture is, so
// scrolling a conversation twice does not decode it twice. A slot in use this
// frame is never evicted, which is what stops a page taller than the cache from
// thrashing against itself.
//
// At most one image is decoded per frame. The resampler in image_decode.cpp
// walks every destination pixel four times, which is tens of milliseconds for a
// large picture; a scroll that uncovered six of them would otherwise drop six
// frames in a row. They arrive over the next few frames instead.

#pragma once

#include <cstddef>
#include <string>

#include "tg3ds/model.hpp"

namespace sporegram::ui::media {

// Opens the frame: releases slots nothing has asked for recently. Call once per
// drawn frame, before the first draw_photo.
void begin_frame();
void shutdown();

// Frame 10's animation switch. Off, the animated formats draw their static
// thumbnail and no player is started — the batteries the deck's caption talks
// about are spent in the players, not in the drawing.
void set_animation_enabled(bool enabled);

// Whether this message has a picture worth giving room to at all.
bool has_photo(const tg3ds::Message& message);

// Draws the thumbnail fitted inside the box, preserving its aspect ratio and
// centring it. Returns false when nothing is available to draw yet — the caller
// then has a placeholder to put there instead, which is not the same thing as
// an error.
bool draw_photo(const tg3ds::Message& message, float x, float y, float width,
                float height);

// The same picture at the largest size the decoder will produce, for the
// viewer. Falls back to the thumbnail when the full file is not downloaded yet,
// or when it is too large for the decoder — a slightly soft picture beats an
// empty screen.
bool draw_photo_full(const tg3ds::Message& message, float x, float y,
                     float width, float height);

// Stickers, static and animated alike. Drawn bare, without a bubble: Telegram
// treats a sticker as a picture standing on its own, and a box around it looks
// like a mistake.
bool has_sticker(const tg3ds::Message& message);

// Side of the square a sticker wants, never more than `limit`.
float sticker_side(const tg3ds::Message& message, float limit);

// Returns false while there is nothing to draw yet — the file is still coming
// down, or its first frame has not been rasterised. An animated sticker
// advances itself; nothing has to be told how often to call this.
bool draw_sticker(const tg3ds::Message& message, float x, float y, float side);

// Whether this sticker already has something to draw — a thumbnail or its own
// file. The picker asks so it can request the ones that do not, rather than
// re-requesting a document whose picture is already here.
bool has_sticker_picture(const tg3ds::MessageMedia& media);

// Whether this sticker needs its file fetched before it can be drawn at all.
//
// True only for a **static** sticker with neither thumbnail bytes nor a
// downloaded file. The controller fetches animated stickers whole by itself,
// but for a static one it asks only for a thumbnail — and Telegram frequently
// ships no thumbs for a static WebP sticker, because the file *is* the image.
// That request then fails against a size type that does not exist, the failure
// is remembered, and the sticker never appears again. Asking for the file
// instead is a UI-side decision the application layer already supports.
bool needs_sticker_download(const tg3ds::Message& message);

// The same, for a sticker that is not in a message — a picker entry is a bare
// document. `fallback` names the cache entry when the document has no id of its
// own, which a real Telegram sticker always does.
bool has_sticker_media(const tg3ds::MessageMedia& media);
bool draw_sticker_media(const tg3ds::MessageMedia& media, std::int64_t fallback,
                        float x, float y, float side);

// A video or a GIF: something the player opens rather than the image decoder.
// A photograph and a clip are both "media with a thumbnail" to the model, and
// only the kind tells them apart.
bool has_video(const tg3ds::Message& message);
// Whether its file is on the card and playable right now.
bool video_ready(const tg3ds::Message& message);

// The clip's poster frame in the bubble — Telegram ships one with the message,
// exactly as it does for a photograph. Only the thumbnail is ever decoded: the
// file is a video stream, and the image decoder remembering its refusal would
// block the thumbnail too.
bool draw_video_preview(const tg3ds::Message& message, float x, float y,
                        float width, float height);

// Box height for a picture of these proportions inside a bubble of this width,
// so the bubble can be measured before the image has decoded. Taken from the
// message rather than the decoded texture on purpose: otherwise the whole
// conversation would reflow as pictures arrived.
float photo_height(const tg3ds::Message& message, float width);

// What to say about a picture that is not on screen yet: downloading, its
// progress, or why it failed. Empty once there is nothing left to say.
std::string transfer_note(const tg3ds::Message& message);

// The last decode attempted, in one line, for the log. Only changes when a
// decode actually happens, so polling it costs nothing and writes nothing.
const std::string& last_decode_note();

// What the animated-sticker slots are doing. A frozen sticker and a sticker
// that never reached the animation path at all look identical on screen — one
// draws a stale frame, the other draws its static thumbnail — so this says
// which it is.
std::string animation_note();

// Why this sticker is drawn the way it is: which of the three formats it is,
// whether its file and thumbnail are there. One line, for the log.
std::string sticker_note(const tg3ds::MessageMedia& media);

}  // namespace sporegram::ui::media
