#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/telegram-3ds-protocol-actions.XXXXXX)"
c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g \
  -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" \
  "$ROOT/tests/test_protocol_actions.cpp" "$ROOT/source/mtproto/api.cpp" \
  "$ROOT/source/mtproto/message_parser.cpp" "$ROOT/source/mtproto/tl.cpp" \
  "$ROOT/source/mtproto/tl_walker.cpp" "$ROOT/source/mtproto/compression.cpp" \
  -lz -o "$OUT/test"
"$OUT/test"
