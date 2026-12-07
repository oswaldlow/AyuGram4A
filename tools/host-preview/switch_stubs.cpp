// Sporegram host preview — link-time stand-ins for the libnx services the
// interface calls. Every service "is not there": the UI then takes the same
// fallbacks it takes on a console where that service did not answer.
//
// The one that does something is pl: the console's shared font is served from
// a file named by SPOREGRAM_PREVIEW_FALLBACK_FONT (optional), so CJK fallback
// can be previewed when a suitable face is available on the host.

#include <switch.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tg3ds/platform/network.hpp"

#define UNAVAILABLE SPOREGRAM_HOST_UNAVAILABLE

u64 armGetSystemTick(void) {
    using namespace std::chrono;
    const auto ns =
        duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    return armNsToTicks(static_cast<u64>(ns));
}

// ── pl ──────────────────────────────────────────────────────────────────────
// SPOREGRAM_PREVIEW_FALLBACK_FONTS is a colon-separated list of font files;
// the first stands in for PlSharedFontType_Standard, the second for
// ChineseSimplified, and so on in libnx's order. The console's Standard face
// is where arrows (↑↓←→) and Japanese come from — NotoSans-Regular has
// neither — so without a fallback those glyphs render as boxes, which is not
// what the console shows. scripts/host-preview.sh defaults it to DejaVu Sans.
namespace {
std::vector<std::vector<unsigned char>> g_shared_fonts;

std::vector<unsigned char> slurp(const std::string& path) {
    std::vector<unsigned char> bytes;
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) return bytes;
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (size > 0) {
        bytes.resize(static_cast<std::size_t>(size));
        if (std::fread(bytes.data(), 1, bytes.size(), file) != bytes.size()) {
            bytes.clear();
        }
    }
    std::fclose(file);
    return bytes;
}
}  // namespace

Result plInitialize(PlServiceType) {
    g_shared_fonts.clear();
    const char* list = std::getenv("SPOREGRAM_PREVIEW_FALLBACK_FONTS");
    if (list == nullptr || *list == '\0') return UNAVAILABLE;
    std::string all(list);
    std::size_t start = 0;
    while (start <= all.size() &&
           g_shared_fonts.size() < PlSharedFontType_Total) {
        const std::size_t end = all.find(':', start);
        const std::string path =
            all.substr(start, end == std::string::npos ? std::string::npos
                                                       : end - start);
        g_shared_fonts.push_back(path.empty() ? std::vector<unsigned char>{}
                                              : slurp(path));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return 0;
}

void plExit(void) { g_shared_fonts.clear(); }

Result plGetSharedFontByType(PlFontData* font, PlSharedFontType type) {
    const std::size_t index = static_cast<std::size_t>(type);
    if (font == nullptr || index >= g_shared_fonts.size() ||
        g_shared_fonts[index].empty()) {
        return UNAVAILABLE;
    }
    font->type = static_cast<u32>(type);
    font->offset = 0;
    font->size = static_cast<u32>(g_shared_fonts[index].size());
    font->address = g_shared_fonts[index].data();
    return 0;
}

// ── psm: a fixed charge, so the top bar shows what it shows on a console ──
Result psmInitialize(void) { return 0; }
void psmExit(void) {}
Result psmGetBatteryChargePercentage(u32* out) {
    if (out == nullptr) return UNAVAILABLE;
    *out = 87;
    return 0;
}

// ── swkbd: always "cancelled" ───────────────────────────────────────────────
Result swkbdCreate(SwkbdConfig* c, s32) {
    if (c != nullptr) std::memset(c, 0, sizeof(*c));
    return 0;
}
void swkbdClose(SwkbdConfig*) {}
void swkbdConfigMakePresetDefault(SwkbdConfig*) {}
void swkbdConfigMakePresetPassword(SwkbdConfig*) {}
void swkbdConfigSetHeaderText(SwkbdConfig*, const char*) {}
void swkbdConfigSetGuideText(SwkbdConfig*, const char*) {}
void swkbdConfigSetInitialText(SwkbdConfig*, const char*) {}
Result swkbdShow(SwkbdConfig*, char* out, std::size_t size) {
    if (out != nullptr && size > 0) out[0] = '\0';
    return UNAVAILABLE;
}

// ── audin: no microphone ────────────────────────────────────────────────────
Result audinInitialize(void) { return UNAVAILABLE; }
void audinExit(void) {}
Result audinStartAudioIn(void) { return UNAVAILABLE; }
Result audinStopAudioIn(void) { return 0; }
Result audinAppendAudioInBuffer(AudioInBuffer*) { return UNAVAILABLE; }
Result audinGetReleasedAudioInBuffer(AudioInBuffer** b, u32* n) {
    if (b) *b = nullptr;
    if (n) *n = 0;
    return UNAVAILABLE;
}
Result audinWaitCaptureFinish(AudioInBuffer** b, u32* n, u64) {
    return audinGetReleasedAudioInBuffer(b, n);
}
u32 audinGetSampleRate(void) { return 48000; }
u32 audinGetChannelCount(void) { return 2; }
PcmFormat audinGetPcmFormat(void) { return PcmFormat_Int16; }

// ── caps / ns ───────────────────────────────────────────────────────────────
Result capsaInitialize(void) { return UNAVAILABLE; }
void capsaExit(void) {}
Result capsaGetAlbumFileCount(CapsAlbumStorage, u64* count) {
    if (count) *count = 0;
    return UNAVAILABLE;
}
Result capsaGetAlbumFileList(CapsAlbumStorage, u64* out, CapsAlbumEntry*, u64) {
    if (out) *out = 0;
    return UNAVAILABLE;
}
Result nsInitialize(void) { return UNAVAILABLE; }
void nsExit(void) {}
Result nsGetApplicationControlData(NsApplicationControlSource, u64,
                                   NsApplicationControlData*, std::size_t,
                                   u64* actual) {
    if (actual) *actual = 0;
    return UNAVAILABLE;
}
Result nacpGetLanguageEntry(NacpStruct*, NacpLanguageEntry** entry) {
    if (entry) *entry = nullptr;
    return UNAVAILABLE;
}

bool appletMainLoop(void) { return true; }
Result romfsInit(void) { return 0; }
Result romfsExit(void) { return 0; }

// ── tg3ds::platform: only the clock and the RNG ─────────────────────────────
//
// source/platform/network.cpp is the console's socket layer and is not linked:
// the preview never opens a connection. The interface only asks it the time.
// The clock can be pinned (SPOREGRAM_PREVIEW_CLOCK_US) so renders are
// reproducible frame to frame.
namespace tg3ds::platform {

namespace {
std::int64_t g_clock_base = -1;
}

std::int64_t monotonic_time_microseconds() {
    using namespace std::chrono;
    const std::int64_t real =
        duration_cast<microseconds>(steady_clock::now().time_since_epoch())
            .count();
    if (g_clock_base < 0) g_clock_base = real;
    // Starts at an arbitrary, comfortably non-zero value: several pieces of
    // the shell treat 0 as "never".
    return 1000000000LL + (real - g_clock_base);
}

std::int64_t unix_time_microseconds() {
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch())
        .count();
}

bool secure_random(std::uint8_t* output, std::size_t size) {
    std::FILE* file = std::fopen("/dev/urandom", "rb");
    if (file == nullptr) return false;
    const bool ok = std::fread(output, 1, size, file) == size;
    std::fclose(file);
    return ok;
}

}  // namespace tg3ds::platform
