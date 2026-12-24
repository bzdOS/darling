#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/build-mig.sh
# PURPOSE: the Mach interface generator, migcom and its wrapper build-mig, built from the bootstrap_cmds of this
#          tree (commit plus patches/series).
# INTENT: the guest images and duct-tape carry the stubs it writes, both ends of the same messages. One generator
#         for both, rebuilt like any other image: guest-image-list.txt names it and runs this script when a source
#         changed. A generator built by hand from another tree does not follow a patch of this one.
#         Compiled here and not by cmake: the tree of bootstrap_cmds has links into an SDK that is not there.
# DEPENDENCIES: clang, bison, flex, awk, bash (runs the wrapper), guest-images.sh --covered-deps, mig-includes/.
# PUBLIC_API: build-mig.sh; installs build-host-tools/migcom/migcom and build-host-tools/build-mig of the tree.
#   Env: DARLING_SRC_DIR, DARLING_BUILD_DIR.
# END_AI_HEADER
set -e
SRC="${DARLING_SRC_DIR:?set DARLING_SRC_DIR}"
B="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR}"
BOOT="$SRC/src/external/bootstrap_cmds"
MIG="$BOOT/migcom.tproj"
XNU="$SRC/src/external/darlingserver/duct-tape/xnu"
INC="$SRC/build-freebsd/mig-includes"
OUT="$SRC/build-host-tools"
# The caller must not choose the tools: the server is built under sudo, whose PATH puts another clang first, and the
# guest images without it. Other bytes from the second of them make every image look stale.
PATH=/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin
export PATH

# START_MIG_BUILD
# Contract: built from nothing in a directory of its own, so the two builds that need the generator may run at once.
# Each object leaves its depfile, and guest-images.sh fails on a file that no source of the row covers.
mkdir -p "$B/host-tools"
W=$(mktemp -d "$B/host-tools/migcom.XXXXXX")
trap 'rm -rf "$W"' EXIT
cd "$W"
# migcom only needs these types to parse the headers of duct-tape
mkdir i386 arm
cat >i386/_types.h <<'EOFH'
#pragma once
/* the part of <i386/_types.h> that migcom needs, on the host */
#include <stdint.h>
typedef unsigned int      __darwin_natural_t;
typedef int               __darwin_ct_rune_t;
typedef unsigned char     __darwin_uint8_t;
typedef unsigned short    __darwin_uint16_t;
typedef unsigned int      __darwin_uint32_t;
typedef unsigned long long __darwin_uint64_t;
typedef signed char       __darwin_int8_t;
typedef short             __darwin_int16_t;
typedef int               __darwin_int32_t;
typedef long long         __darwin_int64_t;
typedef long              __darwin_ssize_t;
typedef unsigned long     __darwin_size_t;
EOFH
cp i386/_types.h arm/_types.h

bison -d -o parser.c "$MIG/parser.y"
flex -o lexer.c "$MIG/lexxer.l"
objects=
for c in error global header mig routine server statement string type user utils xtracemig parser lexer; do
	case "$c" in
	xtracemig) from="$BOOT/darling/src/$c.c" ;;
	parser|lexer) from="$c.c" ;;
	*) from="$MIG/$c.c" ;;
	esac
	clang -std=c99 -Wno-dangling-else -Wno-implicit-function-declaration -include "$INC/mig_version.h" \
		-I"$MIG" -I"$INC" -I. -I"$XNU/osfmk" -I"$XNU/libkern" -I"$XNU/EXTERNAL_HEADERS" -idirafter "$XNU/bsd" \
		-Du_int=unsigned -D__int64_t=int64_t -D__int32_t=int32_t -D__uint32_t=uint32_t \
		-D__uint16_t=uint16_t -D__uint64_t=uint64_t -D_BSD_I386__TYPES_H_ \
		-DDARLING -DDARLING_FREEBSD -DMIG_VERSION_UNUSED \
		-MD -MF "$c.o.d" -c "$from" -o "$c.o"
	objects="$objects $c.o"
done
clang -o migcom $objects
sh "$SRC/build-freebsd/guest-images.sh" --covered-deps src:build-host-tools/migcom/migcom "$W"

awk -v migcc=/usr/bin/cc -v migcom="$OUT/migcom/migcom" -f "$BOOT/darling/src/mig.awk" "$MIG/mig.sh" |
	sed 's|^#!/bin/bash|#!/usr/local/bin/bash|' >build-mig
[ -s build-mig ] || { echo "BUILD-FAIL build-mig: empty wrapper"; exit 1; }
# END_MIG_BUILD

# START_MIG_INSTALL
# Contract: by rename, so a stub that is made beside this has a whole generator. The same bytes are left alone:
# their age is what tells ninja that a stub was written by an older generator (cmake/mig.cmake).
install_tool() {
	if cmp -s "$1" "$2"; then
		echo "BUILD-MIG same $2"
		return 0
	fi
	mkdir -p "${2%/*}"
	new=$(mktemp "$2.XXXXXX")
	cp "$1" "$new"
	chmod 755 "$new"
	mv -f "$new" "$2"
	echo "BUILD-MIG installed $2"
}
install_tool migcom "$OUT/migcom/migcom"
install_tool build-mig "$OUT/build-mig"
# END_MIG_INSTALL
