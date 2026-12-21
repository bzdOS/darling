#!/bin/sh
# stale-overlay-check.sh - refuse a launch when the guest root's supplement images
# are not the ones the build overlay holds.
#
# usage: stale-overlay-check.sh [RELPATH...]
#   default RELPATH: usr/lib/suppl.dylib usr/lib/cg-supl.dylib
# Env: DARLING_OVERLAY (build/install overlay, required);
#      STAGED_OVERLAY (guest root, default /tmp/darling-local-overlay)
#
# One STALE-OVERLAY line per path; exit 1 when a path is missing on either side,
# or its md5, its UUID or its install name differs between overlay and guest root.
# Why: a rebuilt supplement once lost a re-export the framework imports through
# (SystemConfigurationExtras) and the Chrome framework's dlopen died before any
# measurable code; a canon on a stale guest root spends a whole run and its
# counters prove nothing. The check is content, not just name: the two files'
# install names are crossed (suppl.dylib calls itself /usr/lib/supl.dylib,
# cg-supl.dylib calls itself /usr/lib/suppl.dylib), so the install name is
# printed and compared too.

set -u
OD="${DARLING_OVERLAY:?DARLING_OVERLAY is required}"
SO="${STAGED_OVERLAY:-/tmp/darling-local-overlay}"
[ "$#" -gt 0 ] || set -- usr/lib/suppl.dylib usr/lib/cg-supl.dylib

md5_of() { md5 -q "$1" 2>/dev/null || md5sum "$1" 2>/dev/null | awk '{print $1}'; }

# START_STALE_OVERLAY_CHECK
# contract:
#   in:  OD, SO and the RELPATH list (supplement images present in both roots)
#   out: one "STALE-OVERLAY ok ..." or "STALE-OVERLAY <path> ..." line per path,
#        exit 0 only when every path matches in md5, uuid and install name
#   why: a stale or mixed supplement pair is invisible in the run summary and
#        kills the framework at dlopen, before the counters can mean anything
rc=0
for r in "$@"; do
	o_md5=$(md5_of "$OD/$r"); s_md5=$(md5_of "$SO/$r")
	o_uuid=$(llvm-otool -l "$OD/$r" 2>/dev/null | awk '/uuid/ {print $2; exit}')
	s_uuid=$(llvm-otool -l "$SO/$r" 2>/dev/null | awk '/uuid/ {print $2; exit}')
	o_id=$(llvm-otool -D "$OD/$r" 2>/dev/null | tail -1)
	s_id=$(llvm-otool -D "$SO/$r" 2>/dev/null | tail -1)
	if [ -z "$o_md5" ] || [ -z "$s_md5" ] || [ "$o_md5" != "$s_md5" ] ||
	   [ "$o_uuid" != "$s_uuid" ] || [ "$o_id" != "$s_id" ]; then
		echo "STALE-OVERLAY $r overlay=$o_md5/$o_uuid/$o_id staged=$s_md5/$s_uuid/$s_id"
		rc=1
	else
		echo "STALE-OVERLAY ok $r md5=$o_md5 uuid=$o_uuid install=$o_id"
	fi
done
# END_STALE_OVERLAY_CHECK
exit $rc
