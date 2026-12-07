#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
AZAHAR=${AZAHAR_APP:-/Applications/Azahar.app}
ROM="$ROOT/build-ui/visual-smoke/Telegram-3DS-VisualSmoke.3dsx"

if [ ! -d "$AZAHAR" ]; then
  echo "Azahar not found at: $AZAHAR" >&2
  exit 1
fi

"$ROOT/scripts/build-3ds.sh" --visual-smoke
open -a "$AZAHAR" "$ROM"
echo "Launched privacy-safe UI smoke: $ROM"
