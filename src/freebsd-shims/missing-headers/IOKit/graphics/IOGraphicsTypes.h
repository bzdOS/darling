/*
 * IOGraphicsTypes.h -- shim replacement.
 *
 * See src/freebsd-shims/missing-headers/README.md: `IOKit/graphics/
 * IOGraphicsTypes.h` is a dangling symlink into the uninitialized
 * `IOGraphics` submodule everywhere else in this repo.
 * CGDirectDisplay.m #imports this path directly (CGDirectDisplay.m:25),
 * and uses exactly seven identifiers from it: five kDisplay* ones
 * (verified: `grep -n 'kDisplay' src/external/cocotron/CoreGraphics/
 * CGDirectDisplay.m` -- see lines 381, 389, 420, 421, 423) plus
 * IO32BitDirectPixels and IO16BitDirectPixels (verified: `grep -n
 * 'DirectPixels' src/external/cocotron/CoreGraphics/CGDirectDisplay.m`
 * -- lines 311 and 313, inside CGDisplayModeCopyPixelEncoding()). This
 * header provides only those seven, nothing else from the real (much
 * larger) Apple/Darling IOGraphicsTypes.h.
 *
 * RISK -- NOT VERIFIED: the string keys and sentinel values below are
 * reconstructed from general knowledge of the public macOS
 * IOGraphicsTypes.h API, not copied from any file in this repo (none
 * was known to exist here at the time -- an in-tree copy has since been
 * found, see the IO32BitDirectPixels note below and the README) and not
 * checked against a
 * real SDK header. Practical impact if wrong is low: CGDisplayIOServicePort()
 * (CGDirectDisplay.m:393), the only caller in CoreGraphics, never reaches
 * the code that reads these -- iokit_shim.c's IOServiceGetMatchingServices()
 * always returns kIOReturnNoDevice first, so the while-loop that would use
 * kDisplayVendorID/kDisplayProductID/kDisplaySerialNumber never executes.
 * This only matters if some other, unaudited caller (AppKit -- out of
 * scope, see docs/SPEC-iokit-coregraphics-build.md) reads these directly.
 *
 * IO32BitDirectPixels and IO16BitDirectPixels (added 2026-12-01):
 * unlike the five above, their values are copied verbatim from the real
 * Apple public header that lives in this very tree at
 * src/external/IOKitUser/darling/include/IOKit/graphics/
 * IOGraphicsTypes.h:61-62 -- a tracked file of the IOKitUser
 * submodule, which the superproject's `git grep` does not search (that
 * is how the identifiers read as "defined nowhere"). Still RISK -- NOT
 * VERIFIED: that copy's fidelity to the SDK revision this port targets,
 * and what consumers compare the returned encoding against; the only
 * CoreGraphics caller is CGDisplayModeCopyPixelEncoding()
 * (CGDirectDisplay.m:304), which merely returns the constants.
 */
#ifndef BSDOS_SHIM_IOGRAPHICSTYPES_H
#define BSDOS_SHIM_IOGRAPHICSTYPES_H

#define kDisplayVendorID        "DisplayVendorID"
#define kDisplayProductID       "DisplayProductID"
#define kDisplaySerialNumber    "DisplaySerialNumber"

enum {
	kDisplayVendorIDUnknown  = 0xFFFFFFFF,
	kDisplayProductIDGeneric = 0xFFFFFFFF
};

/* 32 bpp direct pixel encoding: 8 ignored + 8 red + 8 green + 8 blue bits.
 * Source: src/external/IOKitUser/darling/include/IOKit/graphics/
 * IOGraphicsTypes.h:62 ("Common Apple pixel formats" section). */
#define IO32BitDirectPixels     "--------RRRRRRRRGGGGGGGGBBBBBBBB"

/* 16 bpp direct pixel encoding: 1 ignored + 5 red + 6 green + 5 blue bits.
 * Source: src/external/IOKitUser/darling/include/IOKit/graphics/
 * IOGraphicsTypes.h:61 ("Common Apple pixel formats" section). */
#define IO16BitDirectPixels     "-RRRRRGGGGGBBBBB"

#endif /* BSDOS_SHIM_IOGRAPHICSTYPES_H */
