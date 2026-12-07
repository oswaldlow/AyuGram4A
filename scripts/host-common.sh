#!/usr/bin/env bash
# Shared host-side build graph for protocol tests and authenticated probes.
# Keep this list explicit: a host probe must link the same transport stack that
# ships to the 3DS, rather than silently succeeding against an older subset.

: "${ROOT:?Set ROOT before sourcing scripts/host-common.sh}"

HOST_TRANSPORT_SOURCES=(
  "$ROOT/source/session.cpp"
  "$ROOT/source/client_credentials.cpp"
  "$ROOT/source/mtproto/api.cpp"
  "$ROOT/source/mtproto/peer_profile.cpp"
  "$ROOT/source/mtproto/directory.cpp"
  "$ROOT/source/mtproto/sponsored.cpp"
  "$ROOT/source/mtproto/compression.cpp"
  "$ROOT/source/mtproto/tl.cpp"
  "$ROOT/source/mtproto/tl_walker.cpp"
  "$ROOT/source/mtproto/message_parser.cpp"
  "$ROOT/source/mtproto/abridged.cpp"
  "$ROOT/source/mtproto/crypto.cpp"
  "$ROOT/source/mtproto/envelope.cpp"
  "$ROOT/source/mtproto/message_container.cpp"
  "$ROOT/source/mtproto/session_state.cpp"
  "$ROOT/source/mtproto/auth.cpp"
  "$ROOT/source/mtproto/connection.cpp"
  "$ROOT/source/mtproto/probe.cpp"
  "$ROOT/source/platform/network.cpp"
  "$ROOT/source/platform/proxy.cpp"
)

HOST_APPLICATION_SOURCES=(
  "${HOST_TRANSPORT_SOURCES[@]}"
  "$ROOT/source/model.cpp"
  "$ROOT/source/app/cache.cpp"
  "$ROOT/source/app/cache_write_job.cpp"
  "$ROOT/source/app/runtime_write_job.cpp"
  "$ROOT/source/app/outbox.cpp"
  "$ROOT/source/app/upload.cpp"
  "$ROOT/source/app/voice_note.cpp"
  "$ROOT/source/app/controller.cpp"
  "$ROOT/source/app/call_controller.cpp"
  "$ROOT/source/calls/call_api.cpp"
  "$ROOT/source/calls/call_audio.cpp"
  "$ROOT/source/calls/call_crypto.cpp"
  "$ROOT/source/calls/call_device.cpp"
  "$ROOT/source/calls/call_echo.cpp"
  "$ROOT/source/calls/call_dh.cpp"
  "$ROOT/source/calls/call_peer.cpp"
  "$ROOT/source/calls/call_relay.cpp"
  "$ROOT/source/calls/call_rtcp.cpp"
  "$ROOT/source/calls/call_session.cpp"
  "$ROOT/source/calls/call_socket.cpp"
  "$ROOT/source/calls/call_wire.cpp"
  "$ROOT/source/calls/call_worker.cpp"

  "$ROOT/source/app/message_tools.cpp"
  "$ROOT/source/app/presence.cpp"
  "$ROOT/source/app/sponsored_messages.cpp"
  "$ROOT/source/app/sponsored_links.cpp"
  "$ROOT/source/app/message_expiry.cpp"
  "$ROOT/source/app/outgoing_status.cpp"
  "$ROOT/source/app/content_receipts.cpp"
  "$ROOT/source/app/cloud_drafts.cpp"
  "$ROOT/source/app/cloud_draft_store.cpp"
  "$ROOT/source/ui/avatar_cache.cpp"
  "$ROOT/source/ui/draft_editor.cpp"
  "$ROOT/source/ui/draft_store.cpp"
  "$ROOT/source/ui/edit_entities.cpp"
  "$ROOT/source/ui/animated_sticker.cpp"
  "$ROOT/source/ui/emoji_pack.cpp"
  "$ROOT/source/ui/image_decode.cpp"
  "$ROOT/source/ui/media_cpu.cpp"
  "$ROOT/source/ui/message_links.cpp"
  "$ROOT/source/ui/message_payload_text.cpp"
  "$ROOT/source/ui/preferences.cpp"
  "$ROOT/source/ui/recent_emoji.cpp"
  "$ROOT/source/ui/local_store.cpp"
  "$ROOT/source/ui/qr_code.cpp"
  "$ROOT/source/ui/rich_text.cpp"
  "$ROOT/source/ui/text_layout.cpp"
  "$ROOT/source/ui/unicode.cpp"
  "$ROOT/source/ui/visual_fixture.cpp"
  "$ROOT/source/platform/notifications.cpp"
)

host_prepare_webp() {
  local build="$ROOT/build-host/libwebp"

  cmake -S "$ROOT/vendor/libwebp" -B "$build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF \
    -DWEBP_ENABLE_SIMD=OFF \
    -DWEBP_USE_THREAD=OFF \
    -DWEBP_BUILD_ANIM_UTILS=OFF \
    -DWEBP_BUILD_CWEBP=OFF \
    -DWEBP_BUILD_DWEBP=OFF \
    -DWEBP_BUILD_EXTRAS=OFF \
    -DWEBP_BUILD_GIF2WEBP=OFF \
    -DWEBP_BUILD_IMG2WEBP=OFF \
    -DWEBP_BUILD_VWEBP=OFF \
    -DWEBP_BUILD_WEBPINFO=OFF \
    -DWEBP_BUILD_WEBPMUX=OFF \
    -DWEBP_BUILD_LIBWEBPMUX=OFF >/dev/null
  cmake --build "$build" --target webpdecoder --parallel 2 >/dev/null
}

host_prepare_thorvg() {
  local build="$ROOT/build-host/thorvg"

  cmake -S "$ROOT/cmake/thorvg-minimal" -B "$build" \
    -DTHORVG_ROOT="$ROOT/vendor/thorvg" \
    -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build "$build" --target thorvg-minimal --parallel 2 >/dev/null
}

host_build_transport() {
  local output="$1"
  shift

  c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
    -Wno-deprecated-declarations -O2 -I"$ROOT/include" \
    -I"$ROOT/vendor/stb_image" \
    "$@" "${HOST_TRANSPORT_SOURCES[@]}" \
    -lz -pthread -o "$output"
}

host_build_application() {
  local output="$1"
  shift

  host_prepare_webp
  host_prepare_thorvg
  cmake -S "$ROOT/cmake/speexdsp-minimal" -B "$ROOT/build-host/speex-echo" -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build "$ROOT/build-host/speex-echo" --parallel 2 >/dev/null
  local webp_build="$ROOT/build-host/libwebp"
  local thorvg_build="$ROOT/build-host/thorvg"

  local call_cflags call_libs
  call_cflags=$(pkg-config --cflags opus openssl)
  call_libs=$(pkg-config --libs opus openssl)
  c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
    -Wno-deprecated-declarations -O2 -I"$ROOT/include" $call_cflags \
    -I"$ROOT/vendor/stb_image" -I"$ROOT/vendor/libwebp/src" -I"$ROOT/vendor/speexdsp/include" \
    -I"$ROOT/vendor/thorvg/inc" -DTVG_STATIC \
    "$@" "${HOST_APPLICATION_SOURCES[@]}" \
    "$thorvg_build/libthorvg-minimal.a" \
    "$webp_build/libwebpdecoder.a" "$ROOT/build-host/speex-echo/libspeex-echo.a" $call_libs -lz -pthread -o "$output"
}
