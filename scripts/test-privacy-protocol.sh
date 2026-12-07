#!/usr/bin/env bash
set -euo pipefail
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
source "$ROOT/scripts/host-common.sh"
mkdir -p "$ROOT/build-host"
OUT=$(mktemp -d "${TMPDIR:-/tmp}/tg3ds-privacy.XXXXXX")
trap 'rm -rf "$OUT"' EXIT
host_build_transport "$ROOT/build-host/test-privacy-protocol" \
  "$ROOT/tests/test_privacy_protocol.cpp" "$ROOT/source/app/cache.cpp" \
  -O0 -fsanitize=undefined -fno-sanitize-recover=all
"$ROOT/build-host/test-privacy-protocol" "$OUT" "$ROOT/tests/fixtures/dialog-cache-v12.bin"
