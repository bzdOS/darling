/* AudioUnit behaviour: the HAL output unit over the null device of CoreAudio.
 *
 * The unit has no clock and no thread of its own: started, it is an IOProc of the device, so device state and
 * the rules of stopping live in CoreAudio alone. What it renders is discarded. Input is refused. */
#include "../null-audio.h"

/* START_NULL_AUDIO_UNIT */
typedef OSStatus (*AURenderCallback)(void *, u32 *, const AudioTimeStamp *, u32, u32, AudioBufferList *);
typedef struct { AURenderCallback inputProc; void *inputProcRefCon; } AURenderCallbackStruct;
typedef struct { u32 componentType, componentSubType, componentManufacturer, componentFlags,
    componentFlagsMask; } AudioComponentDescription;

#define UNIT_CHANNELS_MAX 8u
#define SLICE_FRAMES_MAX 4096u /* one render call; MaximumFramesPerSlice may ask for less */
#define UNIT_MAGIC 0x6e756c6cu

struct unit {
    u32 magic, refs;
    int initialized, running, output_enabled;
    u32 max_frames;
    AudioStreamBasicDescription format; /* what the callback fills: input scope of element 0 */
    AURenderCallbackStruct callback;
    void *io_proc;
    int based;
    u64 base; /* device sample of the first cycle since the start */
    pthread_mutex_t switch_lock; /* serializes Start/Stop of this unit only */
    int in_render;               /* the clock thread is inside this unit's callback */
    pthread_t render_tid;
    __attribute__((aligned(16))) float samples[SLICE_FRAMES_MAX * UNIT_CHANNELS_MAX];
};

static pthread_mutex_t unit_lock = PTHREAD_MUTEX_INITIALIZER;

static struct {
    OSStatus (*create)(AudioObjectID, AudioDeviceIOProc, void *, void **);
    OSStatus (*destroy)(AudioObjectID, void *);
    OSStatus (*start)(AudioObjectID, void *);
    OSStatus (*stop)(AudioObjectID, void *);
    OSStatus (*get)(AudioObjectID, const AudioObjectPropertyAddress *, u32, const void *, u32 *, void *);
    OSStatus (*set)(AudioObjectID, const AudioObjectPropertyAddress *, u32, const void *, u32, const void *);
} hal;

#define CORE_AUDIO "/System/Library/Frameworks/CoreAudio.framework/Versions/A/CoreAudio"

static int hal_open(void)
{
    void *image = dlopen(CORE_AUDIO, RTLD_LAZY);
    if (!image)
        return 0;
    pthread_mutex_lock(&unit_lock);
    if (!hal.set) {
        hal.create = dlsym(image, "AudioDeviceCreateIOProcID");
        hal.destroy = dlsym(image, "AudioDeviceDestroyIOProcID");
        hal.start = dlsym(image, "AudioDeviceStart");
        hal.stop = dlsym(image, "AudioDeviceStop");
        hal.get = dlsym(image, "AudioObjectGetPropertyData");
        hal.set = dlsym(image, "AudioObjectSetPropertyData");
    }
    int found = hal.create && hal.destroy && hal.start && hal.stop && hal.get && hal.set;
    pthread_mutex_unlock(&unit_lock);
    return found;
}

static const u32 subtypes[] = { 'ahal', 'def ' }; /* a component is the address of its entry */
#define COMPONENTS (sizeof(subtypes) / sizeof(subtypes[0]))

static usize component_index(const void *component)
{
    usize i = 0;
    while (i < COMPONENTS && component != &subtypes[i])
        i++;
    return i;
}

const void *AudioComponentFindNext(const void *previous, const AudioComponentDescription *wanted)
{
    if (!wanted || (wanted->componentFlags & wanted->componentFlagsMask))
        return NULL;
    if ((wanted->componentType && wanted->componentType != 'auou')
        || (wanted->componentManufacturer && wanted->componentManufacturer != 'appl'))
        return NULL;
    usize i = previous ? component_index(previous) + 1 : 0;
    for (; i < COMPONENTS; i++)
        if (!wanted->componentSubType || wanted->componentSubType == subtypes[i])
            return &subtypes[i];
    return NULL;
}

static void client_format(AudioStreamBasicDescription *f)
{
    memset(f, 0, sizeof(*f));
    f->mSampleRate = NULL_RATE;
    f->mFormatID = kFormatLinearPCM;
    f->mFormatFlags = kFormatFlagIsFloat | kFormatFlagIsPacked | kFormatFlagIsNonInterleaved;
    f->mBytesPerPacket = f->mBytesPerFrame = sizeof(float);
    f->mFramesPerPacket = 1;
    f->mChannelsPerFrame = NULL_CHANNELS;
    f->mBitsPerChannel = 32;
}

/* native float PCM, interleaved or not, at a whole sample rate */
static int format_supported(const AudioStreamBasicDescription *f)
{
    u32 channels = f->mChannelsPerFrame;
    if (f->mFormatID != kFormatLinearPCM || f->mBitsPerChannel != 32 || f->mFramesPerPacket != 1
        || !(f->mFormatFlags & kFormatFlagIsFloat) || (f->mFormatFlags & kFormatFlagIsBigEndian))
        return 0;
    if (channels < 1 || channels > UNIT_CHANNELS_MAX)
        return 0;
    u32 frame = (f->mFormatFlags & kFormatFlagIsNonInterleaved) ? 1 : channels;
    if (f->mBytesPerFrame != frame * sizeof(float) || f->mBytesPerPacket != f->mBytesPerFrame)
        return 0;
    return f->mSampleRate >= 1 && f->mSampleRate <= 768000 && f->mSampleRate == (double)(u32)f->mSampleRate;
}

static int is_unit(const struct unit *u)
{
    return u && u->magic == UNIT_MAGIC;
}

/* unit_lock held */
static void release(struct unit *u)
{
    if (--u->refs == 0)
        free(u);
}

/* device frames -> unit frames, the same for the end of one cycle and the start of the next */
static u64 unit_frames(u64 device_frames, u32 rate)
{
    return device_frames / NULL_RATE * rate + device_frames % NULL_RATE * rate / NULL_RATE;
}

/* The IOProc of a started unit. Sample time counts the unit's own frames from the start and jumps over what the
 * device skipped; host time is the device's, so the two keep one ratio. The callback may stop, restart or
 * dispose the unit. */
static OSStatus render(AudioObjectID device, const AudioTimeStamp *now, const AudioBufferList *input,
                       const AudioTimeStamp *input_time, AudioBufferList *output, const AudioTimeStamp *output_time,
                       void *context)
{
    struct unit *u = context;
    pthread_mutex_lock(&unit_lock);
    if (!u->running) {
        pthread_mutex_unlock(&unit_lock);
        return 0;
    }
    u->refs++;
    u32 device_frames = output->mBuffers[0].mDataByteSize / (NULL_CHANNELS * sizeof(float));
    u64 device_sample = (u64)output_time->mSampleTime;
    if (!u->based) {
        u->base = device_sample;
        u->based = 1;
    }
    AudioStreamBasicDescription format = u->format;
    AURenderCallbackStruct callback = u->output_enabled ? u->callback : (AURenderCallbackStruct){ 0 };
    u32 slice = u->max_frames < SLICE_FRAMES_MAX ? u->max_frames : SLICE_FRAMES_MAX;
    u32 rate = (u32)format.mSampleRate;
    u64 first = unit_frames(device_sample - u->base, rate);
    u64 end = unit_frames(device_sample - u->base + device_frames, rate);
    pthread_mutex_unlock(&unit_lock);

    int planar = (format.mFormatFlags & kFormatFlagIsNonInterleaved) != 0;
    u32 channels = format.mChannelsPerFrame;
    u64 rel0 = device_sample - u->base;
    float *dst = output->mBuffers[0].mData;
    for (u64 at = first; at < end && callback.inputProc;) {
        u32 frames = end - at > slice ? slice : (u32)(end - at);
        /* every channel buffer is 16 byte aligned, as the HAL's are: a consumer may refuse any other */
        u32 stride = (frames + 3) & ~3u;
        struct { u32 mNumberBuffers; AudioBuffer mBuffers[UNIT_CHANNELS_MAX]; } list;
        memset(&list, 0, sizeof(list));
        list.mNumberBuffers = planar ? channels : 1;
        for (u32 i = 0; i < list.mNumberBuffers; i++) {
            list.mBuffers[i].mNumberChannels = planar ? 1 : channels;
            list.mBuffers[i].mDataByteSize = frames * (planar ? 1 : channels) * (u32)sizeof(float);
            list.mBuffers[i].mData = u->samples + (usize)i * stride;
        }
        memset(u->samples, 0, (usize)stride * channels * sizeof(float));
        AudioTimeStamp stamp = *output_time;
        stamp.mSampleTime = (double)at;
        stamp.mHostTime += ticks_of_frames(at - first, rate);
        u32 flags = 0;
        pthread_mutex_lock(&unit_lock);
        u->in_render = 1;
        u->render_tid = pthread_self();
        pthread_mutex_unlock(&unit_lock);
        callback.inputProc(callback.inputProcRefCon, &flags, &stamp, 0, frames, (AudioBufferList *)&list);
        pthread_mutex_lock(&unit_lock);
        u->in_render = 0;
        pthread_mutex_unlock(&unit_lock);
        u64 d0 = (at * NULL_RATE + rate - 1) / rate;
        u64 d1 = ((at + frames) * NULL_RATE + rate - 1) / rate;
        if (d0 <= rel0)
            d0 = 0;
        else
            d0 -= rel0;
        if (d1 <= rel0)
            d1 = 0;
        else
            d1 -= rel0;
        if (d1 > device_frames)
            d1 = device_frames;
        if (d0 < d1) {
            /* client format -> the device's 48000 Hz stereo float, with amplitude clamped */
            for (u64 d = d0; d < d1; d++) {
                usize si = (usize)(unit_frames(rel0 + d, rate) - at);
                float l, r;
                if (planar) {
                    l = ((const float *)list.mBuffers[0].mData)[si];
                    r = channels > 1 ? ((const float *)list.mBuffers[1].mData)[si] : l;
                } else {
                    const float *p = (const float *)list.mBuffers[0].mData;
                    l = p[si * channels];
                    r = channels > 1 ? p[si * channels + 1] : l;
                }
                dst[d * NULL_CHANNELS] = clamp_float(l);
                dst[d * NULL_CHANNELS + 1] = clamp_float(r);
            }
        }
        at += frames;
        pthread_mutex_lock(&unit_lock);
        int running = u->running;
        pthread_mutex_unlock(&unit_lock);
        if (!running)
            break;
    }

    pthread_mutex_lock(&unit_lock);
    release(u);
    pthread_mutex_unlock(&unit_lock);
    return 0;
}

OSStatus AudioComponentInstanceNew(const void *component, struct unit **instance)
{
    if (component_index(component) == COMPONENTS || !instance)
        return kParamError;
    if (!hal_open())
        return kUnitFailedInitialization;
    struct unit *u = calloc(1, sizeof(*u));
    if (!u)
        return kUnitFailedInitialization;
    u->switch_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
    u->magic = UNIT_MAGIC;
    u->refs = 1;
    u->output_enabled = 1;
    u->max_frames = SLICE_FRAMES_MAX;
    client_format(&u->format);
    OSStatus status = hal.create(NULL_DEVICE, render, u, &u->io_proc);
    if (status) {
        free(u);
        return status;
    }
    *instance = u;
    return 0;
}

/* START_NULL_AUDIO_UNIT_SWITCH
 * Contract: unit_lock guards state and is never held across hal.start/hal.stop. Each unit has its own
 * switch_lock, so Start/Stop of another unit from a render callback cannot wait on a lock held by a thread
 * stuck in hal.stop for that callback. A call on the clock thread from inside the unit's own render callback
 * skips its own switch_lock too: that lock may be held by the outer Stop waiting in hal.stop for this very
 * callback to return. */
static int in_own_callback(struct unit *u)
{
    pthread_mutex_lock(&unit_lock);
    int yes = u->in_render && pthread_equal(pthread_self(), u->render_tid);
    pthread_mutex_unlock(&unit_lock);
    return yes;
}

OSStatus AudioOutputUnitStop(struct unit *u)
{
    if (!is_unit(u))
        return kParamError;
    int reentrant = in_own_callback(u);
    if (!reentrant)
        pthread_mutex_lock(&u->switch_lock);
    pthread_mutex_lock(&unit_lock);
    u->running = 0;
    pthread_mutex_unlock(&unit_lock);
    OSStatus status = hal.stop(NULL_DEVICE, u->io_proc); /* returns when no render is running */
    if (!reentrant)
        pthread_mutex_unlock(&u->switch_lock);
    return status;
}

OSStatus AudioOutputUnitStart(struct unit *u)
{
    if (!is_unit(u))
        return kParamError;
    int reentrant = in_own_callback(u);
    if (!reentrant)
        pthread_mutex_lock(&u->switch_lock);
    pthread_mutex_lock(&unit_lock);
    int initialized = u->initialized;
    if (initialized && !u->running) {
        u->running = 1;
        u->based = 0;
    }
    pthread_mutex_unlock(&unit_lock);
    /* also when running already: a Stop racing with a Start may have left the IOProc stopped */
    OSStatus status = initialized ? hal.start(NULL_DEVICE, u->io_proc) : kUnitUninitialized;
    if (status) {
        pthread_mutex_lock(&unit_lock);
        u->running = 0;
        pthread_mutex_unlock(&unit_lock);
    }
    if (!reentrant)
        pthread_mutex_unlock(&u->switch_lock);
    return status;
}
/* END_NULL_AUDIO_UNIT_SWITCH */

OSStatus AudioComponentInstanceDispose(struct unit *u)
{
    if (!is_unit(u))
        return kParamError;
    AudioOutputUnitStop(u);
    hal.destroy(NULL_DEVICE, u->io_proc);
    pthread_mutex_lock(&unit_lock);
    u->magic = 0;
    release(u);
    pthread_mutex_unlock(&unit_lock);
    return 0;
}

OSStatus AudioUnitInitialize(struct unit *u)
{
    if (!is_unit(u))
        return kParamError;
    pthread_mutex_lock(&unit_lock);
    u->initialized = 1;
    pthread_mutex_unlock(&unit_lock);
    return 0;
}

OSStatus AudioUnitUninitialize(struct unit *u)
{
    if (!is_unit(u))
        return kParamError;
    AudioOutputUnitStop(u);
    pthread_mutex_lock(&unit_lock);
    u->initialized = 0;
    pthread_mutex_unlock(&unit_lock);
    return 0;
}

OSStatus AudioUnitReset(struct unit *u, u32 scope, u32 element)
{
    return is_unit(u) ? 0 : kParamError; /* nothing is buffered */
}

/* pulls from the input side, which this unit does not have */
OSStatus AudioUnitRender(struct unit *u, u32 *flags, const AudioTimeStamp *time, u32 bus, u32 frames,
                         AudioBufferList *data)
{
    return is_unit(u) ? kUnitCannotDoInCurrentContext : kParamError;
}

/* unit_lock held */
static OSStatus set_property(struct unit *u, u32 id, u32 scope, u32 element, const void *data, u32 size)
{
    u32 word = data && size >= sizeof(u32) ? *(const u32 *)data : 0;
    if (!data)
        return kParamError;
    switch (id) {
    case 8: /* StreamFormat */
        if (scope != 1)
            return scope == 2 ? kUnitNotWritable : kUnitInvalidScope;
        if (element != 0)
            return kUnitInvalidElement;
        if (size < sizeof(u->format))
            return kUnitInvalidPropertyValue;
        if (!format_supported(data))
            return kUnitFormatNotSupported;
        if (u->running)
            return kUnitCannotDoInCurrentContext;
        memcpy(&u->format, data, sizeof(u->format));
        return 0;
    case 23: /* SetRenderCallback */
        if (scope > 1)
            return kUnitInvalidScope;
        if (element != 0)
            return kUnitInvalidElement;
        if (size < sizeof(u->callback))
            return kUnitInvalidPropertyValue;
        memcpy(&u->callback, data, sizeof(u->callback));
        return 0;
    case 19: /* AudioChannelLayout: the order of channels that are discarded */
        if (scope != 1 || element != 0)
            return kUnitInvalidScope;
        return size < 3 * sizeof(u32) ? kUnitInvalidPropertyValue : 0;
    }
    if (size < sizeof(u32))
        return kUnitInvalidPropertyValue;
    switch (id) {
    case 14: /* MaximumFramesPerSlice */
        if (!word)
            return kUnitInvalidPropertyValue;
        if (u->running)
            return kUnitCannotDoInCurrentContext;
        u->max_frames = word;
        return 0;
    case 51: /* ShouldAllocateBuffer */
        return 0;
    case 2000: /* CurrentDevice */
        return word == NULL_DEVICE ? 0 : kBadDevice;
    case 2003: /* EnableIO */
        if (scope == 1 && element == 1) /* the input side */
            return word ? kUnitInvalidPropertyValue : 0;
        if (scope == 2 && element == 0) {
            u->output_enabled = word != 0;
            return 0;
        }
        return kUnitInvalidElement;
    }
    return kUnitInvalidProperty;
}

OSStatus AudioUnitSetProperty(struct unit *u, u32 id, u32 scope, u32 element, const void *data, u32 size)
{
    if (!is_unit(u))
        return kParamError;
    if (id == 'fsiz') { /* the unit passes its device's property through */
        AudioObjectPropertyAddress address = { id, kScopeGlobal, 0 };
        return hal.set(NULL_DEVICE, &address, 0, NULL, size, data);
    }
    pthread_mutex_lock(&unit_lock);
    OSStatus status = set_property(u, id, scope, element, data, size);
    pthread_mutex_unlock(&unit_lock);
    return status;
}

union unit_value {
    u32 word;
    double number;
    AudioStreamBasicDescription format;
    StereoLayout layout;
    AudioValueRange range;
};

/* the one description behind AudioUnitGetProperty and AudioUnitGetPropertyInfo */
static OSStatus describe(struct unit *u, u32 id, u32 scope, u32 element, union unit_value *v, u32 *size,
                         unsigned char *writable)
{
    memset(v, 0, sizeof(*v));
    *writable = 0;
    if (id == 'fsiz' || id == 'fsz#') {
        AudioObjectPropertyAddress address = { id, kScopeGlobal, 0 };
        *size = id == 'fsiz' ? sizeof(v->word) : sizeof(v->range);
        *writable = id == 'fsiz';
        u32 room = *size;
        return hal.get(NULL_DEVICE, &address, 0, NULL, &room, v);
    }
    OSStatus status = 0;
    pthread_mutex_lock(&unit_lock);
    switch (id) {
    case 8: /* StreamFormat: the client side of element 0, and what the device side takes */
        if (scope != 1 && scope != 2) {
            status = kUnitInvalidScope;
        } else if (element != 0) {
            status = kUnitInvalidElement;
        } else {
            if (scope == 1)
                v->format = u->format;
            else
                client_format(&v->format);
            *writable = scope == 1;
            *size = sizeof(v->format);
        }
        break;
    case 12: /* Latency in seconds: nothing is queued behind the callback */
        *size = sizeof(v->number);
        break;
    case 14:
        v->word = u->max_frames;
        *writable = 1;
        *size = sizeof(v->word);
        break;
    case 19: /* the device's layout: stereo */
        if (scope != 2 || element != 0) {
            status = kUnitInvalidScope;
        } else {
            v->layout.mNumberChannelDescriptions = 2;
            v->layout.mChannelDescriptions[0].mChannelLabel = 1;
            v->layout.mChannelDescriptions[1].mChannelLabel = 2;
            *size = sizeof(v->layout);
        }
        break;
    case 2000:
        v->word = NULL_DEVICE;
        *writable = 1;
        *size = sizeof(v->word);
        break;
    case 2001: /* IsRunning */
        v->word = u->running;
        *size = sizeof(v->word);
        break;
    case 2003:
        if ((scope == 1 && element == 1) || (scope == 2 && element == 0)) {
            v->word = scope == 2 ? u->output_enabled : 0;
            *writable = 1;
            *size = sizeof(v->word);
        } else {
            status = kUnitInvalidElement;
        }
        break;
    default:
        status = kUnitInvalidProperty;
    }
    pthread_mutex_unlock(&unit_lock);
    return status;
}

OSStatus AudioUnitGetProperty(struct unit *u, u32 id, u32 scope, u32 element, void *data, u32 *size)
{
    if (!is_unit(u) || !data || !size)
        return kParamError;
    union unit_value v;
    u32 wanted = 0;
    unsigned char writable;
    OSStatus status = describe(u, id, scope, element, &v, &wanted, &writable);
    if (status)
        return status;
    if (*size < wanted)
        return kParamError;
    memcpy(data, &v, wanted);
    *size = wanted;
    return 0;
}

OSStatus AudioUnitGetPropertyInfo(struct unit *u, u32 id, u32 scope, u32 element, u32 *size, unsigned char *writable)
{
    if (!is_unit(u))
        return kParamError;
    union unit_value v;
    u32 wanted = 0;
    unsigned char can_write;
    OSStatus status = describe(u, id, scope, element, &v, &wanted, &can_write);
    if (status)
        return status;
    if (size)
        *size = wanted;
    if (writable)
        *writable = can_write;
    return 0;
}
/* END_NULL_AUDIO_UNIT */
