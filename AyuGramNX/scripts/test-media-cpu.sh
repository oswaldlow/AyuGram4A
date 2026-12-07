#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -pthread \
  -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" \
  "$ROOT/tests/test_media_cpu.cpp" "$ROOT/source/ui/media_cpu.cpp" \
  -o "$ROOT/build-host/test-media-cpu"
"$ROOT/build-host/test-media-cpu"
