#!/bin/sh
# Host test of the arm of darlingserver's host timer, no guest: the server's own arm hook (server.cpp), the glue of
# its timer queue (duct-tape/src/timer.c) and the timerfd its build compiles, over a model of the queue. A deadline
# armed for the head of the queue is served whatever is entered or cancelled after it.
# usage: sh server-timer-arm-test.sh [darlingserver source dir] [work dir]
# prints "SERVER-TIMER-ARM pass"; exit 1 a case failed, 2 the test could not be built
H=$(cd "$(dirname "$0")" && pwd)
R=${DARLING_SRC_DIR:-$H/..}
D=${1:-$R/src/external/darlingserver}
if [ -n "$2" ]; then W=$2; else W=$(mktemp -d "${TMPDIR:-/tmp}/server-timer-arm.XXXXXX") || exit 2; trap 'rm -rf "$W"' EXIT; fi
mkdir -p "$W" || exit 2

# a definition as the server has it, from the line which opens it to the one which closes it
cut_out() { # file, first line, last line, output
	awk -v first="$2" -v last="$3" '$0 ~ first { on = 1 } on { print } on && $0 ~ last { found = 1; exit } END { exit !found }' \
		"$1" >"$W/$4" || { echo "SERVER-TIMER-ARM FAIL nothing matches $2 in $1"; exit 2; }
}
cut_out "$D/src/server.cpp" '^\tstatic void dtape_hook_timer_arm[(]' '^\t};$' arm-hook.inc
cut_out "$D/internal-include/darlingserver/server.hpp" '_currentTimerDeadline' ';' arm-state.inc
cut_out "$D/duct-tape/src/timer.c" '^mpqueue_head_t[*] timer_queue_assign[(]' '^};$' timer-assign.inc
cut_out "$D/duct-tape/src/timer.c" '^void dtape_timer_fired[(]' '^};$' timer-fired.inc
cut_out "$D/duct-tape/src/timer.c" '^void timer_queue_cancel[(]' '^};$' timer-cancel.inc

# the server's timerfd is the POSIX shim its build compiles beside it
SHIM=$(grep -o 'startup/[a-z0-9_]*_posix_compat[.]c' "$R/build-freebsd/build-darlingserver.sh" | head -1)
[ -n "$SHIM" ] || { echo "SERVER-TIMER-ARM FAIL the server build names no timerfd source"; exit 2; }
FLAGS="-g -O1 -D_GNU_SOURCE -DDARLING_FREEBSD -I$R/src/startup/compat-includes"
cc $FLAGS -c "$R/src/$SHIM" -o "$W/compat.o" || exit 2
c++ -std=c++17 $FLAGS -I"$W" "$H/server-timer-arm/main.cpp" "$W/compat.o" -lpthread -o "$W/timer-arm" || exit 2
"$W/timer-arm"
