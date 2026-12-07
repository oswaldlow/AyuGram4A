#!/bin/sh
# Sporegram host preview: the real Switch interface (switch/ui) compiled for
# the host, fed a fixture AppModel, rendered offscreen to PNG.
#
#   scripts/host-preview.sh [scene ...]      build (incremental) and render
#   scripts/host-preview.sh --build-only     just build
#
# Output: $PREVIEW_OUT (default /var/minis/workspace/sporegram-preview)/*.png
# Objects: build-host-preview/ (ignored by .gitignore's /build-*/).
#
# Nothing below the interface is linked — no AppController, no MTProto, no
# sockets. libnx is replaced by tools/host-preview/switch.h + switch_stubs.cpp,
# found first on the include path so switch/ui compiles unmodified.

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
HP="$ROOT/tools/host-preview"
OUT="${HOST_PREVIEW_BUILD:-$ROOT/build-host-preview}"
PNG_DIR="${PREVIEW_OUT:-/var/minis/workspace/sporegram-preview}"
CXX="${CXX:-g++}"
CC="${CC:-gcc}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 2)}"
mkdir -p "$OUT/obj" "$PNG_DIR"

PKGS="sdl2 freetype2 libavformat libavcodec libavutil libswscale libswresample opus ogg zlib"
PKG_CFLAGS=$(pkg-config --cflags $PKGS)
PKG_LIBS=$(pkg-config --libs $PKGS)

# __SWITCH__ selects the SDL texture paths in avatar_cache and the plain-row
# pixel layout in image_decode — the host renders exactly what the console's
# SDL backend renders. TG3DS_CRYPTO_MBEDTLS picks mbedtls over CommonCrypto.
DEFINES="-D__SWITCH__ -DSPOREGRAM_HOST_PREVIEW -DTG3DS_CRYPTO_MBEDTLS -DTVG_STATIC -DMBEDTLS_ALLOW_PRIVATE_ACCESS"
INCLUDES="-I$HP -I$ROOT/include -I$ROOT/switch -I$ROOT/vendor/stb_image \
-I$ROOT/vendor/libwebp/src -I$ROOT/vendor/thorvg/inc $PKG_CFLAGS"
CXXFLAGS="-std=gnu++17 -O1 -g0 -w -include $HP/mbedtls_compat.h $DEFINES $INCLUDES"

FLAGS_STAMP="$OUT/obj/.flags"
if [ ! -f "$FLAGS_STAMP" ] || [ "$(cat "$FLAGS_STAMP")" != "$CXX $CXXFLAGS" ]; then
    rm -rf "$OUT/obj"; mkdir -p "$OUT/obj"
    printf '%s' "$CXX $CXXFLAGS" > "$FLAGS_STAMP"
fi

# ── vendored libraries (once) ──────────────────────────────────────────────
if [ ! -f "$OUT/libwebp/libwebpdecoder.a" ]; then
    echo "── libwebp (vendored)"
    cmake -S "$ROOT/vendor/libwebp" -B "$OUT/libwebp" -GNinja \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
        -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF \
        -DWEBP_BUILD_EXTRAS=OFF -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF \
        -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF \
        -DWEBP_BUILD_LIBWEBPMUX=OFF -DWEBP_USE_THREAD=OFF >/dev/null
    cmake --build "$OUT/libwebp" --target webpdecoder --parallel "$JOBS" >/dev/null
fi
if [ ! -f "$OUT/thorvg/libthorvg-minimal.a" ]; then
    echo "── thorvg (vendored)"
    cmake -S "$ROOT/cmake/thorvg-minimal" -B "$OUT/thorvg" -GNinja \
        -DCMAKE_BUILD_TYPE=Release -DTHORVG_ROOT="$ROOT/vendor/thorvg" >/dev/null
    cmake --build "$OUT/thorvg" --target thorvg-minimal --parallel "$JOBS" >/dev/null
fi

# ── sources ────────────────────────────────────────────────────────────────
# The same source/ui subset build-sporegram.sh names (TEXT_ENGINE,
# CONTROLLER_SERVICES, APP_STATE), the three app/ and mtproto/ files the shell
# reaches into directly, all of switch/ui, and the preview itself.
SOURCES=""
for name in unicode text_layout rich_text emoji_pack image_decode message_links \
            media_format avatar_cache media_cpu message_payload_text animated_sticker \
            draft_editor draft_store local_store edit_entities preferences \
            recent_emoji qr_code photo_viewport; do
    SOURCES="$SOURCES $ROOT/source/ui/$name.cpp"
done
SOURCES="$SOURCES $ROOT/source/model.cpp $ROOT/source/app/voice_note.cpp \
$ROOT/source/app/upload.cpp $ROOT/source/mtproto/crypto.cpp \
$ROOT/source/platform/proxy.cpp"
for f in "$ROOT"/switch/ui/*.cpp; do SOURCES="$SOURCES $f"; done
SOURCES="$SOURCES $HP/switch_stubs.cpp $HP/fixture.cpp $HP/preview.cpp"

needs_rebuild() {
    obj=$1; src=$2; dep="$1.d"
    [ -f "$obj" ] || return 0
    [ "$src" -nt "$obj" ] && return 0
    [ -f "$dep" ] || return 0
    for p in $(sed -e 's/^[^:]*://' -e 's/\\//g' "$dep"); do
        [ -f "$p" ] && [ "$p" -nt "$obj" ] && return 0
    done
    return 1
}

echo "── compiling"
OBJECTS=""
TODO=""
for src in $SOURCES; do
    rel=${src#"$ROOT"/}
    obj="$OUT/obj/$(echo "$rel" | tr '/' '_').o"
    OBJECTS="$OBJECTS $obj"
    if needs_rebuild "$obj" "$src"; then TODO="$TODO $src"; fi
done

# Parallel compile with plain sh: a job per source, $JOBS at a time.
FAILED=0
running=0
pids=""
for src in $TODO; do
    rel=${src#"$ROOT"/}
    obj="$OUT/obj/$(echo "$rel" | tr '/' '_').o"
    (
        if $CXX $CXXFLAGS -MMD -MF "$obj.d" -c "$src" -o "$obj" 2>"$obj.log"; then
            echo "  ok   $rel"
        else
            echo "  FAIL $rel"; head -20 "$obj.log" | sed 's/^/       /'
            rm -f "$obj"; exit 1
        fi
    ) &
    pids="$pids $!"
    running=$((running + 1))
    if [ "$running" -ge "$JOBS" ]; then
        for p in $pids; do wait "$p" || FAILED=$((FAILED + 1)); done
        pids=""; running=0
    fi
done
for p in $pids; do wait "$p" || FAILED=$((FAILED + 1)); done
[ "$FAILED" -eq 0 ] || { echo "$FAILED file(s) failed"; exit 1; }

BIN="$OUT/sporegram-preview"
relink=0
[ -f "$BIN" ] || relink=1
for o in $OBJECTS; do [ "$o" -nt "$BIN" ] && relink=1; done
if [ "$relink" -eq 1 ]; then
    echo "── linking"
    $CXX -o "$BIN" $OBJECTS \
        "$OUT/thorvg/libthorvg-minimal.a" "$OUT/libwebp/libwebpdecoder.a" \
        $PKG_LIBS -lmbedcrypto -lpthread
fi

[ "${1:-}" = "--build-only" ] && { echo "built $BIN"; exit 0; }

# ── render ─────────────────────────────────────────────────────────────────
# The interface opens `romfs:/…` and `sdmc:/…`. On a POSIX host those are
# simply relative paths whose first component is a directory named "romfs:" —
# so a scratch directory with those two names is the whole filesystem shim.
RUN="$OUT/run"
rm -rf "$RUN/sdmc:"
mkdir -p "$RUN/romfs:" "$RUN/sdmc:/switch/ayugram-nx/cache"
for asset in NotoSans-Regular.ttf Telegram3DS-Bold.ttf Telegram3DS-Italic.ttf \
             Telegram3DS-Mono.ttf twemoji-17.pack; do
    ln -sf "$ROOT/assets/$asset" "$RUN/romfs:/$asset"
done

# The console's shared system font is the fallback for arrows and CJK. On the
# host any face that has them will do; DejaVu Sans (apk add font-dejavu) is
# the default. Colon-separated, one per libnx PlSharedFontType slot.
if [ -z "${SPOREGRAM_PREVIEW_FALLBACK_FONTS:-}" ]; then
    for f in /usr/share/fonts/dejavu/DejaVuSans.ttf \
             /usr/share/fonts/TTF/DejaVuSans.ttf \
             /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf; do
        if [ -f "$f" ]; then SPOREGRAM_PREVIEW_FALLBACK_FONTS=$f; break; fi
    done
    [ -n "${SPOREGRAM_PREVIEW_FALLBACK_FONTS:-}" ] || \
        echo "note: no DejaVuSans.ttf (apk add font-dejavu) — arrows in hints will be boxes"
fi
export SPOREGRAM_PREVIEW_FALLBACK_FONTS="${SPOREGRAM_PREVIEW_FALLBACK_FONTS:-}"

# A photo message in Алиса's chat, when a picture is available.
if [ -z "${SPOREGRAM_PREVIEW_PHOTO:-}" ] && [ -f "$ROOT/screenshots/02_voice.jpg" ]; then
    export SPOREGRAM_PREVIEW_PHOTO="$ROOT/screenshots/02_voice.jpg"
fi

echo "── rendering"
rm -f "$PNG_DIR"/*.bmp
[ "$#" -eq 0 ] && rm -f "$PNG_DIR"/*.png
cd "$RUN"
SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-dummy}" SDL_AUDIODRIVER=dummy \
    "$BIN" "$PNG_DIR" "$@"

if ! python3 -c 'import PIL' 2>/dev/null; then
    echo "Pillow missing (apk add py3-pillow) — BMPs left in $PNG_DIR"; exit 0
fi
python3 "$HP/bmp2png.py" "$PNG_DIR"
