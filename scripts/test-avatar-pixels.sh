#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all \
 -I"$ROOT/include" "$ROOT/tests/test_avatar_pixels.cpp" -o "$ROOT/build-host/test-avatar-pixels"
"$ROOT/build-host/test-avatar-pixels"
