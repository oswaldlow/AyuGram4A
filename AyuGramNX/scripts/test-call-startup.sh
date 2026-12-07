#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${TG3DS_CALL_STARTUP_BUILD:-$ROOT/build-host/call-startup}"
mkdir -p "$BUILD"
cmake -S "$ROOT/cmake/speexdsp-minimal" -B "$ROOT/build-host/speex-echo" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$ROOT/build-host/speex-echo" --parallel 2 >/dev/null
read -r -a CALL_CFLAGS <<< "$(pkg-config --cflags opus openssl)"
read -r -a CALL_LIBS <<< "$(pkg-config --libs opus openssl)"
BASE=(-std=c++17 -O1 -g -Wall -Wextra -Werror -Wno-deprecated-declarations -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" -I"$ROOT/vendor/speexdsp/include" "${CALL_CFLAGS[@]}")
OBJECTS=()
if [[ -n "${CALL_STARTUP_OBJECTS_DIR:-}" ]]; then
  for object in "$CALL_STARTUP_OBJECTS_DIR"/*.o; do
    case "$(basename "$object")" in call_device.o|call_worker.o|call_audio.o) continue;; esac
    OBJECTS+=("$object")
  done
else
  for file in "$ROOT"/source/calls/*.cpp "$ROOT/source/platform/network.cpp" "$ROOT/source/platform/proxy.cpp" "$ROOT/source/mtproto/crypto.cpp" "$ROOT/source/mtproto/tl.cpp" "$ROOT/source/mtproto/tl_walker.cpp" "$ROOT/source/mtproto/compression.cpp"; do
    case "$(basename "$file")" in call_device.cpp|call_worker.cpp|call_audio.cpp) continue;; esac
    object="$BUILD/$(basename "$file" .cpp).o"
    c++ "${BASE[@]}" -c "$file" -o "$object"
    OBJECTS+=("$object")
  done
fi
c++ "${BASE[@]}" -D__3DS__ -I"$ROOT/tests/call_device_stubs" -c "${TG3DS_CALL_DEVICE_SOURCE:-$ROOT/source/calls/call_device.cpp}" -o "$BUILD/call_device.o"
c++ "${BASE[@]}" -c "${TG3DS_CALL_WORKER_SOURCE:-$ROOT/source/calls/call_worker.cpp}" -o "$BUILD/call_worker.o"
c++ "${BASE[@]}" -Dopus_encoder_create=delayed_opus_encoder_create -c "$ROOT/source/calls/call_audio.cpp" -o "$BUILD/call_audio.o"
c++ "${BASE[@]}" -I"$ROOT/tests/call_device_stubs" "$ROOT/tests/call_startup_test.cpp" "$BUILD/call_device.o" "$BUILD/call_worker.o" "$BUILD/call_audio.o" "${OBJECTS[@]}" "$ROOT/build-host/speex-echo/libspeex-echo.a" "${CALL_LIBS[@]}" -lz -pthread -o "$BUILD/startup"
"$BUILD/startup" "${1:-all}"
