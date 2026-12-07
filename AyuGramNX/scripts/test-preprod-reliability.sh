#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/tg3ds-preprod-reliability-build.XXXXXX)"
source "$ROOT/scripts/host-common.sh"
host_build_application "$OUT/test" "$ROOT/tests/test_preprod_reliability.cpp" \
  -DTG3DS_TESTING -DTG3DS_API_ID=0 -O0 \
  -fsanitize=undefined -fno-sanitize-recover=all
"$OUT/test"
rm -rf "$OUT"
