#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
 -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/tests/render_geometry_stubs" -I"$ROOT/include" \
 "$ROOT/tests/test_render_geometry.cpp" "$ROOT/source/ui/render.cpp" -Wl,-dead_strip -o "$ROOT/build-host/test-render-geometry"
"$ROOT/build-host/test-render-geometry"
