#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
STAGE=$(mktemp -d /private/tmp/telegram-3ds-build.XXXXXX)
CONTAINER=""
CIA_ONLY=0

case "${1:-}" in
  "")
    TARGET="Telegram-3DS"
    BUILD_DIR="build"
    EXTRA_DEFS=""
    OUTPUT_DIR="$ROOT/dist"
    BUILD_CIA=1
    ;;
  --hardware-cia)
    TARGET="Telegram-3DS"
    BUILD_DIR="build-hardware"
    EXTRA_DEFS="-DTG3DS_READ_LEDGER_TRACE=1"
    OUTPUT_DIR="$ROOT/build-ui/hardware"
    BUILD_CIA=1
    CIA_ONLY=1
    ;;
  --visual-smoke)
    TARGET="Telegram-3DS-VisualSmoke"
    BUILD_DIR="build-visual-smoke"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1"
    OUTPUT_DIR="$ROOT/build-ui/visual-smoke"
    BUILD_CIA=0
    ;;
  --visual-photo-smoke)
    TARGET="Telegram-3DS-VisualPhotoSmoke"
    BUILD_DIR="build-visual-photo-smoke"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=13"
    OUTPUT_DIR="$ROOT/build-ui/visual-photo-smoke"
    BUILD_CIA=0
    ;;
  --visual-sticker-packs)
    TARGET="Telegram-3DS-VisualStickerPacks"
    BUILD_DIR="build-visual-sticker-packs"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=17"
    OUTPUT_DIR="$ROOT/build-ui/visual-sticker-packs"
    BUILD_CIA=0
    ;;
  --visual-replies)
    TARGET="Telegram-3DS-VisualReplies"
    BUILD_DIR="build-visual-replies"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=18"
    OUTPUT_DIR="$ROOT/build-ui/visual-replies"
    BUILD_CIA=0
    ;;
  --visual-message-actions)
    TARGET="Telegram-3DS-VisualMessageActions"
    BUILD_DIR="build-visual-message-actions"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=19"
    OUTPUT_DIR="$ROOT/build-ui/visual-message-actions"
    BUILD_CIA=0
    ;;
  --visual-forward)
    TARGET="Telegram-3DS-VisualForward"
    BUILD_DIR="build-visual-forward"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=20"
    OUTPUT_DIR="$ROOT/build-ui/visual-forward"
    BUILD_CIA=0
    ;;
  --visual-reactions)
    TARGET="Telegram-3DS-VisualReactions"
    BUILD_DIR="build-visual-reactions"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=21"
    OUTPUT_DIR="$ROOT/build-ui/visual-reactions"
    BUILD_CIA=0
    ;;
  --visual-links)
    TARGET="Telegram-3DS-VisualLinks"
    BUILD_DIR="build-visual-links"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=22"
    OUTPUT_DIR="$ROOT/build-ui/visual-links"
    BUILD_CIA=0
    ;;
  --visual-custom-emoji)
    TARGET="Telegram-3DS-VisualCustomEmoji"
    BUILD_DIR="build-visual-custom-emoji"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=23"
    OUTPUT_DIR="$ROOT/build-ui/visual-custom-emoji"
    BUILD_CIA=0
    ;;
  --visual-emoji-picker)
    TARGET="Telegram-3DS-VisualEmojiPicker"
    BUILD_DIR="build-visual-emoji-picker"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=24"
    OUTPUT_DIR="$ROOT/build-ui/visual-emoji-picker"
    BUILD_CIA=0
    ;;
  --visual-custom-emoji-picker)
    TARGET="Telegram-3DS-VisualCustomEmojiPicker"
    BUILD_DIR="build-visual-custom-emoji-picker"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=25"
    OUTPUT_DIR="$ROOT/build-ui/visual-custom-emoji-picker"
    BUILD_CIA=0
    ;;
  --visual-tgs)
    TARGET="Telegram-3DS-VisualTgs"
    BUILD_DIR="build-visual-tgs"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=27"
    OUTPUT_DIR="$ROOT/build-ui/visual-tgs"
    BUILD_CIA=0
    ;;
  --live-media-smoke)
    TARGET="Telegram-3DS-LiveMediaSmoke"
    BUILD_DIR="build-live-media-smoke"
    EXTRA_DEFS="-DTG3DS_LIVE_MEDIA_SMOKE=1"
    OUTPUT_DIR="$ROOT/build-ui/live-media-smoke"
    BUILD_CIA=0
    ;;
  --visual-reading)
    TARGET="Telegram-3DS-VisualReading"
    BUILD_DIR="build-visual-reading"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_VISUAL_SMOKE_FIXTURE=28 -DTG3DS_READING_ACCEPTANCE=1"
    OUTPUT_DIR="$ROOT/build-ui/visual-reading"
    BUILD_CIA=0
    ;;
  --visual-audit)
    TARGET="Telegram-3DS-VisualAudit"
    BUILD_DIR="build-visual-audit"
    EXTRA_DEFS="-DTG3DS_VISUAL_SMOKE=1 -DTG3DS_AUDIT_ACCEPTANCE=1"
    OUTPUT_DIR="$ROOT/build-ui/visual-audit"
    BUILD_CIA=0
    ;;
  --open-chat-trace)
    TARGET="Telegram-3DS-OpenChatTrace"
    BUILD_DIR="build-open-chat-trace"
    EXTRA_DEFS="-DTG3DS_READ_LEDGER_TRACE=1 -DTG3DS_OPEN_CHAT_TRACE=1"
    OUTPUT_DIR="$ROOT/build-ui/open-chat-trace"
    BUILD_CIA=0
    ;;
  --read-ledger)
    # Existing-session Azahar acceptance only; native first-run login is not
    # available unless the usual release API configuration is supplied.
    TARGET="Telegram-3DS-ReadLedger"
    BUILD_DIR="build-read-ledger"
    EXTRA_DEFS="-DTG3DS_READ_LEDGER_TRACE=1 -DTG3DS_DETAILED_READ_LEDGER_TRACE=1"
    OUTPUT_DIR="$ROOT/build-ui/read-ledger"
    BUILD_CIA=0
    ;;
  *)
    echo "Usage: $0 [--hardware-cia|--visual-smoke|--visual-photo-smoke|--visual-sticker-packs|--visual-replies|--visual-message-actions|--visual-forward|--visual-reactions|--visual-links|--visual-custom-emoji|--visual-emoji-picker|--visual-custom-emoji-picker|--visual-tgs|--live-media-smoke|--read-ledger|--open-chat-trace|--visual-reading|--visual-audit]" >&2
    exit 2
    ;;
esac

# Keep a separately reviewed experimental CIA alongside the accepted release.
OUTPUT_DIR="${TG3DS_BUILD_OUTPUT_DIR:-$OUTPUT_DIR}"
SYMBOL_DIR="${TG3DS_BUILD_SYMBOL_DIR:-$ROOT/build-ui/symbols}"

# A login-capable build must receive both values together. Isolated visual
# targets may intentionally omit them; a normal
# emulator/device build without credentials is an unusable first-run binary.
# The app API id/hash are release configuration and, like every distributed
# native Telegram client, are compiled into the executable. They are passed
# through a disposable Docker environment so no standalone credential file is
# staged. Account authorization/session material is never sent to Docker.
TELEGRAM_BUILD_API_ID="${TELEGRAM_API_ID:-0}"
TELEGRAM_BUILD_API_HASH="${TELEGRAM_API_HASH:-}"
case "$TELEGRAM_BUILD_API_ID" in
  ''|*[!0-9]*)
    echo "Build failed: TELEGRAM_API_ID must be a positive integer" >&2
    exit 2
    ;;
esac
if [ "$TELEGRAM_BUILD_API_ID" -ne 0 ] &&
   [ -z "$TELEGRAM_BUILD_API_HASH" ]; then
  echo "Build failed: TELEGRAM_API_HASH is required with TELEGRAM_API_ID" >&2
  exit 2
fi
if [ "$TELEGRAM_BUILD_API_ID" -eq 0 ] &&
   [ -z "$TELEGRAM_BUILD_API_HASH" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualSmoke" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualPhotoSmoke" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualStickerPacks" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualReplies" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualMessageActions" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualForward" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualReactions" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualLinks" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualCustomEmoji" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualEmojiPicker" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualCustomEmojiPicker" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualTgs" ] &&
   [ "$TARGET" != "Telegram-3DS-ReadLedger" ] &&
   [ "$TARGET" != "Telegram-3DS-OpenChatTrace" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualReading" ] &&
   [ "$TARGET" != "Telegram-3DS-VisualAudit" ]; then
  echo "Build failed: login-capable builds require Telegram API configuration" >&2
  exit 2
fi
# Opt into Telegram's test environment: different DC address and RSA key, and
# a boot screen that says so. Never set this for a release build.
if [ "${TG3DS_TEST_DC:-0}" != "0" ]; then
  EXTRA_DEFS="$EXTRA_DEFS -DTG3DS_TEST_DC=1"
fi
if [ -n "$TELEGRAM_BUILD_API_HASH" ]; then
  if [ "$TELEGRAM_BUILD_API_ID" -le 0 ] ||
     [ "${#TELEGRAM_BUILD_API_HASH}" -ne 32 ]; then
    echo "Build failed: Telegram API configuration is invalid" >&2
    exit 2
  fi
  case "$TELEGRAM_BUILD_API_HASH" in
    *[!0-9a-fA-F]*)
      echo "Build failed: Telegram API hash must be hexadecimal" >&2
      exit 2
      ;;
  esac
  EXTRA_DEFS="$EXTRA_DEFS -DTG3DS_API_ID=$TELEGRAM_BUILD_API_ID -DTG3DS_API_HASH=\\\"$TELEGRAM_BUILD_API_HASH\\\""
fi

cleanup() {
  if [ -n "$CONTAINER" ]; then
    docker rm -f "$CONTAINER" >/dev/null 2>&1 || true
  fi
  rm -rf "$STAGE"
}
trap cleanup EXIT INT TERM

# The Docker daemon runs in a separate VM and cannot bind-mount this Desktop
# checkout. Stage only build inputs, then stream that tree into a disposable
# container. Authentication material must never enter the Docker VM.
rsync -a \
  --exclude .git \
  --exclude .secrets \
  --exclude .venv-bootstrap \
  --exclude .build-tools \
  --exclude build-host \
  --exclude build-ui \
  --exclude __pycache__ \
  --exclude '*.pyc' \
  --exclude '*.sqlite' \
  --exclude '*.sqlite-shm' \
  --exclude '*.sqlite-wal' \
  --exclude '*.tgs' \
  --exclude build \
  --exclude dist \
  --exclude 'Telegram-3DS.3dsx' \
  --exclude 'Telegram-3DS.elf' \
  --exclude 'Telegram-3DS.smdh' \
  --exclude 'Telegram-3DS.cia' \
  "$ROOT/" "$STAGE/"

if find "$STAGE" \( -name .secrets -o -name .venv-bootstrap -o -name '*.tgs' -o -name '*.sqlite' -o -name '*.sqlite-shm' -o -name '*.sqlite-wal' \) -print -quit | grep -q .; then
  echo "Refusing to build: private Telegram material reached Docker staging" >&2
  exit 1
fi

CONTAINER=$(docker create \
  -e "TARGET=$TARGET" \
  -e "BUILD_DIR=$BUILD_DIR" \
  -e "EXTRA_DEFS=$EXTRA_DEFS" \
  -w /work \
  devkitpro/devkitarm:latest \
  sh -c 'tar -xf /build-inputs.tar -C /work && make -j2 TARGET="$TARGET" BUILD="$BUILD_DIR" EXTRA_DEFS="$EXTRA_DEFS"')

# Stream a metadata-free archive: docker cp tries to apply macOS provenance
# xattrs inside Linux and can fail before compilation begins.
python3 - "$STAGE" <<'PY'
import pathlib
import sys
import tarfile

root = pathlib.Path(sys.argv[1])
with tarfile.open(root / 'build-inputs.tar', 'w', format=tarfile.GNU_FORMAT) as archive:
    for path in sorted(root.iterdir()):
        if path.name != 'build-inputs.tar':
            archive.add(path, arcname=path.name)
PY
docker cp "$STAGE/build-inputs.tar" "$CONTAINER:/build-inputs.tar"
docker start -a "$CONTAINER"

# Package the complete generated RomFS, including both color emoji atlases
# and the lazy Twemoji pack. Copying only the font produces an incomplete CIA
# even though the 3DSX built in the container has every resource.
mkdir -p "$STAGE/romfs"
docker cp "$CONTAINER:/work/romfs/." "$STAGE/romfs/"
python3 "$ROOT/tools/verify_bcfnt_emoji.py" \
  "$STAGE/romfs/telegram-ui.bcfnt" \
  "$ROOT/include/tg3ds/ui/emoji_support.hpp"

docker cp "$CONTAINER:/work/$TARGET.3dsx" "$STAGE/$TARGET.3dsx"
docker cp "$CONTAINER:/work/$TARGET.smdh" "$STAGE/$TARGET.smdh"
if [ "$BUILD_CIA" -eq 1 ] || [ -n "${TG3DS_BUILD_SYMBOL_DIR:-}" ]; then
  docker cp "$CONTAINER:/work/$TARGET.elf" "$STAGE/$TARGET.elf"
  # 3ds_rules expands this Makefile's immediate LDFLAGS before the automatic
  # target stem exists, so the linker currently writes the map as build/.map.
  docker cp "$CONTAINER:/work/$BUILD_DIR/.map" \
    "$STAGE/$TARGET.map"
fi
if [ "$BUILD_CIA" -eq 1 ]; then
  "$ROOT/scripts/package-cia.sh" \
    "$STAGE/$TARGET.elf" "$STAGE/romfs" "$STAGE/$TARGET.cia"
fi

mkdir -p "$OUTPUT_DIR"
if [ "$CIA_ONLY" -eq 0 ]; then
  cp "$STAGE/$TARGET.3dsx" "$OUTPUT_DIR/$TARGET.3dsx"
  cp "$STAGE/$TARGET.smdh" "$OUTPUT_DIR/$TARGET.smdh"
fi
if [ "$BUILD_CIA" -eq 1 ]; then
  cp "$STAGE/$TARGET.cia" "$OUTPUT_DIR/$TARGET.cia"
fi
if [ "$BUILD_CIA" -eq 1 ] || [ -n "${TG3DS_BUILD_SYMBOL_DIR:-}" ]; then
  mkdir -p "$SYMBOL_DIR"
  cp "$STAGE/$TARGET.elf" "$SYMBOL_DIR/$TARGET.elf"
  if [ -s "$STAGE/$TARGET.map" ]; then
    cp "$STAGE/$TARGET.map" "$SYMBOL_DIR/$TARGET.map"
  fi
fi

if [ "$CIA_ONLY" -eq 0 ]; then
  echo "Built: $OUTPUT_DIR/$TARGET.3dsx"
fi
if [ "$BUILD_CIA" -eq 1 ]; then
  echo "Built: $OUTPUT_DIR/$TARGET.cia"
fi
