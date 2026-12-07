#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=$(mktemp -d /tmp/tg3ds-cache-write-job.XXXXXX)
c++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
 -DTG3DS_TESTING -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" \
 "$ROOT/tests/test_cache_write_job.cpp" "$ROOT/source/app/cache_write_job.cpp" \
 "$ROOT/source/app/cache.cpp" "$ROOT/source/mtproto/crypto.cpp" -pthread -o "$OUT/test"
"$OUT/test" "$ROOT/tests/fixtures/dialog-cache-v12.bin"
rm -rf "$OUT"
