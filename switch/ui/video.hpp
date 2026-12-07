// Sporegram — video playback.
//
// The clips this client sends and receives are H.264 or VP9 at up to 720p and
// tens of seconds long. That rules out the approach `webm.cpp` takes for
// stickers, where the whole file is decoded once into a frame cache: a
// 30-second 720p clip is several gigabytes of raw frames. So this streams —
// one packet at a time, one texture, decoded as the clock advances.
//
// Timing follows the **audio** when there is an audio track, because that is
// what the ear notices: a video frame a fiftieth of a second late is invisible,
// and an audio gap of the same length is a click. With no audio track the
// monotonic clock drives it instead.
//
// Everything here is best-effort and says why it failed. A file the console
// cannot decode in real time is a real possibility — software H.264 at 720p on
// four A57 cores is close to the limit — so `note()` reports what is actually
// happening rather than leaving a still picture to be interpreted.

#pragma once

#include <string>

namespace sporegram::ui::video {

// Opens a file and starts playing. Any previous playback is closed first.
//
// A file with no video stream plays too — a voice message, a music file — and
// `has_picture` is how a caller knows whether there is anything to draw. `loop`
// is what a clip in a chat does and what speech must not.
bool open(const std::string& path, std::string& error, bool loop = true);
void close();
bool active();
bool has_picture();
// Reached the end, with the audio device drained, for a playback that does not
// loop. Always false while looping.
bool finished();

// Advances playback without drawing anything. A file with no picture — a voice
// message — needs this: the decoder and the audio queue are driven from `draw`,
// and nobody draws a sound, so nothing ever ran.
void advance();

// Advances playback to now and draws the current frame fitted inside the box.
// False while there is nothing decoded yet, which is a state to caption rather
// than an error.
bool draw(float x, float y, float width, float height);

void toggle_pause();
bool paused();

// Seconds, for the progress line. `duration` is 0 when the container does not
// declare one.
double position();
double duration();

// Steps by whole seconds, clamped to the file. Negative goes back.
void seek(double delta_seconds);

// One line: the size, the codec, whether it is keeping up, or why it stopped.
const std::string& note();

}  // namespace sporegram::ui::video
