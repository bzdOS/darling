#!/bin/sh
# census-tools-rc-test.sh - the read-only census/import tools must not read a failed llvm tool as
# an empty name list. A PATH-shim llvm-nm exits 1 on one image (stderr "cannot read this file");
# the healthy runs stay green and the failed runs go red naming the image, the code and the first
# stderr line. Also covers the isolated-mode sibling import and the importlib load rebuild-stub-data
# uses. No build, no real overlay, no guest.
# Usage: sh census-tools-rc-test.sh [build-freebsd directory to test, default: its own]
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
D="$(cd "${1:-$HERE}" && pwd)"
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT INT TERM
bad=0
fail() { echo "census-tools-rc-test: $1" >&2; bad=1; }

mkdir -p "$T/bin" "$T/ov/usr/lib"
for t in nm objdump; do
	cat > "$T/bin/llvm-$t" <<EOF
#!/bin/sh
for f; do :; done
case "\$f" in "\${FAIL_$t:-none}") echo "cannot read this file" >&2; exit 1 ;; esac
EOF
done
# the import-data gate parses a bind table: one flat non-CFISA bind makes its llvm-nm export scan run
cat >> "$T/bin/llvm-objdump" <<'EOF'
case "$*" in *"--bind"*) echo "__DATA __data 0x0000000000001000 pointer 0 flat-namespace _myFlatSym" ;; esac
EOF
printf '#!/bin/sh\nexit 0\n' > "$T/bin/clang"
chmod +x "$T/bin"/*
PATH="$T/bin:$PATH"

OV="$T/ov"
FAILIMG="$OV/usr/lib/FakeCore.dylib"
python3 - "$OV/usr/lib/darling-extras.dylib" "$FAILIMG" <<'PY'
import sys
for p in sys.argv[1:]:
    with open(p, "wb") as f:
        f.write(b"\xcf\xfa\xed\xfe" + b"\0" * 4092)
PY

# data-shadow-census: a healthy census is green; a failed llvm-nm on one provider is red and names it
if out=$(python3 "$D/data-shadow-census.py" census --overlay "$OV" 2>&1); then
	:
else
	fail "census healthy run failed: $out"
fi
if out=$(FAIL_nm="$FAILIMG" python3 "$D/data-shadow-census.py" census --overlay "$OV" 2>&1); then
	fail "census read a failed llvm-nm as an empty name list (rc=0): $out"
else
	echo "$out" | grep -qF "llvm-nm failed on $FAILIMG" || fail "census red run does not name the image: $out"
	echo "$out" | grep -qF "(exit 1)" || fail "census red run does not name the code: $out"
	echo "$out" | grep -qF "cannot read this file" || fail "census red run does not carry stderr: $out"
fi

# check-import-data: healthy both verdicts pass; a failed llvm-nm is red naming the image
if out=$(python3 "$D/check-import-data.py" --overlay "$OV" 2>&1); then
	echo "$out" | grep -qF "IMPORT-DATA-VERDICT pass" || fail "import-data healthy run lacks the pass verdict: $out"
	echo "$out" | grep -qF "OVERLAY-IMAGES-VERDICT pass" || fail "import-data overlay run lacks the pass verdict: $out"
else
	fail "import-data healthy run failed: $out"
fi
if out=$(FAIL_nm="$FAILIMG" python3 "$D/check-import-data.py" --overlay "$OV" 2>&1); then
	fail "import-data read a failed llvm-nm as an empty export set (rc=0): $out"
else
	echo "$out" | grep -qF "llvm-nm failed on $FAILIMG" || fail "import-data red run does not name the image: $out"
	echo "$out" | grep -qF "(exit 1)" || fail "import-data red run does not name the code: $out"
	echo "$out" | grep -qF "cannot read this file" || fail "import-data red run does not carry stderr: $out"
fi

# isolated mode: the sibling import works with the script directory absent from the initial sys.path
if out=$(python3 -I "$D/data-shadow-census.py" census --overlay "$OV" 2>&1); then
	:
else
	fail "data-shadow-census under python3 -I failed: $out"
fi

# importlib load the way rebuild-stub-data.py loads data-shadow-census.py
if ! python3 - "$D" <<'PY'
import importlib.util, os, sys
d = sys.argv[1]
p = os.path.join(d, "data-shadow-census.py")
sp = importlib.util.spec_from_file_location("dsc", p)
m = importlib.util.module_from_spec(sp)
sp.loader.exec_module(m)
assert hasattr(m, "chrome_imports") and hasattr(m, "run")
PY
then
	fail "importlib load of data-shadow-census.py failed"
fi

if [ "$bad" = 0 ]; then
	echo "CENSUS-TOOLS-RC-TEST pass"
else
	echo "CENSUS-TOOLS-RC-TEST fail"
	exit 1
fi
