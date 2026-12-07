#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/tg3ds-outbox-commit-test.XXXXXX)"
source "$ROOT/scripts/host-common.sh"
c++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-deprecated-declarations \
 -DTG3DS_TESTING -fsanitize=undefined -fno-sanitize-recover=all -I"$ROOT/include" \
 "$ROOT/tests/test_outbox_commit.cpp" "$ROOT/source/app/outbox.cpp" \
 "${HOST_TRANSPORT_SOURCES[@]}" "$ROOT/source/ui/unicode.cpp" -lz -pthread -o "$OUT/test"
"$OUT/test"
rm -rf "$OUT"
