#!/bin/sh
# loaded-dylib-check.sh - sourced with `.`; defines check_loaded_dylib.
# Contract: check_loaded_dylib compares the md5 of the libsystem_kernel.dylib a run loads from
#   the shared staging cache (${STAGED_OVERLAY:-/tmp/darling-local-overlay}) against the slot
#   overlay's copy ($DARLING_OVERLAY). One line on stdout:
#     match:    LOADED-DYLIB md5=<md5>
#     mismatch: STALE-LOADED-DYLIB got=<md5> want=<md5>
#   Returns 0 on match, 1 when the hashes differ or either file is missing; callers abort the
#   series/probe before any guest can load a stale dylib.
# input:  DARLING_OVERLAY (slot overlay root); STAGED_OVERLAY (default /tmp/darling-local-overlay)
# output: one verdict line on stdout
# sideEffects: none (read-only)
# START_LOADED_DYLIB_CHECK
check_loaded_dylib() {
	_ldc_stage="${STAGED_OVERLAY:-/tmp/darling-local-overlay}"
	_ldc_rel="usr/lib/system/libsystem_kernel.dylib"
	_ldc_got=$(md5 -q "$_ldc_stage/$_ldc_rel" 2>/dev/null) || _ldc_got=""
	[ -n "$_ldc_got" ] || _ldc_got=MISSING
	_ldc_want=$(md5 -q "$DARLING_OVERLAY/$_ldc_rel" 2>/dev/null) || _ldc_want=""
	[ -n "$_ldc_want" ] || _ldc_want=MISSING
	if [ "$_ldc_got" != MISSING ] && [ "$_ldc_got" = "$_ldc_want" ]; then
		echo "LOADED-DYLIB md5=$_ldc_got"
		return 0
	fi
	echo "STALE-LOADED-DYLIB got=$_ldc_got want=$_ldc_want"
	return 1
}
# END_LOADED_DYLIB_CHECK
