#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build-host"
BUILD_ONLY=false
if [[ ${1:-} == "--build-only" ]]; then
  BUILD_ONLY=true
  shift
fi
SESSION="${1:-$ROOT/.secrets/telegram-3ds-session.tgs}"

mkdir -p "$BUILD"
. "$ROOT/scripts/host-common.sh"

host_build_transport "$BUILD/probe-top-peers" "$ROOT/tools/probe-top-peers.cpp"

if [[ "$BUILD_ONLY" == true ]]; then
  exit 0
fi

exec "$BUILD/probe-top-peers" "$SESSION"
