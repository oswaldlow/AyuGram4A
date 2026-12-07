#!/usr/bin/env bash
# QR sign-in acceptance through the real AppController and the live,
# non-blocking mtproto::Connection: direct, SOCKS5 and MTProto proxy
# (classic, dd, ee) against local proxies. Each mode is run RUNS times; every
# run must reach AuthQr with a QR url within BUDGET seconds.
#
#   TELEGRAM_API_ID=... TELEGRAM_API_HASH=... scripts/test-login-qr.sh [runs] [budget] [modes...]
#
# Only an auth.exportLoginToken is requested; nothing is ever signed in.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build-host"
mkdir -p "$OUT"
. "$ROOT/scripts/host-common.sh"

RUNS="${1:-5}"
BUDGET="${2:-40}"
shift 2 2>/dev/null || shift $# || true
MODES="${*:-direct socks5 classic dd ee}"
BASE_PORT="${PROXY_TEST_BASE_PORT:-18180}"
SECRET="0123456789abcdef0123456789abcdef"
DOMAIN="www.google.com"
DOMAIN_HEX="$(printf '%s' "$DOMAIN" | od -An -tx1 | tr -d ' \n')"
: "${TELEGRAM_API_ID:?set TELEGRAM_API_ID}"
: "${TELEGRAM_API_HASH:?set TELEGRAM_API_HASH}"

MBEDTLS2_PREFIX="${MBEDTLS2_PREFIX:-/opt/mbedtls2/usr}"
MBED_FLAGS=()
MBED_LIBS=(-lmbedcrypto)
if [[ -f "$MBEDTLS2_PREFIX/include/mbedtls/config.h" ]]; then
  MBED_FLAGS=(-I"$MBEDTLS2_PREFIX/include")
  MBED_LIBS=("$MBEDTLS2_PREFIX/lib/libmbedcrypto.a")
fi

if [[ "${SKIP_BUILD:-0}" != 1 || ! -x "$OUT/probe-login-qr" ]]; then
  echo "── build probe-login-qr"
  host_prepare_webp
  host_prepare_thorvg
  cmake -S "$ROOT/cmake/speexdsp-minimal" -B "$OUT/speex-echo" -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build "$OUT/speex-echo" --parallel 2 >/dev/null
  mkdir -p "$OUT/obj-login-qr"
  call_cflags=$(pkg-config --cflags opus openssl)
  call_libs=$(pkg-config --libs opus openssl)
  CXXFLAGS=(-std=c++17 -Wall -Wextra -Wpedantic -Werror -Wno-deprecated-declarations -Wno-misleading-indentation -O1
    -DTG3DS_CRYPTO_MBEDTLS -include sys/select.h "${MBED_FLAGS[@]}" -I"$ROOT/include" $call_cflags
    -I"$ROOT/vendor/stb_image" -I"$ROOT/vendor/libwebp/src" -I"$ROOT/vendor/speexdsp/include" -I"$ROOT/cmake/speexdsp-minimal"
    -I"$ROOT/vendor/thorvg/inc" -DTVG_STATIC)
  OBJS=()
  PIDS=()
  for src in "$ROOT/tools/probe-login-qr.cpp" "${HOST_APPLICATION_SOURCES[@]}"; do
    obj="$OUT/obj-login-qr/$(echo "${src#$ROOT/}" | tr '/' '_').o"
    OBJS+=("$obj")
    if [[ ! -f "$obj" || "$src" -nt "$obj" || -n "$(find "$ROOT/include" -newer "$obj" -name '*.hpp' | head -1)" ]]; then
      c++ "${CXXFLAGS[@]}" -c "$src" -o "$obj" &
      PIDS+=($!)
      if [[ ${#PIDS[@]} -ge 6 ]]; then wait "${PIDS[0]}"; PIDS=("${PIDS[@]:1}"); fi
    fi
  done
  for pid in "${PIDS[@]}"; do wait "$pid"; done
  c++ "${OBJS[@]}" "$OUT/thorvg/libthorvg-minimal.a" "$OUT/libwebp/libwebpdecoder.a" \
    "$OUT/speex-echo/libspeex-echo.a" "${MBED_LIBS[@]}" $call_libs -lz -pthread \
    -o "$OUT/probe-login-qr"
fi

SPIDS=()
cleanup() { for pid in "${SPIDS[@]}"; do kill "$pid" 2>/dev/null || true; done; }
trap cleanup EXIT
wait_port() {
  for _ in $(seq 1 100); do
    if python3 -c "import socket; socket.create_connection(('127.0.0.1',$1),0.2)" 2>/dev/null; then return 0; fi
    sleep 0.1
  done
  echo "port $1 never opened" >&2; return 1
}
python3 "$ROOT/tools/test-proxy-server.py" socks5 $((BASE_PORT + 0)) >"$OUT/qr-proxy-socks.log" 2>&1 & SPIDS+=($!)
MT_DIR="${MTPROTOPROXY_DIR:-$OUT/mtprotoproxy}"
if [[ ! -f "$MT_DIR/mtprotoproxy.py" ]]; then
  git clone --depth 1 https://github.com/alexbers/mtprotoproxy "$MT_DIR"
fi
MT_PORT=$((BASE_PORT + 4))
(cd "$MT_DIR" && MTPROXY_PORT=$MT_PORT MTPROXY_SECRET=$SECRET MTPROXY_DOMAIN=$DOMAIN \
  exec python3 -u mtprotoproxy.py "$ROOT/tools/test-mtproxy-config.py") >"$OUT/qr-proxy-mtproto.log" 2>&1 & SPIDS+=($!)
wait_port $((BASE_PORT + 0))
wait_port $MT_PORT

link_for() {
  case "$1" in
    direct) echo direct ;;
    socks5) echo "socks5://127.0.0.1:$((BASE_PORT + 0))" ;;
    classic) echo "tg://proxy?server=127.0.0.1&port=$MT_PORT&secret=$SECRET" ;;
    dd) echo "tg://proxy?server=127.0.0.1&port=$MT_PORT&secret=dd$SECRET" ;;
    ee) echo "tg://proxy?server=localhost&port=$MT_PORT&secret=ee$SECRET$DOMAIN_HEX" ;;
  esac
}

SUMMARY=""
FAILED=0
for mode in $MODES; do
  ok=0; times=""
  for run in $(seq 1 "$RUNS"); do
    dir="$(mktemp -d)"; mkdir -p "$dir/cache"
    log="$OUT/qr-$mode-$run.log"
    if timeout $((BUDGET + 20)) "$OUT/probe-login-qr" "$dir" "$BUDGET" "$(link_for "$mode")" --trace >"$log" 2>&1; then
      ok=$((ok + 1))
      times="$times $(rg -o 'RESULT OK ([0-9]+)ms' -r '$1' "$log")ms"
    else
      times="$times FAIL"
      FAILED=$((FAILED + 1))
    fi
    echo "── $mode #$run: $(tail -n 1 "$log")"
    rm -rf "$dir"
  done
  SUMMARY="$SUMMARY
$mode: $ok/$RUNS ok —$times"
done
echo "── summary$SUMMARY"
[[ $FAILED -eq 0 ]] && echo "ALL QR LOGIN MODES PASSED" || { echo "QR LOGIN FAILURES: $FAILED"; exit 1; }
