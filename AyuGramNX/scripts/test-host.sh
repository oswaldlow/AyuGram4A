#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build-host"

cd "$ROOT"
mkdir -p "$OUT"
python3 tools/build_emoji_categories.py --check
. "$ROOT/scripts/host-common.sh"

host_build_application "$OUT/test_core" "$ROOT/tests/test_core.cpp" \
  -DTG3DS_TESTING

"$OUT/test_core"

# UndefinedBehaviorSanitizer runs the same suite a second time. AddressSanitizer
# is deliberately not part of the gate: Apple's ASan runtime deadlocks before
# main() on current macOS (a spin mutex inside AsanInitInternal), which looks
# like a hung test rather than a failure.
host_build_application "$OUT/test_core_ubsan" "$ROOT/tests/test_core.cpp" \
  -DTG3DS_TESTING \
  -fsanitize=undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
UBSAN_OPTIONS=print_stacktrace=1 "$OUT/test_core_ubsan" > /dev/null

sh "$ROOT/scripts/test-tgs-loop-cache.sh"
python3 "$ROOT/tests/test_stereo_guards.py"
python3 "$ROOT/tests/test_deploy.py"
bash "$ROOT/scripts/test-draft-storage.sh"

# Performance paths: scheduling, rendering, worker ownership and durability.
bash "$ROOT/scripts/test-conversation-layout.sh"
bash "$ROOT/scripts/test-media-renderer.sh"
bash "$ROOT/scripts/test-avatar-cache.sh"
bash "$ROOT/scripts/test-avatar-pixels.sh"
bash "$ROOT/scripts/test-media-cpu.sh"
bash "$ROOT/scripts/test-media-cpu-codecs.sh"
bash "$ROOT/scripts/test-cache-write-job.sh"
bash "$ROOT/scripts/test-outbox-commit.sh"
bash "$ROOT/scripts/test-performance-controller.sh"
bash "$ROOT/scripts/test-media-completion.sh"
bash "$ROOT/scripts/test-slow-trace.sh"
bash "$ROOT/scripts/test-runtime-write-job.sh"
bash "$ROOT/scripts/test-runtime-checkpoints.sh"
bash "$ROOT/scripts/test-cache-continuations.sh"
bash "$ROOT/scripts/test-font-cache.sh"
bash "$ROOT/scripts/test-render-geometry.sh"
bash "$ROOT/scripts/test-wake-reconnect.sh"
bash "$ROOT/scripts/test-native-keyboard-lifecycle.sh"

# Build every authenticated probe as part of the ordinary host gate. The
# probes are not run here, so tests never depend on a live Telegram session.
for PROBE in session history dialogs top-peers contacts salt-recovery; do
  "$ROOT/scripts/probe-${PROBE}-host.sh" --build-only
done
