#!/bin/sh
# build-bootstrap-shim.sh - build usr/lib/darling-bootstrapd (stub-frameworks/BootstrapServer.c, the name server of a
# guest that starts without launchd) and usr/lib/darling-bootstrap.dylib (stub-frameworks/BootstrapShim.c, which starts
# it) and install both into the overlay.
# launch-dynamic inserts the library (DYLD_INSERT_LIBRARIES) for chrome-macho and bootstrap-probe-macho.
# Usage: DARLING_SRC_DIR= DARLING_OVERLAY= DARLING_BUILD_DIR= sh build-freebsd/build-bootstrap-shim.sh
set -e
SRC="${DARLING_SRC_DIR:?}"; OD="${DARLING_OVERLAY:?}"; BD="${DARLING_BUILD_DIR:?}"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
SDK_FLAT="$BD/bundle-principal-class-test/sdk-flat"; W="$BD/bootstrap-shim"; mkdir -p "$W"
for name in Server Shim; do
	clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -O1 -w \
		-I"$SRC/tests/vendor/fakesdk" -I"$SDK_FLAT/usr/include" -c "$SRC/build-freebsd/stub-frameworks/Bootstrap$name.c" -o "$W/$name.o"
done
ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "$OD" -Z \
	-o "$W/darling-bootstrapd" "$W/Server.o" "$OD/usr/lib/libSystem.B.dylib"
ld64.lld -dylib -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "$OD" \
	-install_name /usr/lib/darling-bootstrap.dylib -current_version 1.0.0 -compatibility_version 1.0.0 \
	-o "$W/darling-bootstrap.dylib" "$W/Shim.o" "$OD/usr/lib/libSystem.B.dylib"
cp "$W/darling-bootstrapd" "$OD/usr/lib/darling-bootstrapd"
cp "$W/darling-bootstrap.dylib" "$OD/usr/lib/darling-bootstrap.dylib"
echo "installed darling-bootstrapd and darling-bootstrap.dylib into $OD/usr/lib"
