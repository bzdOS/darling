#!/bin/sh
# rebuild-stub-data-test.sh - the stub generator does not take a failed read for an empty image (fake overlay,
# fake llvm tools: no build, no real overlay).
# Usage: sh rebuild-stub-data-test.sh [build-freebsd directory to test, default: its own]
# 1. llvm-nm, llvm-otool and llvm-objdump failing on an image end the run, the file is named;
# 2. a framework built from its sources that is not in the overlay ends the run, the file is named: for the
#    injected image and for a wrapper that re-exports it;
# 3. with every input readable the same runs pass.
# Prints REBUILD-STUB-DATA-TEST pass|fail; exit 0 only on the green path.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
D="$(cd "${1:-$HERE}" && pwd)"
T=$(mktemp -d)
trap 'rm -rf "${T}"' EXIT INT TERM
bad=0
fail() { echo "rebuild-stub-data-test: $1" >&2; bad=1; }

# a fake tool fails on the file named by its variable; llvm-otool prints <file>.lc as the load commands
mkdir -p "$T/bin"
for t in nm otool objdump; do
	cat > "$T/bin/llvm-$t" <<EOF
#!/bin/sh
for f; do :; done
case "\$f" in "\${FAIL_$t:-none}") echo "cannot read this file" >&2; exit 1 ;; esac
EOF
done
echo 'if [ -f "$f.lc" ]; then cat "$f.lc"; fi' >> "$T/bin/llvm-otool"
printf '#!/bin/sh\nexit 0\n' > "$T/bin/clang"
cp "$T/bin/clang" "$T/bin/ld64.lld"
chmod +x "$T/bin"/*
PATH="$T/bin:$PATH"

OV="$T/overlay"
FW=System/Library/Frameworks
img() { mkdir -p "$OV/$(dirname "$1")"; printf '\317\372\355\376' > "$OV/$1"; }
# lc <image> <command> <name>: one load command of a fake image
lc() {
	printf 'Load command 0\n          cmd %s\n         name %s (offset 24)\n      current version 1.0.0\ncompatibility version 1.0.0\n' \
		"$2" "$3" >> "$OV/$1.lc"
}
PLAIN="$FW/Cocoa.framework/Versions/A/Cocoa"
INJECTED=usr/lib/darling-extras.dylib
WRAPPER=usr/lib/IOSurfaceExtras.dylib
REAL="$FW/IOSurface.framework/Versions/A/IOSurface"
img usr/lib/libSystem.B.dylib
img "$PLAIN"
img "$INJECTED"; lc "$INJECTED" LC_ID_DYLIB "/$INJECTED"
img "$WRAPPER"; lc "$WRAPPER" LC_ID_DYLIB "/$WRAPPER"; lc "$WRAPPER" LC_REEXPORT_DYLIB "/$REAL"
for n in IOSurface CoreVideo QuartzCore; do img "$FW/$n.framework/Versions/A/$n"; done

gen() { python3 "$D/rebuild-stub-data.py" --overlay "$OV" --work "$T/work" "$@" 2>&1; }
# refused <label> <file that must be named> <image>
refused() {
	if out=$(gen "$3"); then fail "$1: the run passed: $out"; return; fi
	case "$out" in *"$2"*) ;; *) fail "$1: the file is not named: $out" ;; esac
}

for i in "$PLAIN" "$INJECTED" "$WRAPPER"; do
	out=$(gen "$i") || fail "every input readable, $i: $out"
done
FAIL_nm="$OV/$PLAIN"; export FAIL_nm
refused "llvm-nm fails" "llvm-nm failed on $OV/$PLAIN" "$PLAIN"
unset FAIL_nm
FAIL_otool="$OV/$PLAIN"; export FAIL_otool
refused "llvm-otool fails" "llvm-otool failed on $OV/$PLAIN" "$PLAIN"
unset FAIL_otool
FAIL_objdump="$OV/usr/lib/libSystem.B.dylib"; export FAIL_objdump
refused "llvm-objdump fails" "llvm-objdump failed on $OV/usr/lib/libSystem.B.dylib" "$PLAIN"
unset FAIL_objdump

rm "$OV/$REAL"
refused "framework missing, injected image" "$OV/$REAL is not in the overlay" "$INJECTED"
refused "framework missing, wrapper" "$OV/$REAL is not in the overlay" "$WRAPPER"
out=$(gen "$PLAIN") || fail "an image that leaves no name to the framework needs it: $out"

if [ "$bad" = 0 ]; then echo "REBUILD-STUB-DATA-TEST pass"; else echo "REBUILD-STUB-DATA-TEST fail"; exit 1; fi
