#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-common.sh"
mkdir -p "$ROOT/build-host"
if [[ "${TG3DS_SKIP_HOST_PREPARE:-0}" == 1 ]]; then
  host_prepare_webp() { :; }
  host_prepare_thorvg() { :; }
fi
host_build_application "$ROOT/build-host/test-message-expiry" \
  -DTG3DS_TESTING -DTG3DS_API_ID=0 -O0 -fsanitize=undefined -fno-sanitize-recover=all \
  "$ROOT/tests/test_message_expiry.cpp"
"$ROOT/build-host/test-message-expiry" "$ROOT/tests/fixtures/dialog-cache-v16-privacy-lost.bin"
