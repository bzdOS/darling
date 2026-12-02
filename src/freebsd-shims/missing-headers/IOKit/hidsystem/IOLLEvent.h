/*
 * IOLLEvent.h -- shim replacement.
 *
 * See src/freebsd-shims/missing-headers/README.md: `IOKit/hidsystem/
 * IOLLEvent.h` is a dangling symlink into the uninitialized `IOHIDFamily`
 * submodule everywhere else in this repo.
 * CoreGraphics/include/CoreGraphics/CoreGraphicsPrivate.h #includes this
 * path directly (line 4) and uses exactly one identifier from it,
 * `NXEventData`, purely as a struct member type (CoreGraphicsPrivate.h:96,
 * `CGSEventRecordData data;`).
 *
 * The real definition of NXEventData lives in
 * IOKit/hidsystem/IOLLEEvent.h (two E) in IOKitUser, which is on the
 * -I path. Include it here so CoreGraphicsPrivate.h (and anything else
 * including this shim) gets NXEventData from the real header rather than
 * a duplicate stub. This avoids typedef redefinition when both this shim
 * and the real header end up in the same translation unit (e.g. via
 * -include force-include for NX_* constants).
 */
#ifndef BSDOS_SHIM_IOLLEVENT_H
#define BSDOS_SHIM_IOLLEVENT_H

#include <IOKit/hidsystem/IOLLEEvent.h>

#endif /* BSDOS_SHIM_IOLLEVENT_H */
