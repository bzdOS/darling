#!/bin/sh
# guest-segv-catch-selftest.sh - no Chrome: a test program faults on purpose; checks guest-segv-catch.sh reports the
# fault address, the faulting thread's rip and a frame chain through selftest-image, and that it ends by itself when the
# process was gone before it attached. Prints SEGV-SELFTEST pass|fail.
D=$(cd "$(dirname "$0")" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/segv-selftest.XXXXXX") || exit 1
trap 'rm -rf "$W"' EXIT
"${CC:-clang}" -std=gnu11 -O0 -fno-omit-frame-pointer -o "$W/crasher" "$D/guest-segv-catch-selftest.c" || { echo "SEGV-SELFTEST fail (build)"; exit 1; }
( ulimit -c 0; exec "$W/crasher" "$W/log" "$W/ready" "$W/attached" ) & CP=$!
i=0; while [ ! -e "$W/ready" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i+1)); done
( while ! grep -qs '^SEGVD-ATTACHED' "$W/raw"; do sleep 0.1; done; : > "$W/attached" ) & AP=$!
SEGV_CATCH_OUT="$W/raw" sh "$D/guest-segv-catch.sh" "$CP" "$W/log" > "$W/out" 2>&1
kill $AP 2>/dev/null
: > "$W/attached"	# a catcher that never attached must not leave the crasher waiting for it
wait $CP 2>/dev/null
# $CP is gone now: the catcher must say so and end, not wait for an exit that has already happened
timeout -k 2 60 sh "$D/guest-segv-catch.sh" "$CP" "$W/log" > "$W/gone" 2>&1; GONE=$?
V=$(grep -a '^SEGV-VERDICT' "$W/out")
cat "$W/out" | tail -12
ok=1; why=""
chk() { eval "$1" || { ok=0; why="$why [$2]"; }; }
chk 'echo "$V" | grep -q "caught=1 "' caught
chk 'echo "$V" | grep -q "sig=11 "' sig11
chk 'echo "$V" | grep -q "addr=0x10 "' addr
chk 'echo "$V" | grep -q "rip=selftest-image+0x"' rip-module
chk '[ "$(echo "$V" | grep -o "selftest-image+0x" | wc -l)" -ge 3 ]' frames-ge3
chk '[ $GONE = 1 ] && grep -q "^SEGV-VERDICT caught=0 " "$W/gone"' gone-process-ends
if [ $ok = 1 ]; then echo "SEGV-SELFTEST pass: $V" | cut -c1-400; exit 0; fi
echo "SEGV-SELFTEST fail:$why $V"; exit 1
