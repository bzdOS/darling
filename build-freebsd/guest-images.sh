#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/guest-images.sh
# PURPOSE: the guest images of guest-image-list.txt, the host loader mldr and the launcher launch-dynamic follow
#          their sources, or build and run say so. --rebuild and --check answer for framework-stage-list.txt too.
# INTENT: one build path per image (guest-image-list.txt), built as a whole cmake target, never relinked
#         from hand-picked objects. Staleness is content only (framework-rebuild-guard.sh); the record sits
#         in the overlay next to the images, so a copied overlay carries it. mldr is run from the build
#         directory: its image is build:<path>, its record sits there, and build-mldr-only.sh writes it.
# DEPENDENCIES: framework-rebuild-guard.sh, submodule-sync.py, guest-image-list.txt, guest-exports/, cmake, ninja,
#         python3, md5.
# PUBLIC_API: guest-images.sh --rebuild | --rebuild-guest | --check | --provenance | --ensure-launcher
#             guest-images.sh --build <target> <image> <filetype> | --covered <target> <image>
#             guest-images.sh --inputs <image> | --covered-deps <image> <dir> [list] | --record <image> <inputs>
#   --rebuild     sync the submodules, then build and install every image whose sources changed since its record:
#                 the rows of guest-image-list.txt, then those of framework-stage-list.txt
#   --rebuild-guest  --rebuild without the stage list, for a build that runs that list itself
#   --check       fail when an installed image of either list is not the recorded build of the sources in this
#                 tree; a stale launch-dynamic is built again first
#   --ensure-launcher  only that: build launch-dynamic again when it is stale
#   --provenance  one line per image: installed md5, fingerprint of the sources it was built from, state
#   --build       where the list commands end; it records nothing, --rebuild does
#   --covered     fail when ninja reads a source file that the row of <image> does not name
#   --inputs      fingerprint of the sources of <image>, which a build script takes before it compiles
#   --covered-deps  --covered for the objects in <dir>, from the compiler depfiles (*.o.d), against the row of
#                 <image> in [list] (default guest-image-list.txt)
#   --record      record <image> as built from the sources with the fingerprint <inputs>
#   A built image that lacks a name of guest-exports/<image>.txt is not installed.
#   Env: DARLING_SRC_DIR, DARLING_BUILD_DIR, DARLING_OVERLAY (not needed by the last three).
# END_AI_HEADER
set -e

mode="${1:---check}"
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd -P)}"
case "$mode" in --inputs|--record|--covered-deps) ;; *) : "${DARLING_OVERLAY:?set DARLING_OVERLAY}" ;; esac
OVERLAY="${DARLING_OVERLAY:-}"
BUILD="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR}"
export DARLING_SRC_DIR="$SRC" DARLING_OVERLAY="$OVERLAY" DARLING_BUILD_DIR="$BUILD"
LIST="$SRC/build-freebsd/guest-image-list.txt"
RECORD="$OVERLAY/usr/lib/guest-build-md5.txt"
BUILD_RECORD="$BUILD/guest-build-md5.txt"

guard() {
	OVERLAY="$OVERLAY" BUILD="$BUILD" FRAMEWORK_LIST="$LIST" FRAMEWORK_MD5="$RECORD" \
		FRAMEWORK_BUILD_MD5="$BUILD_RECORD" FRAMEWORK_LOG="${_GLOG:-$BUILD/guest-rebuild.log}" \
		sh "$SRC/build-freebsd/framework-rebuild-guard.sh" "$@"
}

fail() { echo "BUILD-FAIL guest-images: $*"; exit 1; }

# START_ENSURE_LAUNCHER
# Contract: the launcher of every guest run is the build of this tree's source before anything starts it. Its build
# takes seconds, so a stale one is built here instead of failing the check like a guest image; a source that does not
# compile is a failure.
LAUNCHER=build:./launch-dynamic
ensure_launcher() {
	# a list without the row belongs to a tree without this launcher; test-guest-images.py holds that the list of
	# this tree has it
	grep -q "^$LAUNCHER " "$LIST" || return 0
	mkdir -p "$BUILD"
	# one log for each user: a run of another user must still be able to write its own
	_out=$(_GLOG="$BUILD/launcher-rebuild.$(id -u).log"; guard --rebuild "$LAUNCHER" 2>&1) ||
		{ printf '%s\n' "$_out"; fail "launch-dynamic is not built from this tree"; }
	printf '%s\n' "$_out" | sed '/^FRAMEWORK-REBUILD keep /d'
}
# END_ENSURE_LAUNCHER

# START_STAGE_IMAGES
# Contract: one command rebuilds and checks every image a change of the tree can make stale, the staged ones too.
stage_images() {
	# a tree without the stage list has no staged images
	[ -f "$SRC/build-freebsd/framework-stage-list.txt" ] || return 0
	OVERLAY="$OVERLAY" BUILD="$BUILD" sh "$SRC/build-freebsd/framework-rebuild-guard.sh" "$1"
}
# END_STAGE_IMAGES

# START_SYSTEM_VERSION
# Contract: SystemVersion.plist of the guest names the system its kernel layer answers sysctl with.
system_version() {
	# a tree without the script has no such file; system-version-plist-test.sh holds that this tree calls it
	[ -f "$SRC/build-freebsd/system-version-plist.sh" ] || return 0
	sh "$SRC/build-freebsd/system-version-plist.sh" "$1"
}
# END_SYSTEM_VERSION

# START_CONFIGURE
# Contract: $BUILD is a cmake tree of $SRC, configured as below, that links the guest with ld64. A tree of
# other sources or other options would build and record an image that has nothing to do with this one.
configure() {
	[ -x "$SRC/build-host-tools/ld64/x86_64-apple-darwin20-ld" ] ||
		fail "no ld64 under $SRC/build-host-tools: cmake would take another linker"
	[ -x "$SRC/build-host-tools/build-mig" ] ||
		fail "no build-mig under $SRC/build-host-tools: cmake would leave out the rule for the Mach stubs"
	_cache="$BUILD/CMakeCache.txt"
	if [ -f "$_cache" ]; then
		_home=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$_cache")
		[ "$(cd "$_home" 2>/dev/null && pwd -P)" = "$(cd "$SRC" && pwd -P)" ] ||
			fail "$BUILD is configured for '$_home', not for $SRC"
		_i386=$(sed -n 's/^TARGET_i386:BOOL=//p' "$_cache")
		if [ "$_i386" = ON ]; then
			fail "$BUILD cache builds the unused i386 slice (TARGET_i386=ON); reconfigure in place with: cmake -G Ninja -S '$SRC' -B '$BUILD' -DCOMPONENTS=system -DCMAKE_BUILD_TYPE= -DDARLING_OVERLAY='$OVERLAY' -DTARGET_i386=OFF  (or wipe $BUILD), then rebuild; refusing to build two slices silently"
		fi
	fi
	if [ ! -f "$BUILD/build.ninja" ] || ! grep -q '^CMAKE_BUILD_TYPE:[^=]*=$' "$_cache" ||
		! grep -q '^COMPONENTS:[^=]*=system$' "$_cache"; then
		cmake -G Ninja -S "$SRC" -B "$BUILD" -DCOMPONENTS=system -DCMAKE_BUILD_TYPE= -DDARLING_OVERLAY="$OVERLAY"
	fi
}
# END_CONFIGURE

# START_SOURCES_COVERED
# Contract: every file of $SRC that the build of image $3 read is under a source of its row. A source the
# row does not name would never make the image stale. What was read comes from ninja ($1=ninja, $2 the
# target) or from the compiler depfiles of a make tree ($1=depfiles, $2 its directory). $4 is the list of the row.
# A host tool of the list that wrote a part of the image counts as its submodules.
covered() {
	python3 - "$SRC" "$BUILD" "${4:-$LIST}" "$1" "$2" "$3" <<'PY'
import os
import shlex
import subprocess
import sys

src, bd, listfile, how, what, image = sys.argv[1:]
src, bd = os.path.realpath(src), os.path.realpath(bd)


def ninja(*args):
    return subprocess.run(["ninja", "-C", bd, "-t", *args], check=True, capture_output=True,
                          text=True, errors="replace").stdout


def read_by_ninja(target):
    inputs = {shlex.split(line)[0] if line.startswith("'") else line for line in ninja("inputs", target).splitlines()}
    read, mine = set(inputs), False
    for line in ninja("deps").splitlines():
        if line and not line.startswith(" "):
            mine = line.split(":", 1)[0] in inputs
        elif mine and line.strip():
            read.add(line.strip())
    return read


def read_by_depfiles(top):
    """<object>.d lies next to each object the compiler made; relative names are from the top."""
    read, objects = set(), 0
    for where, _, entries in os.walk(top):
        for obj in (os.path.join(where, e) for e in entries if e.endswith(".o")):
            objects += 1
            if not os.path.isfile(obj + ".d"):
                sys.exit("BUILD-FAIL guest-images: %s has no depfile, what it read is unknown" % obj)
            with open(obj + ".d", errors="replace") as f:
                words = shlex.split(f.read().replace("\\\n", " "))
            read.update(os.path.join(top, w) for w in words if not w.endswith(":"))
    if not objects:
        sys.exit("BUILD-FAIL guest-images: no object under %s, what the build read is unknown" % top)
    return read


rows = [line.split("|", 2) for line in open(listfile) if not line.startswith("#") and line.count("|") >= 2]
names = next((srcs.split() for images, srcs, _ in rows if image in images.split()), None)
if names is None:
    sys.exit("BUILD-FAIL guest-images: no row for %s" % image)
# host tools of the list, by path: the submodules they are built from
tools = {image[len("src:"):]: [s for s in srcs.split() if s.startswith("submodule:")]
         for images, srcs, _ in rows for image in images.split() if image.startswith("src:")}
prefixes, files = [], set()
for name in names:
    if name.startswith("submodule:"):
        prefixes.append("src/external/%s/" % name[len("submodule:"):])
    elif name.endswith("/"):
        prefixes.append(name)
    else:
        files.add(name)

if how == "ninja":
    read, reader = read_by_ninja(what), what
else:
    read, reader = read_by_depfiles(os.path.realpath(what)), "the compile of " + os.path.basename(image)

missing = {}
for path in read:
    real = os.path.realpath(os.path.join(bd, path))
    if not os.path.isfile(real) or real.startswith(bd + os.sep) or not real.startswith(src + os.sep):
        continue
    rel = real[len(src) + 1:]
    for name in tools.get(rel, ()):
        if name not in names:
            missing.setdefault(name, rel)
    # build-host-tools: compiler-side tools of the host, not sources of the branch
    if rel.startswith("build-host-tools/") or rel in files or rel.startswith(tuple(prefixes)):
        continue
    parts = rel.split("/")
    depth = 3 if parts[:2] == ["src", "external"] else 2 if parts[0] == "src" else 1
    missing.setdefault("/".join(parts[:depth]), rel)
for root, example in sorted(missing.items()):
    print("BUILD-FAIL guest-images: %s reads %s, the row of %s names no source for it (%s)"
          % (reader, example, image, root))
sys.exit(1 if missing else 0)
PY
}
# END_SOURCES_COVERED

# START_MACHO_TYPE
# Contract: every slice of $1 has Mach-O filetype $2 (6 dylib, 7 dynamic linker); the guest loader
# rejects anything else, and it must not reach the overlay.
macho_type() {
	python3 - "$1" "$2" <<'PY'
import struct
import sys

path, want = sys.argv[1], int(sys.argv[2])
with open(path, "rb") as f:
    data = f.read()
offsets = [0]
if data[:4] == b"\xca\xfe\xba\xbe":
    offsets = [struct.unpack_from(">I", data, 16 + 20 * i)[0] for i in range(struct.unpack_from(">I", data, 4)[0])]
got = sorted({struct.unpack_from("<I", data, off + 12)[0] for off in offsets})
if got != [want]:
    sys.exit("BUILD-FAIL guest-images: %s has Mach-O filetype %s, wanted %d" % (path, got, want))
PY
}
# END_MACHO_TYPE

# START_SINGLE_SLICE
# Contract: the FreeBSD guest runs the x86_64 slice only; an image still carrying
# i386 (the old TARGET_i386=ON build) must not reach the overlay, nothing executes it.
single_slice() {
	python3 - "$1" "$2" <<'PY'
import struct
import sys

path, image = sys.argv[1], sys.argv[2]
with open(path, "rb") as f:
    data = f.read()
slices = 1
if data[:4] == b"\xca\xfe\xba\xbe":
    slices = struct.unpack_from(">I", data, 4)[0]
if slices != 1:
    sys.exit("BUILD-FAIL guest-images: %s has %d Mach-O slices; the FreeBSD guest builds the x86_64 slice only, reconfigure the tree with -DTARGET_i386=OFF and rebuild" % (image, slices))
PY
}
# END_SINGLE_SLICE

# START_LOCK_IMPORTS
# Contract: the library of the locks does not ask the dynamic loader for a symbol, change page protection or
# write through stdio. dyld, stdio and signal handlers take these locks, so such a call from inside one waits
# for a lock its thread holds.
lock_imports() {
	[ "$2" = usr/lib/system/libsystem_platform.dylib ] || return 0
	python3 - "$1" <<'PY'
import re
import sys

forbidden = (rb"dladdr|dlopen|dlsym|mprotect|__stdinp|__stdoutp|__stderrp|printf|fprintf|vprintf|vfprintf|"
             rb"puts|fputs|putchar|putc|fputc|fwrite|fflush|fopen|fclose")
with open(sys.argv[1], "rb") as f:
    # a 32-bit slice names some of them with a suffix, as in fputs$UNIX2003
    names = sorted(set(re.findall(rb"\0_(" + forbidden + rb")(?:\$\w+)?(?=\0)", f.read())))
if names:
    sys.exit("BUILD-FAIL guest-images: %s calls %s, a lock must not" % (sys.argv[1], b" ".join(names).decode()))
PY
}
# END_LOCK_IMPORTS

# START_LAZY_BIND
# Contract: the images whose code runs in a signal handler carry no lazy bind table. The first call of an
# imported function runs dyld_stub_binder on the handler's stack and can overflow it (signal 11);
# -Wl,-bind_at_load empties the table.
lazy_bind_empty() {
	case "$2" in usr/lib/system/libsystem_pthread.dylib|usr/lib/system/libsystem_platform.dylib) ;; *) return 0 ;; esac
	_out=$(llvm-objdump --macho --lazy-bind "$1" 2>&1) || fail "llvm-objdump --macho --lazy-bind failed on $2"
	_rows=$(printf "%s\n" "$_out" | grep -cE "^__DATA " || true)
	[ "$_rows" -eq 0 ] || fail "$2 has $_rows lazy bind entries; a signal handler may reach dyld_stub_binder"
}
# END_LAZY_BIND
# START_EXPORTS_COVERED
# Contract: an image with a name list (guest-exports/<image>.txt) exports every name of it in the x86_64
# slice. A stand-in or a partial build must not reach the overlay: a missing name shows only in a running guest.
exports_covered() {
	_list="$SRC/build-freebsd/guest-exports/${2##*/}.txt"
	[ -f "$_list" ] || return 0
	python3 - "$1" "$_list" "$2" <<'PY'
import struct
import sys

path, listfile, image = sys.argv[1:]
with open(path, "rb") as f:
    data = f.read()
offsets = [0]
if data[:4] == b"\xca\xfe\xba\xbe":
    offsets = [struct.unpack_from(">I", data, 16 + 20 * i)[0] for i in range(struct.unpack_from(">I", data, 4)[0])]
got = set()
for off in offsets:
    magic, cputype, _, _, ncmds = struct.unpack_from("<IIIII", data, off)
    if magic != 0xfeedfacf or cputype != 0x01000007:
        continue
    pos = off + 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", data, pos)
        if cmd == 2:  # LC_SYMTAB
            symoff, nsyms, stroff = struct.unpack_from("<III", data, pos + 8)
            for n in range(nsyms):
                strx, kind = struct.unpack_from("<IB", data, off + symoff + 16 * n)
                # defined and external; no debug entry, not private
                if not kind & 0xe0 and kind & 0x11 == 0x01 and kind & 0x0e:
                    start = off + stroff + strx
                    got.add(data[start:data.index(b"\0", start)].decode("ascii", "replace"))
        pos += size
with open(listfile) as f:
    want = {line.strip() for line in f if line.strip() and not line.startswith("#")}
missing = sorted(want - got)
extra = sorted(got - want)
print("GUEST-IMAGE exports %s listed=%d missing=%d unlisted=%d %s"
      % (image, len(want), len(missing), len(extra), " ".join(extra)))
if missing:
    sys.exit("BUILD-FAIL guest-images: %s lacks %d names of %s: %s"
             % (image, len(missing), listfile.rsplit("/build-freebsd/", 1)[-1], " ".join(missing)))
PY
}
# END_EXPORTS_COVERED

# START_INSTALL_IMAGE
# Contract: the overlay gets the image by rename, so nobody reads half a file; the replaced one stays as .prev.
install_image() {
	if cmp -s "$1" "$2"; then echo "GUEST-IMAGE same ${2##*/}"; return 0; fi
	_new=$(mktemp "$2.XXXXXX")
	cp "$1" "$_new"
	chmod 755 "$_new"
	[ ! -f "$2" ] || ln -f "$2" "$2.prev"
	mv -f "$_new" "$2"
}
# END_INSTALL_IMAGE

# START_PROVENANCE
# Contract: never fails; a run log names the bytes it ran and the sources they were built from. A guest line
# gives the reason as its state, the host line says state=current or state=stale reason=<reason>.
provenance() {
	_checked=$(guard --check 2>&1) || :
	while IFS='|' read -r images _ cmd; do
		case "$images" in ''|'#'*) continue ;; esac
		case "$cmd" in *--prebuilt*) _from=prebuilt ;; *) _from=tree ;; esac
		for rel in $images; do
			_n=${rel##*/}
			_kind=guest _path="$OVERLAY/$rel" _rec="$RECORD"
			case "$rel" in
			build:*) _kind=host _path="$BUILD/${rel#build:}" _rec="$BUILD_RECORD" ;;
			src:*) _kind=host _path="$SRC/${rel#src:}" _rec="$BUILD_RECORD" ;;
			esac
			_state=$(printf '%s\n' "$_checked" |
				sed -n "s/^FRAMEWORK-CHK ok framework=$_n .*/current/p; s/^STAGECHK FAIL framework=$_n .*reason=//p")
			_in=$(awk -v k="$rel" '$1 == k { print $3; exit }' "$_rec" 2>/dev/null) || _in=
			_md5=$(md5 -q "$_path" 2>/dev/null) || _md5=MISSING
			_state=${_state:-unknown}
			[ "$_kind" = guest ] || [ "$_state" = current ] || _state="stale reason=$_state"
			echo "PROVENANCE $_kind image=$_n md5=$_md5 inputs=${_in:-none} from=$_from state=$_state"
		done
	done <"$LIST"
}
# END_PROVENANCE

case "$mode" in
--rebuild|--rebuild-guest)
	mkdir -p "$BUILD"
	# the sources are named by commit and series: the trees ninja reads must be exactly that
	python3 "$SRC/build-freebsd/submodule-sync.py" ||
		fail "submodules are not the recorded commits plus patches/series"
	rc=0
	guard --rebuild || rc=$?
	# the record travels with the overlay: whoever copies the images must be able to read it
	[ ! -f "$RECORD" ] || chmod 644 "$RECORD" 2>/dev/null || :
	[ "$mode" = --rebuild-guest ] || stage_images --rebuild || rc=1
	system_version --write || rc=1
	exit "$rc" ;;
--check)
	ensure_launcher
	rc=0
	guard --check || {
		echo "STAGECHK FAIL guest images are not the build of this tree: run build-freebsd/guest-images.sh --rebuild"
		rc=1
	}
	stage_images --check || {
		echo "STAGECHK FAIL staged images are not the build of this tree: run build-freebsd/guest-images.sh --rebuild"
		rc=1
	}
	system_version --check || {
		echo "STAGECHK FAIL SystemVersion.plist is not of this tree: run build-freebsd/guest-images.sh --rebuild"
		rc=1
	}
	exit "$rc" ;;
--ensure-launcher) ensure_launcher ;;
--provenance) provenance ;;
--covered) covered ninja "$2" "$3" ;;
--covered-deps) covered depfiles "$3" "$2" "${4:-}" ;;
--inputs) guard --inputs "$2" ;;
--record) guard --record "$2" "$3" ;;
--build)
	configure
	# ninja does not know that the linker is an input: an output older than the linker is linked again
	[ ! "$SRC/build-host-tools/ld64/x86_64-apple-darwin20-ld" -nt "$BUILD/$2" ] || rm -f "$BUILD/$2"
	ninja -C "$BUILD" "$2"
	[ -s "$BUILD/$2" ] || fail "ninja made no $2"
	covered ninja "$2" "$3"
	macho_type "$BUILD/$2" "$4"
	single_slice "$BUILD/$2" "$3"
	lock_imports "$BUILD/$2" "$3"
	lazy_bind_empty "$BUILD/$2" "$3"
	exports_covered "$BUILD/$2" "$3"
	install_image "$BUILD/$2" "$OVERLAY/$3" ;;
*) echo "usage: guest-images.sh --rebuild|--rebuild-guest|--check|--provenance|--ensure-launcher|--build <target> <image> <filetype>|--covered <target> <image>"
	echo "       guest-images.sh --inputs <image>|--covered-deps <image> <dir> [list]|--record <image> <inputs>"; exit 2 ;;
esac
