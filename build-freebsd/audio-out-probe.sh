#!/bin/sh
# audio-out-probe.sh - run audio-out-probe in the guest with a host fake sndiod raised for this run.
# The fake is compiled from build-freebsd/audio-out-fake-sndiod.c into a private work directory (PROBE_HOST_CC),
# listens on the socket host libsndio reaches with euid 0, and is stopped by its recorded pid on exit. A live
# socket is a red verdict (a live sndiod is never touched), a stale socket nobody listens on is removed, and a busy
# run is skipped. Env: DARLING_SRC_DIR DARLING_BUILD_DIR DARLING_OVERLAY; AUDIO_OUT_PROBE_WAIT (default 120).
# Each run makes a random AUDIO_OUT_SINK_TOKEN, exported to the fake and passed to the guest in PROBE_ENV, so the
# probe accepts only SINK summaries written by this run and never a stale shared log.
# Output: one AUDIO-OUT-PROBE-VERDICT line; rc 0 on pass.
SRC=${DARLING_SRC_DIR:?}; BD=${DARLING_BUILD_DIR:?}; OD=${DARLING_OVERLAY:?}
V=AUDIO-OUT-PROBE-VERDICT
WAIT=${AUDIO_OUT_PROBE_WAIT:-120}
TOKEN=$(python3 -c 'import secrets; print(secrets.token_hex(8))' 2>/dev/null) || TOKEN=
[ -n "$TOKEN" ] || TOKEN="$(date +%s)-$$"
export AUDIO_OUT_SINK_TOKEN="$TOKEN"
SCRIPT='fail,48000:2:16:keep,44100:1:16:keep,48000:2:16:drop4000,48000:2:16:hold,48000:2:16:keep'
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
export LC_ALL=C
FAKE_PID=; WORK=
PRE0=1; PRE1=1; PRE2=1
say() { echo "$V $1"; }
# absent, stale (nobody listens), live (a listener accepts) or other (symlink leftover/unknown)
sock_state() {
	python3 - "$1" 2>/dev/null <<'PY'
import errno, os, socket, stat, sys
try:
    st = os.lstat(sys.argv[1])
except OSError:
    print("absent"); raise SystemExit(0)
if not stat.S_ISSOCK(st.st_mode):
    print("other"); raise SystemExit(0)
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(1)
try:
    s.connect(sys.argv[1])
except OSError as e:
    print("stale" if e.errno == errno.ECONNREFUSED else "other")
else:
    print("live")
PY
}
remove_sock() { # path pre-existing-flag dir-pre-existing-flag
	[ "$2" = 0 ] && [ -n "$1" ] || return 0
	if [ -e "$1" ] || [ -L "$1" ]; then
		rm -f "$1" 2>/dev/null || :
		[ "$3" = 0 ] && rmdir "${1%/*}" 2>/dev/null || :
	fi
	return 0
}
session_end() {
	[ -z "$FAKE_PID" ] || {
		kill -TERM "$FAKE_PID" 2>/dev/null || :
		_i=0
		while [ "$_i" -lt 20 ] && ps -p "$FAKE_PID" >/dev/null 2>&1; do sleep 0.1; _i=$((_i+1)); done
		ps -p "$FAKE_PID" >/dev/null 2>&1 && kill -KILL "$FAKE_PID" 2>/dev/null || :
		wait "$FAKE_PID" 2>/dev/null || :
		FAKE_PID=
	}
	# remove only a socket and an empty directory this run created (an older fake leaves them on SIGTERM)
	remove_sock /tmp/sndio-0/sock0 "$PRE0" "$PRE0"
	remove_sock /tmp/sndio/sock0 "$PRE1" 1
	remove_sock "/tmp/sndio-$(id -u)/sock0" "$PRE2" "$PRE2"
	[ -z "$WORK" ] || { rm -rf "$WORK" 2>/dev/null || :; WORK=; }
}
trap 'session_end' EXIT INT TERM HUP
classify_sock() { # path pre-existing-variable
	_s=$1; _var=$2
	if [ ! -e "$_s" ] && [ ! -L "$_s" ]; then
		eval "$_var=0"; return 0
	fi
	_st=$(sock_state "$_s")
	case "$_st" in
	live)
		say "FAIL socket-busy $_s (a listener accepts connections)"
		exit 1
		;;
	stale)
		# verified nobody listens: a killed fake left this socket behind, remove it and take the path
		rm -f "$_s" 2>/dev/null || :
		eval "$_var=0"
		;;
	*)
		# a symlink is only a leftover of an older fake; an unknown path is never touched
		eval "$_var=1"
		;;
	esac
}
classify_sock /tmp/sndio-0/sock0 PRE0
classify_sock /tmp/sndio/sock0 PRE1
classify_sock "/tmp/sndio-$(id -u)/sock0" PRE2
# Compile flags of the audio-out sources for standalone checks (never called by the gate itself).
audio_out_compile_flags() {
	audio_out_coreaudio_dir="${SRC}/build-freebsd/stub-frameworks/behaviors/CoreAudio"
	audio_out_coreaudio=$(compile_component AudioOutCoreAudio "${audio_out_coreaudio_dir}" audio_out_coreaudio_sources "-O0")
	audio_out_fake_dir="${SRC}/build-freebsd"
	audio_out_fake=$(compile_component AudioOutFake "${audio_out_fake_dir}" audio_out_fake_sources "-O0")
}
WORK=$(mktemp -d "${TMPDIR:-/tmp}/audio-out-probe.XXXXXX") || { say "FAIL mktemp"; exit 1; }
"${PROBE_HOST_CC:-cc}" -O2 -Wall -o "$WORK/audio-out-fake-sndiod" "$SRC/build-freebsd/audio-out-fake-sndiod.c" -lm \
	>"$WORK/fake.build" 2>&1 || { say "FAIL host-helper-build $(tail -1 "$WORK/fake.build")"; exit 1; }
"$WORK/audio-out-fake-sndiod" "$SCRIPT" "$WORK/sink.log" >"$WORK/fake.out" 2>&1 &
FAKE_PID=$!
SOCK=
_i=0
while [ "$_i" -lt 100 ]; do
	if grep -qa '^HOST-READY ' "$WORK/fake.out" 2>/dev/null; then
		_sock=$(sed -n 's/^HOST-READY //p' "$WORK/fake.out" | head -1)
		[ -n "$_sock" ] && [ -S "$_sock" ] && SOCK=$_sock
	fi
	if [ -z "$SOCK" ]; then
		for _s in /tmp/sndio-0/sock0 /tmp/sndio/sock0 "/tmp/sndio-$(id -u)/sock0"; do
			[ -S "$_s" ] && { SOCK=$_s; break; }
		done
	fi
	[ -n "$SOCK" ] && break
	if ! ps -p "$FAKE_PID" >/dev/null 2>&1; then
		_out=$(tail -2 "$WORK/fake.out" 2>/dev/null | tr '\n' ' ')
		case "$_out" in *HOST-BUSY*|*busy*) say "FAIL socket-busy $_out"; exit 1 ;; esac
		say "FAIL host-helper-exited $_out"
		exit 1
	fi
	sleep 0.1; _i=$((_i+1))
done
[ -n "$SOCK" ] || { say "FAIL host-helper-no-socket"; exit 1; }
export PROBE_ENV="AUDIO_OUT_SINK_LOG=/Volumes/SystemRoot$WORK/sink.log AUDIO_OUT_SINK_TOKEN=$TOKEN${PROBE_ENV:+ $PROBE_ENV}"
sh "$SRC/build-freebsd/guest-probe.sh" audio-out-probe "$WAIT" >"$WORK/probe.out" 2>&1
_rc=$?
_line=$(grep -a '^PROBE-OK\|^PROBE-FAIL' "$WORK/probe.out" | tail -1)
[ -n "$_line" ] || _line=$(tail -1 "$WORK/probe.out")
case "$_rc" in
0)
	case "$_line" in
	PROBE-OK*) say "pass ${_line#PROBE-OK }"; exit 0 ;;
	*) say "FAIL no-probe-ok $_line"; exit 1 ;;
	esac
	;;
2)
	case "$_line" in
	*lock*|*busy*) say "skipped lock-busy ${_line#PROBE-FAIL }"; exit 0 ;;
	*) say "FAIL not-run ${_line#PROBE-FAIL }"; exit 1 ;;
	esac
	;;
*) say "FAIL ${_line#PROBE-FAIL }"; exit 1 ;;
esac
