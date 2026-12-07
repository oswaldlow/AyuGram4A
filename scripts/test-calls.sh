#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build-host/calls"
mkdir -p "$BUILD"
cmake -S "$ROOT/cmake/speexdsp-minimal" -B "$ROOT/build-host/speex-echo" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$ROOT/build-host/speex-echo" --parallel 2 >/dev/null
read -r -a CALL_CFLAGS <<< "$(pkg-config --cflags opus openssl)"
read -r -a CALL_LIBS <<< "$(pkg-config --libs opus openssl)"
BASE=(-std=c++17 -O1 -g -Wall -Wextra -Werror -Wno-deprecated-declarations -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" -I"$ROOT/vendor/speexdsp/include" "${CALL_CFLAGS[@]}")
COMMON=("$ROOT/source/mtproto/crypto.cpp" "$ROOT/source/platform/network.cpp" "$ROOT/source/platform/proxy.cpp" "$ROOT/source/mtproto/tl.cpp" "$ROOT/source/mtproto/tl_walker.cpp" "$ROOT/source/mtproto/compression.cpp")
# Build the actual runtime once, then link independent failure-path suites.
OBJECTS=()
for file in "$ROOT"/source/calls/*.cpp "${COMMON[@]}"; do
  object="$BUILD/$(basename "$file" .cpp).o"
  c++ "${BASE[@]}" -c "$file" -o "$object"
  OBJECTS+=("$object")
done
for name in socket wire api peer session audio echo rtcp resample; do
  c++ "${BASE[@]}" "$ROOT/tests/call_${name}_test.cpp" "${OBJECTS[@]}" "$ROOT/build-host/speex-echo/libspeex-echo.a" "${CALL_LIBS[@]}" -lz -pthread -o "$BUILD/$name"
  "$BUILD/$name"
done
# Keep the production session under test while controlling only worker exit
# timing. The ordinary session suite above still uses real threads/audio/UDP.
MUTE_OBJECTS=()
for object in "${OBJECTS[@]}"; do
  if [[ "$object" != "$BUILD/call_worker.o" ]]; then MUTE_OBJECTS+=("$object"); fi
done
c++ "${BASE[@]}" "$ROOT/tests/call_session_mute_test.cpp" "${MUTE_OBJECTS[@]}" "$ROOT/build-host/speex-echo/libspeex-echo.a" "${CALL_LIBS[@]}" -lz -pthread -o "$BUILD/session-mute"
"$BUILD/session-mute"
CALL_STARTUP_OBJECTS_DIR="$BUILD" bash "$ROOT/scripts/test-call-startup.sh"
