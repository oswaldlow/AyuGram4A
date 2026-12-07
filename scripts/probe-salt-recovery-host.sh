#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build-host"
BUILD_ONLY=false
if [[ ${1:-} == "--build-only" ]]; then
  BUILD_ONLY=true
  shift
fi
SESSION="${1:-$ROOT/.secrets/telegram-3ds-session.tgs}"

mkdir -p "$OUT"
. "$ROOT/scripts/host-common.sh"

host_build_transport "$OUT/probe-salt-recovery" \
  "$ROOT/tools/probe-salt-recovery.cpp"

if [[ "$BUILD_ONLY" == true ]]; then
  exit 0
fi

exec "$OUT/probe-salt-recovery" "$SESSION"
