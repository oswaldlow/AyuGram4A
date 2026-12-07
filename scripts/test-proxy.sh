#!/usr/bin/env bash
# Proxy transport acceptance: runs the real unencrypted MTProto auth-key
# exchange (create_auth_key) against a live Telegram DC through every proxy
# kind TcpSocket supports, plus the offline link/config unit checks.
#
#   direct · SOCKS5 · SOCKS5+auth · HTTP CONNECT · HTTP CONNECT+auth ·
#   MTProto classic · MTProto dd (secure) · MTProto ee (fake TLS)
#
# Needs network access to Telegram, python3, and for the MTProto modes a
# checkout of alexbers/mtprotoproxy (MTPROTOPROXY_DIR, cloned into
# build-host/ on first use) with the `cryptography` module available.
#
# The host build links mbedTLS 2.x, the same API the Switch portlib exposes
# (mbedtls_sha256_ret & co). Set MBEDTLS2_PREFIX if it is not /opt/mbedtls2/usr
# or the system default.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build-host"
mkdir -p "$OUT"
. "$ROOT/scripts/host-common.sh"

DC_ADDRESS="${DC_ADDRESS:-149.154.167.50}"
DC_PORT="${DC_PORT:-443}"
DC_ID="${DC_ID:-2}"
BASE_PORT="${PROXY_TEST_BASE_PORT:-18080}"
SECRET="0123456789abcdef0123456789abcdef"
DOMAIN="www.google.com"
DOMAIN_HEX="$(printf '%s' "$DOMAIN" | od -An -tx1 | tr -d ' \n')"

MBEDTLS2_PREFIX="${MBEDTLS2_PREFIX:-/opt/mbedtls2/usr}"
MBED_FLAGS=()
MBED_LIBS=(-lmbedcrypto)
if [[ -f "$MBEDTLS2_PREFIX/include/mbedtls/config.h" ]]; then
  MBED_FLAGS=(-I"$MBEDTLS2_PREFIX/include")
  MBED_LIBS=("$MBEDTLS2_PREFIX/lib/libmbedcrypto.a")
fi

echo "── build probe-proxy"
c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -Wno-misleading-indentation \
  -Wno-deprecated-declarations -O1 -DTG3DS_CRYPTO_MBEDTLS "${MBED_FLAGS[@]}" \
  -I"$ROOT/include" -I"$ROOT/vendor/stb_image" \
  "$ROOT/tools/probe-proxy.cpp" "${HOST_TRANSPORT_SOURCES[@]}" \
  "${MBED_LIBS[@]}" -lz -pthread \
  -o "$OUT/probe-proxy"

PIDS=()
cleanup() { for pid in "${PIDS[@]}"; do kill "$pid" 2>/dev/null || true; done; }
trap cleanup EXIT

wait_port() {
  for _ in $(seq 1 100); do
    if python3 -c "import socket,sys; socket.create_connection(('127.0.0.1',$1),0.2)" 2>/dev/null; then
      return 0
    fi
    sleep 0.1
  done
  echo "port $1 never opened" >&2
  return 1
}

SERVER="$ROOT/tools/test-proxy-server.py"
python3 "$SERVER" socks5 $((BASE_PORT + 0)) >"$OUT/proxy-socks.log" 2>&1 & PIDS+=($!)
python3 "$SERVER" socks5 $((BASE_PORT + 1)) alice 's3cr3t:pw' >"$OUT/proxy-socks-auth.log" 2>&1 & PIDS+=($!)
python3 "$SERVER" http $((BASE_PORT + 2)) >"$OUT/proxy-http.log" 2>&1 & PIDS+=($!)
python3 "$SERVER" http $((BASE_PORT + 3)) bob 'p@ss w0rd' >"$OUT/proxy-http-auth.log" 2>&1 & PIDS+=($!)

MT_DIR="${MTPROTOPROXY_DIR:-$OUT/mtprotoproxy}"
if [[ ! -f "$MT_DIR/mtprotoproxy.py" ]]; then
  git clone --depth 1 https://github.com/alexbers/mtprotoproxy "$MT_DIR"
fi
MT_PORT=$((BASE_PORT + 4))
(cd "$MT_DIR" && MTPROXY_PORT=$MT_PORT MTPROXY_SECRET=$SECRET MTPROXY_DOMAIN=$DOMAIN \
  exec python3 -u mtprotoproxy.py "$ROOT/tools/test-mtproxy-config.py") >"$OUT/proxy-mtproto.log" 2>&1 & PIDS+=($!)

for port in $((BASE_PORT + 0)) $((BASE_PORT + 1)) $((BASE_PORT + 2)) $((BASE_PORT + 3)) $MT_PORT; do
  wait_port "$port"
done

echo "── unit"
"$OUT/probe-proxy" --unit | tail -n 1

FAILED=0
run() {
  local name="$1" link="$2"
  echo "── $name"
  if ! timeout 90 "$OUT/probe-proxy" "$link" "$DC_ADDRESS" "$DC_PORT" "$DC_ID"; then
    echo "!! $name FAILED"
    FAILED=$((FAILED + 1))
  fi
}
# Negative checks: a wrong password / secret must fail cleanly, not hang.
run_expect_fail() {
  local name="$1" link="$2"
  echo "── $name (expected failure)"
  if timeout 40 "$OUT/probe-proxy" "$link" "$DC_ADDRESS" "$DC_PORT" "$DC_ID"; then
    echo "!! $name unexpectedly succeeded"
    FAILED=$((FAILED + 1))
  fi
}

run "direct" direct
run "socks5" "socks5://127.0.0.1:$((BASE_PORT + 0))"
run "socks5+auth" "tg://socks?server=127.0.0.1&port=$((BASE_PORT + 1))&user=alice&pass=s3cr3t%3Apw"
run "http" "http://127.0.0.1:$((BASE_PORT + 2))"
run "http+auth" "http://bob:p%40ss%20w0rd@127.0.0.1:$((BASE_PORT + 3))"
run "mtproto classic" "tg://proxy?server=127.0.0.1&port=$MT_PORT&secret=$SECRET"
run "mtproto dd" "tg://proxy?server=127.0.0.1&port=$MT_PORT&secret=dd$SECRET"
run "mtproto ee" "https://t.me/proxy?server=localhost&port=$MT_PORT&secret=ee$SECRET$DOMAIN_HEX"
run_expect_fail "socks5 wrong password" "socks5://alice:nope@127.0.0.1:$((BASE_PORT + 1))"
run_expect_fail "http wrong password" "http://bob:nope@127.0.0.1:$((BASE_PORT + 3))"
run_expect_fail "mtproto ee wrong secret" "tg://proxy?server=127.0.0.1&port=$MT_PORT&secret=ee00112233445566778899aabbccddeeff$DOMAIN_HEX"

echo "── proxy logs"
cat "$OUT"/proxy-socks.log "$OUT"/proxy-socks-auth.log "$OUT"/proxy-http.log "$OUT"/proxy-http-auth.log
tail -n 20 "$OUT/proxy-mtproto.log"

if [[ $FAILED -ne 0 ]]; then
  echo "PROXY TESTS FAILED: $FAILED"
  exit 1
fi
echo "ALL PROXY MODES PASSED"
