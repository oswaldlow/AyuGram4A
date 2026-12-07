#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-common.sh"
BUILD="$ROOT/build-host/wake-reconnect"
mkdir -p "$BUILD"
host_build_application "$BUILD/test-wake-reconnect" \
  -fsanitize=undefined -fno-sanitize-recover=all -DTG3DS_TESTING -DTG3DS_API_ID=0 "$ROOT/tests/test_wake_reconnect.cpp"
"$BUILD/test-wake-reconnect"
