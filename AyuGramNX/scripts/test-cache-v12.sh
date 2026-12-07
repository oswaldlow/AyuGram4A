#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
c++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
  -I"$ROOT/include" "$ROOT/tests/test_cache_v12.cpp" \
  "$ROOT/source/app/cache.cpp" "$ROOT/source/mtproto/crypto.cpp" \
  -o "$ROOT/build-host/test_cache_v12"
"$ROOT/build-host/test_cache_v12" "$ROOT/tests/fixtures/dialog-cache-v12.bin"
