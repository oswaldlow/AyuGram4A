#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build-host"
${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -Werror -pthread \
  -fsanitize=undefined -fno-sanitize-recover=all \
  -DTG3DS_READ_LEDGER_TRACE=1 -DTG3DS_TRACE_TESTING=1 -I"$ROOT/include" \
  "$ROOT/tests/test_slow_trace.cpp" -o "$ROOT/build-host/test-slow-trace"
"$ROOT/build-host/test-slow-trace"
