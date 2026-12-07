#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Stereoscopic depth for the top screen.
//
// The 3DS shows a different image to each eye. While the 3D slider is up the
// top screen is drawn twice per frame and every element is shifted
// horizontally by the depth of the layer it belongs to: chrome stays at the
// screen plane, bubbles float slightly above it, a reply quote sinks back into
// its bubble, and stickers or a lone emoji stand well in front. Nothing moves
// vertically and no layout changes, so the flat image is untouched and the
// second pass is skipped entirely while the slider is down.
//
// Header-only: the smallest host tests compile a single UI file and still need
// the shift to resolve.
namespace tg3ds::ui::stereo {

enum class Eye { Mono, Left, Right };

namespace depth {
// Four planes, and one exception.
//
// Everything the interface shows sits at or behind the screen surface: looking
// into a window is restful, while content pulled in front of the glass makes
// the eyes work and is only worth it as an effect. So the surface is the front
// of the interface, the thing you are acting on lives exactly there, and
// everything else steps back from it by role, never by decoration.
//
//   kGlass   the screen surface: fixed chrome, and whatever has focus
//   kNear    content around the focus: the other rows, the other messages
//   kDeep    detail inside content: quotes, media insets, separators
//   kBack    surfaces with nothing to act on: empty and loading states
//   kEffect  the single exception, in front of the glass (see below)
inline constexpr float kGlass = 0.0f;
inline constexpr float kNear = -0.5f;
inline constexpr float kDeep = -1.0f;
inline constexpr float kBack = -1.5f;
// A message that is nothing but one emoji is a gesture, not text: it steps out
// of the screen and breathes. Nothing else in the interface does this.
inline constexpr float kEffect = 1.6f;
inline constexpr float kMax = 3.2f;
}  // namespace depth

// Half of the on-screen parallax of one depth unit at a full 3D slider. The
// eyes move by this much in opposite directions, so one unit is under 3 px of
// total parallax: comfortable on the 3DS panel even for the closest layer.
inline constexpr float kPixelsPerLayer = 1.45f;
// Breathing has a rhythm, not a wobble: a four second cycle of a deliberate
// inhale, a short hold, a slower exhale and a rest. Each segment is eased at
// both ends, so the value never jumps between frames (under 0.02 of a plane at
// 60 Hz) while the phrasing still reads as breathing.
inline constexpr std::int64_t kBreathPeriodUs = 4000000;
inline constexpr float kBreathInhaleEnd = 0.275f;  // 1.10 s rising
inline constexpr float kBreathHoldEnd = 0.363f;    // 0.35 s held
inline constexpr float kBreathExhaleEnd = 0.738f;  // 1.50 s falling, 1.05 s rest
inline constexpr float kBreathDepth = 0.45f;
inline constexpr float kBreathScale = 0.022f;

namespace detail {
struct State {
    Eye eye = Eye::Mono;
    float slider = 0.0f;
    float layer = 0.0f;
    // Sampled once per frame: both eyes must animate from the same instant,
    // or the two images disagree and the picture shimmers.
    std::int64_t frame_us = 0;
    bool top_surface = false;
    bool suppressed = false;
};
inline State& state() {
    static State value;
    return value;
}
inline float smoothstep(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
// 0 at rest, 1 at the top of the inhale.
inline float breath(std::int64_t now_us) {
    const std::int64_t wrapped = ((now_us % kBreathPeriodUs) + kBreathPeriodUs) % kBreathPeriodUs;
    const float t = static_cast<float>(wrapped) / static_cast<float>(kBreathPeriodUs);
    if (t < kBreathInhaleEnd) return smoothstep(t / kBreathInhaleEnd);
    if (t < kBreathHoldEnd) return 1.0f;
    if (t < kBreathExhaleEnd)
        return 1.0f - smoothstep((t - kBreathHoldEnd) / (kBreathExhaleEnd - kBreathHoldEnd));
    return 0.0f;
}
}  // namespace detail

inline void begin_eye(Eye eye, float slider, std::int64_t now_us) {
    auto& s = detail::state();
    s.eye = eye;
    s.slider = std::clamp(slider, 0.0f, 1.0f);
    s.layer = 0.0f;
    // The right eye repeats the left eye's instant, never a later one.
    if (eye != Eye::Right) s.frame_us = now_us;
    s.top_surface = false;
    s.suppressed = false;
}
inline std::int64_t frame_time() { return detail::state().frame_us; }
inline Eye current_eye() { return detail::state().eye; }
inline bool second_eye() { return detail::state().eye == Eye::Right; }
inline float slider() { return detail::state().slider; }

// The top screen is the only stereoscopic surface. The bottom one always draws
// flat, and during the second eye pass its content is skipped entirely.
inline void begin_surface(bool top_screen) {
    auto& s = detail::state();
    s.top_surface = top_screen;
    s.layer = 0.0f;
    s.suppressed = !top_screen && s.eye == Eye::Right;
}
inline bool suppressed() { return detail::state().suppressed; }

inline void set_layer(float layer) {
    detail::state().layer = std::clamp(layer, -depth::kMax, depth::kMax);
}
inline float current_layer() { return detail::state().layer; }

// Horizontal offset in pixels for the current eye and layer; 0 when flat.
inline float shift() {
    const auto& s = detail::state();
    if (s.eye == Eye::Mono || !s.top_surface || s.slider <= 0.0f) return 0.0f;
    const float half = s.slider * kPixelsPerLayer * s.layer;
    return s.eye == Eye::Left ? half : -half;
}

// The lone emoji rests on the effect plane and rises from it as it breathes in.
// The scale pulse carries the same rhythm, so the gesture reads with the 3D
// slider down as well.
inline float breathing_layer(std::int64_t now_us) {
    return depth::kEffect + kBreathDepth * detail::breath(now_us);
}
inline float breathing_scale(std::int64_t now_us) {
    return 1.0f + kBreathScale * detail::breath(now_us);
}
inline float breathing_layer() { return breathing_layer(frame_time()); }
inline float breathing_scale() { return breathing_scale(frame_time()); }

class ScopedLayer {
   public:
    explicit ScopedLayer(float layer) : previous_(current_layer()) { set_layer(layer); }
    ScopedLayer(const ScopedLayer&) = delete;
    ScopedLayer& operator=(const ScopedLayer&) = delete;
    ~ScopedLayer() { set_layer(previous_); }

   private:
    float previous_;
};

// Lift the current layer, e.g. an emoji above the line of text it sits on.
class ScopedLift {
   public:
    explicit ScopedLift(float amount) : previous_(current_layer()) {
        set_layer(previous_ + amount);
    }
    ScopedLift(const ScopedLift&) = delete;
    ScopedLift& operator=(const ScopedLift&) = delete;
    ~ScopedLift() { set_layer(previous_); }

   private:
    float previous_;
};

}  // namespace tg3ds::ui::stereo
