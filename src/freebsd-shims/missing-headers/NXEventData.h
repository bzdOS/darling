/* Shim: NXEventData is not ported to Darling; CoreGraphics CGEventObjC.m
 * reads _eventRecord->data.mouse/mouseMove/scrollWheel through it. Define
 * just enough of the layout for those member accesses to compile.
 * NOT VERIFIED against a real macOS SDK -- field names/types are inferred
 * from usage in CGEventObjC.m only. */
#ifndef BSDOS_SHIM_NXEVENTDATA_H
#define BSDOS_SHIM_NXEVENTDATA_H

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

typedef union NXEventDataUnion {
	NXEventMouse mouse;
	NXEventMouseMove mouseMove;
	NXEventScrollWheel scrollWheel;
} NXEventDataUnion;

typedef union NXEventData {
	NXEventMouse mouse;
	NXEventMouseMove mouseMove;
	NXEventScrollWheel scrollWheel;
} NXEventData;

#endif /* BSDOS_SHIM_NXEVENTDATA_H */
