#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
. "$ROOT/scripts/host-common.sh"
host_prepare_webp
c++ -std=c++17 -Wall -Wextra -Werror -O2 -I"$ROOT/include" \
  -I"$ROOT/vendor/stb_image" -I"$ROOT/vendor/libwebp/src" \
  "$ROOT/tests/test_photo_viewport.cpp" "$ROOT/source/ui/photo_viewport.cpp" \
  "$ROOT/source/ui/image_decode.cpp" \
  "$ROOT/build-host/libwebp/libwebpdecoder.a" \
  -o "$ROOT/build-host/test_photo_viewport"
"$ROOT/build-host/test_photo_viewport" "$ROOT/tests/fixtures/photo-zoom.png"
