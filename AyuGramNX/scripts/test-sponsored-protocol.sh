#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-common.sh"
OUT="$(mktemp -d /tmp/telegram-3ds-sponsored.XXXXXX)"
trap 'rm -rf "$OUT"' EXIT
host_build_transport "$OUT/test" "$ROOT/tests/test_sponsored_protocol.cpp" \
 "$ROOT/source/app/sponsored_links.cpp" -O1 -fsanitize=undefined -fno-sanitize-recover=all
"$OUT/test"
