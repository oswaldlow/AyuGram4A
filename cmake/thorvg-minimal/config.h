#pragma once

// Telegram TGS playback needs only ThorVG's software rasterizer and Lottie
// loader. Keep every optional loader, threading, SIMD and expression runtime
// out of the 3DS binary.
#define THORVG_CPU_ENGINE_SUPPORT 1
#define THORVG_LOTTIE_LOADER_SUPPORT 1
#define THORVG_VERSION_STRING "1.2.0"

