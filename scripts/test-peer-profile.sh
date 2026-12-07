#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/telegram-3ds-profile.XXXXXX)"
trap 'rm -rf "$OUT"' EXIT
c++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=undefined \
  -fno-sanitize-recover=all -I"$ROOT/include" \
  "$ROOT/tests/test_peer_profile.cpp" "$ROOT/source/mtproto/peer_profile.cpp" \
  "$ROOT/source/mtproto/tl.cpp" "$ROOT/source/mtproto/tl_walker.cpp" \
  "$ROOT/source/mtproto/compression.cpp" -lz -o "$OUT/test"
"$OUT/test"
