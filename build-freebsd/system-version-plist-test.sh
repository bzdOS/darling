#!/bin/sh
# system-version-plist-test.sh - system-version-plist.sh on a tree of three files: what it writes, what it refuses.
# Prints one line, SYSTEM-VERSION-PLIST-TEST pass|FAIL ...; exit 0 on pass.
set -u
HERE=$(cd "$(dirname "$0")" && pwd -P)
T=$(mktemp -d "${TMPDIR:-/tmp}/system-version.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT INT TERM HUP
export DARLING_SRC_DIR="$T/src" DARLING_OVERLAY="$T/overlay"
NUMBERS="$T/src/src/external/xnu/darling/src/libsystem_kernel/emulation/CMakeLists.txt"
KEYS="$T/src/src/frameworks/CoreServices/SystemVersion.plist"
FILE="$T/overlay/System/Library/CoreServices/SystemVersion.plist"
failed= n=0

fresh() { # <version> <build>
	rm -rf "$T/src" "$T/overlay"
	mkdir -p "${NUMBERS%/*}" "${KEYS%/*}" "$T/overlay"
	printf 'add_definitions(\n\t-DEMULATED_OSVERSION="%s"\n\t-DEMULATED_OSPRODUCTVERSION="%s"\n)\n' "$2" "$1" >"$NUMBERS"
	cp "$HERE/../src/frameworks/CoreServices/SystemVersion.plist" "$KEYS"
}
expect() { # <name> <mode> <exit code> <text the output must hold>
	n=$((n + 1)); out=$(sh "$HERE/system-version-plist.sh" "$2" 2>&1); rc=$?
	case "$rc:$out" in "$3:"*"$4"*) ;; *) failed="$failed $1(rc=$rc $out)" ;; esac
}
holds() { # <name> <key> <value>
	n=$((n + 1))
	[ "$(grep -A1 "<key>$2</key>" "$FILE" | sed -n 's/.*<string>\(.*\)<\/string>.*/\1/p')" = "$3" ] || failed="$failed $1"
}

fresh 12.6.1 21G217
expect missing --check 1 "missing: "
expect write --write 0 "wrote 12.6.1 21G217"
holds version ProductVersion 12.6.1
holds visible ProductUserVisibleVersion 12.6.1
holds build ProductBuildVersion 21G217
holds name ProductName macOS
expect check --check 0 "ok 12.6.1 21G217"
expect again --write 0 "keep 12.6.1 21G217"
sed 's/12\.6\.1/12.7.0/' "$NUMBERS" >"$T/n" && cp "$T/n" "$NUMBERS"
expect other-numbers --check 1 "says 12.6.1 21G217, the kernel layer 12.7.0 21G217"
expect write-over --write 0 "wrote 12.7.0"
expect check-over --check 0 "ok 12.7.0"
fresh 12.6.1 21G217; sed '/OSPRODUCTVERSION/d' "$NUMBERS" >"$T/n" && cp "$T/n" "$NUMBERS"
expect no-version --write 1 "no single EMULATED_OSPRODUCTVERSION"
fresh 12.6.1 21G217; echo '	-DEMULATED_OSVERSION="22A1"' >>"$NUMBERS"
expect two-builds --write 1 "no single EMULATED_OSVERSION"
fresh 12.6.1 21G217; sed 's/ProductUserVisibleVersion/Other/' "$KEYS" >"$T/k" && cp "$T/k" "$KEYS"
expect no-key --write 1 "are not all in"
n=$((n + 1)); [ ! -e "$FILE" ] || failed="$failed file-of-a-refusal"
# the build of the guest has to call it both ways
for mode in --write --check; do
	n=$((n + 1)); grep -q "^[[:space:]]*system_version $mode" "$HERE/guest-images.sh" || failed="$failed guest-images.sh-without$mode"
done

if [ -z "$failed" ]; then echo "SYSTEM-VERSION-PLIST-TEST pass cases=$n"; exit 0; fi
echo "SYSTEM-VERSION-PLIST-TEST FAIL$failed"
exit 1
