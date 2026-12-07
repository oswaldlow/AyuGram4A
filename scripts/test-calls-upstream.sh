#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REF="$ROOT/build-host/calls/upstream"
mkdir -p "$REF"
# Only a host test dependency. Never linked into the CIA.
REV=efd330ca04f74706024a5abdfb5b41f4e4dd1065
for name in CryptoHelper.h CryptoHelper.cpp; do
  if [[ ! -f "$REF/$name" ]]; then
    curl --fail --location --silent --show-error \
      "https://raw.githubusercontent.com/TelegramMessenger/tgcalls/$REV/tgcalls/$name" \
      -o "$REF/$name.tmp"
    mv "$REF/$name.tmp" "$REF/$name"
  fi
done
read -r -a FLAGS <<< "$(pkg-config --cflags openssl)"
read -r -a LIBS <<< "$(pkg-config --libs openssl)"
c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -Wno-deprecated-declarations \
  -fsanitize=undefined -fno-sanitize-recover=all -include algorithm \
  -I"$ROOT/include" -I"$REF" "${FLAGS[@]}" \
  "$ROOT/tests/call_upstream_crypto_test.cpp" "$REF/CryptoHelper.cpp" \
  "$ROOT/source/calls/call_crypto.cpp" "$ROOT/source/mtproto/crypto.cpp" \
  "${LIBS[@]}" -o "$ROOT/build-host/calls/upstream-crypto"
"$ROOT/build-host/calls/upstream-crypto"
