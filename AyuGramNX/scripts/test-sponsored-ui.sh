#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
python3 "$ROOT/tests/sponsored_ui_host.py"
python3 "$ROOT/tests/conversation_layout_host.py"
c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -Wno-unused-const-variable \
 -DTG3DS_AUDIT_ACCEPTANCE -DTG3DS_EMOJI_PACK_PATH=\""$ROOT/assets/twemoji-17.pack"\" \
 -fsanitize=undefined -fno-sanitize-recover=all \
 -I"$ROOT/tests/sponsored_ui_stubs" -I"$ROOT/include" \
 "$ROOT/tests/test_sponsored_ui.cpp" "$ROOT/build-host/sponsored-ui/production.cpp" \
 "$ROOT/build-host/conversation-layout/metrics-production.cpp" \
 "$ROOT/source/app/sponsored_links.cpp" "$ROOT/source/ui/message_links.cpp" \
 "$ROOT/source/ui/rich_text.cpp" "$ROOT/source/ui/text_layout.cpp" \
 "$ROOT/source/ui/unicode.cpp" "$ROOT/source/ui/emoji_pack.cpp" \
 -o "$ROOT/build-host/sponsored-ui/test"
"$ROOT/build-host/sponsored-ui/test"
