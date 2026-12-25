/* CoreAudio behaviour: one output device that keeps time and discards what it is given.
 *
 * The plain stubs returned 0 and wrote nothing, so a program believed it had opened a device whose render
 * callback never came. Here there is a device with honest properties and one clock thread that calls every
 * started IOProc; the output unit of AudioUnit is one of those IOProcs. There is no input device. */
#include "../null-audio.h"

/* START_NULL_AUDIO_CLOCK
 * Contract: one thread per process drives the device while any IOProc is started, and calls them one after
 * another. Sample time counts device frames on a single time line, host time is a function of it, so neither
 * drifts; a thread late by more than two periods skips the missed periods instead of calling in a burst.
 * AudioDeviceStop returns once the IOProc is not running and will not run again; from the clock thread itself
 * it returns at once, which is enough, because nothing else can be running there. */
struct io_proc {
    struct io_proc *next;
    AudioDeviceIOProc proc;
    void *client;
    int running, busy, refs;
    u64 cycle; /* the last cycle that called it */
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t returned = PTHREAD_COND_INITIALIZER; /* an IOProc call ended */
static struct io_proc *io_procs;
static u32 buffer_frames = NULL_FRAMES_DEFAULT;
static int clock_alive;
static pthread_t clock_thread;
static u64 epoch;       /* host time of sample 0 */
static u64 next_sample; /* where the previous clock thread stopped */
static u64 cycles;

static u64 frames_of_ticks(u64 ticks)
{
    u32 tb[2] = { 1, 1 };
    mach_timebase_info(tb);
    u64 ns = ticks / tb[1] * tb[0] + ticks % tb[1] * tb[0] / tb[1];
    return ns / 1000000000ull * NULL_RATE + ns % 1000000000ull * NULL_RATE / 1000000000ull;
}

static int any_running(void)
{
    for (struct io_proc *p = io_procs; p; p = p->next)
        if (p->running)
            return 1;
    return 0;
}

static u32 current_frames(void)
{
    pthread_mutex_lock(&lock);
    u32 frames = buffer_frames;
    pthread_mutex_unlock(&lock);
    return frames;
}

static void release(struct io_proc *p)
{
    if (--p->refs == 0)
        free(p);
}

/* lock held, dropped around every call */
static void call_io_procs(u64 sample, u64 host, u32 frames)
{
    /* the clock thread's alone; 16 byte aligned, as the HAL's buffers are */
    static __attribute__((aligned(16))) float output[NULL_FRAMES_MAX * NULL_CHANNELS];
    AudioTimeStamp stamp;
    memset(&stamp, 0, sizeof(stamp));
    stamp.mSampleTime = (double)sample;
    stamp.mHostTime = host;
    stamp.mRateScalar = 1.0;
    stamp.mFlags = kTimeStampValid;
    u64 cycle = ++cycles;
    for (;;) {
        struct io_proc *p = io_procs;
        while (p && (!p->running || p->cycle == cycle))
            p = p->next;
        if (!p)
            return;
        p->cycle = cycle;
        p->busy = 1;
        p->refs++;
        pthread_mutex_unlock(&lock);
        AudioBufferList input = { 0 };
        AudioBufferList out = { 1, { { NULL_CHANNELS, frames * NULL_CHANNELS * (u32)sizeof(float), output } } };
        memset(output, 0, out.mBuffers[0].mDataByteSize);
        p->proc(NULL_DEVICE, &stamp, &input, &stamp, &out, &stamp, p->client);
        pthread_mutex_lock(&lock);
        p->busy = 0;
        pthread_cond_broadcast(&returned);
        release(p);
    }
}

static void *clock_main(void *unused)
{
    pthread_mutex_lock(&lock);
    u64 sample = frames_of_ticks(mach_absolute_time() - epoch);
    if (sample < next_sample)
        sample = next_sample;
    while (any_running()) {
        u32 frames = buffer_frames;
        u64 due = epoch + ticks_of_frames(sample, NULL_RATE);
        pthread_mutex_unlock(&lock);
        while (mach_absolute_time() < due)
            if (mach_wait_until(due) != 0)
                usleep(1000);
        pthread_mutex_lock(&lock);
        u64 now = frames_of_ticks(mach_absolute_time() - epoch);
        if (now > sample + 2 * frames) {
            sample += (now - sample) / frames * frames;
            due = epoch + ticks_of_frames(sample, NULL_RATE);
        }
        call_io_procs(sample, due, frames);
        sample += frames;
    }
    next_sample = sample;
    clock_alive = 0;
    pthread_mutex_unlock(&lock);
    return unused;
}

/* lock held */
static OSStatus start_clock(void)
{
    if (clock_alive)
        return 0;
    if (!epoch)
        epoch = mach_absolute_time();
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int failed = pthread_create(&thread, &attr, clock_main, NULL);
    pthread_attr_destroy(&attr);
    if (failed)
        return kUnspecified;
    clock_alive = 1;
    clock_thread = thread; /* the new thread waits for the lock */
    return 0;
}

/* lock held */
static void drain(struct io_proc *p)
{
    p->running = 0;
    if (clock_alive && pthread_equal(pthread_self(), clock_thread))
        return;
    p->refs++;
    while (p->busy)
        pthread_cond_wait(&returned, &lock);
    release(p);
}

/* lock held */
static struct io_proc **find_io_proc(void *id)
{
    struct io_proc **at = &io_procs;
    while (*at && (void *)*at != id)
        at = &(*at)->next;
    return at;
}

OSStatus AudioDeviceCreateIOProcID(AudioObjectID device, AudioDeviceIOProc proc, void *client, void **id)
{
    if (device != NULL_DEVICE)
        return kBadDevice;
    if (!proc || !id)
        return kIllegalOperation;
    struct io_proc *p = calloc(1, sizeof(*p));
    if (!p)
        return kUnspecified;
    p->proc = proc;
    p->client = client;
    p->refs = 1;
    pthread_mutex_lock(&lock);
    p->next = io_procs;
    io_procs = p;
    pthread_mutex_unlock(&lock);
    *id = p;
    return 0;
}

OSStatus AudioDeviceDestroyIOProcID(AudioObjectID device, void *id)
{
    if (device != NULL_DEVICE)
        return kBadDevice;
    pthread_mutex_lock(&lock);
    struct io_proc **at = find_io_proc(id), *p = *at;
    if (p) {
        *at = p->next;
        drain(p);
        release(p);
    }
    pthread_mutex_unlock(&lock);
    return p ? 0 : kIllegalOperation;
}

OSStatus AudioDeviceStart(AudioObjectID device, void *id)
{
    if (device != NULL_DEVICE)
        return kBadDevice;
    pthread_mutex_lock(&lock);
    struct io_proc *p = *find_io_proc(id);
    OSStatus status = kIllegalOperation;
    if (p) {
        status = start_clock();
        if (status == 0)
            p->running = 1;
    }
    pthread_mutex_unlock(&lock);
    return status;
}

OSStatus AudioDeviceStop(AudioObjectID device, void *id)
{
    if (device != NULL_DEVICE)
        return kBadDevice;
    pthread_mutex_lock(&lock);
    struct io_proc *p = *find_io_proc(id);
    if (p)
        drain(p);
    pthread_mutex_unlock(&lock);
    return p ? 0 : kIllegalOperation;
}
/* END_NULL_AUDIO_CLOCK */

/* START_NULL_AUDIO_PROPERTIES
 * Contract: one function says what each property is; HasProperty, GetPropertyDataSize and GetPropertyData all
 * answer from it. A property the device does not have is an error, never a silent success: no volume, no mute,
 * no data source. Strings are returned with +1. */
struct value {
    u32 size;
    const char *text; /* returned as a CFString when set */
    union {
        u32 u[2];
        double d;
        AudioValueRange range;
        AudioStreamBasicDescription format;
        struct { AudioStreamBasicDescription format; AudioValueRange rates; } ranged;
        StereoLayout layout;
        AudioBufferList buffers;
    } as;
};

typedef struct { void *mInputData; u32 mInputDataSize; void *mOutputData; u32 mOutputDataSize; } AudioValueTranslation;

#define UID "DarlingNullOutput"

static void interleaved_format(AudioStreamBasicDescription *f)
{
    f->mSampleRate = NULL_RATE;
    f->mFormatID = kFormatLinearPCM;
    f->mFormatFlags = kFormatFlagIsFloat | kFormatFlagIsPacked;
    f->mBytesPerPacket = f->mBytesPerFrame = NULL_CHANNELS * (u32)sizeof(float);
    f->mFramesPerPacket = 1;
    f->mChannelsPerFrame = NULL_CHANNELS;
    f->mBitsPerChannel = 32;
}

#define WORD(x) (v->as.u[0] = (x), v->size = sizeof(u32), 0)
#define TEXT(x) (v->text = (x), v->size = sizeof(void *), 0)

static OSStatus describe_system(u32 selector, struct value *v)
{
    switch (selector) {
    case 'bcls': return WORD('aobj');
    case 'clas': return WORD('asys');
    case 'dev#':
    case 'dOut':
    case 'sOut': return WORD(NULL_DEVICE);
    case 'dIn ': return WORD(0); /* kAudioObjectUnknown: no input device */
    case 'plg#': return 0;
    case 'duid': v->size = sizeof(AudioValueTranslation); return 0;
    case 'uidd': return WORD(0);
    }
    return kUnknownProperty;
}

static OSStatus describe_device(u32 selector, u32 scope, struct value *v)
{
    int input = scope == kScopeInput;
    switch (selector) {
    case 'bcls': return WORD('aobj');
    case 'clas': return WORD('adev');
    case 'stdv': return WORD(1);
    case 'lnam': return TEXT("Null Output");
    case 'lmak': return TEXT("Darling");
    case 'uid ': return TEXT(UID);
    case 'muid': return TEXT(UID "Model");
    case 'tran': return WORD('virt');
    case 'livn': return WORD(1);
    case 'hidn':
    case 'clkd':
    case 'ltnc':
    case 'saft': return WORD(0);
    case 'akin': return WORD(NULL_DEVICE);
    case 'goin':
    case 'gone': {
        pthread_mutex_lock(&lock);
        int running = any_running();
        pthread_mutex_unlock(&lock);
        return WORD(running);
    }
    case 'nsrt':
    case 'asrt': v->as.d = NULL_RATE; v->size = sizeof(double); return 0;
    case 'nsr#':
        v->as.range.mMinimum = v->as.range.mMaximum = NULL_RATE;
        v->size = sizeof(v->as.range);
        return 0;
    case 'fsiz': return WORD(current_frames());
    case 'fsz#':
        v->as.range.mMinimum = NULL_FRAMES_MIN;
        v->as.range.mMaximum = NULL_FRAMES_MAX;
        v->size = sizeof(v->as.range);
        return 0;
    case 'stm#':
        if (input)
            return 0;
        return WORD(NULL_STREAM);
    case 'slay':
        if (input) {
            v->size = __builtin_offsetof(AudioBufferList, mBuffers); /* no buffers */
            return 0;
        }
        v->as.buffers.mNumberBuffers = 1;
        v->as.buffers.mBuffers[0].mNumberChannels = NULL_CHANNELS;
        v->as.buffers.mBuffers[0].mDataByteSize = current_frames() * NULL_CHANNELS * (u32)sizeof(float);
        v->size = sizeof(AudioBufferList);
        return 0;
    case 'srnd':
        if (input)
            break;
        v->as.layout.mNumberChannelDescriptions = 2; /* tag 0: use the descriptions */
        v->as.layout.mChannelDescriptions[0].mChannelLabel = 1; /* left */
        v->as.layout.mChannelDescriptions[1].mChannelLabel = 2; /* right */
        v->size = sizeof(StereoLayout);
        return 0;
    case 'dch2':
        if (input)
            break;
        v->as.u[0] = 1;
        v->as.u[1] = 2;
        v->size = 2 * sizeof(u32);
        return 0;
    case 'sfmt':
        if (input)
            break;
        interleaved_format(&v->as.format);
        v->size = sizeof(v->as.format);
        return 0;
    }
    return kUnknownProperty;
}

static OSStatus describe_stream(u32 selector, struct value *v)
{
    switch (selector) {
    case 'bcls': return WORD('aobj');
    case 'clas': return WORD('astr');
    case 'stdv': return WORD(NULL_DEVICE);
    case 'sdir': return WORD(0); /* output */
    case 'term': return WORD('spkr');
    case 'schn': return WORD(1);
    case 'ltnc': return WORD(0);
    case 'sfmt':
    case 'pft ':
        interleaved_format(&v->as.format);
        v->size = sizeof(v->as.format);
        return 0;
    case 'sfma':
    case 'pfta':
        interleaved_format(&v->as.ranged.format);
        v->as.ranged.rates.mMinimum = v->as.ranged.rates.mMaximum = NULL_RATE;
        v->size = sizeof(v->as.ranged);
        return 0;
    }
    return kUnknownProperty;
}

static OSStatus describe(AudioObjectID object, const AudioObjectPropertyAddress *address, struct value *v)
{
    memset(v, 0, sizeof(*v));
    if (object < 1 || object > NULL_STREAM)
        return kBadObject;
    if (!address)
        return kParamError;
    u32 scope = address->mScope;
    if (address->mElement != 0)
        return kUnknownProperty;
    if (object == 1)
        return scope == kScopeGlobal ? describe_system(address->mSelector, v) : kUnknownProperty;
    if (scope != kScopeGlobal && scope != kScopeInput && scope != kScopeOutput)
        return kUnknownProperty;
    if (object == NULL_DEVICE)
        return describe_device(address->mSelector, scope, v);
    return scope == kScopeInput ? kUnknownProperty : describe_stream(address->mSelector, v);
}

#define CORE_FOUNDATION "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"

static void *core_foundation(const char *name)
{
    void *image = dlopen(CORE_FOUNDATION, RTLD_LAZY);
    return image ? dlsym(image, name) : NULL;
}

static void *cf_string(const char *text)
{
    void *(*create)(void *, const char *, u32) = core_foundation("CFStringCreateWithCString");
    return create ? create(NULL, text, 0x08000100 /* UTF-8 */) : NULL;
}

static AudioObjectID device_of_uid(const void *uid)
{
    unsigned char (*equal)(const void *, const void *) = core_foundation("CFEqual");
    void (*release_object)(const void *) = core_foundation("CFRelease");
    void *own = cf_string(UID);
    AudioObjectID device = uid && own && equal && equal(own, uid) ? NULL_DEVICE : 0;
    if (own && release_object)
        release_object(own);
    return device;
}

unsigned char AudioObjectHasProperty(AudioObjectID object, const AudioObjectPropertyAddress *address)
{
    struct value v;
    return describe(object, address, &v) == 0;
}

OSStatus AudioObjectGetPropertyDataSize(AudioObjectID object, const AudioObjectPropertyAddress *address,
                                        u32 qualifier_size, const void *qualifier, u32 *size)
{
    struct value v;
    OSStatus status = describe(object, address, &v);
    if (status)
        return status;
    if (!size)
        return kParamError;
    *size = v.size;
    return 0;
}

OSStatus AudioObjectGetPropertyData(AudioObjectID object, const AudioObjectPropertyAddress *address,
                                    u32 qualifier_size, const void *qualifier, u32 *size, void *data)
{
    struct value v;
    OSStatus status = describe(object, address, &v);
    if (status)
        return status;
    if (!size || (!data && v.size))
        return kParamError;
    if (*size < v.size)
        return kBadSize;
    if (object == 1 && address->mSelector == 'duid') {
        AudioValueTranslation *t = data;
        if (t->mInputDataSize < sizeof(void *) || t->mOutputDataSize < sizeof(AudioObjectID) || !t->mInputData
            || !t->mOutputData)
            return kBadSize;
        *(AudioObjectID *)t->mOutputData = device_of_uid(*(void *const *)t->mInputData);
    } else {
        if (object == 1 && address->mSelector == 'uidd') {
            if (qualifier_size < sizeof(void *) || !qualifier)
                return kBadSize;
            v.as.u[0] = device_of_uid(*(void *const *)qualifier);
        }
        if (v.text) {
            void *string = cf_string(v.text);
            if (!string)
                return kUnspecified;
            *(void **)data = string;
        } else if (v.size) {
            memcpy(data, &v.as, v.size);
        }
    }
    *size = v.size;
    return 0;
}

OSStatus AudioObjectIsPropertySettable(AudioObjectID object, const AudioObjectPropertyAddress *address,
                                       unsigned char *settable)
{
    struct value v;
    OSStatus status = describe(object, address, &v);
    if (status)
        return status;
    if (!settable)
        return kParamError;
    *settable = object == NULL_DEVICE && address->mSelector == 'fsiz';
    return 0;
}

OSStatus AudioObjectSetPropertyData(AudioObjectID object, const AudioObjectPropertyAddress *address,
                                    u32 qualifier_size, const void *qualifier, u32 size, const void *data)
{
    struct value v;
    OSStatus status = describe(object, address, &v);
    if (status)
        return status;
    if (object != NULL_DEVICE || address->mSelector != 'fsiz')
        return kUnsupportedOperation;
    if (size != sizeof(u32) || !data)
        return kBadSize;
    u32 frames = *(const u32 *)data;
    if (frames < NULL_FRAMES_MIN)
        frames = NULL_FRAMES_MIN;
    if (frames > NULL_FRAMES_MAX)
        frames = NULL_FRAMES_MAX;
    pthread_mutex_lock(&lock);
    buffer_frames = frames;
    pthread_mutex_unlock(&lock);
    return 0;
}
/* END_NULL_AUDIO_PROPERTIES */

/* START_NULL_AUDIO_LISTENERS
 * Contract: listeners are kept so that removal is answered truthfully. Nothing the device reports changes by
 * itself, so none is called. */
struct listener {
    struct listener *next;
    AudioObjectID object;
    AudioObjectPropertyAddress address;
    const void *call, *context; /* proc and client data, or block and queue */
};

static struct listener *listeners;

static OSStatus add_listener(AudioObjectID object, const AudioObjectPropertyAddress *address, const void *call,
                             const void *context)
{
    if (object < 1 || object > NULL_STREAM)
        return kBadObject;
    if (!address || !call)
        return kIllegalOperation;
    struct listener *l = calloc(1, sizeof(*l));
    if (!l)
        return kUnspecified;
    l->object = object;
    l->address = *address;
    l->call = call;
    l->context = context;
    pthread_mutex_lock(&lock);
    l->next = listeners;
    listeners = l;
    pthread_mutex_unlock(&lock);
    return 0;
}

static OSStatus remove_listener(AudioObjectID object, const AudioObjectPropertyAddress *address, const void *call,
                                const void *context)
{
    if (object < 1 || object > NULL_STREAM)
        return kBadObject;
    if (!address || !call)
        return kIllegalOperation;
    OSStatus status = kIllegalOperation;
    pthread_mutex_lock(&lock);
    for (struct listener **at = &listeners; *at; at = &(*at)->next) {
        struct listener *l = *at;
        if (l->object == object && l->address.mSelector == address->mSelector && l->address.mScope == address->mScope
            && l->address.mElement == address->mElement && l->call == call && l->context == context) {
            *at = l->next;
            free(l);
            status = 0;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    return status;
}

OSStatus AudioObjectAddPropertyListener(AudioObjectID object, const AudioObjectPropertyAddress *address,
                                        const void *proc, const void *client)
{
    return add_listener(object, address, proc, client);
}

OSStatus AudioObjectRemovePropertyListener(AudioObjectID object, const AudioObjectPropertyAddress *address,
                                           const void *proc, const void *client)
{
    return remove_listener(object, address, proc, client);
}

OSStatus AudioObjectAddPropertyListenerBlock(AudioObjectID object, const AudioObjectPropertyAddress *address,
                                             const void *queue, const void *block)
{
    return add_listener(object, address, block, queue);
}

OSStatus AudioObjectRemovePropertyListenerBlock(AudioObjectID object, const AudioObjectPropertyAddress *address,
                                                const void *queue, const void *block)
{
    return remove_listener(object, address, block, queue);
}
/* END_NULL_AUDIO_LISTENERS */

/* START_NULL_AUDIO_REFUSALS
 * Contract: there is nothing to aggregate or to tap, and success would promise a device that does not exist. */
OSStatus AudioHardwareCreateAggregateDevice(const void *description, AudioObjectID *device)
{
    if (device)
        *device = 0;
    return kUnsupportedOperation;
}

OSStatus AudioHardwareDestroyAggregateDevice(AudioObjectID device)
{
    return kBadObject;
}

OSStatus AudioHardwareCreateProcessTap(const void *description, AudioObjectID *tap)
{
    if (tap)
        *tap = 0;
    return kUnsupportedOperation;
}

OSStatus AudioHardwareDestroyProcessTap(AudioObjectID tap)
{
    return kBadObject;
}
/* END_NULL_AUDIO_REFUSALS */
