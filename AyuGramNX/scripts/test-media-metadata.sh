#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$ROOT/build-host"
. "$ROOT/scripts/host-common.sh"
host_build_application "$ROOT/build-host/test_media_metadata" \
  "$ROOT/tests/test_media_metadata.cpp" -DTG3DS_TESTING
"$ROOT/build-host/test_media_metadata"
