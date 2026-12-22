#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/narrow-build-kernel.sh
# PURPOSE: the one way the guest libsystem_kernel.dylib and libsystem_platform.dylib are built and installed.
# INTENT: the cmake targets as they are: ninja knows every object, generated wrapper and the link line, so
#         nothing is assembled by hand and nothing is relinked from a subset of the objects.
# DEPENDENCIES: guest-images.sh. Command of the kernel row in guest-image-list.txt: run it through
#         guest-images.sh --rebuild, which also records what was built.
# PUBLIC_API: narrow-build-kernel.sh   Env: DARLING_SRC_DIR, DARLING_OVERLAY, DARLING_BUILD_DIR.
# END_AI_HEADER
set -e
one="$(cd "$(dirname "$0")" && pwd -P)/guest-images.sh"
sh "$one" --build \
	src/external/xnu/darling/src/libsystem_kernel/libsystem_kernel.dylib usr/lib/system/libsystem_kernel.dylib 6
exec sh "$one" --build src/external/libplatform/libsystem_platform.dylib usr/lib/system/libsystem_platform.dylib 6
