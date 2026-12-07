#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-common.sh"
BUILD="$ROOT/build-host/runtime-checkpoints"
mkdir -p "$BUILD"
host_build_application "$BUILD/test-runtime-checkpoints" \
  -fsanitize=undefined -fno-sanitize-recover=all -DTG3DS_TESTING -DTG3DS_API_ID=0 "$ROOT/tests/test_runtime_checkpoints.cpp"
"$BUILD/test-runtime-checkpoints"
