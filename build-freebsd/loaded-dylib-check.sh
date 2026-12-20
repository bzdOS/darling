#!/bin/sh
# loaded-dylib-check.sh - sourced with `.`; defines check_loaded_dylib and install_extras_source.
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
# START_EXTRAS_INSTALL_SOURCE
# Contract: install_extras_source installs the marker extras into the shared staging cache from
#   this tree's fresh build output, never from the stale base-overlay copy. Before the first write
#   it refuses when md5(source) != md5(current build): it prints EXTRAS-INSTALL-REFUSED with both
#   hashes and returns 1 without touching the staging tree. On success it prints
#   EXTRAS-INSTALL md5=<md5> and returns 0.
# input: DARLING_BUILD_DIR; EXTRAS_BUILD_REF overrides the source path; STAGED_OVERLAY (default
#   /tmp/darling-local-overlay); STAGE_GATE_SUDO overrides the privileged copy (tests use "").
# output: one verdict line on stdout
# sideEffects: writes usr/lib/darling-extras.dylib into STAGED_OVERLAY only after the guard passes
install_extras_source() {
	_ies_build="$DARLING_BUILD_DIR/real-macho/staged-overlay/usr/lib/darling-extras.dylib"
	_ies_src="${EXTRAS_BUILD_REF:-$_ies_build}"
	_ies_stage="${STAGED_OVERLAY:-/tmp/darling-local-overlay}"
	_ies_sudo="${STAGE_GATE_SUDO-/usr/local/bin/sudo -n}"
	_ies_build_md5=$(md5 -q "$_ies_build" 2>/dev/null) || _ies_build_md5=MISSING
	_ies_src_md5=$(md5 -q "$_ies_src" 2>/dev/null) || _ies_src_md5=MISSING
	if [ "$_ies_build_md5" = MISSING ] || [ "$_ies_src_md5" = MISSING ] || [ "$_ies_src_md5" != "$_ies_build_md5" ]; then
		echo "EXTRAS-INSTALL-REFUSED source=$_ies_src_md5 build=$_ies_build_md5"
		return 1
	fi
	mkdir -p "$_ies_stage/usr/lib" 2>/dev/null || { echo "EXTRAS-INSTALL-REFUSED mkdir"; return 1; }
	$_ies_sudo cp -p "$_ies_src" "$_ies_stage/usr/lib/darling-extras.dylib" 2>/dev/null || {
		echo "EXTRAS-INSTALL-REFUSED cp source=$_ies_src_md5"; return 1; }
	echo "EXTRAS-INSTALL md5=$_ies_build_md5"
	return 0
}
# END_EXTRAS_INSTALL_SOURCE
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
