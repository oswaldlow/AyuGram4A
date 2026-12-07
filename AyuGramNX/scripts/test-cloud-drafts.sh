#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/telegram-3ds-cloud-drafts.XXXXXX)"
trap 'rm -rf "$OUT"' EXIT
source "$ROOT/scripts/host-common.sh"
host_build_application "$OUT/test" "$ROOT/tests/test_cloud_drafts.cpp" \
 -DTG3DS_TESTING -DTG3DS_API_ID=0 -O1 -g \
 -fsanitize=undefined -fno-sanitize-recover=all
"$OUT/test" "$OUT"
