#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

if [ -z "${TELEGRAM_API_ID:-}" ] || [ -z "${TELEGRAM_API_HASH:-}" ]; then
  echo "Release check failed: set TELEGRAM_API_ID and TELEGRAM_API_HASH for a login-capable build" >&2
  exit 2
fi

# A release must talk to production. The test environment has its own DC and
# RSA key, and its accounts are not real ones.
if [ "${TG3DS_TEST_DC:-0}" != "0" ]; then
  echo "Release check failed: TG3DS_TEST_DC is set; a release must build against production" >&2
  exit 2
fi

if [ "${TG3DS_BANNER_TEST:-0}" != "0" ] || [ "${TG3DS_BANNER_3D:-0}" != "0" ]; then
  echo "Release check failed: banner-test title flags are set; use the production title" >&2
  exit 2
fi

bash "$ROOT/scripts/test-preprod.sh"
"$ROOT/scripts/build-3ds.sh"

for artifact in \
  "$ROOT/dist/Telegram-3DS.3dsx" \
  "$ROOT/dist/Telegram-3DS.smdh" \
  "$ROOT/dist/Telegram-3DS.cia"; do
  if [ ! -s "$artifact" ]; then
    echo "Release check failed: missing or empty artifact: $artifact" >&2
    exit 1
  fi
done

# `dist/` is safe to hand to another person. Logged-in Telegram material stays
# under .secrets locally or on the console's SD card, never beside a release.
if find "$ROOT/dist" -type f \
  \( -name '*.tgs' -o -name '*.session' -o -name '*.sqlite' \
     -o -name '*.sqlite-shm' -o -name '*.sqlite-wal' \) \
  -print -quit | grep . >/dev/null; then
  echo "Release check failed: private session material found in dist/" >&2
  exit 1
fi

echo "Release check passed: public ARM11 artifacts are ready in $ROOT/dist"
