#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/build-dyld-only.sh
# PURPOSE: the one way usr/lib/dyld of the guest gets into the overlay.
# INTENT: --prebuilt: nothing is built, the installed file must be the one declared in guest-dyld.md5.
#         Without it: target system_loader of the cmake tree, installed like any guest image. No file is
#         copied over the dyld submodule: what is built is what the branch records.
# DEPENDENCIES: guest-images.sh, guest-dyld.md5. Command of the dyld row in guest-image-list.txt.
# PUBLIC_API: build-dyld-only.sh [--prebuilt]   Env: DARLING_SRC_DIR, DARLING_OVERLAY, DARLING_BUILD_DIR.
# END_AI_HEADER
set -e
HERE=$(cd "$(dirname "$0")" && pwd -P)

# START_PREBUILT_DYLD
if [ "${1:-}" = --prebuilt ]; then
	want=$(sed '/^#/d' "$HERE/guest-dyld.md5")
	got=$(md5 -q "${DARLING_OVERLAY:?set DARLING_OVERLAY}/usr/lib/dyld" 2>/dev/null) || got=missing
	[ "$got" = "$want" ] || {
		echo "BUILD-FAIL guest-images: usr/lib/dyld is $got, not the declared prebuilt $want (build-freebsd/guest-dyld.md5)"
		exit 1
	}
	exit 0
fi
# END_PREBUILT_DYLD

exec sh "$HERE/guest-images.sh" --build src/external/dyld/dyld usr/lib/dyld 7
