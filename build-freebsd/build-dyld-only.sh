#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/build-dyld-only.sh
# PURPOSE: the one way usr/lib/dyld of the guest gets into the overlay.
# INTENT: --prebuilt: nothing is built, the installed file must be the one declared in guest-dyld.md5 and the
#         RPC generator of the tree the one in guest-dyld.rpc: the binary carries its wrappers.
#         Without it: target system_loader of the cmake tree, installed like any guest image. No file is
#         copied over the dyld submodule: what is built is what the branch records.
# DEPENDENCIES: guest-images.sh, guest-dyld.md5, guest-dyld.rpc. Command of the dyld row in guest-image-list.txt.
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
	# a server of other RPC rules is not known to answer the wrappers inside the binary until someone checks
	rpc=$(md5 -q "$HERE/../src/external/darlingserver/scripts/generate-rpc-wrappers.py") || rpc=missing
	[ "$rpc" = "$(sed '/^#/d' "$HERE/guest-dyld.rpc")" ] || {
		echo "BUILD-FAIL guest-images: the prebuilt dyld was not checked against the RPC generator $rpc (build-freebsd/guest-dyld.rpc)"
		exit 1
	}
	exit 0
fi
# END_PREBUILT_DYLD

exec sh "$HERE/guest-images.sh" --build src/external/dyld/dyld usr/lib/dyld 7
