/* null-audio-probe: the output device of a machine without sound: CoreAudio describes it honestly and the output
 * unit renders against its clock.
 *
 * With stubs that answer 0 and write nothing, the first case is the one that says so: the default output device
 * stays kAudioObjectUnknown. Clock cases compare the time stamps of the render calls with each other, not with
 * the wall clock, so a busy machine does not redden them.
 *
 * PROBE-LINK: System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
 * PROBE-LINK: usr/lib/CoreAudioExtras.dylib
 * PROBE-LINK: System/Library/Frameworks/AudioUnit.framework/Versions/A/AudioUnit */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <mach/mach_time.h>

typedef int32_t OSStatus;
typedef struct { uint32_t mSelector, mScope, mElement; } Address;
typedef struct { uint32_t mNumberChannels, mDataByteSize; void *mData; } Buffer;
typedef struct { uint32_t mNumberBuffers; Buffer mBuffers[8]; } BufferList;
typedef struct {
    double mSampleRate;
    uint32_t mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame,
        mBitsPerChannel, mReserved;
} Format;
typedef struct {
    double mSampleTime;
    uint64_t mHostTime;
    double mRateScalar;
    uint64_t mWordClockTime;
    uint32_t mSMPTETime[6];
    uint32_t mFlags, mReserved;
} Stamp;
typedef struct { double mMinimum, mMaximum; } Range;
typedef struct { void *mInputData; uint32_t mInputDataSize; void *mOutputData; uint32_t mOutputDataSize; } Translation;
typedef struct { uint32_t mChannelLayoutTag, mChannelBitmap, mNumberChannelDescriptions;
    struct { uint32_t mChannelLabel, mChannelFlags; float mCoordinates[3]; } mChannelDescriptions[2]; } Layout;
typedef struct { uint32_t type, subtype, manufacturer, flags, mask; } Description;
typedef OSStatus (*RenderProc)(void *, uint32_t *, const Stamp *, uint32_t, uint32_t, BufferList *);
typedef struct { RenderProc proc; void *context; } RenderCallback;
typedef void *Unit;
typedef OSStatus (*IOProc)(uint32_t, const Stamp *, const BufferList *, const Stamp *, BufferList *, const Stamp *,
                           void *);

extern void CFRelease(const void *);
extern unsigned char AudioObjectHasProperty(uint32_t, const Address *);
extern OSStatus AudioObjectIsPropertySettable(uint32_t, const Address *, unsigned char *);
extern OSStatus AudioObjectGetPropertyDataSize(uint32_t, const Address *, uint32_t, const void *, uint32_t *);
extern OSStatus AudioObjectGetPropertyData(uint32_t, const Address *, uint32_t, const void *, uint32_t *, void *);
extern OSStatus AudioObjectSetPropertyData(uint32_t, const Address *, uint32_t, const void *, uint32_t, const void *);
extern OSStatus AudioObjectAddPropertyListener(uint32_t, const Address *, void *, void *);
extern OSStatus AudioObjectRemovePropertyListener(uint32_t, const Address *, void *, void *);
extern OSStatus AudioObjectAddPropertyListenerBlock(uint32_t, const Address *, void *, void *);
extern OSStatus AudioObjectRemovePropertyListenerBlock(uint32_t, const Address *, void *, void *);
extern OSStatus AudioDeviceCreateIOProcID(uint32_t, IOProc, void *, void **);
extern OSStatus AudioDeviceDestroyIOProcID(uint32_t, void *);
extern OSStatus AudioDeviceStart(uint32_t, void *);
extern OSStatus AudioDeviceStop(uint32_t, void *);
extern OSStatus AudioHardwareCreateAggregateDevice(const void *, uint32_t *);
extern OSStatus AudioHardwareCreateProcessTap(const void *, uint32_t *);
extern const void *AudioComponentFindNext(const void *, const Description *);
extern OSStatus AudioComponentInstanceNew(const void *, Unit *);
extern OSStatus AudioComponentInstanceDispose(Unit);
extern OSStatus AudioUnitSetProperty(Unit, uint32_t, uint32_t, uint32_t, const void *, uint32_t);
extern OSStatus AudioUnitGetProperty(Unit, uint32_t, uint32_t, uint32_t, void *, uint32_t *);
extern OSStatus AudioUnitGetPropertyInfo(Unit, uint32_t, uint32_t, uint32_t, uint32_t *, unsigned char *);
extern OSStatus AudioUnitInitialize(Unit);
extern OSStatus AudioUnitUninitialize(Unit);
extern OSStatus AudioOutputUnitStart(Unit);
extern OSStatus AudioOutputUnitStop(Unit);

static int cases, failures;

static void check(const char *name, int passed, long long first, long long second)
{
    cases++;
    if (passed) {
        printf("NULL-AUDIO %s ok\n", name);
    } else {
        failures++;
        printf("NULL-AUDIO %s FAIL (%lld, %lld)\n", name, first, second);
    }
    fflush(stdout);
}

static OSStatus get(uint32_t object, uint32_t selector, uint32_t scope, void *data, uint32_t *size)
{
    Address address = { selector, scope, 0 };
    return AudioObjectGetPropertyData(object, &address, 0, NULL, size, data);
}

static uint32_t word(uint32_t object, uint32_t selector, uint32_t scope)
{
    uint32_t value = 0xdeadbeef, size = sizeof(value);
    return get(object, selector, scope, &value, &size) == 0 ? value : 0xdeadbeef;
}

static long long size_of(uint32_t object, uint32_t selector, uint32_t scope)
{
    Address address = { selector, scope, 0 };
    uint32_t size = 0;
    return AudioObjectGetPropertyDataSize(object, &address, 0, NULL, &size) == 0 ? (long long)size : -1;
}

static int has(uint32_t object, uint32_t selector, uint32_t scope)
{
    Address address = { selector, scope, 0 };
    return AudioObjectHasProperty(object, &address);
}

static double seconds(uint64_t ticks)
{
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    return (double)ticks * tb.numer / tb.denom / 1e9;
}

static void listener(void) {}
static void (^listener_block)(uint32_t, const Address *) = ^(uint32_t count, const Address *addresses) {};

static uint32_t test_device(void)
{
    uint32_t device = 0, input = 99, size = sizeof(device), stream = 0;
    OSStatus status = get(1, 'dOut', 'glob', &device, &size);
    check("default-output-device", status == 0 && device != 0, status, device);
    if (!device)
        return 0;
    size = sizeof(input);
    status = get(1, 'dIn ', 'glob', &input, &size);
    check("no-default-input-device", status == 0 && input == 0, status, input);
    check("device-list", size_of(1, 'dev#', 'glob') == 4 && word(1, 'dev#', 'glob') == device,
          size_of(1, 'dev#', 'glob'), word(1, 'dev#', 'glob'));

    const void *strings[4] = { 0 };
    uint32_t names[4] = { 'uid ', 'lnam', 'muid', 'lmak' };
    int got = 0;
    for (int i = 0; i < 4; i++) {
        size = sizeof(strings[i]);
        got += get(device, names[i], 'glob', &strings[i], &size) == 0 && strings[i];
    }
    check("device-strings", got == 4, got, 4);
    if (strings[0]) {
        const void *uid = strings[0];
        uint32_t by_uid = 0, by_qualifier = 0;
        Translation t = { &uid, sizeof(uid), &by_uid, sizeof(by_uid) };
        size = sizeof(t);
        status = get(1, 'duid', 'glob', &t, &size);
        check("device-for-uid", status == 0 && by_uid == device, status, by_uid);
        Address address = { 'uidd', 'glob', 0 };
        size = sizeof(by_qualifier);
        status = AudioObjectGetPropertyData(1, &address, sizeof(uid), &uid, &size, &by_qualifier);
        check("translate-uid", status == 0 && by_qualifier == device, status, by_qualifier);
    }
    for (int i = 0; i < 4; i++)
        if (strings[i])
            CFRelease(strings[i]);

    size = sizeof(stream);
    status = get(device, 'stm#', 'outp', &stream, &size);
    check("one-output-stream", status == 0 && stream && size == 4 && size_of(device, 'stm#', 'glob') == 4
          && size_of(device, 'stm#', 'inpt') == 0, stream, size_of(device, 'stm#', 'inpt'));
    check("output-stream-direction", word(stream, 'sdir', 'glob') == 0 && word(stream, 'term', 'glob') == 'spkr',
          word(stream, 'sdir', 'glob'), word(stream, 'term', 'glob'));
    check("transport-virtual", word(device, 'tran', 'glob') == 'virt', word(device, 'tran', 'glob'), 'virt');

    BufferList list;
    memset(&list, 0, sizeof(list));
    size = (uint32_t)size_of(device, 'slay', 'outp');
    status = size <= sizeof(list) ? get(device, 'slay', 'outp', &list, &size) : -1;
    check("stream-configuration", status == 0 && list.mNumberBuffers == 1 && list.mBuffers[0].mNumberChannels == 2,
          status, list.mBuffers[0].mNumberChannels);
    memset(&list, 0xff, sizeof(list));
    size = sizeof(list);
    status = get(device, 'slay', 'inpt', &list, &size);
    check("no-input-channels", status == 0 && list.mNumberBuffers == 0, status, list.mNumberBuffers);

    double rate = 0;
    size = sizeof(rate);
    status = get(device, 'nsrt', 'glob', &rate, &size);
    check("nominal-rate", status == 0 && rate == 48000 && size_of(device, 'nsrt', 'glob') == 8, (long long)rate,
          size_of(device, 'nsrt', 'glob'));
    Format format;
    memset(&format, 0, sizeof(format));
    size = sizeof(format);
    status = get(stream, 'sfmt', 'glob', &format, &size);
    check("stream-format", status == 0 && format.mFormatID == 'lpcm' && format.mFormatFlags == 9
          && format.mChannelsPerFrame == 2 && format.mBytesPerFrame == 8, format.mFormatFlags, format.mBytesPerFrame);

    Layout layout;
    memset(&layout, 0, sizeof(layout));
    size = (uint32_t)size_of(device, 'srnd', 'outp');
    status = size <= sizeof(layout) ? get(device, 'srnd', 'outp', &layout, &size) : -1;
    check("preferred-layout-stereo", status == 0 && layout.mNumberChannelDescriptions == 2
          && layout.mChannelDescriptions[0].mChannelLabel == 1 && layout.mChannelDescriptions[1].mChannelLabel == 2,
          status, layout.mNumberChannelDescriptions);

    Range range = { 0, 0 };
    size = sizeof(range);
    status = get(device, 'fsz#', 'outp', &range, &size);
    check("buffer-size-range", status == 0 && size == sizeof(range) && range.mMinimum <= 128 && range.mMaximum >= 4096,
          (long long)range.mMinimum, (long long)range.mMaximum);
    check("latencies", word(device, 'ltnc', 'outp') == 0 && word(stream, 'ltnc', 'outp') == 0,
          word(device, 'ltnc', 'outp'), word(stream, 'ltnc', 'outp'));

    check("no-data-source", !has(device, 'ssrc', 'outp') && word(device, 'ssrc', 'outp') == 0xdeadbeef,
          has(device, 'ssrc', 'outp'), 0);
    check("no-volume-or-mute", !has(device, 'volm', 'outp') && !has(device, 'mute', 'outp')
          && !has(device, 'nzca', 'inpt'), has(device, 'volm', 'outp'), has(device, 'mute', 'outp'));

    uint32_t value = 0;
    size = sizeof(value);
    status = get(device, 'zzzz', 'glob', &value, &size);
    check("unknown-property-refused", status == 'who?', status, 'who?');
    size = sizeof(value);
    status = get(9999, 'lnam', 'glob', &value, &size);
    check("unknown-object-refused", status == '!obj', status, '!obj');
    size = 4;
    status = get(device, 'nsrt', 'glob', &rate, &size);
    check("short-buffer-refused", status == '!siz', status, '!siz');

    Address name = { 'lnam', 'glob', 0 };
    unsigned char settable = 1;
    status = AudioObjectIsPropertySettable(device, &name, &settable);
    OSStatus written = AudioObjectSetPropertyData(device, &name, 0, NULL, sizeof(value), &value);
    check("read-only-refused", status == 0 && !settable && written != 0, settable, written);

    Address nominal = { 'nsrt', 'glob', 0 };
    OSStatus added = AudioObjectAddPropertyListener(device, &nominal, (void *)listener, &value);
    OSStatus removed = AudioObjectRemovePropertyListener(device, &nominal, (void *)listener, &value);
    OSStatus again = AudioObjectRemovePropertyListener(device, &nominal, (void *)listener, &value);
    check("listener-add-remove", added == 0 && removed == 0 && again != 0, removed, again);
    added = AudioObjectAddPropertyListenerBlock(device, &nominal, NULL, (void *)listener_block);
    removed = AudioObjectRemovePropertyListenerBlock(device, &nominal, NULL, (void *)listener_block);
    again = AudioObjectRemovePropertyListenerBlock(device, &nominal, NULL, (void *)listener_block);
    check("listener-block-add-remove", added == 0 && removed == 0 && again != 0, removed, again);

    uint32_t aggregate = 7, tap = 7;
    status = AudioHardwareCreateAggregateDevice(NULL, &aggregate);
    check("aggregate-refused", status != 0 && aggregate == 0, status, aggregate);
    status = AudioHardwareCreateProcessTap(NULL, &tap);
    check("tap-refused", status != 0 && tap == 0, status, tap);
    return device;
}

/* what the render calls of one client saw */
struct seen {
    pthread_mutex_t lock;
    uint32_t rate, channels, planar, frames;
    int calls, gaps, bad_stamps, early, bad_buffers, misaligned, inside, overlaps;
    double first_sample, last_sample, next_sample, largest_jump, worst_drift;
    uint64_t first_host, last_host;
    pthread_t thread;
    Unit unit;
    int stop_at, dispose_at, stall_at, hold_us;
};

static void seen_init(struct seen *s, uint32_t rate, uint32_t planar)
{
    memset(s, 0, sizeof(*s));
    pthread_mutex_init(&s->lock, NULL);
    s->rate = rate;
    s->planar = planar;
    s->channels = 2;
}

static int calls_of(struct seen *s)
{
    pthread_mutex_lock(&s->lock);
    int calls = s->calls;
    pthread_mutex_unlock(&s->lock);
    return calls;
}

static int inside_of(struct seen *s)
{
    pthread_mutex_lock(&s->lock);
    int inside = s->inside;
    pthread_mutex_unlock(&s->lock);
    return inside;
}

/* the HAL's buffers are 16 byte aligned, and a consumer may check that before it wraps them as vector data */
static int misaligned(const void *data)
{
    return ((uintptr_t)data & 15) != 0;
}

static void note(struct seen *s, const Stamp *stamp, uint32_t frames)
{
    if (stamp->mFlags != 7 || (s->calls && stamp->mHostTime <= s->last_host))
        s->bad_stamps++;
    if (mach_absolute_time() < stamp->mHostTime)
        s->early++;
    if (!s->calls) {
        s->first_sample = stamp->mSampleTime;
        s->first_host = stamp->mHostTime;
        s->thread = pthread_self();
    } else {
        double jump = stamp->mSampleTime - s->next_sample;
        if (jump < 0)
            s->bad_stamps++;
        else if (jump > 0)
            s->gaps++;
        if (jump > s->largest_jump)
            s->largest_jump = jump;
        double drift = seconds(stamp->mHostTime - s->first_host) - (stamp->mSampleTime - s->first_sample) / s->rate;
        if (drift < 0)
            drift = -drift;
        if (drift > s->worst_drift)
            s->worst_drift = drift;
    }
    s->last_sample = stamp->mSampleTime;
    s->next_sample = stamp->mSampleTime + frames;
    s->last_host = stamp->mHostTime;
    s->frames = frames;
    s->calls++;
}

static OSStatus render(void *context, uint32_t *flags, const Stamp *stamp, uint32_t bus, uint32_t frames,
                       BufferList *data)
{
    struct seen *s = context;
    pthread_mutex_lock(&s->lock);
    if (s->inside++)
        s->overlaps++;
    uint32_t buffers = s->planar ? s->channels : 1, each = s->planar ? 1 : s->channels;
    if (bus != 0 || data->mNumberBuffers != buffers)
        s->bad_buffers++;
    for (uint32_t i = 0; i < data->mNumberBuffers && i < 8; i++) {
        s->misaligned += misaligned(data->mBuffers[i].mData);
        if (data->mBuffers[i].mNumberChannels != each || data->mBuffers[i].mDataByteSize != frames * each * 4)
            s->bad_buffers++;
        else
            memset(data->mBuffers[i].mData, 0, data->mBuffers[i].mDataByteSize);
    }
    note(s, stamp, frames);
    int call = s->calls, hold = s->hold_us;
    Unit unit = s->unit;
    int stop = s->stop_at == call, dispose = s->dispose_at == call;
    if (s->stall_at == call)
        hold = 150000;
    pthread_mutex_unlock(&s->lock);
    if (stop)
        AudioOutputUnitStop(unit);
    if (dispose)
        AudioComponentInstanceDispose(unit);
    if (hold)
        usleep(hold);
    pthread_mutex_lock(&s->lock);
    s->inside--;
    pthread_mutex_unlock(&s->lock);
    return 0;
}

/* a busy machine takes longer, it does not fail: ten seconds at most */
static int wait_calls(struct seen *s, int calls)
{
    for (int i = 0; i < 2000 && calls_of(s) < calls; i++)
        usleep(5000);
    return calls_of(s) >= calls;
}

struct proc_seen { struct seen seen; int input_buffers, output_channels; };

static OSStatus io_proc(uint32_t device, const Stamp *now, const BufferList *input, const Stamp *input_time,
                        BufferList *output, const Stamp *output_time, void *context)
{
    struct proc_seen *p = context;
    pthread_mutex_lock(&p->seen.lock);
    p->input_buffers = input ? (int)input->mNumberBuffers : -1;
    p->output_channels = output && output->mNumberBuffers == 1 ? (int)output->mBuffers[0].mNumberChannels : -1;
    if (p->output_channels == 2)
        p->seen.misaligned += misaligned(output->mBuffers[0].mData);
    note(&p->seen, output_time, output ? output->mBuffers[0].mDataByteSize / 8 : 0);
    pthread_mutex_unlock(&p->seen.lock);
    return 0;
}

static void test_io_proc(uint32_t device)
{
    static struct proc_seen p;
    seen_init(&p.seen, 48000, 0);
    void *id = NULL;
    OSStatus created = AudioDeviceCreateIOProcID(device, io_proc, &p, &id);
    OSStatus started = created == 0 ? AudioDeviceStart(device, id) : -1;
    check("ioproc-start", created == 0 && id && started == 0, created, started);
    if (started)
        return;
    int arrived = wait_calls(&p.seen, 20);
    uint32_t running = word(device, 'goin', 'glob');
    OSStatus stopped = AudioDeviceStop(device, id);
    int calls = calls_of(&p.seen);
    usleep(60000);
    check("ioproc-clock", arrived && !p.seen.bad_stamps && !p.seen.early && p.seen.worst_drift < 0.001,
          p.seen.bad_stamps, (long long)(p.seen.worst_drift * 1e6));
    check("ioproc-buffers", p.input_buffers == 0 && p.output_channels == 2, p.input_buffers, p.output_channels);
    check("ioproc-buffers-aligned", p.seen.calls && !p.seen.misaligned, p.seen.misaligned, p.seen.calls);
    check("device-is-running", running == 1 && word(device, 'goin', 'glob') == 0, running,
          word(device, 'goin', 'glob'));
    check("ioproc-stop", stopped == 0 && calls_of(&p.seen) == calls, calls, calls_of(&p.seen));
    check("ioproc-destroy", AudioDeviceDestroyIOProcID(device, id) == 0 && AudioDeviceStart(device, id) != 0, 0, 0);
}

static const void *output_component(uint32_t subtype)
{
    Description wanted = { 'auou', subtype, 'appl', 0, 0 };
    return AudioComponentFindNext(NULL, &wanted);
}

static void float_format(Format *f, uint32_t rate, uint32_t planar)
{
    memset(f, 0, sizeof(*f));
    f->mSampleRate = rate;
    f->mFormatID = 'lpcm';
    f->mFormatFlags = 1 | 8 | (planar ? 32 : 0);
    f->mBytesPerPacket = f->mBytesPerFrame = planar ? 4 : 8;
    f->mFramesPerPacket = 1;
    f->mChannelsPerFrame = 2;
    f->mBitsPerChannel = 32;
}

/* a configured and initialized unit that renders into `s` */
static Unit open_unit(uint32_t device, struct seen *s)
{
    Unit unit = NULL;
    const void *component = output_component('ahal');
    if (!component || AudioComponentInstanceNew(component, &unit) || !unit)
        return NULL;
    uint32_t off = 0, on = 1;
    Format format;
    float_format(&format, s->rate, s->planar);
    RenderCallback callback = { render, s };
    OSStatus status = AudioUnitSetProperty(unit, 2003, 1, 1, &off, sizeof(off));
    status |= AudioUnitSetProperty(unit, 2003, 2, 0, &on, sizeof(on));
    status |= AudioUnitSetProperty(unit, 2000, 0, 0, &device, sizeof(device));
    status |= AudioUnitSetProperty(unit, 8, 1, 0, &format, sizeof(format));
    status |= AudioUnitSetProperty(unit, 23, 1, 0, &callback, sizeof(callback));
    status |= AudioUnitInitialize(unit);
    s->unit = unit;
    return status ? NULL : unit;
}

static void close_unit(Unit unit)
{
    AudioOutputUnitStop(unit);
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
}

static void test_unit_setup(uint32_t device)
{
    Description any = { 'auou', 0, 'appl', 0, 0 };
    const void *first = AudioComponentFindNext(NULL, &any);
    const void *second = first ? AudioComponentFindNext(first, &any) : NULL;
    check("output-components", output_component('ahal') && output_component('def ') && first && second
          && !AudioComponentFindNext(second, &any), first != NULL, second != NULL);

    static struct seen s;
    seen_init(&s, 48000, 1);
    Unit unit = open_unit(device, &s);
    check("unit-setup", unit != NULL, 0, 0);
    if (!unit)
        return;
    uint32_t frames = 256, size = sizeof(frames), got = 0;
    OSStatus set = AudioUnitSetProperty(unit, 'fsiz', 0, 0, &frames, sizeof(frames));
    OSStatus read = AudioUnitGetProperty(unit, 'fsiz', 0, 0, &got, &size);
    check("unit-buffer-size", set == 0 && read == 0 && got == 256 && word(device, 'fsiz', 'glob') == 256, set, got);

    Layout layout = { 0, 0, 2, { { 1, 0, { 0 } }, { 2, 0, { 0 } } } };
    set = AudioUnitSetProperty(unit, 19, 1, 0, &layout, sizeof(layout));
    memset(&layout, 0, sizeof(layout));
    size = 0;
    read = AudioUnitGetPropertyInfo(unit, 19, 2, 0, &size, NULL);
    if (read == 0 && size <= sizeof(layout))
        read = AudioUnitGetProperty(unit, 19, 2, 0, &layout, &size);
    check("unit-channel-layout", set == 0 && read == 0 && layout.mNumberChannelDescriptions == 2, set, read);

    double latency = -1;
    size = sizeof(latency);
    read = AudioUnitGetProperty(unit, 12, 0, 0, &latency, &size);
    check("unit-latency", read == 0 && latency == 0, read, (long long)(latency * 1e6));

    uint32_t on = 1, none = 0;
    set = AudioUnitSetProperty(unit, 2003, 1, 1, &on, sizeof(on));
    OSStatus other = AudioUnitSetProperty(unit, 2000, 0, 0, &none, sizeof(none));
    check("input-refused", set != 0 && other != 0, set, other);
    Format integer;
    float_format(&integer, 48000, 0);
    integer.mFormatFlags = 4 | 8;
    set = AudioUnitSetProperty(unit, 8, 1, 0, &integer, sizeof(integer));
    check("integer-format-refused", set == -10868, set, -10868);
    AudioUnitUninitialize(unit);
    set = AudioOutputUnitStart(unit);
    check("start-before-initialize-refused", set == -10867, set, -10867);
    AudioComponentInstanceDispose(unit);
}

static void test_render(uint32_t device)
{
    static struct seen planar, other;
    seen_init(&planar, 48000, 1);
    seen_init(&other, 44100, 0);
    Unit a = open_unit(device, &planar), b = open_unit(device, &other);
    if (!a || !b) {
        check("render-units", 0, a != NULL, b != NULL);
        return;
    }
    OSStatus started = AudioOutputUnitStart(a) | AudioOutputUnitStart(a) | AudioOutputUnitStart(b);
    check("unit-start-twice", started == 0, started, 0);
    /* a fifth of a second of 256 frame calls */
    int arrived = wait_calls(&planar, 40) && wait_calls(&other, 40);
    check("render-calls-arrive", arrived, calls_of(&planar), calls_of(&other));

    pthread_mutex_lock(&planar.lock);
    planar.stall_at = planar.calls + 1;
    int after = planar.stall_at + 5;
    pthread_mutex_unlock(&planar.lock);
    wait_calls(&planar, after);
    OSStatus stopped = AudioOutputUnitStop(a) | AudioOutputUnitStop(a) | AudioOutputUnitStop(b);
    int calls = calls_of(&planar);
    usleep(60000);
    check("unit-stop-twice", stopped == 0 && calls_of(&planar) == calls && !inside_of(&planar), calls,
          calls_of(&planar));

    check("render-time-stamps", !planar.bad_stamps && !planar.early && planar.worst_drift < 0.001,
          planar.bad_stamps, (long long)(planar.worst_drift * 1e6));
    check("render-buffers-planar", !planar.bad_buffers && planar.frames == 256, planar.bad_buffers, planar.frames);
    check("render-buffers-aligned", !planar.misaligned && !other.misaligned, planar.misaligned, other.misaligned);
    /* 150 ms were lost in one call: the clock skips them, it does not call for each missed period */
    check("late-periods-skipped", planar.largest_jump >= 4800, (long long)planar.largest_jump, planar.gaps);
    check("render-44100-interleaved", !other.bad_stamps && !other.early && !other.bad_buffers
          && other.worst_drift < 0.001 && other.frames >= 235 && other.frames <= 236,
          other.frames, (long long)(other.worst_drift * 1e6));
    check("one-clock-thread", pthread_equal(planar.thread, other.thread)
          && !pthread_equal(planar.thread, pthread_self()), 0, 0);
    close_unit(a);
    close_unit(b);
}

/* a period that is no multiple of four frames: every channel buffer still starts on a 16 byte boundary */
static void test_odd_period(uint32_t device)
{
    static struct seen s;
    seen_init(&s, 48000, 1);
    Unit unit = open_unit(device, &s);
    uint32_t frames = 441, before = word(device, 'fsiz', 'glob');
    Address address = { 'fsiz', 'glob', 0 };
    OSStatus status = unit ? AudioObjectSetPropertyData(device, &address, 0, NULL, sizeof(frames), &frames) : -1;
    if (status == 0)
        status = AudioOutputUnitStart(unit);
    int arrived = status == 0 && wait_calls(&s, 3);
    if (unit)
        close_unit(unit);
    AudioObjectSetPropertyData(device, &address, 0, NULL, sizeof(before), &before);
    check("odd-period-aligned", arrived && s.frames == 441 && !s.bad_buffers && !s.misaligned, s.misaligned, s.frames);
}

static void test_stop_contract(uint32_t device)
{
    static struct seen s;
    seen_init(&s, 48000, 1);
    s.hold_us = 80000;
    Unit unit = open_unit(device, &s);
    if (!unit) {
        check("stop-units", 0, 0, 0);
        return;
    }
    AudioOutputUnitStart(unit);
    for (int i = 0; i < 2000 && !inside_of(&s); i++)
        usleep(1000);
    OSStatus status = AudioOutputUnitStop(unit);
    check("stop-waits-for-render", status == 0 && calls_of(&s) && !inside_of(&s), calls_of(&s), inside_of(&s));
    AudioOutputUnitStart(unit);
    wait_calls(&s, calls_of(&s) + 2);
    for (int i = 0; i < 2000 && !inside_of(&s); i++)
        usleep(1000);
    status = AudioComponentInstanceDispose(unit);
    int calls = calls_of(&s);
    check("dispose-waits-for-render", status == 0 && !inside_of(&s) && !s.overlaps, inside_of(&s), s.overlaps);
    usleep(120000);
    check("no-render-after-dispose", calls_of(&s) == calls, calls, calls_of(&s));

    static struct seen quick;
    seen_init(&quick, 48000, 1);
    unit = open_unit(device, &quick);
    OSStatus failed = 0;
    for (int i = 0; unit && i < 200; i++)
        failed |= AudioOutputUnitStart(unit) | AudioOutputUnitStop(unit);
    check("start-stop-200-times", unit && !failed && !quick.overlaps && !inside_of(&quick), failed, quick.overlaps);
    if (unit)
        close_unit(unit);

    static struct seen itself;
    seen_init(&itself, 48000, 1);
    itself.stop_at = 5;
    unit = open_unit(device, &itself);
    if (!unit)
        return;
    AudioOutputUnitStart(unit);
    int arrived = wait_calls(&itself, 5);
    usleep(80000);
    uint32_t running = 1, size = sizeof(running);
    AudioUnitGetProperty(unit, 2001, 0, 0, &running, &size);
    check("stop-from-render", arrived && calls_of(&itself) == 5 && !running, calls_of(&itself), running);
    OSStatus restarted = AudioOutputUnitStart(unit);
    check("restart-after-stop-from-render", restarted == 0 && wait_calls(&itself, 8), restarted, calls_of(&itself));
    close_unit(unit);

    static struct seen gone;
    seen_init(&gone, 48000, 1);
    gone.dispose_at = 3;
    unit = open_unit(device, &gone);
    if (!unit)
        return;
    AudioOutputUnitStart(unit);
    arrived = wait_calls(&gone, 3);
    usleep(80000);
    check("dispose-from-render", arrived && calls_of(&gone) == 3 && !inside_of(&gone), calls_of(&gone),
          inside_of(&gone));
}

int main(void)
{
    uint32_t device = test_device();
    if (device) {
        test_io_proc(device);
        test_unit_setup(device);
        test_render(device);
        test_odd_period(device);
        test_stop_contract(device);
    }
    if (failures) {
        printf("PROBE-FAIL null-audio: %d of %d cases\n", failures, cases);
        return 1;
    }
    printf("PROBE-OK null-audio: %d cases\n", cases);
    return 0;
}
