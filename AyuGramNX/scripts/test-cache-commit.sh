#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
c++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
  -DTG3DS_TESTING -I"$ROOT/include" "$ROOT/tests/test_cache_commit.cpp" \
  "$ROOT/source/app/cache.cpp" "$ROOT/source/mtproto/crypto.cpp" \
  -o "$ROOT/build-host/test_cache_commit"
"$ROOT/build-host/test_cache_commit" "$ROOT/tests/fixtures/dialog-cache-v12.bin"
