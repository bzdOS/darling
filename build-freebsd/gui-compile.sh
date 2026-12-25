# START_AI_HEADER
# MODULE: build-freebsd/gui-compile.sh
# PURPOSE: the compiler flags and the compile step of the Cocotron GUI stack, for build-gui.sh and build-appkit.sh.
# INTENT: sourced, not run. The caller sets SRC, COCOTRON, SDK_FLAT and BUILD first.
# DEPENDENCIES: clang, python3, xargs.
# PUBLIC_API: CLANG_BASE, SDK_SYSTEM_INCLUDES, SDK_INCLUDES, compile_list, compile_component
# END_AI_HEADER

# START_GUI_COMPILE_FLAGS
# Include order matters: SDK_SYSTEM_INCLUDES, then the component's own paths, then SDK_INCLUDES.
# The SDK system headers come first so that <objc/objc.h> is the SDK copy, not the host's bare stub in
# /usr/local/include/objc. The fakesdk fallback comes last: its stub CoreGraphics headers would otherwise win
# over cocotron's real ones ("unknown type name 'CGRect'").
CLANG_BASE="-target x86_64-apple-macos10.10 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1"
CLANG_BASE="${CLANG_BASE} -fblocks -fconstant-cfstrings -fobjc-runtime=macosx-10.10"
CLANG_BASE="${CLANG_BASE} -DOBJC_OLD_DISPATCH_PROTOTYPES=1 -DDARLING"
SDK_SYSTEM_INCLUDES="-I${SDK_FLAT}/usr/include"
SDK_INCLUDES="-I${SRC}/tests/vendor/fakesdk"
SDK_INCLUDES="${SDK_INCLUDES} -I${SDK_FLAT}/corefoundation-headers"
SDK_INCLUDES="${SDK_INCLUDES} -I${COCOTRON}/../foundation/include -I${COCOTRON}/../foundation/include/Foundation"
# -F: the flat headers include each other as <CoreFoundation/CFBase.h>; only a framework path resolves that form.
SDK_INCLUDES="${SDK_INCLUDES} -F${SDK_FLAT}/Frameworks"
# END_GUI_COMPILE_FLAGS

# START_EXTRACT_SOURCES
# Contract: print the files of `set(<variable> ...)` in a CMakeLists.txt, comments dropped, each file once
# (AppKit_sources names NSTreeNode.m twice; two objects of one file are duplicate symbols at link time).
extract_sources() {
	python3 - "$2" "$1" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
varname = sys.argv[2]
m = re.search(r"set\(" + re.escape(varname) + r"\n(.*?)\n\)", txt, re.S)
if not m:
	sys.exit("FATAL: could not find set(%s ...) in %s" % (varname, sys.argv[1]))
seen = set()
for line in m.group(1).splitlines():
	f = line.split("#")[0].strip()
	if f and f not in seen:
		seen.add(f)
		print(f)
PYEOF
}
# END_EXTRACT_SOURCES

# START_COMPILE_LIST
# Contract: compile_list DIR OBJ_DIR LIST FLAGS - compile DIR/<name> for every name in the file LIST into
# OBJ_DIR/<name with / as _>.o, one clang per processor (JOBS may only lower that). Every file that does not compile
# is named; the status is non-zero when any did not.
compile_list() {
	_n=$(getconf _NPROCESSORS_ONLN)
	case "${JOBS:-}" in ''|*[!0-9]*|0) ;; *) [ "$JOBS" -ge "$_n" ] || _n=$JOBS ;; esac
	CC_FLAGS="$4" COMP_DIR="$1" OBJ_DIR="$2" \
		xargs -P "$_n" -n 1 sh -c '
			clang ${CC_FLAGS} -c "${COMP_DIR}/$1" -o "${OBJ_DIR}/$(echo "$1" | tr / _).o" || { echo "FAILED $1" >&2; exit 1; }
		' compile < "$3"
}
# END_COMPILE_LIST

# START_COMPILE_COMPONENT
# Contract: compile_component NAME DIR SOURCES_VARIABLE FLAGS - compile every source of a component, one clang
# per processor, and print the objects in the order of its CMakeLists.txt. Every file that does not compile is
# named, then the script stops: nothing is linked from a partial build.
compile_component() {
	comp_name="$1"
	comp_dir="$2"
	obj_dir="${BUILD}/${comp_name}-build"
	mkdir -p "${obj_dir}"
	extract_sources "$3" "${comp_dir}/CMakeLists.txt" > "${obj_dir}/sources.txt" || exit 1
	if [ ! -s "${obj_dir}/sources.txt" ]; then
		echo "FATAL: $3 is empty in ${comp_dir}/CMakeLists.txt" >&2
		exit 1
	fi
	compile_list "${comp_dir}" "${obj_dir}" "${obj_dir}/sources.txt" \
		"${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} $4 ${SDK_INCLUDES} -w -O0" >&2 ||
		{ echo "FATAL: ${comp_name} does not compile" >&2; exit 1; }
	sed -e 's|/|_|g' -e "s|^|${obj_dir}/|" -e 's|$|.o|' "${obj_dir}/sources.txt" | tr '\n' ' '
}
# END_COMPILE_COMPONENT
