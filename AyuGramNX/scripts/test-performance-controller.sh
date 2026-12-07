#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-common.sh"
BUILD="$ROOT/build-host/performance-controller"
mkdir -p "$BUILD"
host_build_application "$BUILD/test-performance-controller" \
  -DTG3DS_TESTING -DTG3DS_API_ID=0 "$ROOT/tests/test_performance_controller.cpp"
"$BUILD/test-performance-controller"
