/* What the null audio behaviours of CoreAudio and AudioUnit share.
 *
 * Behaviours are compiled without an SDK, so a system header would be the build host's and would give the
 * pthread objects the host's layout. The Darwin ABI in use is declared here instead. */
#ifndef DARLING_NULL_AUDIO_H
#define DARLING_NULL_AUDIO_H

/* START_DARWIN_ABI */
typedef __UINT32_TYPE__ u32;
typedef __INT32_TYPE__ OSStatus;
typedef __UINT64_TYPE__ u64;
typedef __SIZE_TYPE__ usize;
#define NULL ((void *)0)

typedef struct opaque_pthread *pthread_t;
typedef struct { long sig; char opaque[56]; } pthread_mutex_t;
typedef struct { long sig; char opaque[40]; } pthread_cond_t;
typedef struct { long sig; char opaque[56]; } pthread_attr_t;
#define PTHREAD_MUTEX_INITIALIZER { 0x32AAABA7, { 0 } }
#define PTHREAD_COND_INITIALIZER { 0x3CB0B1BB, { 0 } }
#define PTHREAD_CREATE_DETACHED 2
#define RTLD_LAZY 1
int pthread_mutex_lock(pthread_mutex_t *);
int pthread_mutex_unlock(pthread_mutex_t *);
int pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
int pthread_cond_broadcast(pthread_cond_t *);
int pthread_attr_init(pthread_attr_t *);
int pthread_attr_setdetachstate(pthread_attr_t *, int);
int pthread_attr_destroy(pthread_attr_t *);
int pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
pthread_t pthread_self(void);
int pthread_equal(pthread_t, pthread_t);
void *calloc(usize, usize);
void free(void *);
void *memset(void *, int, usize);
void *memcpy(void *, const void *, usize);
void *dlopen(const char *, int);
void *dlsym(void *, const char *);
int usleep(u32);
u64 mach_absolute_time(void);
int mach_wait_until(u64);
int mach_timebase_info(u32 info[2]); /* numer, denom */
/* END_DARWIN_ABI */

/* AudioHardwareBase.h, AudioHardware.h, AUComponent.h, AudioUnitProperties.h */
enum {
    kBadObject = '!obj',
    kBadDevice = '!dev',
    kBadSize = '!siz',
    kUnknownProperty = 'who?',
    kUnsupportedOperation = 'unop',
    kIllegalOperation = 'nope',
    kUnspecified = 'what',
    kParamError = -50,
    kUnitInvalidProperty = -10879,
    kUnitInvalidElement = -10877,
    kUnitFailedInitialization = -10875,
    kUnitFormatNotSupported = -10868,
    kUnitUninitialized = -10867,
    kUnitInvalidScope = -10866,
    kUnitNotWritable = -10865,
    kUnitCannotDoInCurrentContext = -10863,
    kUnitInvalidPropertyValue = -10851,
};

enum {
    kScopeGlobal = 'glob',
    kScopeInput = 'inpt',
    kScopeOutput = 'outp',
    kFormatLinearPCM = 'lpcm',
    kFormatFlagIsFloat = 1,
    kFormatFlagIsBigEndian = 2,
    kFormatFlagIsPacked = 8,
    kFormatFlagIsNonInterleaved = 32,
    kTimeStampValid = 1 | 2 | 4, /* sample time, host time, rate scalar */
};

/* the one device: one output stream of interleaved stereo float, no input */
#define NULL_DEVICE 2u
#define NULL_STREAM 3u
#define NULL_RATE 48000u
#define NULL_CHANNELS 2u
#define NULL_FRAMES_DEFAULT 512u
#define NULL_FRAMES_MIN 16u
#define NULL_FRAMES_MAX 4096u

typedef u32 AudioObjectID;
typedef struct { u32 mSelector, mScope, mElement; } AudioObjectPropertyAddress;
typedef struct { u32 mNumberChannels, mDataByteSize; void *mData; } AudioBuffer;
typedef struct { u32 mNumberBuffers; AudioBuffer mBuffers[1]; } AudioBufferList;
typedef struct {
    double mSampleRate;
    u32 mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame,
        mBitsPerChannel, mReserved;
} AudioStreamBasicDescription;
typedef struct {
    double mSampleTime;
    u64 mHostTime;
    double mRateScalar;
    u64 mWordClockTime;
    u32 mSMPTETime[6];
    u32 mFlags, mReserved;
} AudioTimeStamp;
_Static_assert(sizeof(AudioTimeStamp) == 64, "AudioTimeStamp");
typedef struct { double mMinimum, mMaximum; } AudioValueRange;
typedef struct { u32 mChannelLabel, mChannelFlags; float mCoordinates[3]; } AudioChannelDescription;
/* AudioChannelLayout with the two descriptions of a stereo pair */
typedef struct {
    u32 mChannelLayoutTag, mChannelBitmap, mNumberChannelDescriptions;
    AudioChannelDescription mChannelDescriptions[2];
} StereoLayout;

typedef OSStatus (*AudioDeviceIOProc)(AudioObjectID, const AudioTimeStamp *, const AudioBufferList *,
                                      const AudioTimeStamp *, AudioBufferList *, const AudioTimeStamp *, void *);

/* host ticks in `frames` frames at `rate`: split so that no product overflows */
static inline u64 ticks_of_frames(u64 frames, u32 rate)
{
    u32 tb[2] = { 1, 1 };
    mach_timebase_info(tb);
    u64 ns = frames / rate * 1000000000ull + frames % rate * 1000000000ull / rate;
    return ns / tb[0] * tb[1] + ns % tb[0] * tb[1] / tb[0];
}

#endif
