/*
 * IOGraphicsTypes.h -- shim replacement.
 *
 * See src/freebsd-shims/missing-headers/README.md: `IOKit/graphics/
 * IOGraphicsTypes.h` is a dangling symlink into the uninitialized
 * `IOGraphics` submodule everywhere else in this repo.
 * CGDirectDisplay.m #imports this path directly (CGDirectDisplay.m:25),
 * and uses exactly six identifiers from it: five kDisplay* ones
 * (verified: `grep -n 'kDisplay' src/external/cocotron/CoreGraphics/
 * CGDirectDisplay.m` -- see lines 381, 389, 420, 421, 423) plus
 * IO32BitDirectPixels (verified: `grep -n 'IO32BitDirectPixels'
 * src/external/cocotron/CoreGraphics/CGDirectDisplay.m` -- line 311,
 * inside CGDisplayModeCopyPixelEncoding()). This header provides only
 * those six, nothing else from the real (much larger) Apple/Darling
 * IOGraphicsTypes.h. IO16BitDirectPixels (same function,
 * CGDirectDisplay.m:313, two lines below) is deliberately NOT defined
 * here: one missing-identifier class per build measure -- see the README.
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
 * IO32BitDirectPixels (added 2026-12-01): unlike the five above, its
 * value is copied verbatim from the real Apple public header that lives
 * in this very tree at src/external/IOKitUser/darling/include/IOKit/
 * graphics/IOGraphicsTypes.h:62 -- a tracked file of the IOKitUser
 * submodule, which the superproject's `git grep` does not search (that
 * is how the identifier read as "defined nowhere"). Still RISK -- NOT
 * VERIFIED: that copy's fidelity to the SDK revision this port targets,
 * and what consumers compare the returned encoding against; the only
 * CoreGraphics caller is CGDisplayModeCopyPixelEncoding()
 * (CGDirectDisplay.m:305), which merely returns the constant.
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

#endif /* BSDOS_SHIM_IOGRAPHICSTYPES_H */
