#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
ELF=${1:-"$ROOT/dist/Telegram-3DS.elf"}
ROMFS=${2:-"$ROOT/romfs"}
OUTPUT=${3:-"$ROOT/dist/Telegram-3DS.cia"}
TOOLS_DIR=${TG3DS_CIA_TOOLS_DIR:-"$ROOT/.build-tools/cia"}

# Pinned deliberately: makerom 0.19.0 accepts -ver and the major/minor/micro
# flags without complaint but never writes the title version into the TMD, so
# every CIA it builds reports 0.0.0. FBI and Universal-Updater compare that
# number to decide whether a download is newer than what is installed, so the
# bug is silent until updates stop working for everyone. 0.18.4 writes it.
# Verified by reading the TMD, not by trusting the tool - see the check below.
MAKEROM_VERSION=0.18.4
MAKEROM_BASE=https://github.com/3DSGuy/Project_CTR/releases/download/makerom-v${MAKEROM_VERSION}
BANNERTOOL_VERSION=1.2.2
BANNERTOOL_URL=https://github.com/Epicpkmn11/bannertool/releases/download/v${BANNERTOOL_VERSION}/bannertool.zip
BANNERTOOL_SHA256=e4259c08fe8944ebadd5f4b96f9a8603e5427338074cfc46323fbbc3410d51ed

case "$(uname -s):$(uname -m)" in
  Darwin:arm64)
    MAKEROM_ARCHIVE=makerom-v${MAKEROM_VERSION}-macos_arm64.zip
    MAKEROM_SHA256=813fd517ec23d54cacee2c9a718a3b5fda7678a541b37d19dab9f8b1de1297a2
    BANNERTOOL_MEMBER=mac-x86_64/bannertool
    ;;
  Darwin:x86_64)
    MAKEROM_ARCHIVE=makerom-v${MAKEROM_VERSION}-macos_x86_64.zip
    MAKEROM_SHA256=a52563e5549cd2dd84e9b8d1cb0d1fdf15ea9bd0f6241e2e178fe4e4bf3a9277
    BANNERTOOL_MEMBER=mac-x86_64/bannertool
    ;;
  Linux:x86_64)
    MAKEROM_ARCHIVE=makerom-v${MAKEROM_VERSION}-ubuntu_x86_64.zip
    MAKEROM_SHA256=287b809dec064e0ad597e3d272c49ecb7eed41693d5ee6fef9d8a8aa24c2497e
    BANNERTOOL_MEMBER=linux-x86_64/bannertool
    ;;
  *)
    echo "CIA packaging is unsupported on $(uname -s) $(uname -m)" >&2
    exit 2
    ;;
esac

for required in "$ELF" "$ROMFS" "$ROOT/resources/icon.png" \
                "$ROOT/resources/banner.png" \
                "$ROOT/resources/banner.wav" \
                "$ROOT/resources/Telegram-3DS.rsf"; do
  if [ ! -e "$required" ]; then
    echo "CIA packaging input is missing: $required" >&2
    exit 1
  fi
done

sha256_file() {
  if command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print $1}'
  else
    sha256sum "$1" | awk '{print $1}'
  fi
}

download_checked() {
  url=$1
  expected=$2
  destination=$3
  if [ -f "$destination" ] && [ "$(sha256_file "$destination")" = "$expected" ]; then
    return
  fi
  temporary=${destination}.download
  curl -fL --retry 3 --connect-timeout 15 "$url" -o "$temporary"
  actual=$(sha256_file "$temporary")
  if [ "$actual" != "$expected" ]; then
    echo "Checksum mismatch for $(basename "$destination")" >&2
    exit 1
  fi
  mv -f "$temporary" "$destination"
}

mkdir -p "$TOOLS_DIR/makerom-$MAKEROM_VERSION" \
         "$TOOLS_DIR/bannertool-$BANNERTOOL_VERSION"
MAKEROM_ZIP="$TOOLS_DIR/$MAKEROM_ARCHIVE"
BANNERTOOL_ZIP="$TOOLS_DIR/bannertool-v${BANNERTOOL_VERSION}.zip"
download_checked "$MAKEROM_BASE/$MAKEROM_ARCHIVE" "$MAKEROM_SHA256" "$MAKEROM_ZIP"
download_checked "$BANNERTOOL_URL" "$BANNERTOOL_SHA256" "$BANNERTOOL_ZIP"

MAKEROM="$TOOLS_DIR/makerom-$MAKEROM_VERSION/makerom"
BANNERTOOL="$TOOLS_DIR/bannertool-$BANNERTOOL_VERSION/$BANNERTOOL_MEMBER"
if [ ! -x "$MAKEROM" ]; then
  unzip -oq "$MAKEROM_ZIP" makerom -d "$TOOLS_DIR/makerom-$MAKEROM_VERSION"
  chmod +x "$MAKEROM"
fi
if [ ! -x "$BANNERTOOL" ]; then
  unzip -oq "$BANNERTOOL_ZIP" "$BANNERTOOL_MEMBER" \
    -d "$TOOLS_DIR/bannertool-$BANNERTOOL_VERSION"
  chmod +x "$BANNERTOOL"
fi

WORK=$(mktemp -d /private/tmp/telegram-3ds-cia.XXXXXX)
cleanup() {
  rm -rf "$WORK"
}
# Name and version live here and in include/tg3ds/app_identity.hpp. The check
# below fails the build if the two ever drift apart, because the version the
# CIA advertises and the one the client reports to Telegram must agree.
APP_NAME="AAhead Unofficial Telegram"
APP_VERSION_MAJOR=0
APP_VERSION_MINOR=1
APP_VERSION_MICRO=0
# makerom 0.19 takes one encoded title version, not major/minor/micro flags -
# those belong to an older build of the tool and are silently ignored, which is
# how this shipped as 0.0.0. FBI and Universal-Updater compare this number to
# decide whether a download is newer than what is installed, so a zero here
# would quietly break every future update.
APP_TITLE_VERSION=$(( (APP_VERSION_MAJOR << 10) | (APP_VERSION_MINOR << 4) | APP_VERSION_MICRO ))
# A test-environment package gets its own title id, product code and menu
# name so it installs alongside the real app instead of replacing it.
DISPLAY_NAME="$APP_NAME"
APP_UNIQUE_ID=0x7E1E6
APP_PRODUCT_CODE=CTR-N-AAUT
if [ "${TG3DS_TEST_DC:-0}" != "0" ]; then
  DISPLAY_NAME="AAhead Telegram TEST"
  APP_UNIQUE_ID=0x7E1E7
  APP_PRODUCT_CODE=CTR-N-AAUX
fi

# The banner is a CGFX scene the HOME Menu renders live, not a flat texture,
# and no emulator renders banners at all. A malformed one can freeze the HOME
# Menu on hardware, so two escapes stay wired up:
#   TG3DS_BANNER_TEST=1  same banner under its own title id and name, for
#                        trying a risky one without touching the real app
#   TG3DS_BANNER_FLAT=1  fall back to the flat PNG, no script edit needed
if [ "${TG3DS_BANNER_FLAT:-0}" != "0" ]; then
  BANNER_INPUT="-i $ROOT/resources/banner.png"
else
  if [ ! -s "$ROOT/resources/banner3d.cgfx" ]; then
    echo "CIA packaging failed: resources/banner3d.cgfx is missing" >&2
    exit 1
  fi
  BANNER_INPUT="-ci $ROOT/resources/banner3d.cgfx"
fi
if [ "${TG3DS_BANNER_TEST:-${TG3DS_BANNER_3D:-0}}" != "0" ]; then
  DISPLAY_NAME="AAhead Banner Test"
  APP_UNIQUE_ID=0x7E1E8
  APP_PRODUCT_CODE=CTR-N-AAUB
fi
IDENTITY="$ROOT/include/tg3ds/app_identity.hpp"
EXPECTED="$APP_NAME $APP_VERSION_MAJOR.$APP_VERSION_MINOR"
if ! grep -q "kAppVersion = \"$EXPECTED\"" "$IDENTITY"; then
  echo "CIA packaging failed: app_identity.hpp does not declare kAppVersion \"$EXPECTED\"" >&2
  exit 1
fi
if ! grep -q "kAppName = \"$APP_NAME\"" "$IDENTITY"; then
  echo "CIA packaging failed: app_identity.hpp does not declare kAppName \"$APP_NAME\"" >&2
  exit 1
fi

trap cleanup EXIT INT TERM

# shellcheck disable=SC2086 # BANNER_INPUT is a controlled two-token flag
"$BANNERTOOL" makebanner \
  $BANNER_INPUT \
  -a "$ROOT/resources/banner.wav" \
  -o "$WORK/banner.bnr"
"$BANNERTOOL" makesmdh \
  -s "$DISPLAY_NAME" \
  -l "Unofficial Telegram client for Nintendo 3DS" \
  -p "AAhead" \
  -i "$ROOT/resources/icon.png" \
  -f visible,nosavebackups,new3ds \
  -o "$WORK/icon.icn"

mkdir -p "$(dirname "$OUTPUT")"
"$MAKEROM" \
  -f cia \
  -o "$OUTPUT" \
  -DAPP_ENCRYPTED=false \
  -rsf "$ROOT/resources/Telegram-3DS.rsf" \
  -target t \
  -exefslogo \
  -elf "$ELF" \
  -icon "$WORK/icon.icn" \
  -banner "$WORK/banner.bnr" \
  "-DAPP_TITLE=$DISPLAY_NAME" \
  "-DAPP_PRODUCT_CODE=$APP_PRODUCT_CODE" \
  "-DAPP_UNIQUE_ID=$APP_UNIQUE_ID" \
  "-DAPP_ROMFS=$ROMFS" \
  -DAPP_SYSTEM_MODE_EXT=124MB \
  "-DAPP_TITLE_VERSION=$APP_TITLE_VERSION" \
  -ver "$APP_TITLE_VERSION"

# Read the title version back out of the finished CIA. A tool that silently
# drops it is exactly how this shipped as 0.0.0 once already.
if ! python3 - "$OUTPUT" "$APP_TITLE_VERSION" <<'PYEOF'
import struct, sys
data = open(sys.argv[1], "rb").read()
expected = int(sys.argv[2])
header_size, _t, _v, cert_size, ticket_size, tmd_size = struct.unpack_from("<IHHIII", data, 0)
align = lambda x: (x + 63) & ~63
tmd = data[align(header_size) + align(cert_size) + align(ticket_size):][:tmd_size]
sig_lengths = {0x10000: 0x200, 0x10001: 0x100, 0x10002: 0x3C,
               0x10003: 0x200, 0x10004: 0x100, 0x10005: 0x3C}
signature = sig_lengths[struct.unpack_from(">I", tmd, 0)[0]]
header = (4 + signature + 63) & ~63
found = struct.unpack_from(">H", tmd, header + 0x9C)[0]
if found != expected:
    print(f"title version in the TMD is {found}, expected {expected}", file=sys.stderr)
    raise SystemExit(1)
PYEOF
then
  echo "CIA packaging failed: the title version did not reach the TMD" >&2
  exit 1
fi

if [ ! -s "$OUTPUT" ]; then
  echo "CIA packaging failed: empty output" >&2
  exit 1
fi
python3 "$ROOT/tools/verify_cia_resources.py" "$OUTPUT" "$ROMFS"
echo "Built: $OUTPUT"
