#!/bin/sh
# system-version-plist.sh - SystemVersion.plist of the guest, made from the numbers its kernel layer is built with.
# sysctl kern.osproductversion and kern.osversion answer with EMULATED_OSPRODUCTVERSION and EMULATED_OSVERSION; sw_vers,
# CoreFoundation and Foundation read the file. Both have to name one system, so the file is not written by hand: the
# keys come from src/frameworks/CoreServices/SystemVersion.plist, the versions in it from the kernel layer.
# Usage: system-version-plist.sh --write | --check
#   --write  puts the file into $DARLING_OVERLAY/System/Library/CoreServices
#   --check  exit 1 when the file there is missing or is not what --write would put
# Env: DARLING_OVERLAY, DARLING_SRC_DIR (default: the tree of this script).
set -u
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd -P)}"
OVERLAY="${DARLING_OVERLAY:?set DARLING_OVERLAY}"
NUMBERS="$SRC/src/external/xnu/darling/src/libsystem_kernel/emulation/CMakeLists.txt"
KEYS="$SRC/src/frameworks/CoreServices/SystemVersion.plist"
DIR="$OVERLAY/System/Library/CoreServices"
FILE="$DIR/SystemVersion.plist"

fail() { echo "SYSTEM-VERSION FAIL $*"; exit 1; }

number() { # <macro>
	_v=$(sed -n "s/^[[:space:]]*-D$1=\"\\([0-9A-Za-z.]*\\)\"[[:space:]]*\$/\\1/p" "$NUMBERS")
	case "$_v" in ''|*[!0-9A-Za-z.]*) return 1 ;; esac
	echo "$_v"
}

value() { # <key> <file>
	awk -v key="<key>$1</key>" 'index($0, key) { getline; gsub(/.*<string>|<\/string>.*/, ""); print; exit }' "$2" 2>/dev/null
}

[ -r "$NUMBERS" ] || fail "unreadable: $NUMBERS"
[ -r "$KEYS" ] || fail "unreadable: $KEYS"
version=$(number EMULATED_OSPRODUCTVERSION) || fail "no single EMULATED_OSPRODUCTVERSION in $NUMBERS"
build=$(number EMULATED_OSVERSION) || fail "no single EMULATED_OSVERSION in $NUMBERS"

text=$(awk -v version="$version" -v build="$build" '
	/<key>/ { key = $0; gsub(/.*<key>|<\/key>.*/, "", key) }
	/<string>/ {
		new = key == "ProductBuildVersion" ? build : key == "ProductVersion" || key == "ProductUserVisibleVersion" ? version : ""
		if (new != "") { sub(/<string>.*<\/string>/, "<string>" new "</string>"); set++ }
	}
	{ print }
	END { exit set != 3 }' "$KEYS") || fail "ProductBuildVersion, ProductVersion and ProductUserVisibleVersion are not all in $KEYS"

case "${1:-}" in
--write)
	mkdir -p "$DIR" || fail "cannot make $DIR"
	if [ -f "$FILE" ] && [ "$(cat "$FILE")" = "$text" ]; then
		echo "SYSTEM-VERSION keep $version $build"
		exit 0
	fi
	tmp=$(mktemp "$DIR/.SystemVersion.XXXXXX") || fail "cannot write in $DIR"
	if printf '%s\n' "$text" >"$tmp" && chmod 644 "$tmp" && mv -f "$tmp" "$FILE"; then
		echo "SYSTEM-VERSION wrote $version $build"
	else
		rm -f "$tmp"
		fail "cannot write $FILE"
	fi ;;
--check)
	[ -f "$FILE" ] || fail "missing: $FILE, the kernel layer says $version $build"
	[ "$(cat "$FILE")" = "$text" ] ||
		fail "$FILE says $(value ProductVersion "$FILE") $(value ProductBuildVersion "$FILE"), the kernel layer $version $build"
	echo "SYSTEM-VERSION ok $version $build" ;;
*) echo "usage: system-version-plist.sh --write|--check"; exit 2 ;;
esac
