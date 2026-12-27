#!/bin/sh
# solo-probes-parallel.sh - launch short solo gate probes while GUEST-CONTRACTS runs.
# Sourced by stage-gate.sh; see START_SOLO_HELPER / END_SOLO_HELPER.
# START_SOLO_HELPER
# Contract: under a kept guest root (no full restage) and STAGE_GATE_SOLO_PARALLEL=1,
# solo_parallel_launch starts the named probe in the background with DARLING_LOCK_HELD=1
# so it shares the staged tree instead of waiting on .darling-run.lock held by
# GUEST-CONTRACTS. solo_parallel_finish waits in the original probe order and prints
# the same verdict and PROBE-DETAIL lines, calling stage_fail on the same conditions
# as the serial gate. With parallel mode off, the command is stored and run at its
# original finish point with the original locking.
# Leftover processes: the probes of the group and GUEST-CONTRACTS overlap, so the list of processes is taken once,
# before the first launch, and compared once, in solo_parallel_end, after the last finish.
SOLO_PARALLEL_DIR=
SOLO_SERIAL_DIR=
SOLO_ORPHAN_GROUP=0
SOLO_ORPHAN_PRE=

solo_parallel_begin() {
	SOLO_PARALLEL_DIR=; SOLO_SERIAL_DIR=
	SOLO_SERIAL_DIR=$(mktemp -d "$(gate_tmpdir)/solo-serial.XXXXXX") || return 1
	[ "${STAGE_GATE_SOLO_PARALLEL:-1}" = 1 ] || return 0
	[ "${DARLING_SMOKE_REFRESH:-0}" != 1 ] || return 0
	[ "${STAGE_GATE_KEEP_STAGED:-0}" = 1 ] || return 0
	SOLO_PARALLEL_DIR=$(mktemp -d "$(gate_tmpdir)/solo-probes.XXXXXX") || return 0
	orphan_begin || :
	SOLO_ORPHAN_PRE=${_OPRE:-}
	SOLO_ORPHAN_GROUP=1
}

solo_parallel_end() {
	[ "$SOLO_ORPHAN_GROUP" = 1 ] || return 0
	SOLO_ORPHAN_GROUP=0
	_OPRE=$SOLO_ORPHAN_PRE
	orphan_end PARALLEL-PROBES
}

solo_parallel_launch() { # name command
	_sp_name=$1; _sp_cmd=$2
	if [ -n "$SOLO_PARALLEL_DIR" ]; then
		( DARLING_LOCK_HELD=1 DARLING_SRC_DIR="$SRCD"; eval "$_sp_cmd" ) \
			>"$SOLO_PARALLEL_DIR/$_sp_name.log" 2>&1 &
		echo $! >"$SOLO_PARALLEL_DIR/$_sp_name.pid"
	else
		printf '%s\n' "$_sp_cmd" >"$SOLO_SERIAL_DIR/$_sp_name.cmd"
	fi
}

# the kind of a red line, as guest_said_no in stage-gate.sh gives it: kind=guest when the probe itself said no
solo_kind() {
	[ "$_sp_synth" != 1 ] || return 0
	case "$_sp_o" in ""|*no-verdict*|*"not run"*) ;; *) printf ' kind=guest' ;; esac
}

solo_parallel_finish() { # name
	_sp_name=$1
	if [ -z "$SOLO_PARALLEL_DIR" ]; then
		_sp_serial=$(cat "$SOLO_SERIAL_DIR/$_sp_name.cmd" 2>/dev/null)
		[ -n "$_sp_serial" ] && { DARLING_SRC_DIR="$SRCD"; eval "$_sp_serial"; }
		return 0
	fi
	_sp_pid=$(cat "$SOLO_PARALLEL_DIR/$_sp_name.pid" 2>/dev/null)
	_sp_rc=0
	if [ -n "$_sp_pid" ] && wait "$_sp_pid" 2>/dev/null; then _sp_rc=0; else _sp_rc=$?; fi
	_sp_log="$SOLO_PARALLEL_DIR/$_sp_name.log"
	_sp_o=
	_sp_synth=0
	case "$_sp_name" in
		FORK)
			_sp_o=$(grep -a "^FORK-VERDICT" "$_sp_log" | tail -1)
			[ -n "$_sp_o" ] || { _sp_synth=1; _sp_o="FORK-VERDICT FAIL no-verdict"; }
			echo "$_sp_o"
			case "$_sp_o" in "FORK-VERDICT pass"*) ;; *) echo "STAGECHK FAIL fork=FAIL$(solo_kind)"; stage_fail;; esac ;;
		FONT-RESOLVE)
			_sp_o=$(grep -a "^FONT-RESOLVE-VERDICT" "$_sp_log" | tail -1)
			[ -n "$_sp_o" ] || { _sp_synth=1; _sp_o="FONT-RESOLVE-VERDICT FAIL no-verdict"; }
			echo "$_sp_o"
			case "$_sp_o" in "FONT-RESOLVE-VERDICT pass"*) ;; *) echo "STAGECHK FAIL font-resolve=FAIL$(solo_kind)"; stage_fail;; esac ;;
		PTATTACH)
			_sp_o=$(grep -a "^PTATTACH" "$_sp_log" | grep -a "^PTATTACH pass\|^PTATTACH FAIL\|^PTATTACH skipped" | tail -1)
			[ -n "$_sp_o" ] || { _sp_synth=1; _sp_o="PTATTACH fail no-verdict"; }
			echo "$_sp_o"
			case "$_sp_o" in "PTATTACH pass"*|"PTATTACH skipped"*) ;; *) echo "STAGECHK FAIL ptattach=FAIL$(solo_kind)"; stage_fail;; esac ;;
		PSYNCH-RING)
			_sp_o=$(grep -a "^PSYNCH-RING\|^RWLABEL" "$_sp_log" | tail -2)
			[ -n "$_sp_o" ] || { _sp_synth=1; _sp_o="PSYNCH-RING fail no-verdict"; }
			echo "$_sp_o"
			case "$_sp_o" in *"fail"*|"") echo "STAGECHK FAIL psynch-ring=FAIL$(solo_kind)"; stage_fail;; esac ;;
		CATX-KVC)
			_sp_o=$(grep -a "^CATX-KVC-PROOF" "$_sp_log" | tail -1)
			[ -n "$_sp_o" ] || { _sp_synth=1; _sp_o="CATX-KVC-PROOF no-verdict"; }
			echo "$_sp_o"
			case "$_sp_o" in *"throws=n"*|"CATX-KVC-PROOF skipped"*) ;; *) echo "STAGECHK FAIL catx-kvc=FAIL$(solo_kind)"; stage_fail;; esac ;;
		FONT-FAMILIES)
			_sp_o=$(grep -a "^FONT-FAMILIES-VERDICT" "$_sp_log" | tail -1)
			[ -n "$_sp_o" ] || { _sp_synth=1; _sp_o="FONT-FAMILIES-VERDICT FAIL no-verdict"; }
			echo "$_sp_o"
			case "$_sp_o" in "FONT-FAMILIES-VERDICT pass"*) ;; *) echo "STAGECHK FAIL font-families=FAIL$(solo_kind)"; stage_fail;; esac ;;
		IMAGEIO)
			_sp_o=$(grep -a "^IMAGEIO-DECODE\|^IMGREP-NULL\|^IMAGEIO-PAK\|^IMAGEIO-PREMULT" "$_sp_log")
			[ -n "$_sp_o" ] || { _sp_synth=1; _sp_o="IMAGEIO-DECODE FAIL no-verdict"; }
			echo "$_sp_o"
			case "$_sp_o" in *"IMAGEIO-DECODE pass"*|*"IMAGEIO-DECODE skipped"*) ;; *) echo "STAGECHK FAIL imageio-decode=FAIL$(solo_kind)"; stage_fail;; esac
			case "$_sp_o" in *"IMGREP-NULL pass"*|*"IMAGEIO-DECODE skipped"*) ;; *) echo "STAGECHK FAIL imgrep-null=FAIL$(solo_kind)"; stage_fail;; esac
			case "$_sp_o" in *"IMAGEIO-PAK pass"*|*"IMAGEIO-DECODE skipped"*) ;; *"IMAGEIO-PAK skipped no-pak"*) echo "IMAGEIO-PAK not verified: no resource pack";; *) echo "STAGECHK FAIL imageio-pak=FAIL$(solo_kind)"; stage_fail;; esac
			case "$_sp_o" in *"IMAGEIO-PREMULT pass"*|*"IMAGEIO-DECODE skipped"*) ;; *"IMAGEIO-PAK skipped no-pak"*|*"IMAGEIO-PREMULT skipped incomplete"*) echo "IMAGEIO-PREMULT not verified: no complete icon check";; *) echo "STAGECHK FAIL imageio-premult=FAIL$(solo_kind)"; stage_fail;; esac ;;
		LAYER-DRAW)
			_sp_o=$(grep -a "^LAYER-DRAW-VERDICT" "$_sp_log" | tail -1)
			[ -n "$_sp_o" ] || { _sp_synth=1; _sp_o="LAYER-DRAW-VERDICT FAIL no-verdict"; }
			echo "$_sp_o"
			case "$_sp_o" in "LAYER-DRAW-VERDICT pass"*) ;; *) echo "STAGECHK FAIL layer-draw=FAIL$(solo_kind)"; stage_fail;; esac ;;
		*) echo "SOLO-PARALLEL FAIL unknown-probe:$_sp_name"; stage_fail ;;
	esac
	if grep -a -q "^PROBE-DETAIL $_sp_name: " "$_sp_log" 2>/dev/null; then
		grep -a "^PROBE-DETAIL $_sp_name: " "$_sp_log"
	elif [ "$_sp_synth" = 1 ] && [ -s "$_sp_log" ]; then
		tail -3 "$_sp_log" | sed "s/^/PROBE-DETAIL $_sp_name: /"
	fi
	_sp_orph=$(grep -a "^PROBE-ORPHAN FAIL \|^STAGECHK FAIL .*orphan" "$_sp_log" 2>/dev/null || :)
	if [ -n "$_sp_orph" ]; then
		printf '%s\n' "$_sp_orph"
		stage_fail
	elif grep -a -q "^STAGECHK FAIL " "$_sp_log" 2>/dev/null; then
		stage_fail
	fi
	if [ "$_sp_rc" != 0 ]; then
		# a probe which ended badly without a red line of its own is named here: no red of the gate goes unsaid
		grep -a -q "^STAGECHK FAIL " "$_sp_log" 2>/dev/null || echo "STAGECHK FAIL $_sp_name ended with status $_sp_rc"
		stage_fail
	fi
}
# END_SOLO_HELPER
