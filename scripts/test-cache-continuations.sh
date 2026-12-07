#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-common.sh"
BUILD="$ROOT/build-host/cache-continuations"
mkdir -p "$BUILD"
if [[ "${TG3DS_SKIP_HOST_PREPARE:-0}" == 1 ]]; then
  host_prepare_webp() { :; }
  host_prepare_thorvg() { :; }
fi
host_build_application "$BUILD/test-cache-continuations" -DTG3DS_TESTING -DTG3DS_API_ID=0 "$ROOT/tests/test_cache_continuations.cpp"
"$BUILD/test-cache-continuations"
