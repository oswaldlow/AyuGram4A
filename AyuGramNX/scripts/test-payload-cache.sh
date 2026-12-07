#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PAYLOAD_TEMP=/tmp/tg3ds-payload-cache-fixes
mkdir -p "$PAYLOAD_TEMP"
c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -Wno-deprecated-declarations -O1 \
  -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" \
  "$ROOT/tests/test_payload_cache.cpp" "$ROOT/source/app/cache.cpp" "$ROOT/source/mtproto/crypto.cpp" \
  -lz -pthread -o "$PAYLOAD_TEMP/test-payload-cache-current"
"$PAYLOAD_TEMP/test-payload-cache-current" "$ROOT/tests/fixtures/dialog-cache-v13-independent.bin" "$ROOT/tests/fixtures/dialog-cache-v14-independent.bin"
