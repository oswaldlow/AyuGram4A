#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VENV="$ROOT/.venv-bootstrap"

if [ ! -x "$VENV/bin/python" ]; then
  python3 -m venv "$VENV"
  "$VENV/bin/python" -m pip install --quiet --upgrade pip
  "$VENV/bin/python" -m pip install --quiet \
    'Telethon>=1.40,<2' 'qrcode>=8,<9'
fi

exec "$VENV/bin/python" "$ROOT/scripts/bootstrap-session.py"
