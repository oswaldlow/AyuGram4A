#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror \
  -fsanitize=undefined -fno-sanitize-recover=all \
  -I"$ROOT/tests/media_renderer_stubs" -I"$ROOT/include" \
  "$ROOT/tests/test_media_renderer.cpp" "$ROOT/source/ui/media_renderer.cpp" \
  "$ROOT/source/ui/photo_viewport.cpp" -o "$ROOT/build-host/test-media-renderer"
"$ROOT/build-host/test-media-renderer"
