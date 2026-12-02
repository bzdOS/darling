/*
 * IOLLEvent.h -- shim replacement.
 *
 * See src/freebsd-shims/missing-headers/README.md: `IOKit/hidsystem/
 * IOLLEvent.h` is a dangling symlink into the uninitialized `IOHIDFamily`
 * submodule everywhere else in this repo.
 * CoreGraphics/include/CoreGraphics/CoreGraphicsPrivate.h #includes this
 * path directly (line 4) and uses exactly one identifier from it,
 * `NXEventData`, purely as a struct member type (CoreGraphicsPrivate.h:96,
 * ":110" -- `CGSEventRecordData data; /o type-dependent data: 40 bytes o/`,
 * comment in the original). Verified: `grep -n 'NX' .../CoreGraphicsPrivate.h`
 * finds only that one identifier; no CoreGraphics or (checked) AppKit
 * source reads/writes specific NXEventData fields (only that struct member
 * declaration and its typedef exist anywhere in the grepped tree).
 *
 * RISK -- NOT VERIFIED: the real NXEventData is a union of several
 * event-specific structs (key/mouse/tablet data) whose exact layout is not
 * reconstructed here -- only the documented overall size (40 bytes, per
 * the comment cited above) is honored, as an opaque byte blob. If any code
 * anywhere in this tree (outside the CoreGraphics/AppKit files actually
 * grepped for this task) reads/writes specific NXEventData fields, this
 * stub will not match and needs real field definitions.
 *
 * UPDATE (this change): CoreGraphics CGEventObjC.m reads
 * _eventRecord->data.mouse.{buttonNumber,eventNum,pressure,click,subType},
 * _eventRecord->data.mouseMove.{dx,dy,subType} and
 * _eventRecord->data.scrollWheel.deltaAxis1. Add those members to the
 * union so CGEventObjC.m compiles. Field names/types are inferred from
 * usage in CGEventObjC.m only -- NOT VERIFIED against a real macOS SDK.
 */
#ifndef BSDOS_SHIM_IOLLEVENT_H
#define BSDOS_SHIM_IOLLEVENT_H

typedef struct NXEventMouse {
	int buttonNumber;
	int eventNum;
	int pressure;
	int click;
	int subType;
} NXEventMouse;

typedef struct NXEventMouseMove {
	int dx;
	int dy;
	int subType;
} NXEventMouseMove;

typedef struct NXEventScrollWheel {
	int deltaAxis1;
	int deltaAxis2;
	int deltaAxis3;
	int fixedPtDeltaAxis1;
	int fixedPtDeltaAxis2;
	int fixedPtDeltaAxis3;
} NXEventScrollWheel;

typedef union NXEventData {
	NXEventMouse mouse;
	NXEventMouseMove mouseMove;
	NXEventScrollWheel scrollWheel;
	unsigned char opaque[40];
} NXEventData;

#endif /* BSDOS_SHIM_IOLLEVENT_H */
