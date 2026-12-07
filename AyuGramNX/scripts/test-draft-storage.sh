#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build-host"
mkdir -p "$OUT"
SOURCES=("$ROOT/source/ui/local_store.cpp" "$ROOT/source/ui/draft_store.cpp"
  "$ROOT/source/ui/draft_editor.cpp" "$ROOT/source/ui/edit_entities.cpp"
  "$ROOT/source/ui/preferences.cpp" "$ROOT/source/ui/unicode.cpp"
  "$ROOT/source/ui/text_layout.cpp")
for TEST in draft_native local_store; do
  c++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -DTG3DS_TESTING \
    -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" \
    "$ROOT/tests/test_${TEST}.cpp" "${SOURCES[@]}" -o "$OUT/test_${TEST}_audit"
  "$OUT/test_${TEST}_audit"
done
