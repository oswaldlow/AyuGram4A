#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/telegram-3ds-presence.XXXXXX)"
trap 'rm -rf "$OUT"' EXIT
for MODE in normal ubsan; do
  FLAGS=()
  if [ "$MODE" = ubsan ]; then FLAGS=(-fsanitize=undefined -fno-sanitize-recover=all); fi
  c++ -std=c++17 -O2 -Wall -Wextra -Werror "${FLAGS[@]}" -I"$ROOT/include" \
    "$ROOT/tests/test_presence.cpp" "$ROOT/source/app/presence.cpp" \
    "$ROOT/source/mtproto/message_parser.cpp" "$ROOT/source/mtproto/tl.cpp" \
    "$ROOT/source/mtproto/tl_walker.cpp" "$ROOT/source/mtproto/compression.cpp" -lz -o "$OUT/test-$MODE"
  "$OUT/test-$MODE"
done
