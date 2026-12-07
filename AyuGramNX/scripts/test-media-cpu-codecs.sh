#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
source "$ROOT/scripts/host-common.sh"
host_prepare_webp
host_prepare_thorvg
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -pthread \
  -fsanitize=undefined -fno-sanitize-recover=all -DTVG_STATIC -DTG3DS_AUDIT_ACCEPTANCE \
  -Itests/media_renderer_stubs -Iinclude -Ivendor/stb_image -Ivendor/libwebp/src -Ivendor/thorvg/inc \
  tests/test_media_cpu_codecs.cpp source/ui/media_cpu.cpp source/ui/image_decode.cpp source/ui/animated_sticker.cpp source/ui/media_renderer.cpp source/ui/photo_viewport.cpp source/ui/media_format.cpp \
  build-host/libwebp/libwebpdecoder.a build-host/thorvg/libthorvg-minimal.a -lz \
  -o build-host/test-media-cpu-codecs
build-host/test-media-cpu-codecs
