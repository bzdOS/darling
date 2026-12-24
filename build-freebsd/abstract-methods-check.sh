#!/bin/sh
# abstract-methods-check.sh - no object of the guest has an abstract method left without a decision, for the gate.
# The rule and the list are in abstract-methods-check.py; its own cases run first.      exit 0 on pass
D=$(cd "$(dirname "$0")" && pwd)
python3 "$D/abstract-methods-check.py" --selftest || exit 1
exec python3 "$D/abstract-methods-check.py" --overlay "${DARLING_OVERLAY:?}" --src "${DARLING_SRC_DIR:-$D/..}"
