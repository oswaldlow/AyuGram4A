#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
AZAHAR=${AZAHAR_APP:-/Applications/Azahar.app}
ROM="$ROOT/dist/Telegram-3DS.3dsx"
SESSION=${TELEGRAM_3DS_SESSION:-"$ROOT/.secrets/telegram-3ds-session.tgs"}
SDMC=${AZAHAR_SDMC:-"$HOME/Library/Application Support/Azahar/sdmc"}
SESSION_TARGET="$SDMC/3ds/telegram-3ds/session.tgs"
BUILD=1
INSTALL_SESSION=1

for ARG in "$@"; do
  case "$ARG" in
    --no-build) BUILD=0 ;;
    --no-session) INSTALL_SESSION=0 ;;
    *)
      echo "usage: $0 [--no-build] [--no-session]" >&2
      exit 2
      ;;
  esac
done

if [ ! -d "$AZAHAR" ]; then
  echo "Azahar not found at: $AZAHAR" >&2
  exit 1
fi

if [ "$BUILD" -eq 1 ]; then
  "$ROOT/scripts/build-3ds.sh"
fi

if [ ! -f "$ROM" ]; then
  echo "Build artifact not found: $ROM" >&2
  exit 1
fi

if [ "$INSTALL_SESSION" -eq 1 ]; then
  if [ ! -f "$SESSION" ]; then
    echo "Telegram session not found: $SESSION" >&2
    exit 1
  fi
  mkdir -p "$(dirname "$SESSION_TARGET")"
  install -m 600 "$SESSION" "$SESSION_TARGET"
else
  echo "Session install skipped: clean first-run mode"
fi

open -a "$AZAHAR" "$ROM"
echo "Launched: $ROM"
if [ "$INSTALL_SESSION" -eq 1 ]; then
  echo "Session installed: $SESSION_TARGET"
fi
