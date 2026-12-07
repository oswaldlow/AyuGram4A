#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/telegram-3ds-notifications.XXXXXX)"
c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g \
 -fsanitize="${TG3DS_SANITIZERS:-undefined}" -fno-sanitize-recover=all -D__3DS__ \
 -I"$ROOT/tests/notification_stubs" -I"$ROOT/include" \
 "$ROOT/tests/test_notifications.cpp" "$ROOT/source/platform/notifications.cpp" \
 "$ROOT/source/ui/preferences.cpp" "$ROOT/source/ui/local_store.cpp" -o "$OUT/test"
"$OUT/test"
