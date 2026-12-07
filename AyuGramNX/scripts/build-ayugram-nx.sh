#!/bin/bash
# Build AyuGram NX — AyuGram for Nintendo Switch.
#
# AyuGram NX is Sporegram (the Switch Telegram client, itself built on AAhead's
# 3DS transport and app layer) with AyuGram4A's features ported in — ghost
# mode, saved deleted/edited messages, regex filters (source/ayu) — and an
# on-screen keyboard with Chinese and Japanese input methods (switch/ime) in
# place of the console's own keyboard.
#
# What is linked and what is not is the whole point of this script:
#
#   kept      source/mtproto, source/app, source/calls, source/session.cpp,
#             source/model.cpp, source/platform — everything below the
#             interface, already proven against Telegram on hardware
#   kept      the text engine: unicode, text_layout, rich_text, emoji_pack,
#             image_decode, message_links. Not interface composition but
#             plumbing — UTF-8, wrapping, Telegram entities — and rewriting it
#             would buy nothing
#   dropped   the rest of source/ui — views composed for two stacked 400x240
#             panels, and the citro2d compatibility layer that existed to run
#             them here
#   ours      switch/ui — draw layer, theme and shell, composed for one wide
#             screen
#
# Requires:
#   dkp-pacman -S --noconfirm switch-sdl2 switch-freetype switch-harfbuzz \
#       switch-mbedtls switch-libopus switch-opusfile switch-libogg \
#       switch-mpg123 switch-libvorbisidec switch-zlib switch-pkg-config
# Run inside devkitpro/devkita64 with the project mounted at /project.

set -e

export DEVKITPRO=/opt/devkitpro
export DEVKITA64=$DEVKITPRO/devkitA64
export LIBNX=$DEVKITPRO/libnx
export PORTLIBS=$DEVKITPRO/portlibs/switch
export PATH=$DEVKITA64/bin:$PORTLIBS/bin:$DEVKITPRO/tools/bin:$PATH
export PKG_CONFIG_LIBDIR=$PORTLIBS/lib/pkgconfig

# The repository root, mounted at /project. In the working tree this port grew
# in, the sources sat one level down in `upstream-aahead/` beside the script;
# in the published repository they are the repository.
ROOT=${ROOT:-/project}
OUT=${OUT:-$ROOT/build-ayugram-nx}
TOOLCHAIN=$DEVKITPRO/cmake/Switch.cmake
mkdir -p "$OUT/obj"

CXX=aarch64-none-elf-g++
# -ftls-model=local-exec and -fPIE both come from devkitPro's own
# Platform/NintendoSwitch.cmake; without either the link fails with a message
# about segments rather than about the missing flag. See HANDOFF.md.
ARCH_FLAGS="-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE -ftls-model=local-exec -D__SWITCH__"
STD=-std=gnu++17
JOBS=${JOBS:-4}

log() { echo; echo "─── $* ───────────────────────────────"; }

SDL_CFLAGS=$(pkg-config --cflags sdl2 freetype2)
# --static, or freetype and harfbuzz go unresolved: a plain --libs lists only
# what SDL itself exports.
SDL_LIBS=$(pkg-config --static --libs sdl2 freetype2)

# ffmpeg, for video stickers — WebM is VP9 in Matroska, and nothing else in the
# tree reads it. avformat demuxes, avcodec decodes, swscale converts to the
# packing the texture path wants. Verified present in switch-ffmpeg 7.1:
# ff_vp9_decoder, ff_vp8_decoder, ff_matroska_demuxer and sws_scale are all in
# the static archives.
FFMPEG_CFLAGS=$(pkg-config --cflags libavformat libavcodec libavutil libswscale libswresample)
# swresample joins the set for video playback: a clip's audio track is
# rarely in the format the console's audio device wants, and resampling is
# what stands between the two.
FFMPEG_LIBS=$(pkg-config --static --libs libavformat libavcodec libavutil libswscale libswresample)

INCLUDES="
-I$ROOT/include
-I$ROOT/switch
-I$ROOT/vendor/googlepinyin/compat
-I$ROOT/vendor/stb_image
-I$ROOT/vendor/libwebp/src
-I$ROOT/vendor/thorvg/inc
-I$ROOT/vendor/speexdsp/include
-I$ROOT/cmake/speexdsp-minimal
-I$PORTLIBS/include
-I$PORTLIBS/include/opus
-I$LIBNX/include
$SDL_CFLAGS
"

# Telegram's api_id/api_hash are NOT compiled in by default.
#
# A compiled-in api_hash is a plain 32-character string in the NRO: `strings`
# finds it in one pass, and then the key belongs to whoever downloaded the file
# while the account it is registered to is still ours. A released build reads
# them at run time from sdmc:/switch/ayugram-nx/api.txt instead, so each user
# brings their own.
#
# Baking them in is opt-in and deliberately awkward, because the documented
# workflow exports TELEGRAM_API_ID/HASH from .env.local for every build — keying
# off their presence alone, as this did, meant every build baked them in and a
# release would have leaked the key by simply following the instructions.
DEFINES="-DTG3DS_CRYPTO_MBEDTLS -DTVG_STATIC"
if [ "${SPOREGRAM_BAKE_CREDENTIALS:-0}" = "1" ]; then
    if [ -z "${TELEGRAM_API_ID:-}" ] || [ -z "${TELEGRAM_API_HASH:-}" ]; then
        echo "SPOREGRAM_BAKE_CREDENTIALS=1 but TELEGRAM_API_ID/HASH are unset" >&2
        exit 1
    fi
    DEFINES="$DEFINES -DTG3DS_API_ID=$TELEGRAM_API_ID -DTG3DS_API_HASH=\"$TELEGRAM_API_HASH\""
    echo "credentials: BAKED IN — this binary must not be published"
else
    echo "credentials: runtime (sdmc:/switch/ayugram-nx/api.txt)"
fi

# `needs_rebuild` compares timestamps, not compiler flags. Left alone, a release
# built over the object tree of a baked-in build relinks those objects and ships
# the key inside a binary whose log line says there is none. The flags are
# recorded beside the objects and a change throws them away.
mkdir -p "$OUT/obj"
DEFINES_STAMP="$OUT/obj/.defines"
if [ ! -f "$DEFINES_STAMP" ] || [ "$(cat "$DEFINES_STAMP")" != "$DEFINES" ]; then
    if [ -f "$DEFINES_STAMP" ]; then
        echo "compile flags changed — discarding objects"
    fi
    rm -rf "$OUT/obj"
    mkdir -p "$OUT/obj"
    printf '%s' "$DEFINES" > "$DEFINES_STAMP"
fi

# What we keep out of source/ui, by name. Listed explicitly rather than excluded
# by pattern, so adding a file there never silently pulls a 3DS view into the
# link.
#
# The first group is the text engine — UTF-8, wrapping, Telegram entities,
# emoji, image decoding. Plumbing, not composition.
#
# The second group is there because AppController reaches into it: avatar
# caching, media-format detection and the media CPU worker all live under
# source/ui but are called from the controller. The boundary between "app" and
# "interface" in this tree is not where the directory names suggest, and the
# link is what says so. None of them needs citro2d on this platform.
TEXT_ENGINE="unicode text_layout rich_text emoji_pack image_decode message_links"
CONTROLLER_SERVICES="media_format avatar_cache media_cpu message_payload_text animated_sticker"
# Pure state and storage that happens to live under source/ui: draft editing and
# its serialisation, the local key-value store, entity editing, preferences, the
# recent-emoji list, QR generation and viewport arithmetic. None of them draws
# anything; they are named "ui" only by where the directory boundary fell.
APP_STATE="draft_editor draft_store local_store edit_entities preferences recent_emoji qr_code photo_viewport"

collect_sources() {
    for f in "$ROOT"/source/*.cpp "$ROOT"/source/mtproto/*.cpp \
             "$ROOT"/source/app/*.cpp "$ROOT"/source/platform/*.cpp \
             "$ROOT"/source/ayu/*.cpp "$ROOT"/switch/ime/*.cpp; do
        case "$f" in */source/main.cpp) continue ;; esac
        echo "$f"
    done
    for name in $TEXT_ENGINE $CONTROLLER_SERVICES $APP_STATE; do
        echo "$ROOT/source/ui/$name.cpp"
    done
    # Calls: the controller owns a CallSession, so its lifetime has to resolve
    # even when no call is ever placed. `call_device.cpp` is the exception —
    # it is 3DS MIC and NDSP, and off that console it is a stub that captures
    # silence. `switch/calls/device.cpp` is the real one for this machine.
    for f in "$ROOT"/source/calls/*.cpp; do
        case "$f" in */call_device.cpp) continue ;; esac
        echo "$f"
    done
    echo "$ROOT/switch/calls/device.cpp"
    echo "$ROOT/switch/ui/album.cpp"
    echo "$ROOT/switch/ui/ayu_views.cpp"
    echo "$ROOT/switch/ui/composer.cpp"
    echo "$ROOT/switch/ui/draw.cpp"
    echo "$ROOT/switch/ui/keyboard.cpp"
    echo "$ROOT/switch/ui/log.cpp"
    echo "$ROOT/switch/ui/media.cpp"
    echo "$ROOT/switch/ui/shell.cpp"
    echo "$ROOT/switch/ui/sound.cpp"
    echo "$ROOT/switch/ui/strings.cpp"
    echo "$ROOT/switch/ui/video.cpp"
    echo "$ROOT/switch/ui/voice_recorder.cpp"
    echo "$ROOT/switch/ui/webm.cpp"
    echo "$ROOT/switch/main_sporegram.cpp"
}

# Google Pinyin IME (AOSP, Apache-2.0, via Qt Virtual Keyboard). 2009-era C++:
# built as gnu++11, and without the dictionary builder, which is a host tool.
collect_vendor_sources() {
    for f in "$ROOT"/vendor/googlepinyin/share/*.cpp; do
        case "$f" in */dictbuilder.cpp) continue ;; esac
        echo "$f"
    done
}

needs_rebuild() {
    local obj=$1 src=$2 dep="$1.d"
    [ -f "$obj" ] || return 0
    [ "$src" -nt "$obj" ] && return 0
    [ -f "$dep" ] || return 0
    local prerequisite
    for prerequisite in $(sed -e 's/^[^:]*://' -e 's/\\//g' "$dep"); do
        [ -f "$prerequisite" ] && [ "$prerequisite" -nt "$obj" ] && return 0
    done
    return 1
}

# libwebp is vendored at 1.6.0 against portlibs' 1.0.2, old enough that the
# decoder API differs. -fPIE because devkitPro's CMake platform file leaves it
# out of the compiler flags; see HANDOFF.md.
build_vendor() {
    [ -f "$OUT/speex/libspeex-echo.a" ] && return 0
    log "vendored libraries"
    export CFLAGS="-fPIE -ftls-model=local-exec"
    export CXXFLAGS="$CFLAGS"
    cmake -S "$ROOT/vendor/libwebp" -B "$OUT/libwebp" -GNinja \
        -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=OFF -DWEBP_ENABLE_SIMD=OFF -DWEBP_USE_THREAD=OFF \
        -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF \
        -DWEBP_BUILD_EXTRAS=OFF -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF \
        -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF \
        -DWEBP_BUILD_LIBWEBPMUX=OFF >/dev/null
    cmake --build "$OUT/libwebp" --target webpdecoder --parallel "$JOBS" >/dev/null
    echo "  libwebp"

    # thorvg renders Lottie, which is what a Telegram animated sticker is.
    cmake -S "$ROOT/cmake/thorvg-minimal" -B "$OUT/thorvg" -GNinja \
        -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" -DCMAKE_BUILD_TYPE=Release \
        -DTHORVG_ROOT="$ROOT/vendor/thorvg" >/dev/null
    cmake --build "$OUT/thorvg" --target thorvg-minimal --parallel "$JOBS" >/dev/null
    echo "  thorvg"

    # speexdsp: echo cancellation for calls. CallDevice owns an EchoCanceller,
    # so it has to resolve even before calls are reachable from this interface.
    cmake -S "$ROOT/cmake/speexdsp-minimal" -B "$OUT/speex" -GNinja \
        -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build "$OUT/speex" --parallel "$JOBS" >/dev/null
    echo "  speexdsp"

    unset CFLAGS CXXFLAGS
}

build() {
    log "compiling"
    local objects="" failed=0 rebuilt=0
    for src in $(collect_sources); do
        local rel=${src#"$ROOT"/}
        local obj="$OUT/obj/$(echo "$rel" | tr '/' '_').o"
        if ! needs_rebuild "$obj" "$src"; then
            objects="$objects $obj"
            continue
        fi
        rebuilt=$((rebuilt + 1))
        if $CXX $STD -O2 -g0 -MMD -MF "$obj.d" $ARCH_FLAGS $DEFINES $INCLUDES \
                -c "$src" -o "$obj" 2>"$obj.log"; then
            objects="$objects $obj"
        else
            failed=$((failed + 1))
            echo "  FAIL $rel"
            grep -m3 -E "error:" "$obj.log" | sed 's/^/       /'
        fi
    done
    for src in $(collect_vendor_sources); do
        local rel=${src#"$ROOT"/}
        local obj="$OUT/obj/$(echo "$rel" | tr '/' '_').o"
        if ! needs_rebuild "$obj" "$src"; then
            objects="$objects $obj"
            continue
        fi
        rebuilt=$((rebuilt + 1))
        if $CXX -std=gnu++11 -O2 -g0 -MMD -MF "$obj.d" $ARCH_FLAGS \
                -I"$ROOT/vendor/googlepinyin/compat" -w \
                -c "$src" -o "$obj" 2>"$obj.log"; then
            objects="$objects $obj"
        else
            failed=$((failed + 1))
            echo "  FAIL $rel"
            grep -m3 -E "error:" "$obj.log" | sed 's/^/       /'
        fi
    done
    if [ "$failed" -ne 0 ]; then
        echo; echo "$failed file(s) failed"
        # The full log of every failure, for CI where there is no shell to
        # go and look.
        for log in "$OUT"/obj/*.log; do
            if [ -s "$log" ] && grep -q "error" "$log"; then
                echo "=== $log"; head -80 "$log"
            fi
        done
        exit 1
    fi
    echo "  $(echo $objects | wc -w) objects ($rebuilt rebuilt)"

    log "linking"
    $CXX -specs="$LIBNX/switch.specs" $ARCH_FLAGS \
        $objects \
        "$OUT/thorvg/libthorvg-minimal.a" \
        "$OUT/libwebp/libwebpdecoder.a" \
        "$OUT/speex/libspeex-echo.a" \
        -L"$PORTLIBS/lib" -L"$LIBNX/lib" \
        $SDL_LIBS \
        $FFMPEG_LIBS \
        -lopusfile -lopus -lmpg123 -lvorbisidec -logg \
        -lmbedtls -lmbedx509 -lmbedcrypto -lz -lnx \
        -o "$OUT/ayugram-nx.elf"
    echo "  $(ls -la "$OUT/ayugram-nx.elf" | awk '{print $5}') bytes"
}

# Fonts plus the emoji pack. The pack (format TG3EMJ1) is a 188 KB index over
# concatenated 72x72 PNGs, and emoji_pack.cpp reads it with no platform
# dependency at all — only the index is held in memory, each image is read from
# the file when first needed.
#
# The pre-rendered colour atlases are deliberately left out: they are stored in
# the PICA200's swizzled layout and would need regenerating, while the pack
# covers the same characters from a format that needs nothing.
romfs() {
    log "romfs"
    rm -rf "$OUT/romfs"
    mkdir -p "$OUT/romfs"
    for asset in NotoSans-Regular.ttf Telegram3DS-Bold.ttf \
                 Telegram3DS-Italic.ttf Telegram3DS-Mono.ttf \
                 twemoji-17.pack; do
        cp "$ROOT/assets/$asset" "$OUT/romfs/"
    done
    # The keyboard's dictionaries: Google Pinyin's system dictionary and
    # SKK-JISYO.L (converted to UTF-8; see vendor/skk-jisyo/README.md).
    mkdir -p "$OUT/romfs/ime"
    cp "$ROOT/vendor/googlepinyin/data/dict_pinyin.dat" "$OUT/romfs/ime/"
    cp "$ROOT/vendor/skk-jisyo/SKK-JISYO.L.utf8" "$OUT/romfs/ime/"
    echo "  $(du -sh "$OUT/romfs" | cut -f1)"
}

package() {
    log "packaging"
    # Name, author and version, exactly as hbmenu shows them on the card.
    local version
    version=$(sed -n 's/.*kVersionNumber = "\([^"]*\)".*/\1/p' \
        "$ROOT/include/tg3ds/app_identity.hpp")
    [ -n "$version" ] || { echo "kVersionNumber not found" >&2; exit 1; }
    echo "  version $version"
    nacptool --create "AyuGram NX" "AyuGram NX contributors" "$version" "$OUT/ayugram-nx.nacp"
    elf2nro "$OUT/ayugram-nx.elf" "$OUT/ayugram-nx.nro" \
            --icon=$ROOT/assets/ayugram-nx-icon.jpg \
            --nacp="$OUT/ayugram-nx.nacp" \
            --romfsdir="$OUT/romfs"
    # Also at the project root, which is where the NRO gets picked up from to
    # go on the card. It used to be copied there by hand, and the moment that
    # stopped the root file went stale while every build log kept pointing at
    # the one in build-sporegram — so the console was running a different
    # binary than the one just built. One copy, done by the build, cannot
    # drift.
    cp "$OUT/ayugram-nx.nro" "$ROOT/ayugram-nx.nro"
    ls -la "$OUT/ayugram-nx.nro" "$ROOT/ayugram-nx.nro"
}

case "${1:-all}" in
    build)   build_vendor; build ;;
    romfs)   romfs ;;
    all)     build_vendor; build; romfs; package ;;
    *)       echo "usage: $0 [build|romfs|all]"; exit 1 ;;
esac

echo
echo "═══ done ═══"
