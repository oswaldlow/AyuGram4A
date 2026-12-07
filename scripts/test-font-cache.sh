#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all \
 -DTG3DS_FONT_CACHE_TESTING=1 -I"$ROOT/tests/font_cache_stubs" -I"$ROOT/include" \
 "$ROOT/tests/test_font_cache.cpp" "$ROOT/source/ui/fonts.cpp" "$ROOT/source/ui/unicode.cpp" "$ROOT/source/ui/emoji_pack.cpp" \
 -o "$ROOT/build-host/test-font-cache"
"$ROOT/build-host/test-font-cache"
