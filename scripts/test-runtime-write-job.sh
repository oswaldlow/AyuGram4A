#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=$(mktemp -d /tmp/tg3ds-runtime-write-job.XXXXXX)
c++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
 -DTG3DS_TESTING -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" \
 "$ROOT/tests/test_runtime_write_job.cpp" "$ROOT/source/app/runtime_write_job.cpp" \
 "$ROOT/source/mtproto/session_state.cpp" "$ROOT/source/mtproto/crypto.cpp" -pthread -o "$OUT/test"
"$OUT/test"
rm -rf "$OUT"
