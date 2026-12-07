#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-common.sh"
OUT="$(mktemp -d /tmp/tg3ds-sponsored-controller-build.XXXXXX)"
trap 'rm -rf "$OUT"' EXIT
host_build_application "$OUT/test" "$ROOT/tests/test_sponsored_controller.cpp" \
 -DTG3DS_TESTING -DTG3DS_API_ID=0 -O0 -fsanitize=undefined -fno-sanitize-recover=all
"$OUT/test"
