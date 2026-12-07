#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
c++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" "$ROOT/tests/test_avatar_cache.cpp" "$ROOT/source/ui/avatar_cache.cpp" -o "$ROOT/build-host/test-avatar-cache"
"$ROOT/build-host/test-avatar-cache"
