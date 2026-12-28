/* audio-out-probe: the null output device sends its render stream to the host's libsndio.
 *
 * The fake sndiod server (build-freebsd/audio-out-fake-sndiod.c) listens at /tmp/sndio-0/sock0, the socket host
 * libsndio reaches with euid 0 inside darlingserver, and also writes one "SINK <n> ..." summary per connection
 * to a per-connection file next to its log, read by this guest through /Volumes/SystemRoot (or the path named in
 * AUDIO_OUT_SINK_LOG). Every line carries " token=<AUDIO_OUT_SINK_TOKEN>"; a summary without this run's token is
 * ignored, because a shared log left by another run must never answer for this one. Server and probe agree on the
 * order of connections: 1 refuse, 2 same rate stereo 16-bit, 3 other rate mono 16-bit, 4 mid-stream disconnect,
 * rest normal.
 *
 * PROBE-ENV: AUDIODEVICE=snd/0
 * PROBE-LINK: System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
 * PROBE-LINK: usr/lib/CoreAudioExtras.dylib
 * PROBE-LINK: System/Library/Frameworks/AudioUnit.framework/Versions/A/AudioUnit */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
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
typedef struct { uint32_t type, subtype, manufacturer, flags, mask; } Description;
typedef OSStatus (*RenderProc)(void *, uint32_t *, const Stamp *, uint32_t, uint32_t, BufferList *);
typedef struct { RenderProc proc; void *context; } RenderCallback;
typedef void *Unit;

extern OSStatus AudioObjectGetPropertyData(uint32_t, const Address *, uint32_t, const void *, uint32_t *, void *);
extern OSStatus AudioObjectSetPropertyData(uint32_t, const Address *, uint32_t, const void *, uint32_t, const void *);
extern const void *AudioComponentFindNext(const void *, const Description *);
extern OSStatus AudioComponentInstanceNew(const void *, Unit *);
extern OSStatus AudioComponentInstanceDispose(Unit);
extern OSStatus AudioUnitSetProperty(Unit, uint32_t, uint32_t, uint32_t, const void *, uint32_t);
extern OSStatus AudioUnitGetProperty(Unit, uint32_t, uint32_t, uint32_t, void *, uint32_t *);
extern OSStatus AudioUnitInitialize(Unit);
extern OSStatus AudioUnitUninitialize(Unit);
extern OSStatus AudioOutputUnitStart(Unit);
extern OSStatus AudioOutputUnitStop(Unit);

#define SINK_LOG "/Volumes/SystemRoot/tmp/audio-out-sink.log"
#define RATE 48000.0
#define SIN_C 0.9983418166140283 /* cos(2*pi*440/48000) */
#define SIN_S 0.057564026959567284 /* sin(2*pi*440/48000) */

static int cases, failures;

static void check(const char *name, int passed, long long first, long long second)
{
    cases++;
    if (!passed)
        failures++;
    printf("AUDIO-OUT %s %s (%lld, %lld)\n", name, passed ? "ok" : "FAIL", first, second);
    fflush(stdout);
}

struct seen {
    pthread_mutex_t lock;
    uint32_t frames;
    int calls, overlaps, bad_stamps, bad_buffers, misaligned, inside;
    double first_sample, next_sample, worst_drift, sine_c, sine_s;
    uint64_t first_host, last_host;
    Unit unit, other_unit;
    int stop_at, dispose_at, hold_us, stop_other_at;
};

static void seen_init(struct seen *s)
{
    memset(s, 0, sizeof(*s));
    pthread_mutex_init(&s->lock, NULL);
    s->sine_s = 1.0;
}

static int calls_of(struct seen *s)
{
    pthread_mutex_lock(&s->lock);
    int n = s->calls;
    pthread_mutex_unlock(&s->lock);
    return n;
}

static int inside_of(struct seen *s)
{
    pthread_mutex_lock(&s->lock);
    int n = s->inside;
    pthread_mutex_unlock(&s->lock);
    return n;
}

static double seconds(uint64_t ticks)
{
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    return (double)ticks * tb.numer / tb.denom / 1e9;
}

static OSStatus render(void *context, uint32_t *flags, const Stamp *stamp, uint32_t bus, uint32_t frames,
                       BufferList *data)
{
    struct seen *s = context;
    pthread_mutex_lock(&s->lock);
    if (s->inside++)
        s->overlaps++;
    int bad = bus != 0 || data->mNumberBuffers != 2;
    /* every channel of one callback starts at the same phase; the generator advances once per frame */
    double c0 = s->sine_c, sn0 = s->sine_s;
    for (uint32_t i = 0; i < data->mNumberBuffers && i < 8; i++) {
        if (((uintptr_t)data->mBuffers[i].mData & 15) || data->mBuffers[i].mNumberChannels != 1
            || data->mBuffers[i].mDataByteSize != frames * sizeof(float))
            bad++;
        float *p = data->mBuffers[i].mData;
        double c = c0, sn = sn0;
        for (uint32_t k = 0; k < frames; k++) {
            p[k] = (float)(0.8 * sn);
            double nc = c * SIN_C - sn * SIN_S;
            sn = c * SIN_S + sn * SIN_C;
            c = nc;
        }
    }
    {
        double c = c0, sn = sn0;
        for (uint32_t k = 0; k < frames; k++) {
            double nc = c * SIN_C - sn * SIN_S;
            sn = c * SIN_S + sn * SIN_C;
            c = nc;
        }
        s->sine_c = c;
        s->sine_s = sn;
    }
    s->bad_buffers += bad;
    if (s->calls && (stamp->mFlags != 7 || stamp->mHostTime <= s->last_host
                     || stamp->mSampleTime < s->next_sample
                     || mach_absolute_time() < stamp->mHostTime))
        s->bad_stamps++;
    if (!s->calls) {
        s->first_sample = stamp->mSampleTime;
        s->first_host = stamp->mHostTime;
    } else {
        double drift = seconds(stamp->mHostTime - s->first_host) - (stamp->mSampleTime - s->first_sample) / RATE;
        if (drift < 0)
            drift = -drift;
        if (drift > s->worst_drift)
            s->worst_drift = drift;
    }
    s->next_sample = stamp->mSampleTime + frames;
    s->last_host = stamp->mHostTime;
    s->frames = frames;
    int call = ++s->calls, hold = s->hold_us;
    Unit unit = s->unit, other = s->other_unit;
    int stop = s->stop_at == call, stop_other = s->stop_other_at == call, dispose = s->dispose_at == call;
    pthread_mutex_unlock(&s->lock);
    if (stop)
        AudioOutputUnitStop(unit);
    if (stop_other && other)
        AudioOutputUnitStop(other);
    if (dispose)
        AudioComponentInstanceDispose(unit);
    if (hold)
        usleep((useconds_t)hold);
    pthread_mutex_lock(&s->lock);
    s->inside--;
    pthread_mutex_unlock(&s->lock);
    return 0;
}

static int wait_calls(struct seen *s, int want)
{
    for (int i = 0; i < 2000 && calls_of(s) < want; i++)
        usleep(5000);
    return calls_of(s) >= want;
}

static Unit open_unit(struct seen *s)
{
    Description wanted = { 'auou', 'ahal', 'appl', 0, 0 };
    const void *comp = AudioComponentFindNext(NULL, &wanted);
    Unit unit = NULL;
    if (!comp || AudioComponentInstanceNew(comp, &unit) || !unit)
        return NULL;
    uint32_t off = 0, on = 1, device = 2;
    Format f;
    memset(&f, 0, sizeof(f));
    f.mSampleRate = RATE;
    f.mFormatID = 'lpcm';
    f.mFormatFlags = 1 | 8 | 32;
    f.mBytesPerPacket = f.mBytesPerFrame = 4;
    f.mFramesPerPacket = 1;
    f.mChannelsPerFrame = 2;
    f.mBitsPerChannel = 32;
    RenderCallback cb = { render, s };
    OSStatus status = AudioUnitSetProperty(unit, 2003, 1, 1, &off, sizeof(off));
    status |= AudioUnitSetProperty(unit, 2003, 2, 0, &on, sizeof(on));
    status |= AudioUnitSetProperty(unit, 2000, 0, 0, &device, sizeof(device));
    status |= AudioUnitSetProperty(unit, 8, 1, 0, &f, sizeof(f));
    status |= AudioUnitSetProperty(unit, 23, 1, 0, &cb, sizeof(cb));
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

struct sink_line {
    unsigned frames, zero_frames, gaps;
    double sine440;
    int reject, drop;
};

/* START_AUDIO_OUT_SINK_READ
 * Contract: read one connection's summary (its "frames=" or "reject" line, never the "hello" line) from the
 * connection's own log file next to AUDIO_OUT_SINK_LOG (or SINK_LOG), falling back to that shared log. Only a
 * line tagged with this run's AUDIO_OUT_SINK_TOKEN counts: an untagged or differently tagged line may come from
 * another run (a stale shared log) and is ignored; no token, no summary. Polls at 100 ms: a 5 ms loop floods the
 * host server and the summary line stays invisible to the guest. */
static int sink_parse_line(const char *line, unsigned conn, const char *token, struct sink_line *out)
{
    unsigned n = 0;
    if (sscanf(line, "SINK %u ", &n) != 1 || n != conn)
        return 0;
    if (!strstr(line, "frames=") && !strstr(line, "reject"))
        return 0;
    if (!token || !*token)
        return 0;
    char tag[96];
    snprintf(tag, sizeof(tag), " token=%s", token);
    const char *at = strstr(line, tag);
    if (!at)
        return 0;
    char after = at[strlen(tag)];
    if (after && after != '\n' && after != '\r' && after != ' ')
        return 0;
    if (strstr(line, "reject"))
        out->reject = 1;
    if (strstr(line, "drop="))
        out->drop = 1;
    (void)sscanf(line, "SINK %u frames=%u zero_frames=%u gaps=%u sine440=%lf",
                 &n, &out->frames, &out->zero_frames, &out->gaps, &out->sine440);
    return 1;
}

static int read_sink(unsigned conn, struct sink_line *out)
{
    memset(out, 0, sizeof(*out));
    const char *base = getenv("AUDIO_OUT_SINK_LOG");
    if (!base || !*base)
        base = SINK_LOG;
    const char *token = getenv("AUDIO_OUT_SINK_TOKEN");
    char one[256], shared[512];
    snprintf(one, sizeof(one), "%s.%u", base, conn);
    snprintf(shared, sizeof(shared), "%s", base);
    for (int tries = 0; tries < 100; tries++) {
        for (int which = 0; which < 2; which++) {
            const char *path = which ? shared : one;
            FILE *fp = fopen(path, "r");
            if (!fp)
                continue;
            char line[512];
            int got = 0;
            while (fgets(line, sizeof(line), fp)) {
                if (sink_parse_line(line, conn, token, out)) {
                    got = 1;
                    break;
                }
            }
            fclose(fp);
            if (got)
                return 1;
        }
        usleep(100000);
    }
    return 0;
}
/* END_AUDIO_OUT_SINK_READ */

static void test_open_refused(void)
{
    static struct seen s;
    seen_init(&s);
    Unit unit = open_unit(&s);
    OSStatus started = unit ? AudioOutputUnitStart(unit) : -1;
    int arrived = started == 0 && wait_calls(&s, 20);
    AudioOutputUnitStop(unit);
    struct sink_line sink;
    int logged = read_sink(1, &sink);
    check("open-refused-clock", unit && arrived && logged && sink.reject && !s.bad_stamps
          && s.worst_drift < 0.001, s.calls, (long long)(s.worst_drift * 1e6));
    close_unit(unit);
}

static void test_sine_to_sink(unsigned conn, const char *name, unsigned min_frames)
{
    static struct seen s;
    seen_init(&s);
    Unit unit = open_unit(&s);
    OSStatus started = unit ? AudioOutputUnitStart(unit) : -1;
    int arrived = started == 0 && wait_calls(&s, 60);
    usleep(250000);
    OSStatus stopped = unit ? AudioOutputUnitStop(unit) : -1;
    struct sink_line sink;
    int logged = read_sink(conn, &sink);
    check(name, arrived && stopped == 0 && logged && !sink.reject && !sink.drop
          && sink.frames >= min_frames && sink.gaps <= 2 && sink.sine440 > 0.6
          && !s.bad_buffers && !s.overlaps,
          (long long)sink.frames, (long long)(sink.sine440 * 1000));
    close_unit(unit);
}

static void test_sink_eof(void)
{
    static struct seen s;
    seen_init(&s);
    Unit unit = open_unit(&s);
    OSStatus started = unit ? AudioOutputUnitStart(unit) : -1;
    if (started == 0)
        wait_calls(&s, 80);
    OSStatus stopped = unit ? AudioOutputUnitStop(unit) : -1;
    struct sink_line sink;
    int logged = read_sink(4, &sink);
    check("sink-eof-midstream", started == 0 && calls_of(&s) >= 80 && stopped == 0
          && logged && sink.drop && sink.frames >= 4000 && sink.gaps <= 2 && !s.overlaps,
          (long long)sink.frames, calls_of(&s));
    close_unit(unit);
}

/* A connection closed with hold keeps the server's descriptor open; the next open is accepted at once */
static void test_close_hangs_next_run_plays(void)
{
    static struct seen a, b;
    seen_init(&a);
    seen_init(&b);
    Unit ua = open_unit(&a);
    Unit ub = open_unit(&b);
    OSStatus start_a = ua ? AudioOutputUnitStart(ua) : -1;
    int arrived_a = start_a == 0 && wait_calls(&a, 60);
    OSStatus stop_a = ua ? AudioOutputUnitStop(ua) : -1;
    OSStatus start_b = ub ? AudioOutputUnitStart(ub) : -1;
    int arrived_b = start_b == 0 && wait_calls(&b, 60);
    usleep(250000);
    OSStatus stop_b = ub ? AudioOutputUnitStop(ub) : -1;
    struct sink_line sink;
    int logged = read_sink(6, &sink);
    check("close-hangs-next-run-plays", start_a == 0 && arrived_a && stop_a == 0 && start_b == 0 && arrived_b
          && stop_b == 0 && logged && !sink.reject && !sink.drop && sink.frames >= 20000 && sink.sine440 > 0.6
          && !a.bad_buffers && !a.overlaps && !b.bad_buffers && !b.overlaps,
          (long long)sink.frames, (long long)(sink.sine440 * 1000));
    if (ua)
        close_unit(ua);
    if (ub)
        close_unit(ub);
}

/* Guard: A's callback on its 5th call stops B while the main thread stops A at the same time */
static void test_stop_other_from_render(void)
{
    static struct seen a, b;
    seen_init(&a);
    seen_init(&b);
    Unit ua = open_unit(&a);
    Unit ub = open_unit(&b);
    if (!ua || !ub) {
        check("stop-other-from-render", 0, 0, 0);
        if (ua)
            close_unit(ua);
        if (ub)
            close_unit(ub);
        return;
    }
    a.stop_other_at = 5;
    a.other_unit = ub;
    OSStatus start_a = AudioOutputUnitStart(ua);
    OSStatus start_b = AudioOutputUnitStart(ub);
    int arrived_a = start_a == 0 && wait_calls(&a, 5);
    OSStatus stop_a = AudioOutputUnitStop(ua);
    OSStatus stop_b = AudioOutputUnitStop(ub);
    int calls_a = calls_of(&a), calls_b = calls_of(&b);
    usleep(80000);
    check("stop-other-from-render", start_a == 0 && start_b == 0 && arrived_a && stop_a == 0 && stop_b == 0
          && calls_of(&a) == calls_a && calls_of(&b) == calls_b && !a.overlaps && !b.overlaps, calls_a, calls_b);
    close_unit(ua);
    close_unit(ub);
}

static void test_stop_contract(void)
{
    static struct seen s;
    seen_init(&s);
    s.hold_us = 80000;
    Unit unit = open_unit(&s);
    if (!unit) {
        check("stop-units", 0, 0, 0);
        return;
    }
    AudioOutputUnitStart(unit);
    for (int i = 0; i < 2000 && !inside_of(&s); i++)
        usleep(1000);
    OSStatus status = AudioOutputUnitStop(unit);
    int calls = calls_of(&s);
    check("stop-blocks-late-callback", status == 0 && calls && !inside_of(&s), calls, inside_of(&s));
    usleep(120000);
    check("no-callback-after-stop", calls_of(&s) == calls, calls, calls_of(&s));

    static struct seen itself;
    seen_init(&itself);
    itself.stop_at = 5;
    unit = open_unit(&itself);
    AudioOutputUnitStart(unit);
    int arrived = wait_calls(&itself, 5);
    usleep(80000);
    uint32_t running = 1, size = sizeof(running);
    AudioUnitGetProperty(unit, 2001, 0, 0, &running, &size);
    check("stop-from-render", arrived && calls_of(&itself) == 5 && !running, calls_of(&itself), running);
    close_unit(unit);

    static struct seen quick;
    seen_init(&quick);
    unit = open_unit(&quick);
    OSStatus failed = 0;
    for (int i = 0; unit && i < 100; i++)
        failed |= AudioOutputUnitStart(unit) | AudioOutputUnitStop(unit);
    int calls_quick = calls_of(&quick);
    usleep(80000);
    check("start-stop-100-pairs", unit && !failed && !quick.overlaps && calls_of(&quick) == calls_quick
          && !inside_of(&quick), failed, quick.overlaps);
    if (unit)
        close_unit(unit);
}

int main(void)
{
    test_open_refused();
    test_sine_to_sink(2, "sine-440-to-sink", 20000);
    test_sine_to_sink(3, "other-receiver-format", 18000);
    test_sink_eof();
    test_close_hangs_next_run_plays();
    test_stop_other_from_render();
    test_stop_contract();
    if (failures) {
        printf("PROBE-FAIL audio-out: %d of %d cases\n", failures, cases);
        return 1;
    }
    printf("PROBE-OK audio-out: %d cases\n", cases);
    return 0;
}
