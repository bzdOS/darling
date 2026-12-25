#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/build-vulkan-bridge.sh
# PURPOSE: build and install the guest Vulkan ICD that forwards calls to this host's Vulkan driver.
# INTENT: the guest and host share one address space and one x86_64 calling convention, so the ICD hands
#         the host driver's entry points to the guest loader unchanged. Only the hidden callback-bearing
#         extensions and commands are answered here, from a table generated out of vk.xml.
# DEPENDENCIES: src/native/vulkan/, src/startup/mldr/elfcalls/elfcalls.h, vk.xml and vulkan-headers
#         on this host, a flat SDK, and libSystem.B.dylib in DARLING_OVERLAY.
# PUBLIC_API: build-vulkan-bridge.sh
#   Env: DARLING_SRC_DIR, DARLING_BUILD_DIR, DARLING_OVERLAY; optional DARLING_SDK_FLAT, VK_XML, VK_INC.
#   All intermediate files stay under $DARLING_BUILD_DIR/vulkan-bridge/.
# END_AI_HEADER
set -eu

SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd -P)}"
BUILD="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR}/vulkan-bridge"
OVERLAY="${DARLING_OVERLAY:?set DARLING_OVERLAY}"
VK_XML="${VK_XML:-/usr/local/share/vulkan/registry/vk.xml}"
VK_INC="${VK_INC:-/usr/local/include}"

if [ ! -f "$VK_XML" ] || [ ! -d "$VK_INC/vulkan" ] || [ ! -d "$VK_INC/vk_video" ]; then
	echo "build-vulkan-bridge: install the vulkan-headers package (vk.xml and the vulkan/vk_video headers)" >&2
	exit 2
fi

SDK_FLAT="${DARLING_SDK_FLAT:-}"
if [ -z "$SDK_FLAT" ]; then
	for cand in "$DARLING_BUILD_DIR/gui/sdk-flat" "$DARLING_BUILD_DIR/real-macho/sdk-flat" \
	            "$DARLING_BUILD_DIR/bundle-principal-class-test/sdk-flat"; do
		[ -d "$cand/usr/include" ] && { SDK_FLAT="$cand"; break; }
	done
fi
if [ ! -d "${SDK_FLAT:-}/usr/include" ]; then
	echo "build-vulkan-bridge: no flat SDK; set DARLING_SDK_FLAT to a directory with usr/include" >&2
	exit 2
fi
if [ ! -f "$OVERLAY/usr/lib/libSystem.B.dylib" ]; then
	echo "build-vulkan-bridge: no libSystem.B.dylib in DARLING_OVERLAY" >&2
	exit 2
fi

mkdir -p "$BUILD/obj" "$BUILD/include" "$BUILD/syslib/usr/lib/system"
ln -sfn "$VK_INC/vulkan" "$BUILD/include/vulkan"
ln -sfn "$VK_INC/vk_video" "$BUILD/include/vk_video"
# libSystem.B.dylib re-exports usr/lib/system/*: stage that closure here so ld64 resolves it
# even when DARLING_OVERLAY holds only a link to libSystem.B.dylib.
libsystem=$(realpath "$OVERLAY/usr/lib/libSystem.B.dylib")
libdir=$(dirname "$libsystem")
[ -d "$libdir/system" ] || {
	echo "build-vulkan-bridge: no usr/lib/system beside libSystem.B.dylib" >&2
	exit 2
}
cp "$libsystem" "$BUILD/syslib/usr/lib/libSystem.B.dylib"
(cd "$libdir/system" && find . -maxdepth 1 -type f -name '*.dylib' | pax -rw "$BUILD/syslib/usr/lib/system")

python3 "$SRC/src/native/vulkan/gen-vulkan-bridge.py" "$VK_XML" >"$BUILD/vk_bridge_gen.h"

clang -target x86_64-apple-macos10.10 -nostdinc -O2 -Wall -Wextra -Werror -fvisibility=hidden \
	-isystem "$SDK_FLAT/usr/include" -isystem "$BUILD/include" \
	-idirafter "$SRC/tests/vendor/fakesdk" \
	-I"$SRC/src/startup/mldr/elfcalls" -I"$BUILD" \
	-c "$SRC/src/native/vulkan/darling_vulkan_icd.c" -o "$BUILD/obj/darling_vulkan_icd.o"

ld64.lld -arch x86_64 -platform_version macos 11.0 11.0 -syslibroot "$BUILD/syslib" -Z -dylib \
	-install_name /usr/local/lib/darling/libdarling_vulkan_icd.dylib \
	-o "$BUILD/libdarling_vulkan_icd.dylib" "$BUILD/obj/darling_vulkan_icd.o" \
	"$BUILD/syslib/usr/lib/libSystem.B.dylib"

got=$(llvm-nm -gU "$BUILD/libdarling_vulkan_icd.dylib" | awk 'NF >= 3 { print $3 }' | sed 's/^_//' | sort)
want=$(printf '%s\n' vk_icdGetInstanceProcAddr vk_icdGetPhysicalDeviceProcAddr \
	vk_icdNegotiateLoaderICDInterfaceVersion | sort)
if [ "$got" != "$want" ]; then
	echo "build-vulkan-bridge: ICD exports disagree with darling_vulkan_icd.c" >&2
	echo "wanted: $(printf '%s' "$want" | tr '\n' ' ')" >&2
	echo "got:    $(printf '%s' "$got" | tr '\n' ' ')" >&2
	exit 1
fi

mkdir -p "$OVERLAY/usr/local/lib/darling" "$OVERLAY/usr/local/share/vulkan/icd.d"
install -m 755 "$BUILD/libdarling_vulkan_icd.dylib" "$OVERLAY/usr/local/lib/darling/libdarling_vulkan_icd.dylib"
install -m 644 "$SRC/src/native/vulkan/darling_vulkan_icd.json" \
	"$OVERLAY/usr/local/share/vulkan/icd.d/darling_vulkan_icd.json"

echo "VULKAN-BRIDGE-BUILD pass exports=3 image=$OVERLAY/usr/local/lib/darling/libdarling_vulkan_icd.dylib"
