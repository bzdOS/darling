#!/bin/sh
# rebuild-stub-data-test.sh - the stub generator does not take a failed read for an empty image (fake overlay,
# fake llvm tools: no build, no real overlay).
# Usage: sh rebuild-stub-data-test.sh [build-freebsd directory to test, default: its own]
# 1. llvm-nm, llvm-otool and llvm-objdump failing on an image end the run, the file is named;
# 2. a framework built from its sources that is not in the overlay ends the run, the file is named: for the
#    injected image and for a wrapper that re-exports it;
# 3. with every input readable the same runs pass;
# 4. with one job and with six, finishing in another order, the output, the installed images and the work files are
#    the same, and an image sees what an earlier one of the list installed;
# 5. a failed link or compile of one job of several ends the run, the file is named, and nothing behind it in the list
#    is installed; of two failures the one that comes first in the list is reported;
# 6. no llvm tool reads a file twice in a run that installs nothing;
# 7. the runner of the tools (stub_data_rules.run_tool) answers what subprocess.run answers.
# Prints REBUILD-STUB-DATA-TEST pass|fail; exit 0 only on the green path.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
D="$(cd "${1:-$HERE}" && pwd)"
T=$(mktemp -d)
trap 'rm -rf "${T}"' EXIT INT TERM
# a small pool: the fakes do nothing worth sharing out, and the host is shared (--jobs of a case overrides)
JOBS=4
export JOBS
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

# START_JOBS_CASES
# Fakes that keep a little state: an image is a text of "ID name", "DEP command name" and "SYM segment section name"
# lines; the compiler copies its source and the linker writes the image its command line and objects describe.
mkdir -p "$T/jbin"
# the fakes are shell builtins alone where they can be: one process a call
cat > "$T/jbin/llvm-nm" <<'EOF'
#!/bin/sh
for f; do :; done
echo "nm $f" >> "$CALLS"
case "$f" in *"${FAIL_NM:-//}"*) echo "cannot read this file" >&2; exit 1 ;; esac
[ -f "$f" ] || exit 0
while read -r k a b c; do
	[ "$k" != SYM ] || echo "0000000000000000 ($a,$b) external $c"
done < "$f"
EOF
cat > "$T/jbin/llvm-otool" <<'EOF'
#!/bin/sh
for f; do :; done
echo "otool $f" >> "$CALLS"
while read -r k a b; do
	case "$k" in
	ID) printf 'Load command 0\n cmd LC_ID_DYLIB\n name %s (offset 24)\n current version 1.0.0\ncompatibility version 1.0.0\n' "$a" ;;
	DEP) printf 'Load command 1\n cmd %s\n name %s (offset 24)\n' "$a" "$b" ;;
	esac
done < "$f"
EOF
cat > "$T/jbin/llvm-objdump" <<'EOF'
#!/bin/sh
for f; do :; done
echo "objdump $f" >> "$CALLS"
EOF
cat > "$T/jbin/clang" <<'EOF'
#!/bin/sh
while [ $# -gt 0 ]; do
	case "$1" in
	-c) src=$2; shift ;;
	-o) out=$2; shift ;;
	esac
	shift
done
case "$src" in *"${FAIL_CC:-//}"*) echo "cannot compile $src" >&2; exit 1 ;; esac
while IFS= read -r line; do printf '%s\n' "$line"; done < "$src" > "$out"
EOF
cat > "$T/jbin/ld64.lld" <<'EOF'
#!/bin/sh
deps= objs=
while [ $# -gt 0 ]; do
	case "$1" in
	-o) out=$2; shift 2 ;;
	-install_name) id=$2; shift 2 ;;
	-needed_library) deps="$deps LC_LOAD_DYLIB:${2#"$OVJ"}"; shift 2 ;;
	-reexport_library) deps="$deps LC_REEXPORT_DYLIB:${2#"$OVJ"}"; shift 2 ;;
	-arch | -current_version | -compatibility_version | -syslibroot | -undefined) shift 2 ;;
	-platform_version) shift 4 ;;
	-dylib | -bind_at_load) shift ;;
	*) objs="$objs $1"; shift ;;
	esac
done
# the earlier an image is in the list, the later its link ends
case "$out" in *A) sleep 0.9 ;; *tdC_dylib) sleep 0.6 ;; *tdD_dylib) sleep 0.3 ;; esac
case "$out" in *"${FAIL_LD:-//}"*) echo "cannot link $out" >&2; exit 1 ;; esac
{
	echo "ID $id"
	for d in $deps; do echo "DEP ${d%%:*} ${d#*:}"; done
	g= s=
	for o in $objs; do
		while read -r k a rest; do
			case "$k" in
			.text) g=__TEXT s=__text ;;
			.section) g=${a%%,*}; s=${a#*,}; s=${s%%,*} ;;
			.globl) echo "SYM $g $s $a" ;;
			esac
		done < "$o"
	done
} > "$out"
EOF
chmod +x "$T/jbin"/*

A="$FW/TdA.framework/Versions/A/TdA"
B=usr/lib/tdB.dylib
LIST="$A $B usr/lib/tdC.dylib usr/lib/tdD.dylib usr/lib/tdE.dylib"
# fresh <dir>: the overlay of the cases. A and B export _tdShared as code and B loads A; every image has a name of its own
fresh() {
	rm -rf "$1"
	mkdir -p "$1/ov/usr/lib" "$1/ov/$(dirname "$A")"
	: > "$1/ov/usr/lib/libSystem.B.dylib"
	: > "$1/data"
	for i in $LIST; do
		n=$(basename "$i" .dylib)
		printf 'ID /%s\nSYM __TEXT __text _%s\n' "$i" "$n" > "$1/ov/$i"
		echo "_$n" >> "$1/data"
	done
	echo "SYM __TEXT __text _tdShared" >> "$1/ov/$A"
	printf 'SYM __TEXT __text _tdShared\nDEP LC_LOAD_DYLIB /%s\n' "$A" >> "$1/ov/$B"
	# E loads C: the run waits for C in the middle of the list, with D queued behind it
	echo 'DEP LC_LOAD_DYLIB /usr/lib/tdC.dylib' >> "$1/ov/usr/lib/tdE.dylib"
	echo _tdShared >> "$1/data"
}
# run <dir> <jobs> [image...]: a pass that installs; DIR/out has what it printed
run_jobs() {
	_d=$1 _j=$2
	shift 2
	PATH="$T/jbin:$PATH" OVJ="$_d/ov" CALLS="$_d/calls" \
		FAIL_LD="${FAIL_LD:-}" FAIL_NM="${FAIL_NM:-}" FAIL_CC="${FAIL_CC:-}" \
		python3 "$D/rebuild-stub-data.py" --overlay "$_d/ov" --work "$_d/work" --data-list "$_d/data" --jobs "$_j" "$@" \
		> "$_d/out" 2>&1
}
# sums <dir>: the images and the work files of a case by name and content
sums() { (cd "$1" && for f in $(find ov work -type f | sort); do printf '%s %s\n' "$f" "$(cksum < "$f")"; done); }

# shellcheck disable=SC2086
for j in 1 6; do
	fresh "$T/j$j"
	run_jobs "$T/j$j" $j --install $LIST || fail "--jobs $j: the run failed: $(cat "$T/j$j/out")"
	sums "$T/j$j" > "$T/j$j.sums"
	sed "s|$T/j$j|@|g" "$T/j$j/out" > "$T/j$j.out"
done
cmp -s "$T/j1.sums" "$T/j6.sums" || fail "one job and six write different files: $(diff "$T/j1.sums" "$T/j6.sums")"
cmp -s "$T/j1.out" "$T/j6.out" || fail "one job and six print differently: $(diff "$T/j1.out" "$T/j6.out")"
grep -q '^rebuild-stub-data: 5 images rebuilt$' "$T/j6.out" || fail "five images were to be rebuilt: $(cat "$T/j6.out")"
grep -q "^rebuilt $B: 0 functions, 1 data objects, 0 ObjC classes, 1 dropped" "$T/j6.out" ||
	fail "B does not see what A installed: $(cat "$T/j6.out")"

# red <label> <what the output has to say> <images that must be installed> <images that must be untouched>
red() {
	for w in "$2"; do grep -qF "$w" "$T/red/out" || fail "$1: no '$w' in: $(cat "$T/red/out")"; done
	for i in $3; do cmp -s "$T/red/ov/$i" "$T/pristine/ov/$i" && fail "$1: $i was not installed"; done
	for i in $4; do cmp -s "$T/red/ov/$i" "$T/pristine/ov/$i" || fail "$1: $i was installed behind the failure"; done
}
fresh "$T/pristine"
C=usr/lib/tdC.dylib
BEHIND="usr/lib/tdD.dylib usr/lib/tdE.dylib"
# shellcheck disable=SC2086
{
	fresh "$T/red"
	if FAIL_LD=tdC_dylib run_jobs "$T/red" 6 --install $LIST; then fail "a failed link: the run passed"; fi
	red "a failed link" "rebuild-stub-data: FAIL $C: not built" "$A $B" "$C $BEHIND"
	fresh "$T/red"
	if FAIL_LD=tdB_dylib FAIL_NM=tdD.dylib run_jobs "$T/red" 6 --install $LIST; then fail "two failures: the run passed"; fi
	red "two failures" "rebuild-stub-data: FAIL $B: not built" "$A" "$B $C $BEHIND"
	fresh "$T/red"
	if FAIL_NM=tdD.dylib run_jobs "$T/red" 6 --install $LIST; then fail "a failed read: the run passed"; fi
	red "a failed read" "llvm-nm failed on $T/red/ov/usr/lib/tdD.dylib" "$A $B $C" "$BEHIND"
}

# a behaviour source that does not compile is named
BIMG=usr/lib/IOKitExtras.dylib
BSRC=$(ls "$D/stub-frameworks/behaviors/${BIMG##*/}"/*.c | head -n 1)
fresh "$T/red"
printf 'ID /%s\n' "$BIMG" > "$T/red/ov/$BIMG"
if FAIL_CC="$BSRC" run_jobs "$T/red" 6 --install $LIST "$BIMG"; then fail "a failed compile: the run passed"; fi
grep -qF "rebuild-stub-data: FAIL $BSRC: not compiled" "$T/red/out" ||
	fail "a failed compile: the source is not named: $(cat "$T/red/out")"

fresh "$T/once"
printf 'ID /%s\n' "$BIMG" > "$T/once/ov/$BIMG"
# shellcheck disable=SC2086
run_jobs "$T/once" 6 $LIST "$BIMG" || fail "a run that installs nothing failed: $(cat "$T/once/out")"
[ -s "$T/once/calls" ] || fail "no llvm tool was seen to run"
twice=$(sort "$T/once/calls" | uniq -d)
[ -z "$twice" ] || fail "read twice in one run: $twice"
# END_JOBS_CASES

# START_READONLY_GATE_RC
# The read-only gates must not read a crashed tool's empty output as a green verdict: a PATH-shim llvm-nm
# exits 1 on one of several images and both gates go red naming it, at JOBS=1 and JOBS=6; rc=0 with no
# symbols (llvm-nm "no symbols") stays green.
RC="$T/rc"
mimg() { mkdir -p "$(dirname "$1")"; python3 -c "import sys;open(sys.argv[1],'wb').write(b'\xcf\xfa\xed\xfe'+b'\0'*28)" "$1"; }
rc_fresh() {
	rm -rf "$RC"
	mkdir -p "$RC/ov/usr/lib"
	for X in Alpha Beta Gamma; do
		W="$RC/ov/usr/lib/${X}Extras.dylib"
		mimg "$W"
		: > "$RC/ov/usr/lib/${X}Core.dylib"
		cat > "$W.lc" <<EOF
Load command 0
          cmd LC_REEXPORT_DYLIB
         name /usr/lib/${X}Core.dylib (offset 24)
      current version 1.0.0
compatibility version 1.0.0
EOF
	done
}
# rc_gates <jobs> <FAIL_nm> <outdir>: run nm-audit and check-data-as-code; echoes "nm=<rc> cdc=<rc>"
rc_gates() {
	_j="$1"; _fn="$2"; _o="$3"
	mkdir -p "$_o"
	_nm=0; _cdc=0
	JOBS="$_j" FAIL_nm="$_fn" PATH="$T/bin:$PATH" python3 "$D/nm-audit.py" "$RC/ov" >"$_o/nm.out" 2>&1 || _nm=$?
	JOBS="$_j" FAIL_nm="$_fn" PATH="$T/bin:$PATH" python3 "$D/check-data-as-code.py" --overlay "$RC/ov" --no-discover \
		--stub "$RC/ov/usr/lib/AlphaExtras.dylib" --stub "$RC/ov/usr/lib/BetaExtras.dylib" \
		--stub "$RC/ov/usr/lib/GammaExtras.dylib" >"$_o/cdc.out" 2>&1 || _cdc=$?
	echo "nm=$_nm cdc=$_cdc"
}
BETA="$RC/ov/usr/lib/BetaExtras.dylib"
for j in 1 6; do
	rc_fresh
	green=$(rc_gates "$j" "__none__" "$RC/h$j")
	[ "$green" = "nm=0 cdc=0" ] || fail "readonly gates JOBS=$j healthy not green ($green): $(cat "$RC/h$j/nm.out") $(cat "$RC/h$j/cdc.out")"
	red=$(rc_gates "$j" "$BETA" "$RC/f$j")
	[ "$red" = "nm=1 cdc=1" ] || fail "readonly gates JOBS=$j failed llvm-nm not red ($red): $(cat "$RC/f$j/nm.out") $(cat "$RC/f$j/cdc.out")"
	for o in nm cdc; do
		f="$RC/f$j/$o.out"
		grep -qF "llvm-nm failed on $BETA" "$f" || fail "JOBS=$j $o does not name the failed image: $(cat "$f")"
		grep -qF "(exit 1)" "$f" || fail "JOBS=$j $o message lacks the code: $(cat "$f")"
		grep -qF "cannot read this file" "$f" || fail "JOBS=$j $o message lacks the first stderr line: $(cat "$f")"
	done
done
# END_READONLY_GATE_RC

PYTHONPATH="$D" python3 - <<'EOF' || fail "run_tool does not answer as subprocess.run"
import subprocess
import stub_data_rules as R

# the exit code, both streams, a death by signal, and SIGPIPE left to its default in the child
for script in ("echo out; echo err >&2; exit 3", "kill -TERM $$", "yes | head -n 1"):
    a = R.run_tool(["sh", "-c", script])
    b = subprocess.run(["sh", "-c", script], capture_output=True, text=True)
    assert (a.returncode, a.stdout, a.stderr) == (b.returncode, b.stdout, b.stderr), (script, a, b)
try:
    R.run_tool(["no-such-tool-of-the-stub-pass"])
except FileNotFoundError:
    pass
else:
    raise AssertionError("a missing tool is not an error")
EOF

# START_SPAWN_TOOL_CASES
# The shared launcher carries env, cwd, a /dev/null stdin, replacement of undecodable output and a
# file as stdout/stderr: the calls submodule-sync.py and framework_rebuild_guard.py make. A launcher
# that ignored cwd/env, waited on inherited stdin, raised on bad bytes or dropped a file stream fails.
PYTHONPATH="$D" python3 - <<'EOF' || fail "spawn_tool launcher options do not match subprocess.run"
import os
import subprocess
import sys
import tempfile
import spawn_tool as S

run = S.run_tool
r = run(["sh", "-c", "printf '%s' \"$MY_VAR\""], env=dict(os.environ, MY_VAR="hello"))
assert r.returncode == 0 and r.stdout == "hello", ("env", r.returncode, r.stdout, r.stderr)

d = tempfile.mkdtemp()
r = run(["sh", "-c", "pwd"], cwd=d)
assert r.returncode == 0 and os.path.realpath(r.stdout.strip()) == os.path.realpath(d), ("cwd", r.stdout, d)

r = run(["cat"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
assert r.returncode == 0 and r.stdout == "", ("stdin", r.returncode, r.stdout)

r = run([sys.executable, "-c", "import sys; sys.stdout.buffer.write(bytes([97, 255, 98]))"],
       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
assert r.returncode == 0 and r.stdout.startswith("a") and r.stdout.rstrip().endswith("b") \
    and chr(0xFFFD) in r.stdout, ("replace", r.stdout)

lf_path = os.path.join(d, "guard.log")
with open(lf_path, "ab") as lf:
    r = run(["sh", "-c", "echo out; echo err >&2"], cwd=d, env=dict(os.environ, SRC=d),
            stdout=lf, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
assert r.returncode == 0, ("file rc", r.returncode)
body = open(lf_path, errors="replace").read()
assert "out" in body and "err" in body, ("file streams", body)

r = run(["sh", "-c", "echo secret >&2; echo keep"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
assert r.returncode == 0 and r.stdout == "keep\n" and r.stderr is None, ("devnull err", r.stdout, r.stderr)

# /dev/null is opened read-write: a python child that writes to a DEVNULL stdout or stderr exits 0
# as under subprocess; a read-only /dev/null dup'd onto a writable fd gives EBADF and rc 120. The
# sh echo case above cannot see it: the shell does not return the child's write error.
py = [sys.executable, "-c", "import sys; sys.stdout.write('out'); sys.stderr.write('err'); sys.stdout.flush(); sys.stderr.flush()"]
cases = ({"stdout": subprocess.DEVNULL, "stderr": subprocess.PIPE},
         {"stderr": subprocess.DEVNULL, "stdout": subprocess.PIPE})
for kw in cases:
    a = run(py, **kw)
    b = subprocess.run(py, **kw)
    assert a.returncode == b.returncode == 0, ("devnull writer", kw, a.returncode, b.returncode)

# CRLF and a lone CR decode to LF as under subprocess.run(text=True)
crlf = run(["sh", "-c", "printf 'a\\r\\nb\\r'"])
ref = subprocess.run(["sh", "-c", "printf 'a\\r\\nb\\r'"], capture_output=True, text=True)
assert crlf.returncode == 0 and crlf.stdout == ref.stdout == "a\nb\n", ("crlf", repr(crlf.stdout), repr(ref.stdout))
print("spawn_tool cases ok")
EOF
# END_SPAWN_TOOL_CASES

# START_SHARED_BEHAVIOR_GATE
# The class-duplicate gate exempts a wrapper class only when the wrapper includes its implementation from the
# reexport target's behaviour directory. A second @implementation in the wrapper, or an include from another
# behaviour directory, is red with the duplicated names.
SB="$T/shared"
mkdir -p "$T/sbin" "$SB/ov/usr/lib" \
	"$SB/ov/System/Library/Frameworks/AVFoundation.framework/Versions/A" \
	"$SB/src/build-freebsd/stub-frameworks/behaviors/AVFoundationExtras.dylib" \
	"$SB/src/build-freebsd/stub-frameworks/behaviors/AVFoundation" \
	"$SB/src/build-freebsd/stub-frameworks/behaviors/Other"
cat > "$T/sbin/llvm-nm" <<'EOF'
#!/bin/sh
for f; do :; done
if [ -f "$f.sym" ]; then cat "$f.sym"; fi
exit 0
EOF
cat > "$T/sbin/llvm-otool" <<'EOF'
#!/bin/sh
for f; do :; done
if [ -f "$f.lc" ]; then cat "$f.lc"; fi
exit 0
EOF
chmod +x "$T/sbin"/*
SYMS='0000000000000000 S _OBJC_CLASS_$_AVCaptureDevice
0000000000000000 S _OBJC_METACLASS_$_AVCaptureDevice'
: > "$SB/ov/usr/lib/AVFoundationExtras.dylib"
: > "$SB/ov/System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation"
printf '%s\n' "$SYMS" > "$SB/ov/usr/lib/AVFoundationExtras.dylib.sym"
printf '%s\n' "$SYMS" > "$SB/ov/System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation.sym"
printf 'Load command 0\n          cmd LC_REEXPORT_DYLIB\n         name /System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation (offset 24)\n' \
	> "$SB/ov/usr/lib/AVFoundationExtras.dylib.lc"
printf '@implementation AVCaptureDevice\n@end\n' > "$SB/src/build-freebsd/stub-frameworks/behaviors/AVFoundation/AVCaptureDevice.m"
cp "$SB/src/build-freebsd/stub-frameworks/behaviors/AVFoundation/AVCaptureDevice.m" \
	"$SB/src/build-freebsd/stub-frameworks/behaviors/Other/AVCaptureDevice.m"
shared_gate() {
	PATH="$T/sbin:$PATH" python3 "$D/nm-audit.py" "$SB/ov" "$SB/src" > "$SB/out" 2>&1
}
printf '#include "../AVFoundation/AVCaptureDevice.m"\n' \
	> "$SB/src/build-freebsd/stub-frameworks/behaviors/AVFoundationExtras.dylib/avfoundation-classes.m"
if shared_gate; then
	grep -qF "dup=0 kept=2" "$SB/out" || fail "shared behavior green lacks kept=2: $(cat "$SB/out")"
	grep -qF "included from behaviors/AVFoundation/ (one source)" "$SB/out" || fail "shared behavior green lacks the reason"
else
	fail "shared behavior include was not green: $(cat "$SB/out")"
fi
printf '@implementation AVCaptureDevice\n@end\n' \
	> "$SB/src/build-freebsd/stub-frameworks/behaviors/AVFoundationExtras.dylib/avfoundation-classes.m"
if shared_gate; then
	fail "wrapper's own @implementation was not red"
else
	grep -qF "dup: S _OBJC_CLASS_\$_AVCaptureDevice (wrapper) / S (target)" "$SB/out" || fail "red lacks the class name"
	grep -qF "TOTAL duplicates=2" "$SB/out" || fail "red lacks the total: $(cat "$SB/out")"
fi
printf '#include "../Other/AVCaptureDevice.m"\n' \
	> "$SB/src/build-freebsd/stub-frameworks/behaviors/AVFoundationExtras.dylib/avfoundation-classes.m"
if shared_gate; then
	fail "include from another behaviour directory was not red"
else
	grep -qF "TOTAL duplicates=2" "$SB/out" || fail "wrong-directory red lacks the total: $(cat "$SB/out")"
fi
# END_SHARED_BEHAVIOR_GATE

if [ "$bad" = 0 ]; then echo "REBUILD-STUB-DATA-TEST pass"; else echo "REBUILD-STUB-DATA-TEST fail"; exit 1; fi
