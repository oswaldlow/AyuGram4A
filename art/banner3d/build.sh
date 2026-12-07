#!/bin/sh
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PY="$HERE/.venv/bin/python"
BLENDER=${AAHEAD_BLENDER:-/Applications/Blender.app/Contents/MacOS/Blender}
if [ ! -x "$PY" ]; then
    python3 -m venv "$HERE/.venv"
    "$HERE/.venv/bin/pip" install -r "$HERE/requirements.txt"
fi
"$BLENDER" --background --python "$HERE/model.py"
"$PY" "$HERE/export.py"
cp "$HERE/output/flight.cgfx" "$HERE/output/AAhead-banner3d.cgfx"
cp "$HERE/output/flight.glb" "$HERE/output/AAhead-banner3d.glb"
"$PY" "$HERE/build_test.py" "$@"
"$PY" "$HERE/make_viewer.py"
"$PY" "$HERE/preview.py" "$HERE/output/from-cia.bnr" \
    --frames 72 --gif --out "$HERE/output/AAhead-final"
"$PY" "$HERE/validate.py"
