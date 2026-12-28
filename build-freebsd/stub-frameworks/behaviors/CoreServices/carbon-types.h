/* What the CarbonCore behaviours of CoreServices share: the types, the error codes and the error of the thread.
 *
 * Behaviours are compiled without an SDK, so the Darwin ABI in use is declared here. All the .c files of this
 * directory are linked into one image: a helper is static or carries the prefix carbon_. */
#ifndef DARLING_CARBON_TYPES_H
#define DARLING_CARBON_TYPES_H

/* START_DARWIN_ABI */
typedef __UINT8_TYPE__ UInt8;
typedef __INT8_TYPE__ SInt8;
typedef __UINT16_TYPE__ UInt16;
typedef __INT16_TYPE__ SInt16;
typedef __UINT32_TYPE__ UInt32;
typedef __INT32_TYPE__ SInt32;
typedef __UINT64_TYPE__ UInt64;
typedef __SIZE_TYPE__ usize;
#define NULL ((void *)0)

typedef struct { long sig; char opaque[56]; } pthread_mutex_t;
typedef unsigned long pthread_key_t;
#define PTHREAD_MUTEX_INITIALIZER { 0x32AAABA7, { 0 } }
int pthread_mutex_lock(pthread_mutex_t *);
int pthread_mutex_unlock(pthread_mutex_t *);
int pthread_key_create(pthread_key_t *, void (*)(void *));
void *pthread_getspecific(pthread_key_t);
int pthread_setspecific(pthread_key_t, const void *);
void *malloc(usize);
void *calloc(usize, usize);
void *realloc(void *, usize);
void free(void *);
void *memcpy(void *, const void *, usize);
void *memset(void *, int, usize);
int memcmp(const void *, const void *, usize);
/* END_DARWIN_ABI */

typedef unsigned char Boolean;
typedef unsigned char Str255[256];
typedef SInt16 ResourceIndex;
typedef SInt16 ResourceCount;
typedef SInt16 OSErr;
typedef SInt32 OSStatus;
typedef char *Ptr;
typedef Ptr *Handle;
typedef long Size;
typedef UInt32 ResType;
typedef SInt16 ResID;
typedef int ResFileRefNum; /* FSIORefNum of a 64-bit process */
typedef UInt16 UniChar;
typedef unsigned long UniCharCount;

typedef struct { UInt8 hidden[80]; } FSRef;
typedef struct { UInt16 length; UniChar unicode[255]; } HFSUniStr255;
_Static_assert(sizeof(FSRef) == 80, "FSRef");
_Static_assert(sizeof(HFSUniStr255) == 512, "HFSUniStr255");

enum {
	noErr = 0,
	eofErr = -39,
	fnfErr = -43,
	paramErr = -50,
	wrPermErr = -61,
	memFullErr = -108,
	nilHandleErr = -109,
	resNotFound = -192,
	resFNotFound = -193,
	mapReadErr = -199,
	pathTooLongErr = -2110,
	errFSRefsDifferent = -1420,
	diffVolErr = -1303,
	errFSBadForkName = -1402,
};

enum {
	kResFileNotOpened = -1,
	fsCurPerm = 0,
	fsRdPerm = 1,
	fsWrPerm = 2,
	fsRdWrPerm = 3,
};

/* What MemError() and ResError() answer: every thread has its own. Never NULL. */
struct carbon_errors {
	OSErr mem;
	OSErr res;
};
struct carbon_errors *carbon_errors(void);

/* The full path of the file a reference names, to be freed by the caller. noErr, fnfErr, paramErr or memFullErr. */
OSStatus carbon_ref_path(const FSRef *ref, char **path);

#endif
