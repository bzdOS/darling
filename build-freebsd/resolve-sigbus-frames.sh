#!/bin/sh
# resolve-sigbus-frames.sh - resolve the guest fatal-stack frames of a
# chrome-sr run log against the overlay frameworks' symbol tables.
#
# usage: [DARLING_OVERLAY=<overlay>] resolve-sigbus-frames.sh <run.log> [overlay-root]
#
# Reads the "[darling-mldr] fatal stack" block and the per-frame vmmap cover
# lines the crash handler printed, then names each frame:
#   - a frame covered by a symbol-bearing overlay framework (AppKit,
#     Foundation, CoreFoundation) gets the nearest lower nm symbol + delta;
#   - a frame covered by a framework without a usable symbol table (the
#     Chrome testing framework keeps 3 exports) is framework+<off>;
#   - an uncovered frame is reported as UNCOVERED.
# Env: DARLING_OVERLAY - overlay root the vmmap paths are matched against
# (or pass the overlay root as the second argument).
set -eu

LOG=${1:?usage: resolve-sigbus-frames.sh <run.log> [overlay-root]}
OV=${2:-${DARLING_OVERLAY:?set DARLING_OVERLAY or pass overlay-root as argv2}}

T=$(mktemp -d /tmp/framesym.XXXXXX)
trap 'rm -rf "$T"' EXIT

AWK_NAMEME='
function h(s,  v,c,i){ s=tolower(s); v=0
	for (i=1;i<=length(s);i++){ c=index("0123456789abcdef",substr(s,i,1))-1
		if (c>=0) v=v*16+c }
	return v }
{ a=h($1); if (a<=rel && NF>=3 && $3!="" && $3!="prev") { s=substr($0, index($0,$3)); sa=a }
  else if (a>rel) { if (s!="") printf "%s+0x%x\n", s, rel-sa; else print "?"; exit } }
END { if (s!="") printf "%s+0x%x\n", s, rel-sa; else if (NR>0) print "?" }'

# 1. ordered unique fatal-stack frame addresses ("   at 0x..." lines).
awk '/fatal stack: signal=/ {f=1; next} f && /^.*   at 0x/ {print $3}' "$LOG" \
	| awk '!s[$0]++' > "$T/frames"

# 2. vmmap cover lines the crash handler printed for those frames.
grep -F 'vmmap:' "$LOG" | grep -F ' covers ' > "$T/covers" || : > "$T/covers"

n=0
while read -r addr; do
	n=$((n+1))
	cover=$(grep -F "vmmap: $addr covers" "$T/covers" | tail -1)
	if [ -z "$cover" ]; then
		# the handler does not print a cover line for every walked frame:
		# fall back to any printed region whose range contains the address.
		cover=$(awk 'function h(s,  v,c,i){ s=tolower(s); v=0
			for (i=1;i<=length(s);i++){ c=index("0123456789abcdef",substr(s,i,1))-1
				if (c>=0) v=v*16+c }
			return v }
		{ s=$0; sub(/.* covers 0x[0-9a-f]*: /,"",s); split(s, r, "[- ]")
			if (h(r[1]) <= a2 && a2 < h(r[2])) {print; exit} }' a2="$(( 0x${addr#0x} ))" "$T/covers")
	fi
	if [ -z "$cover" ]; then
		printf '%2d %s UNCOVERED\n' "$n" "$addr"
		continue
	fi
	lo=$(printf '%s' "$cover" | sed 's/.*: \([0-9a-f]*\)-.*/\1/')
	off=$(printf '%s' "$cover" | sed 's/.* off=//' | sed 's/^0x//')
	path=$(printf '%s' "$cover" | sed 's/.* [a-z-]\{3,\} \(.*\) off=.*/\1/')
	rel=$(( 0x${addr#0x} - 0x$lo + 0x$off ))
	case "$path" in
		anon)
			printf '%2d %s anon+0x%x\n' "$n" "$addr" "$rel"; continue ;;
	esac
	dylib=""
	case "$path" in
		*AppKit.framework/Versions/C/AppKit)      dylib="$OV/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" ;;
		*Foundation.framework/Versions/C/Foundation) dylib="$OV/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" ;;
		*CoreFoundation.framework/Versions/A/CoreFoundation) dylib="$OV/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" ;;
	esac
	if [ -n "$dylib" ] && [ -f "$dylib" ]; then
		nm -n "$dylib" 2>/dev/null | awk -v rel="$rel" "$AWK_NAMEME" > "$T/sym"
		sym=$(cat "$T/sym")
		if [ -n "$sym" ] && [ "$sym" != "?" ]; then
			printf '%2d %s %s+0x%x %s\n' "$n" "$addr" "$(basename "$path")" "$rel" "$sym"
		else
			printf '%2d %s %s+0x%x (no symbol <= off)\n' "$n" "$addr" "$(basename "$path")" "$rel"
		fi
	else
		printf '%2d %s %s+0x%x (framework without symbol table)\n' "$n" "$addr" "$(basename "$path")" "$rel"
	fi
done < "$T/frames"
