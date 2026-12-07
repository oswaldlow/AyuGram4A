#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d /tmp/telegram-3ds-native-keyboard.XXXXXX)"
python3 - "$ROOT/source/main.cpp" "$OUT/lifecycle_hook.inc" <<'PY'
import pathlib, sys
source=pathlib.Path(sys.argv[1]).read_text()
start=source.index('struct LifecycleSignals {')
end=source.index('\n#endif',start)
hook=source[start:end]
assert 'void lifecycle_hook(' in hook
pathlib.Path(sys.argv[2]).write_text(hook+'\n')
PY
c++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -O1 -g \
 -fsanitize="${TG3DS_SANITIZERS:-undefined}" -fno-sanitize-recover=all -D__3DS__ \
 -DTG3DS_LIFECYCLE_HOOK_PATH="\"$OUT/lifecycle_hook.inc\"" \
 -I"$ROOT/tests/native_keyboard_stubs" -I"$ROOT/include" \
 "$ROOT/tests/test_native_keyboard_lifecycle.cpp" \
 "$ROOT/source/platform/native_keyboard.cpp" -o "$OUT/test"
"$OUT/test"
