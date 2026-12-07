#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/telegram-3ds-touch.XXXXXX)"
trap 'rm -rf "$OUT"' EXIT
c++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=undefined \
  -fno-sanitize-recover=all -I"$ROOT/include" \
  "$ROOT/tests/test_touch_scroll.cpp" -o "$OUT/test"
"$OUT/test"
