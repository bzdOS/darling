#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/vulkan-bridge-test.sh
# PURPOSE: run the Vulkan bridge's host test through this system's Vulkan loader, and prove its red half.
# INTENT: the same darling_vulkan_icd.c is compiled as an ELF shared object here, with host-shim.c
#         answering elfcalls; smoke.c calls it directly and as the only ICD of the host loader.
#         Then one entry of the dispatch table is corrupted, and the same test has to fail.
# PUBLIC_API: vulkan-bridge-test.sh [--selftest]      --selftest: the corrupted table only
#   Prints VULKAN-BRIDGE pass|FAIL|skip ... (skip exits 0). It has no time limit of its own: the row of
#   selftests.txt has one, and runs again when the machine was starved.
# END_AI_HEADER
set -eu

HERE=$(cd "$(dirname "$0")" && pwd -P)
SRC="${DARLING_SRC_DIR:-$HERE/..}"
VULKAN="$SRC/src/native/vulkan"
ELFCALLS="$SRC/src/startup/mldr/elfcalls"
VK_XML="${VK_XML:-/usr/local/share/vulkan/registry/vk.xml}"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/vulkan-bridge-test.XXXXXX") || exit 1
trap 'rm -rf "$TMP"' EXIT

if [ ! -f "$VK_XML" ] || [ ! -d /usr/local/include/vulkan ] || [ ! -d /usr/local/include/vk_video ]; then
	echo "VULKAN-BRIDGE skip: no vk.xml or Vulkan headers (install vulkan-headers)"
	exit 0
fi
if ! command -v cc >/dev/null 2>&1 || [ ! -f /usr/local/lib/libvulkan.so ]; then
	echo "VULKAN-BRIDGE skip: no host compiler or Vulkan loader"
	exit 0
fi
driver=${DARLING_VULKAN_DRIVER:-libvulkan_lvp.so}
if [ ! -f "/usr/local/lib/$driver" ] && [ -z "${VK_DRIVER_FILES:-}${VK_ICD_FILENAMES:-}" ]; then
	echo "VULKAN-BRIDGE skip: no host Vulkan driver ($driver)"
	exit 0
fi

python3 "$VULKAN/gen-vulkan-bridge.py" "$VK_XML" >"$TMP/vk_bridge_gen.h"

build_host() { # source .c -> shared object path [generated-header directory]
	cc -shared -fPIC -O1 -Wall -Wextra -Werror -fvisibility=hidden \
		-I"$ELFCALLS" -I"${3:-$TMP}" -isystem /usr/local/include \
		"$1" "$VULKAN/host-shim.c" -lpthread -o "$2"
}

run_smoke() { # shared object path
	printf '{"file_format_version":"1.0.1","ICD":{"library_path":"%s","api_version":"1.4.0"}}\n' "$1" >"$TMP/icd.json"
	VK_DRIVER_FILES="$TMP/icd.json" nice -n 10 "$TMP/smoke" "$1"
}

cc -O1 -Wall -Wextra -Werror -isystem /usr/local/include "$VULKAN/smoke.c" \
	-L/usr/local/lib -lvulkan -o "$TMP/smoke"

red_half() {
	# one entry of the generated hidden-command table names a different command
	mkdir -p "$TMP/bad"
	sed 's/"vkCreateDebugUtilsMessengerEXT"/"vkSetDebugUtilsObjectTagEXT"/' "$TMP/vk_bridge_gen.h" >"$TMP/bad/vk_bridge_gen.h"
	cmp -s "$TMP/vk_bridge_gen.h" "$TMP/bad/vk_bridge_gen.h" && {
		echo "VULKAN-BRIDGE-SELFTEST FAIL: no table entry to corrupt"; return 1; }
	cp "$VULKAN/darling_vulkan_icd.c" "$TMP/bad/darling_vulkan_icd.c"
	build_host "$TMP/bad/darling_vulkan_icd.c" "$TMP/libbridge_bad.so" "$TMP/bad"
	if out=$(run_smoke "$TMP/libbridge_bad.so" 2>&1); then
		echo "VULKAN-BRIDGE-SELFTEST FAIL: the corrupted table still passed"
		printf '%s\n' "$out"
		return 1
	fi
	case "$out" in *"a hidden command is handed out"*) ;; *)
		echo "VULKAN-BRIDGE-SELFTEST FAIL: the corrupted table failed for another reason"
		printf '%s\n' "$out"; return 1 ;;
	esac
	echo "VULKAN-BRIDGE-SELFTEST pass corrupted-table=detected"
}
if [ "${1:-}" = --selftest ]; then
	red_half
	exit
fi

build_host "$VULKAN/darling_vulkan_icd.c" "$TMP/libbridge_host.so"
if out=$(run_smoke "$TMP/libbridge_host.so" 2>&1); then
	printf '%s\n' "$out"
	red_half || { echo "VULKAN-BRIDGE FAIL a corrupted table is not detected"; exit 1; }
	echo "VULKAN-BRIDGE pass host-driver=$driver"
	exit 0
fi
echo "VULKAN-BRIDGE FAIL host-driver=$driver"
printf '%s\n' "$out"
exit 1
