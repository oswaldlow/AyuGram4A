#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FIX_TEMP=/tmp/tg3ds-reliability-fixes
mkdir -p "$FIX_TEMP"
source "$ROOT/scripts/host-common.sh"
c++ -std=c++17 -Wall -Wextra -Wpedantic -Wno-deprecated-declarations -O1 \
  -DTG3DS_TESTING -DTG3DS_API_ID=0 -I"$ROOT/include" \
  -I"$ROOT/vendor/stb_image" -I"$ROOT/vendor/libwebp/src" \
  -I"$ROOT/vendor/thorvg/inc" -DTVG_STATIC \
  "$ROOT/tests/test_reliability.cpp" "${HOST_APPLICATION_SOURCES[@]}" \
  "$ROOT/build-host/thorvg/libthorvg-minimal.a" \
  "$ROOT/build-host/libwebp/libwebpdecoder.a" -lz -pthread \
  -o "$FIX_TEMP/test-reliability-current"
"$FIX_TEMP/test-reliability-current"

c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -Wno-deprecated-declarations -O1 \
  -DTG3DS_API_ID=0 -I"$ROOT/include" "$ROOT/tests/test_transport_drain.cpp" \
  "${HOST_TRANSPORT_SOURCES[@]}" -lz -pthread -o "$FIX_TEMP/test-transport-drain-current"
"$FIX_TEMP/test-transport-drain-current"
