/*
 * IOLLEvent.h -- shim replacement.
 *
 * See src/freebsd-shims/missing-headers/README.md: dangling symlink in some
 * trees. Prefer the real header if another include path provides it; fall
 * back to a size-correct NXEventData so CoreGraphicsPrivate.h can embed it.
 */
#ifndef BSDOS_SHIM_IOLLEVENT_H
#define BSDOS_SHIM_IOLLEVENT_H

#if defined(__has_include_next)
#  if __has_include_next(<IOKit/hidsystem/IOLLEvent.h>)
#    include_next <IOKit/hidsystem/IOLLEvent.h>
#    define BSDOS_SHIM_IOLLEVENT_FOUND 1
#  endif
#endif

#ifndef BSDOS_SHIM_IOLLEVENT_FOUND
   /* Real header may have been included already under a different path. */
#  if !defined(_NXEVENTDATA_) && !defined(kNXEventDataVersion)
#  define _NXEVENTDATA_
typedef union {
	unsigned char raw[40];
} NXEventData;
#  endif
#endif

#endif /* BSDOS_SHIM_IOLLEVENT_H */
