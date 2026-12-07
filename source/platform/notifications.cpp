#include "tg3ds/platform/notifications.hpp"

#ifdef __3DS__
#include <3ds.h>
#include <3ds/services/mcuhwc.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tg3ds::platform {
namespace {

constexpr int kSoundChannel = 1;
constexpr unsigned kRate = 16000;
constexpr unsigned kSamples = kRate * 180 / 1000;
constexpr std::uint64_t kPulseMs = 2200;
constexpr std::uint64_t kCooldownMs = 1500;

struct State {
    bool initialized = false;
    bool mcu_ready = false;
    bool ptm_ready = false;
    bool sound = false;
    bool led = false;
    bool pocket = false;
    bool configured = false;
    bool previous_sleep_allowed = true;
    bool shell_closed = false;
    bool shell_checked = false;
    bool signaled = false;
    bool led_active = false;
    std::uint64_t last_signal = 0;
    std::uint64_t last_shell_check = 0;
    std::uint64_t led_until = 0;
    std::int16_t* pcm = nullptr;
    ndspWaveBuf wave{};
};
State state;

std::uint64_t now_ms() {
    // Monotonic ticks keep cooldowns independent of network clock updates.
    const auto ticks = static_cast<std::uint64_t>(svcGetSystemTick());
    return (ticks / SYSCLOCK_ARM11) * 1000ULL +
           (ticks % SYSCLOCK_ARM11) * 1000ULL / SYSCLOCK_ARM11;
}

void clear_light() {
    if (!state.mcu_ready || !state.led_active) return;
    InfoLedPattern off{};
    off.loopDelay = 0xff;
    (void)MCUHWC_SetInfoLedPattern(&off);
    state.led_active = false;
}

void clear_sound() {
    if (!state.pcm) return;
    ndspChnWaveBufClear(kSoundChannel);
    state.wave = {};
}

void initialize_sound(bool audio_ready) {
    if (!audio_ready) return;
    state.pcm = static_cast<std::int16_t*>(linearAlloc(kSamples * sizeof(std::int16_t)));
    if (!state.pcm) return;
    constexpr double pi = 3.14159265358979323846;
    for (unsigned n = 0; n < kSamples; ++n) {
        const double t = static_cast<double>(n) / kRate;
        const double fade = std::sin(pi * static_cast<double>(n) / (kSamples - 1));
        state.pcm[n] = static_cast<std::int16_t>(
            2500.0 * fade * (std::sin(2 * pi * 660 * t) + std::sin(2 * pi * 880 * t)));
    }
    DSP_FlushDataCache(state.pcm, kSamples * sizeof(std::int16_t));
    ndspChnReset(kSoundChannel);
    ndspChnSetInterp(kSoundChannel, NDSP_INTERP_LINEAR);
    ndspChnSetRate(kSoundChannel, static_cast<float>(kRate));
    ndspChnSetFormat(kSoundChannel, NDSP_FORMAT_MONO_PCM16);
    float mix[12] = {};
    mix[0] = mix[1] = 0.65f;
    ndspChnSetMix(kSoundChannel, mix);
}

}  // namespace

void init_notifications(bool audio_ready) {
    if (state.initialized) return;
    state.initialized = true;
    state.previous_sleep_allowed = aptIsSleepAllowed();
    state.mcu_ready = R_SUCCEEDED(mcuHwcInit());
    state.ptm_ready = R_SUCCEEDED(ptmuInit());
    initialize_sound(audio_ready);
    pump_notifications();
}

void configure_notifications(bool sound_enabled, bool led_enabled,
                             bool pocket_mode) {
    if (!state.initialized) return;
    if (!sound_enabled && state.sound) clear_sound();
    if (!led_enabled && state.led) clear_light();
    state.sound = sound_enabled;
    state.led = led_enabled;
    // Pocket mode only changes this foreground application's lid policy.
    // No HOME background execution, power LED, register or I2C access.
    // The policy is an APT setting and does not need PTM: PTM only tells the
    // app that the lid moved, so that it can stop drawing. Gating the policy
    // on PTM would silently turn the whole feature off on a console where the
    // service is unavailable, which is the one case nobody could diagnose.
    if (!state.configured || pocket_mode != state.pocket)
        aptSetSleepAllowed(pocket_mode ? false : state.previous_sleep_allowed);
    state.pocket = pocket_mode;
    state.configured = true;
}

void notify_incoming() {
    if (!state.initialized || (!state.sound && !state.led)) return;
    const std::uint64_t now = now_ms();
    if (state.signaled && now - state.last_signal < kCooldownMs) return;
    state.signaled = true;
    state.last_signal = now;
    if (state.sound && state.pcm &&
        (state.wave.status == NDSP_WBUF_FREE || state.wave.status == NDSP_WBUF_DONE)) {
        state.wave = {};
        state.wave.data_pcm16 = state.pcm;
        state.wave.nsamples = kSamples;
        ndspChnSetPaused(kSoundChannel, false);
        ndspChnWaveBufAdd(kSoundChannel, &state.wave);
    }
    if (state.led && state.mcu_ready) {
        InfoLedPattern pattern{};
        pattern.delay = 1;
        pattern.smoothing = 1;
        pattern.loopDelay = 0xff;
        for (unsigned n = 0; n < 24; ++n) {
            const unsigned level = n < 12 ? n : 23 - n;
            pattern.greenPattern[n] = static_cast<u8>(level * 12);
            pattern.bluePattern[n] = static_cast<u8>(level * 20);
        }
        if (R_SUCCEEDED(MCUHWC_SetInfoLedPattern(&pattern))) {
            state.led_active = true;
            state.led_until = now + kPulseMs;
        }
    }
}

void pump_notifications() {
    if (!state.initialized) return;
    const std::uint64_t now = now_ms();
    if (state.led_active && now >= state.led_until) clear_light();
    if (state.ptm_ready && (!state.shell_checked || now - state.last_shell_check >= 250)) {
        state.shell_checked = true;
        state.last_shell_check = now;
        u8 shell = 1;
        state.shell_closed = R_SUCCEEDED(PTMU_GetShellState(&shell)) && shell == 0;
    }
}

bool notifications_shell_closed() { return state.shell_closed; }

bool notifications_shell_known() { return state.ptm_ready; }

bool notifications_sleep_allowed() { return aptIsSleepAllowed(); }

void suspend_notifications() {
    if (!state.initialized) return;
    clear_light();
    clear_sound();
}

void shutdown_notifications() {
    if (!state.initialized) return;
    suspend_notifications();
    if (state.pcm) {
        ndspChnReset(kSoundChannel);
        linearFree(state.pcm);
    }
    if (state.mcu_ready) mcuHwcExit();
    if (state.ptm_ready) ptmuExit();
    aptSetSleepAllowed(state.previous_sleep_allowed);
    state = {};
}

}  // namespace tg3ds::platform

#else
namespace tg3ds::platform {
void init_notifications(bool) {}
void configure_notifications(bool, bool, bool) {}
void notify_incoming() {}
void pump_notifications() {}
bool notifications_shell_closed() { return false; }
bool notifications_shell_known() { return false; }
bool notifications_sleep_allowed() { return true; }
void suspend_notifications() {}
void shutdown_notifications() {}
}  // namespace tg3ds::platform
#endif
