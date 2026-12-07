#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/telegram-3ds-recent-test.XXXXXX)"
trap 'rm -rf "$OUT"' EXIT
c++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -DTG3DS_TESTING \
 -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" \
 "$ROOT/tests/test_recent_emoji.cpp" "$ROOT/source/ui/recent_emoji.cpp" \
 "$ROOT/source/ui/unicode.cpp" "$ROOT/source/ui/local_store.cpp" -o "$OUT/test"
"$OUT/test"
