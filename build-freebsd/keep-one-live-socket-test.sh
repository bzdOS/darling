#!/bin/sh
# keep-one-live-socket-test.sh - a live foreign-owned pid (kill -0 = EPERM) and a socket held by a live process keep
# their mldr socket even when it is older than 5 min; fstat on the path cannot see the holder, procstat can.
# The guard scans both socket directories (the legacy /tmp and the in-memory loader dir); this test spreads the
# sockets over two directories and points KEEPONE_SOCKETS at the space-separated list.
# Verdict: KEEPONE-LIVE-SOCKET-TEST pass|FAIL ...; exit 0 on pass.
# KEEPONE_CHECK_SCRIPT names the keep-one-check.sh under test (defaults to the one beside this script).
D=$(cd "$(dirname "$0")" && pwd)
C="${KEEPONE_CHECK_SCRIPT:-$D/keep-one-check.sh}"
T=$(mktemp -d "${TMPDIR:-/tmp}/keepone-live-sock.XXXXXX") || { echo "KEEPONE-LIVE-SOCKET-TEST FAIL mktemp"; exit 1; }
HOLD=
SOCKS=$(mktemp -d /tmp/keepone-live-sock.XXXXXX) || { echo "KEEPONE-LIVE-SOCKET-TEST FAIL mktemp sockets"; exit 1; }
SOCKS2=$(mktemp -d /tmp/keepone-live-sock2.XXXXXX) || { echo "KEEPONE-LIVE-SOCKET-TEST FAIL mktemp sockets2"; exit 1; }
trap '[ -z "$HOLD" ] || kill "$HOLD" 2>/dev/null; rm -rf "$T" "$SOCKS" "$SOCKS2"' EXIT INT TERM
. "$D/keep-one-sandbox.sh"; keepone_sandbox "$T"
KEEPONE_SOCKETS="$SOCKS $SOCKS2"; export KEEPONE_SOCKETS
mkdir -p "$T/tree/build" "$T/tree/backup"
KEEPONE_ROOT="$T/tree"; export KEEPONE_ROOT
bad() { echo "KEEPONE-LIVE-SOCKET-TEST FAIL $*"; exit 1; }

# a live root-owned pid seen from an unprivileged user: kill -0 gives EPERM, ps -p sees it
ROOT_PID=$(LC_ALL=C ps -ax -o user= -o pid= | awk '$1 == "root" && $2 > 0 { print $2; exit }')
[ -n "${ROOT_PID:-}" ] || bad "no root-owned pid"
K0=$(kill -0 "$ROOT_PID" 2>&1)
case "$K0" in *"Operation not permitted"*|*"EPERM"*) ;; *) bad "pid $ROOT_PID did not give EPERM: $K0";; esac
DEAD1=999997; DEAD2=999998
! ps -p "$DEAD1" >/dev/null 2>&1 && ! ps -p "$DEAD2" >/dev/null 2>&1 || bad "control pids are alive"

# the two live cases sit in the first directory, the stale one in the second, so both dirs are walked
S_EPERM="$SOCKS/darling-mldr-$ROOT_PID-5"
S_HELD="$SOCKS/darling-mldr-$DEAD2-5"
S_STALE="$SOCKS2/darling-mldr-$DEAD1-5"
# unbound socket files: one named after the live root pid, one control with a dead pid
python3 -c 'import socket,sys; socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM).bind(sys.argv[1])' "$S_EPERM" || bad "bind EPERM socket"
python3 -c 'import socket,sys; socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM).bind(sys.argv[1])' "$S_STALE" || bad "bind stale socket"
# a socket named after a dead pid but held by a live process of this user
python3 -c 'import os,socket,sys,time
test = os.getppid()
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.bind(sys.argv[1])
open(sys.argv[2], "w").write(str(os.getpid()))
# holds the socket as long as the test runs, however slow the node is
while os.getppid() == test:
    time.sleep(0.2)' "$S_HELD" "$T/holder.pid" >"$T/holder.log" 2>&1 &
_n=0; while [ ! -s "$T/holder.pid" ] && [ $_n -lt 50 ]; do sleep 0.1; _n=$((_n+1)); done
[ -s "$T/holder.pid" ] || bad "holder did not bind $S_HELD"
HOLD=$(cat "$T/holder.pid")
ps -p "$HOLD" >/dev/null 2>&1 || bad "holder $HOLD is not alive"

touch -t 202001010000 "$S_EPERM" "$S_HELD" "$S_STALE" || bad "age sockets"
out=$(sh "$C" --clean-sockets 2>&1); rc=$?
[ "$rc" = 0 ] || bad "clean-sockets rc=$rc out=$out"
[ "$out" = "KEEP-ONE sockets removed=1 kept_live=2" ] || bad "clean-sockets out=$out"
[ -S "$S_EPERM" ] && [ -S "$S_HELD" ] && [ ! -e "$S_STALE" ] || bad "wrong socket removed: $out"
verdict=$(sh "$C" 2>&1)
case "$verdict" in *"stale_sockets=0 "*) ;; *) bad "verdict=$verdict";; esac
echo "KEEPONE-LIVE-SOCKET-TEST pass EPERM-pid=$ROOT_PID held-pid=$HOLD removed=1 kept_live=2 dirs=2"
