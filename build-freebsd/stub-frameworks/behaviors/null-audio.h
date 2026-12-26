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
int pthread_sigmask(int, const u32 *, void *); /* Darwin sigset_t is one word */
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
int dprintf(int, const char *, ...);
int poll(void *, u32, int);
/* END_DARWIN_ABI */

/* START_NULL_AUDIO_SNDIO_ABI
 * Contract: the host libsndio ABI (sndio.h, struct pollfd) as resolved lazily through the native wrapper.
 * The layout is that of the host library, not of an SDK that is absent in the behaviour pass. */
#define SIO_DEVANY "default"
#define SIO_PLAY 1u

struct sio_hdl;
struct sio_par {
    u32 bits, bps, sig, le, msb, rchan, pchan, rate, bufsz, xrun, round, appbufsz;
    int pad[3];
    u32 magic;
};
_Static_assert(sizeof(struct sio_par) == 64, "sndio sio_par");
struct sndio_pollfd { int fd; short events, revents; };

struct sndio_api {
    void (*initpar)(struct sio_par *);
    struct sio_hdl *(*open)(const char *, u32, int);
    void (*close)(struct sio_hdl *);
    int (*setpar)(struct sio_hdl *, struct sio_par *);
    int (*getpar)(struct sio_hdl *, struct sio_par *);
    int (*start)(struct sio_hdl *);
    usize (*write)(struct sio_hdl *, const void *, usize);
    int (*eof)(struct sio_hdl *);
    int (*pollfd)(struct sio_hdl *, struct sndio_pollfd *, int);
    int (*revents)(struct sio_hdl *, const struct sndio_pollfd *);
};
/* END_NULL_AUDIO_SNDIO_ABI */

/* START_NULL_AUDIO_PCM
 * Contract: every conversion from float to the receiver's PCM clamps to [-1, 1] first, then writes exactly
 * par->bps bytes in the requested byte order and alignment. No sample value wraps around. */
static inline float clamp_float(float x)
{
    return x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x);
}

static inline u32 encode_pcm(float x, const struct sio_par *par, unsigned char *out)
{
    u32 bits = par->bits >= 8 && par->bits <= 32 ? par->bits : 16;
    u32 bps = par->bps >= 1 && par->bps <= 4 ? par->bps : 2;
    double v = clamp_float(x);
    double scale = (double)(1ull << (bits - 1)) - (par->sig ? 1.0 : 0.5);
    double scaled = par->sig ? v * scale : (v + 1.0) * scale;
    long long q = (long long)(scaled + (scaled >= 0 ? 0.5 : -0.5));
    long long limit = 1ll << (bits - 1);
    if (par->sig) {
        if (q >= limit) q = limit - 1;
        if (q < -limit) q = -limit;
    } else {
        if (q < 0) q = 0;
        if (q >= 2 * limit) q = 2 * limit - 1;
    }
    u64 word = (u64)q;
    if (par->msb && bits < bps * 8)
        word <<= bps * 8 - bits;
    for (u32 i = 0; i < bps; i++)
        out[par->le ? i : bps - 1 - i] = (unsigned char)(word >> (8 * i));
    return bps;
}
/* END_NULL_AUDIO_PCM */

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
