#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -I"$ROOT/include" \
  -fsanitize=undefined -fno-sanitize-recover=all \
  "$ROOT/tests/test_tgs_loop_cache.cpp" -o "$ROOT/build-host/test-tgs-loop-cache"
"$ROOT/build-host/test-tgs-loop-cache"
