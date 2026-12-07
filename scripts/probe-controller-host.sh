#!/usr/bin/env bash
# Runs the real AppController against the paired account from the host.
# Prints phases, counts and message ids only. With --send it starts a second
# session that writes a harmless marker to Saved Messages so the first
# session's live-update path is exercised end to end.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build-host"
SESSION="${TELEGRAM_3DS_SESSION:-$ROOT/.secrets/telegram-3ds-session.tgs}"
STATE_DIR="$ROOT/.secrets"
SECONDS_BUDGET="${1:-45}"
MODE="${2:-}"

mkdir -p "$OUT"
. "$ROOT/scripts/host-common.sh"
host_build_application "$OUT/probe-controller" "$ROOT/tools/probe-controller.cpp"
exec "$OUT/probe-controller" "$SESSION" "$STATE_DIR" "$SECONDS_BUDGET" $MODE
