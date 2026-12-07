#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-common.sh"
BUILD="$ROOT/build-host/media-completion"
mkdir -p "$BUILD"
host_build_application "$BUILD/test-media-completion" \
  -DTG3DS_TESTING -DTG3DS_API_ID=0 "$ROOT/tests/test_media_completion.cpp"
cd "$ROOT"
"$BUILD/test-media-completion"
