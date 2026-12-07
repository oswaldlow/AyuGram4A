#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/host-common.sh"
mkdir -p "$ROOT/build-host/calls"
host_build_application "$ROOT/build-host/calls/controller" "$ROOT/tests/test_call_controller.cpp" \
  -DTG3DS_TESTING -fsanitize=undefined -fno-sanitize-recover=all
"$ROOT/build-host/calls/controller"
