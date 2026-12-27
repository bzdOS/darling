#!/bin/sh
# gate-memory-test.sh - gate-memory.sh on a made-up tree, without a guest. Every field is changed once, has to be named in
# the miss, and is put back; the hit after it shows that the miss came from that change and from nothing else.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/gate-memory-test.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT; trap 'exit 1' INT TERM
bad=0; n=0
B=$T/build; O=$T/overlay; R=$T/root; L=$T/libexec; S=$T/src

gm() { # VERB [LOG] with the variables of $V
	env -i PATH="$PATH" HOME="$T" DARLING_SRC_DIR="$S" DARLING_BUILD_DIR="$B" DARLING_OVERLAY="$O" \
		DARLING_INSTALLED_LIBEXEC="$L" STAGED_OVERLAY="$R" STAGE_GATE_KEEPONE=1 $V sh "$HERE/gate-memory.sh" "$@"
}
want() { # NAME RC PREFIX VERB...
	_n=$1 _r=$2 _p=$3; shift 3; n=$((n+1)); _o=$(gm "$@" 2>&1); _c=$?
	case "$_c:$_o" in "$_r:$_p"*) ;; *) bad=$((bad+1)); echo "FAIL $_n: rc=$_c '$_o', expected rc=$_r '$_p'" ;; esac
}
back() { want "$1: put back" 0 "GATE-MEMORY hit " check; }
G() { git -C "$S" -c user.name=t -c user.email=t@example.invalid "$@" >/dev/null 2>&1; }

V=
mkdir -p "$B/dserver/mldr-real" "$B/stub-data" "$O/usr/lib" "$R/usr/lib" "$L" "$S"
echo mldr > "$B/dserver/mldr-real/mldr"; echo launcher > "$B/launch-dynamic"; echo server > "$L/darlingserver"
echo one > "$O/usr/lib/a.dylib"; echo two > "$O/usr/lib/b.dylib"; ln -s a.dylib "$O/usr/lib/c.dylib"
cp "$O/usr/lib/a.dylib" "$R/usr/lib/"; echo "$O/usr/lib/a.dylib" > "$B/stub-data/images.txt"
echo x > "$S/f"; G init; G add f; G commit -m one || { echo "FAIL no made-up tree"; exit 1; }
printf 'STAGECHK ok\nGATE-ENDED rc=0\n' > "$T/log"; printf 'STAGECHK FAIL x\nGATE-ENDED rc=1\n' > "$T/log.red"; echo 'STAGECHK ok' > "$T/log.cut"

want "no record" 1 "GATE-MEMORY miss no-record" check
want "green" 0 "GATE-MEMORY recorded" green "$T/log"
want "same key" 0 "GATE-MEMORY hit green=" check

echo y > "$S/f"; want "dirty tree" 1 "GATE-MEMORY miss tree dirty" check
G commit -am two; want "another tree" 1 "GATE-MEMORY miss tree" check; G reset --hard HEAD~1; back "another tree"
echo TWO > "$O/usr/lib/b.dylib"; want "another image" 1 "GATE-MEMORY miss overlay" check; echo two > "$O/usr/lib/b.dylib"; back "another image"
ln -sf b.dylib "$O/usr/lib/c.dylib"; want "another link" 1 "GATE-MEMORY miss overlay" check; ln -sf a.dylib "$O/usr/lib/c.dylib"; back "another link"
echo SERVER > "$L/darlingserver"; want "another server" 1 "GATE-MEMORY miss installed" check; echo server > "$L/darlingserver"; back "another server"
echo MLDR > "$B/dserver/mldr-real/mldr"; want "another mldr" 1 "GATE-MEMORY miss mldr" check; echo mldr > "$B/dserver/mldr-real/mldr"; back "another mldr"
mv "$B/launch-dynamic" "$T/ld"; want "no launcher" 1 "GATE-MEMORY miss launcher unreadable" check; mv "$T/ld" "$B/launch-dynamic"; back "no launcher"
echo ONE > "$R/usr/lib/a.dylib"; want "another staged image" 1 "GATE-MEMORY miss staged usr/lib/a.dylib" check; echo one > "$R/usr/lib/a.dylib"; back "another staged image"
V=STAGE_GATE_WINDOW_RUN=0; want "a variable more" 1 "GATE-MEMORY miss STAGE_GATE_WINDOW_RUN" check; V=; back "a variable more"
V=GATE_FRESH=1; want "fresh asked" 1 "GATE-MEMORY miss fresh-asked" check; V=; back "fresh asked"

cp "$B/gate-green" "$T/rec"
sed 's/^boot .*/boot { sec = 1, usec = 1 }/' "$T/rec" > "$B/gate-green"; want "another boot" 1 "GATE-MEMORY miss boot" check
sed '$d' "$T/rec" > "$B/gate-green"; want "record cut" 1 "GATE-MEMORY miss record-cut" check
sed "s/^end .*/end $(($(date +%s) - 21601))/" "$T/rec" > "$B/gate-green"; want "old record" 1 "GATE-MEMORY miss age" check
sed "s/^end .*/end $(($(date +%s) + 600))/" "$T/rec" > "$B/gate-green"; want "record of the future" 1 "GATE-MEMORY miss age" check
{ sed '$d' "$T/rec"; echo "STAGE_GATE_GONE 1"; tail -n 1 "$T/rec"; } > "$B/gate-green"; want "a variable less" 1 "GATE-MEMORY miss STAGE_GATE_GONE" check
cp "$T/rec" "$B/gate-green"; back "record"

want "red gate" 1 "GATE-MEMORY not recorded: the gate did not end green" green "$T/log.red"; want "red gate forgets" 1 "GATE-MEMORY miss no-record" check
want "gate without an end" 1 "GATE-MEMORY not recorded: the gate did not end green" green "$T/log.cut"
want "before" 1 "GATE-MEMORY miss no-record" check; echo ONE > "$O/usr/lib/b.dylib"
want "moved under the gate" 1 "GATE-MEMORY not recorded: the key moved" green "$T/log"; echo two > "$O/usr/lib/b.dylib"
want "green again" 0 "GATE-MEMORY recorded" green "$T/log"; back "green again"
want "red" 0 "" red; want "red forgets" 1 "GATE-MEMORY miss no-record" check

[ "$bad" = 0 ] && echo "GATE-MEMORY-TEST pass cases=$n" || { echo "GATE-MEMORY-TEST fail bad=$bad cases=$n"; exit 1; }
