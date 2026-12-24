#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/parallel-compile.sh
# PURPOSE: the objects of one image, compiled at once, for the scripts that build an image with clang.
# INTENT: sourced. The caller writes one line per object, keeps the order of its link line itself and links only the
#         names it listed. No object is reused: whether an image is built at all is the stage list's business.
# DEPENDENCIES: xargs, clang, getconf.
# PUBLIC_API: parallel_compile <jobs-file> with CC_FLAGS set; a line is "object source [flag...]"
# END_AI_HEADER

# START_PARALLEL_COMPILE
# Contract: every line is compiled as clang $CC_FLAGS <flags of the line> -c source -o object, with the depfile
# object.d, on at most half of the CPUs (JOBS may only lower that: the machine is shared). It returns 0 only when
# every object of the file exists; otherwise it prints what the first compilers said and names all that failed.
# A line has no trailing blank and its names have no blanks or quotes. The objects must not exist before the call.
parallel_compile() {
	_half=$(($(getconf _NPROCESSORS_ONLN) / 2))
	[ "$_half" -ge 1 ] || _half=1
	_jobs=${JOBS:-$_half}
	[ "$_jobs" -ge 1 ] && [ "$_jobs" -le "$_half" ] || _jobs=$_half
	_rc=0
	CC_FLAGS="$CC_FLAGS" xargs -P "$_jobs" -L 1 sh -c 'obj=$1; src=$2; shift 2
		clang $CC_FLAGS "$@" -MD -MF "$obj.d" -c "$src" -o "$obj" >"$obj.log" 2>&1 || { rm -f "$obj"; exit 1; }' \
		compile <"$1" || _rc=$?
	_failed=""
	_shown=0
	while read -r _obj _src _rest; do
		[ -s "$_obj" ] && continue
		_failed="$_failed $(basename "$_src")"
		[ "$_shown" -lt 5 ] && [ -s "$_obj.log" ] || continue
		head -20 "$_obj.log"
		_shown=$((_shown + 1))
	done <"$1"
	[ -z "$_failed" ] && [ "$_rc" = 0 ] && return 0
	echo "BUILD-FAIL parallel-compile: xargs rc=$_rc, not compiled:$_failed"
	return 1
}
# END_PARALLEL_COMPILE
