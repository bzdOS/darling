#!/bin/sh
# framework-resources-check.sh - every resource a framework's sources ask their own bundle for by a constant name is one
# the framework installs, an image in a kind AppKit reads, for the gate. The list is its CMakeLists.txt
# (framework-resources.py); the program's own cases run first.      exit 0 on pass
D=$(cd "$(dirname "$0")" && pwd)
python3 "$D/framework-resources.py" --selftest || exit 1
exec python3 "$D/framework-resources.py" --check --src "${DARLING_SRC_DIR:-$D/..}"
