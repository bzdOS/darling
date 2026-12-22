#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/narrow-build-kernel.sh
# PURPOSE: the one way the guest libsystem_kernel.dylib is built and installed.
# INTENT: the cmake target as it is: ninja knows every object, generated wrapper and the link line, so
#         nothing is assembled by hand and nothing is relinked from a subset of the objects.
# DEPENDENCIES: guest-images.sh. Command of the kernel row in guest-image-list.txt: run it through
#         guest-images.sh --rebuild, which also records what was built.
# PUBLIC_API: narrow-build-kernel.sh   Env: DARLING_SRC_DIR, DARLING_OVERLAY, DARLING_BUILD_DIR.
# END_AI_HEADER
exec sh "$(cd "$(dirname "$0")" && pwd -P)/guest-images.sh" --build \
	src/external/xnu/darling/src/libsystem_kernel/libsystem_kernel.dylib usr/lib/system/libsystem_kernel.dylib 6
