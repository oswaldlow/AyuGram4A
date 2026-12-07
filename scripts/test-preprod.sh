#!/usr/bin/env bash
# Offline release regression gate. All network fixtures use loopback peers;
# authenticated probes in test-host are compiled but are never executed.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
bash "$ROOT/scripts/test-host.sh"
bash "$ROOT/scripts/test-cloud-drafts.sh"
bash "$ROOT/scripts/test-calls.sh"
bash "$ROOT/scripts/test-calls-upstream.sh"
bash "$ROOT/scripts/test-preprod-reliability.sh"
bash "$ROOT/scripts/test-privacy-protocol.sh"
python3 "$ROOT/tests/test_srp_parameter_guards.py"
bash "$ROOT/scripts/test-message-expiry.sh"
bash "$ROOT/scripts/test-sponsored-protocol.sh"
bash "$ROOT/scripts/test-sponsored-controller.sh"
bash "$ROOT/scripts/test-sponsored-ui.sh"
