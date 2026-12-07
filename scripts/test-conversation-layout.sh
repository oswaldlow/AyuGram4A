#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
python3 "$ROOT/tests/conversation_layout_host.py"
c++ -std=c++17 -O2 -Wall -Wextra -Werror -Wno-unused-const-variable \
  -DTG3DS_EMOJI_PACK_PATH=\""$ROOT/assets/twemoji-17.pack"\" -I"$ROOT/include" "$ROOT/tests/test_conversation_layout.cpp" \
  "$ROOT/build-host/conversation-layout/metrics-production.cpp" \
  "$ROOT/source/ui/rich_text.cpp" "$ROOT/source/ui/text_layout.cpp" "$ROOT/source/ui/unicode.cpp" "$ROOT/source/ui/emoji_pack.cpp" \
  -o "$ROOT/build-host/conversation-layout/test_conversation_layout"
"$ROOT/build-host/conversation-layout/test_conversation_layout"
