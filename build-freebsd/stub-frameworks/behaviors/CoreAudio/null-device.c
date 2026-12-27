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
static int clock_alive, clock_exiting;
static int sink_restart; /* a new run started while the previous one ended: reopen the sink for it */
static pthread_t clock_thread;
static u64 epoch;       /* host time of sample 0 */
static u64 next_sample; /* where the previous clock thread stopped */
static u64 cycles;
static void *sndio_image;
static struct sndio_api sndio;
static struct sio_hdl *sink;
static struct sio_par sink_par;
static u64 sink_k, sink_last_end;
static int sink_warned, sink_ready, sink_tried;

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

/* START_NULL_AUDIO_SINK
 * Contract: the clock thread alone owns the sndio handle. It is opened lazily at the first start, negotiated once
 * before sio_start, driven from the same device buffer as the IOProcs and closed on stop or sio_eof. A failed open,
 * a failed negotiation or an eof logs one line and leaves the clock running on its own time. */
#define SINK_LIB "/usr/lib/native/libsndio.dylib"
#define SINK_OP_TIMEOUT_MS 2000

/* START_NULL_AUDIO_SINK_OPS
 * Contract: sio_open and sio_close can block on a hung receiver, so each runs on a detached worker thread and the
 * clock thread waits at most SINK_OP_TIMEOUT_MS for it. A timed-out open leaves no handle; a timed-out close holds
 * sink_closing until its worker really returns, and no new open is attempted meanwhile. An abandoned worker owns
 * the op: it closes its handle and frees the op, while the waiter has returned 0 without touching it again. */
struct sink_op {
    pthread_mutex_t m;
    int done, abandoned, ok;
    const char *why;
    struct sio_hdl *h;
    struct sio_hdl *arg_h;
    struct sio_par par;
};

static volatile int sink_closing;

static void sink_note(const char *why)
{
    if (!sink_warned) {
        sink_warned = 1;
        dprintf(2, "null-audio: host output unavailable (%s), clock only\n", why);
    }
}

static void sink_op_done(struct sink_op *o, int ok, struct sio_hdl *h, const struct sio_par *par, const char *why)
{
    pthread_mutex_lock(&o->m);
    if (o->abandoned) {
        pthread_mutex_unlock(&o->m);
        if (h)
            sndio.close(h); /* the worker owns the abandoned handle and may block here, not the clock thread */
        free(o); /* the waiter already returned 0 and never touches the op again */
        return;
    }
    o->ok = ok;
    o->h = h;
    if (par)
        o->par = *par;
    o->why = why;
    o->done = 1;
    pthread_mutex_unlock(&o->m);
}

static void *sink_open_thread(void *arg)
{
    struct sink_op *o = arg;
    struct sio_hdl *h = sndio.open(SIO_DEVANY, SIO_PLAY, 1);
    if (!h) {
        sink_op_done(o, 0, NULL, NULL, "sio_open");
        return NULL;
    }
    struct sio_par par;
    sndio.initpar(&par);
    par.bits = 32;
    par.bps = 4;
    par.sig = 1;
    par.le = 1;
    par.msb = 0;
    par.rchan = 0;
    par.pchan = NULL_CHANNELS;
    par.rate = NULL_RATE;
    par.xrun = 1;
    par.appbufsz = NULL_FRAMES_DEFAULT * 2;
    if (!sndio.setpar(h, &par) || !sndio.getpar(h, &par) || !sndio.start(h)) {
        sndio.close(h);
        sink_op_done(o, 0, NULL, NULL, "negotiation");
        return NULL;
    }
    if (par.rate < 1 || par.rate > 768000 || par.pchan < 1 || par.pchan > 2
        || par.bits < 8 || par.bits > 32 || par.bps < 1 || par.bps > 4) {
        sndio.close(h);
        sink_op_done(o, 0, NULL, NULL, "format");
        return NULL;
    }
    sink_op_done(o, 1, h, &par, "");
    return NULL;
}

static void *sink_close_thread(void *arg)
{
    struct sink_op *o = arg;
    if (o->arg_h)
        sndio.close(o->arg_h);
    sink_closing = 0;
    sink_op_done(o, 1, NULL, NULL, "");
    return NULL;
}

/* 1: the worker finished within the timeout; 0: abandoned, the worker cleans up and owns the op */
static int sink_op_wait(struct sink_op *o)
{
    for (int waited = 0; ; waited++) {
        pthread_mutex_lock(&o->m);
        if (o->done) {
            pthread_mutex_unlock(&o->m);
            return 1;
        }
        if (waited >= SINK_OP_TIMEOUT_MS) {
            o->abandoned = 1;
            pthread_mutex_unlock(&o->m);
            return 0;
        }
        pthread_mutex_unlock(&o->m);
        usleep(1000);
    }
}

static struct sink_op *sink_op_new(void)
{
    struct sink_op *o = calloc(1, sizeof(*o));
    if (o)
        o->m = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
    return o;
}

static int sink_op_start(struct sink_op *o, void *(*fn)(void *))
{
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int failed = pthread_create(&thread, &attr, fn, o);
    pthread_attr_destroy(&attr);
    return failed;
}
/* END_NULL_AUDIO_SINK_OPS */

static int sink_load(void)
{
    if (sink_ready)
        return 1;
    if (sink_tried)
        return 0;
    sink_tried = 1;
    sndio_image = dlopen(SINK_LIB, RTLD_LAZY);
    if (!sndio_image)
        return 0;
    sndio.initpar = dlsym(sndio_image, "sio_initpar");
    sndio.open = dlsym(sndio_image, "sio_open");
    sndio.close = dlsym(sndio_image, "sio_close");
    sndio.setpar = dlsym(sndio_image, "sio_setpar");
    sndio.getpar = dlsym(sndio_image, "sio_getpar");
    sndio.start = dlsym(sndio_image, "sio_start");
    sndio.write = dlsym(sndio_image, "sio_write");
    sndio.eof = dlsym(sndio_image, "sio_eof");
    sndio.pollfd = dlsym(sndio_image, "sio_pollfd");
    sndio.revents = dlsym(sndio_image, "sio_revents");
    if (!(sndio.initpar && sndio.open && sndio.close && sndio.setpar && sndio.getpar
          && sndio.start && sndio.write && sndio.eof && sndio.pollfd && sndio.revents))
        return 0;
    sink_ready = 1;
    return 1;
}

/* every clock thread writes to the host socket with plain write(): block SIGPIPE on each of them */
static int sink_block_sigpipe(void)
{
    u32 set[4] = { 0 };
    set[0] = 1u << 12; /* FreeBSD SIGPIPE = 13, bit 12 (sigmask(13)) */
    return pthread_sigmask(1, set, NULL) == 0; /* SIG_BLOCK */
}

/* clock_main only: no lock held */
static void sink_open(u64 sample)
{
    if (!sink_load()) {
        sink_note("libsndio absent");
        return;
    }
    if (!sink_block_sigpipe()) {
        sink_note("sigpipe");
        return;
    }
    if (sink_closing) {
        sink_note("sio_close busy");
        return;
    }
    struct sink_op *o = sink_op_new();
    if (!o) {
        sink_note("sink op");
        return;
    }
    if (sink_op_start(o, sink_open_thread)) {
        free(o);
        sink_note("sio_open thread");
        return;
    }
    if (!sink_op_wait(o)) {
        sink_note("sio_open timeout");
        return;
    }
    pthread_mutex_lock(&o->m);
    int ok = o->ok;
    struct sio_hdl *h = o->h;
    struct sio_par par = o->par;
    const char *why = o->why ? o->why : "sio_open";
    pthread_mutex_unlock(&o->m);
    free(o);
    if (!ok) {
        sink_note(why);
        return;
    }
    sink = h;
    sink_par = par;
    sink_k = (sample * (u64)par.rate + NULL_RATE - 1) / NULL_RATE;
    sink_last_end = sample;
    sink_warned = 0;
}

static void sink_close(void)
{
    if (!sink)
        return;
    struct sio_hdl *h = sink;
    sink = NULL;
    struct sink_op *o = sink_op_new();
    if (!o) {
        sndio.close(h);
        return;
    }
    o->arg_h = h;
    sink_closing = 1;
    if (sink_op_start(o, sink_close_thread)) {
        sink_closing = 0;
        free(o);
        sndio.close(h);
        return;
    }
    if (!sink_op_wait(o)) {
        sink_note("sio_close timeout");
        return;
    }
    free(o);
}

/* clock_main only: send one bounded chunk with flow control; returns 0 if the sink died or lagged.
 * A short sio_write is continued with the next bytes of the same chunk: dropping the tail would splice
 * the next callback's bytes into the pending data message and corrupt every frame after the splice. */
static int sink_send(const unsigned char *at, usize left)
{
    u64 deadline = mach_absolute_time() + 2000000000ull;
    while (left) {
        /* read pending flow control and see the peer's EOF before writing, so a closed receiver never raises SIGPIPE */
        struct sndio_pollfd pre;
        int pre_nfds = sndio.pollfd(sink, &pre, 1 | 4); /* POLLIN | POLLOUT */
        if (pre_nfds > 0 && poll(&pre, (u32)pre_nfds, 0) > 0) {
            sndio.revents(sink, &pre);
            if (sndio.eof(sink)) {
                sink_close();
                sink_note("sio_eof");
                return 0;
            }
        }
        usize n = sndio.write(sink, at, left);
        at += n;
        left -= n;
        if (!left)
            return 1;
        if (sndio.eof(sink)) {
            sink_close();
            sink_note("sio_eof");
            return 0;
        }
        struct sndio_pollfd pfd;
        int nfds = sndio.pollfd(sink, &pfd, 1 | 4); /* POLLIN | POLLOUT */
        if (nfds <= 0 || poll(&pfd, (u32)nfds, 1) <= 0) {
            if (mach_absolute_time() > deadline) {
                sink_close();
                sink_note("sio_write timeout");
                return 0;
            }
            continue;
        }
        sndio.revents(sink, &pfd);
    }
    return 1;
}

/* clock_main only: `buf` holds `frames` frames of 48000 Hz, stereo float32 LE from sample */
static void sink_write(u64 sample, u32 frames, const float *buf)
{
    if (!sink)
        return;
    if (sndio.eof(sink)) {
        sink_close();
        sink_note("sio_eof");
        return;
    }
    u32 rate = sink_par.rate, pchan = sink_par.pchan, bps = sink_par.bps;
    u64 end = sample + frames;
    if (sample > sink_last_end)
        sink_k += (sample - sink_last_end) * (u64)rate / NULL_RATE;
    sink_last_end = end;
    u64 kmin = (sample * (u64)rate + NULL_RATE - 1) / NULL_RATE;
    if (sink_k < kmin)
        sink_k = kmin;
    /* bounded chunks: wire size does not depend on frames or rate, so rate > 48000 cannot overflow it */
    unsigned char wire[4096];
    usize used = 0;
    for (;;) {
        u64 dev = sink_k * NULL_RATE / rate;
        if (dev >= end)
            break;
        if (used + pchan * bps > sizeof(wire)) {
            if (!sink_send(wire, used))
                return;
            used = 0;
            continue;
        }
        const float *pair = buf + (dev - sample) * NULL_CHANNELS;
        if (pchan == 1)
            used += encode_pcm((pair[0] + pair[1]) * 0.5f, &sink_par, wire + used);
        else
            for (u32 c = 0; c < pchan; c++)
                used += encode_pcm(pair[c], &sink_par, wire + used);
        sink_k++;
    }
    if (used)
        sink_send(wire, used);
}
/* END_NULL_AUDIO_SINK */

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
        if (sink_restart)
            return; /* a new run started: leave its first cycle to the reopened sink */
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
        sink_write(sample, frames, output);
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
    pthread_mutex_unlock(&lock);
    for (;;) {
        /* sio_open performs a blocking handshake on the host socket: never under the CoreAudio lock */
        sink_open(sample);
        pthread_mutex_lock(&lock);
        sink_restart = 0;
        while (any_running()) {
            if (sink_restart)
                break; /* close this run's sink and reopen it for the run that just started */
            u32 frames = buffer_frames;
            u64 due = epoch + ticks_of_frames(sample, NULL_RATE);
            pthread_mutex_unlock(&lock);
            while (mach_absolute_time() < due)
                if (mach_wait_until(due) != 0)
                    usleep(1000);
            pthread_mutex_lock(&lock);
            if (sink_restart)
                break;
            u64 now = frames_of_ticks(mach_absolute_time() - epoch);
            if (now > sample + 2 * frames) {
                sample += (now - sample) / frames * frames;
                due = epoch + ticks_of_frames(sample, NULL_RATE);
            }
            call_io_procs(sample, due, frames);
            pthread_mutex_unlock(&lock);
            sample += frames;
            pthread_mutex_lock(&lock);
        }
        /* clock_exiting covers sink_close: a Start here keeps clock_alive set and the loop reopens */
        clock_exiting = 1;
        pthread_mutex_unlock(&lock);
        sink_close();
        pthread_mutex_lock(&lock);
        clock_exiting = 0;
        if (!any_running()) {
            next_sample = sample;
            clock_alive = 0;
            pthread_mutex_unlock(&lock);
            break;
        }
        pthread_mutex_unlock(&lock);
    }
    return unused;
}

/* lock held */
static OSStatus start_clock(void)
{
    if (clock_alive) {
        (void)clock_exiting; /* a thread leaving sink_close re-checks any_running() and reopens the sink */
        return 0;
    }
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
        int was_alive = clock_alive, idle = !any_running();
        status = start_clock();
        if (status == 0) {
            p->running = 1;
            if (was_alive && idle)
                sink_restart = 1;
        }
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
    if (p) {
        drain(p);
        if (!any_running())
            sink_restart = 0; /* a pair that stopped before the clock saw it opens nothing */
    }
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
