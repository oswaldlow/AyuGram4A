#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/telegram-3ds-outgoing-status.XXXXXX)"
source "$ROOT/scripts/host-common.sh"
c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -Wno-deprecated-declarations -O1 -g \
 -fsanitize=undefined -fno-sanitize-recover=all -DTG3DS_TESTING -DTG3DS_API_ID=0 \
 -I"$ROOT/include" -I"$ROOT/vendor/stb_image" -I"$ROOT/vendor/libwebp/src" -I"$ROOT/vendor/thorvg/inc" -DTVG_STATIC \
 "$ROOT/tests/test_outgoing_status.cpp" "$ROOT/source/platform/keyboard_service.cpp" "${HOST_APPLICATION_SOURCES[@]}" \
 "$ROOT/build-host/thorvg/libthorvg-minimal.a" "$ROOT/build-host/libwebp/libwebpdecoder.a" \
 -lz -pthread -o "$OUT/test"
"$OUT/test" "$OUT"
rm -rf "$OUT"
