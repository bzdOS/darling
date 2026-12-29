/* CoreServices behaviour: the streams of FSEvents.
 *
 * Contract: from FSEventStreamStart() to FSEventStreamStop() a thread of the stream collects what fs-events-watch.c finds.
 * The changes of one latency arrive in one call, on the run loops or on the queue the stream is scheduled on, never on
 * the thread of the stream. Once Stop or Invalidate returned to the thread that is called back, no call follows, though
 * one may have been on its way. A stream may be stopped and released by its own callback.
 * The guest keeps no journal of past events: a stream that asks for history, and one started again after a stop, get
 * kFSEventStreamEventFlagMustScanSubDirs for each path and then kFSEventStreamEventFlagHistoryDone.
 * Event numbers are microseconds of the wall clock, moved on when needed: they grow in a process and from one to the next.
 * kFSEventStreamCreateFlagIgnoreSelf and MarkSelf have no effect: the kernel does not tell who made a change. */
#include "fs-events.h"

#define MAX_EVENTS 4096
#define SINCE_NOW 0xffffffffffffffffULL
#define USE_EXTENDED_DATA 0x40

/* START_DARWIN_ABI */
typedef struct { long sig; char opaque[40]; } pthread_cond_t;
#define PTHREAD_COND_INITIALIZER { 0x3CB0B1BB, { 0 } }
typedef void *pthread_t;
enum { CLOCK_MONOTONIC = 6, SIG_SETMASK = 3 };
int pthread_create(pthread_t *, const void *, void *(*)(void *), void *);
int pthread_join(pthread_t, void **);
int pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
int pthread_cond_timedwait_relative_np(pthread_cond_t *, pthread_mutex_t *, const struct moment *);
int pthread_cond_broadcast(pthread_cond_t *);
int pthread_cond_destroy(pthread_cond_t *);
int pthread_mutex_destroy(pthread_mutex_t *);
int pthread_sigmask(int, const UInt32 *, UInt32 *);
int pthread_setname_np(const char *);
int clock_gettime(int, struct moment *);
int gettimeofday(struct moment *, void *); /* the microseconds are the low half of the second word */
char *getcwd(char *, usize);
void dispatch_async_f(void *, void *, void (*)(void *));
void dispatch_sync_f(void *, void *, void (*)(void *));
void *dispatch_get_global_queue(long, usize);
void *dispatch_queue_create(const char *, void *);
void dispatch_set_target_queue(void *, void *);
void dispatch_retain(void *);
void dispatch_release(void *);
void dispatch_queue_set_specific(void *, const void *, void *, void (*)(void *));
void *dispatch_get_specific(const void *);

typedef const void *CFRef;
typedef long CFIndex;
struct source_context {
	CFIndex version;
	void *info;
	const void *(*retain)(const void *);
	void (*release)(const void *);
	void *describe, *equal, *hash, *schedule, *cancel;
	void (*perform)(void *);
};
extern const char kCFTypeArrayCallBacks[];
CFRef CFRetain(CFRef);
void CFRelease(CFRef);
CFRef CFStringCreateWithFileSystemRepresentation(CFRef, const char *);
Boolean CFStringGetFileSystemRepresentation(CFRef, char *, CFIndex);
CFIndex CFStringGetMaximumSizeOfFileSystemRepresentation(CFRef);
CFRef CFArrayCreateCopy(CFRef, CFRef);
CFRef CFArrayCreateMutable(CFRef, CFIndex, const void *);
void CFArrayAppendValue(CFRef, const void *);
CFIndex CFArrayGetCount(CFRef);
const void *CFArrayGetValueAtIndex(CFRef, CFIndex);
CFRef CFRunLoopSourceCreate(CFRef, CFIndex, struct source_context *);
void CFRunLoopSourceSignal(CFRef);
void CFRunLoopSourceInvalidate(CFRef);
void CFRunLoopAddSource(CFRef, CFRef, CFRef);
void CFRunLoopRemoveSource(CFRef, CFRef, CFRef);
void CFRunLoopWakeUp(CFRef);
/* END_DARWIN_ABI */

struct context {
	CFIndex version;
	void *info;
	const void *(*retain)(const void *);
	void (*release)(const void *);
	CFRef (*describe)(const void *);
};

typedef struct stream *FSEventStreamRef;
typedef void (*callback)(const struct stream *, void *info, usize count, void *paths, const UInt32 *flags, const UInt64 *ids);

struct events {
	char **paths;
	UInt32 *flags;
	UInt64 *ids;
	usize count, room;
};

struct stream {
	long references;
	callback call;
	struct context context;
	UInt32 flags;
	double latency;
	CFRef given; /* the paths as the caller spelled them */
	char **paths;
	usize count;

	pthread_mutex_t lock; /* guards all below */
	pthread_cond_t changed;
	pthread_t thread;
	struct fse_watch *watch;
	int running;  /* between Start and Stop */
	int alive;    /* the thread still answers */
	int history;  /* the next Start has to tell that nothing is known of the past */
	UInt64 asked, flushed;
	UInt64 latest, queued;
	struct events events;
	CFRef source, loops;
	void *queue;  /* of this stream alone, it runs on top of `target`, the queue of the caller */
	void *target;
	int posted;   /* a call is on its way through the queue */
};

/* START_FSE_NUMBERS */
static UInt64 last_number;

static UInt64 wall_clock(void)
{
	struct moment time = { 0, 0 };

	(void)gettimeofday(&time, NULL);
	return (UInt64)time.seconds * 1000000 + (UInt32)time.nanoseconds;
}

UInt64 FSEventsGetCurrentEventId(void)
{
	UInt64 time = wall_clock(), last = __atomic_load_n(&last_number, __ATOMIC_SEQ_CST);

	return time > last ? time : last;
}

static UInt64 next_number(void)
{
	UInt64 last = __atomic_load_n(&last_number, __ATOMIC_SEQ_CST), next;

	do {
		UInt64 time = wall_clock();

		next = time > last ? time : last + 1;
	} while (!__atomic_compare_exchange_n(&last_number, &last, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
	return next;
}
/* END_FSE_NUMBERS */

/* START_FSE_EVENTS */
static void free_events(struct events *events)
{
	for (usize i = 0; i < events->count; i++)
		free(events->paths[i]);
	free(events->paths);
	free(events->flags);
	free(events->ids);
	*events = (struct events){ 0 };
}

static int make_room(struct events *events)
{
	usize room = events->room ? events->room * 2 : 16;
	char **paths;
	UInt32 *flags;
	UInt64 *ids;

	if (events->count < events->room)
		return 1;
	paths = realloc(events->paths, room * sizeof(*paths));
	events->paths = paths ? paths : events->paths;
	flags = realloc(events->flags, room * sizeof(*flags));
	events->flags = flags ? flags : events->flags;
	ids = realloc(events->ids, room * sizeof(*ids));
	events->ids = ids ? ids : events->ids;
	if (!paths || !flags || !ids)
		return 0;
	events->room = room;
	return 1;
}

/* Changes of one path in one call are one event, as on macOS. */
static void add_event(struct stream *stream, const char *path, UInt32 flags)
{
	struct events *events = &stream->events;
	char *copy;

	for (usize i = 0; i < events->count && flags != kFSEventStreamEventFlagHistoryDone; i++)
		if (events->flags[i] != kFSEventStreamEventFlagHistoryDone && strcmp(events->paths[i], path) == 0) {
			events->flags[i] |= flags;
			return;
		}
	copy = strdup(path);
	if (!copy || !make_room(events)) {
		free(copy);
		return;
	}
	stream->queued = next_number();
	events->paths[events->count] = copy;
	events->flags[events->count] = flags;
	events->ids[events->count++] = stream->queued;
}

/* All that is known: something may have changed anywhere. */
static void scan_all(struct stream *stream, UInt32 flags)
{
	for (usize i = 0; i < stream->count; i++)
		add_event(stream, stream->paths[i], kFSEventStreamEventFlagMustScanSubDirs | flags);
}

/* More changes than anybody wants to read, or nobody takes them: what stays is about whole trees. */
static void shrink_events(struct stream *stream)
{
	const UInt32 whole = kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagHistoryDone |
	                     kFSEventStreamEventFlagRootChanged;
	struct events *events = &stream->events;
	usize kept = 0;

	for (usize i = 0; i < events->count; i++) {
		if (!(events->flags[i] & whole)) {
			free(events->paths[i]);
			continue;
		}
		events->paths[kept] = events->paths[i];
		events->flags[kept] = events->flags[i];
		events->ids[kept++] = events->ids[i];
	}
	events->count = kept;
	scan_all(stream, kFSEventStreamEventFlagUserDropped);
}

/* fse_report: called by fs-events-watch.c with the lock held. */
static void found(void *owner, const char *path, UInt32 flags)
{
	struct stream *stream = owner;

	if (stream->events.count >= MAX_EVENTS)
		shrink_events(stream);
	add_event(stream, path, flags);
}
/* END_FSE_EVENTS */

/* START_FSE_CALL */
FSEventStreamRef FSEventStreamRetain(FSEventStreamRef stream)
{
	__atomic_add_fetch(&stream->references, 1, __ATOMIC_SEQ_CST);
	return stream;
}

void FSEventStreamRelease(FSEventStreamRef stream);

static void call_back(struct stream *stream, struct events *events)
{
	CFRef array;

	if (!(stream->flags & kFSEventStreamCreateFlagUseCFTypes)) {
		stream->call(stream, stream->context.info, events->count, events->paths, events->flags, events->ids);
		return;
	}
	array = CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
	for (usize i = 0; i < events->count; i++) {
		CFRef path = CFStringCreateWithFileSystemRepresentation(NULL, events->paths[i]);

		/* a name that is no text still has to have its place in the array */
		CFArrayAppendValue(array, path ? path : CFArrayGetValueAtIndex(stream->given, 0));
		if (path)
			CFRelease(path);
	}
	stream->call(stream, stream->context.info, events->count, (void *)array, events->flags, events->ids);
	CFRelease(array);
}

/* Hands over what was collected. Runs on a run loop, on the queue or in FSEventStreamFlushSync(). */
static void deliver(void *argument)
{
	struct stream *stream = argument;
	struct events events = { 0 };

	(void)FSEventStreamRetain(stream); /* the callback may release the stream */
	pthread_mutex_lock(&stream->lock);
	if (stream->running) { /* else a stop came first */
		events = stream->events;
		stream->events = (struct events){ 0 };
		if (events.count)
			stream->latest = events.ids[events.count - 1];
	}
	pthread_mutex_unlock(&stream->lock);
	if (events.count)
		call_back(stream, &events);
	free_events(&events);
	FSEventStreamRelease(stream);
}

static void deliver_posted(void *argument)
{
	struct stream *stream = argument;

	pthread_mutex_lock(&stream->lock);
	stream->posted = 0;
	pthread_mutex_unlock(&stream->lock);
	deliver(stream);
	FSEventStreamRelease(stream);
}

/* Asks for a call of deliver() where the stream is scheduled. The lock is held. */
static void post(struct stream *stream)
{
	if (!stream->events.count)
		return;
	if (stream->queue && !stream->posted) {
		stream->posted = 1;
		dispatch_async_f(stream->queue, FSEventStreamRetain(stream), deliver_posted);
	}
	if (stream->source) {
		CFRunLoopSourceSignal(stream->source);
		for (CFIndex i = 0; i < CFArrayGetCount(stream->loops); i++)
			CFRunLoopWakeUp(CFArrayGetValueAtIndex(stream->loops, i));
	}
}
/* END_FSE_CALL */

/* START_FSE_THREAD */
static double monotonic(void)
{
	struct moment time = { 0, 0 };

	(void)clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.seconds + (double)time.nanoseconds / 1e9;
}

/* Lets changes gather until `end`, unless somebody stops or flushes the stream. The lock is held. */
static void gather(struct stream *stream, double end)
{
	double left;

	while (stream->running && stream->asked == stream->flushed && (left = end - monotonic()) > 0) {
		struct moment limit = { (long)left, 0 };

		limit.nanoseconds = (long)((left - (double)limit.seconds) * 1e9);
		(void)pthread_cond_timedwait_relative_np(&stream->changed, &stream->lock, &limit);
	}
}

static void *collect(void *argument)
{
	const UInt32 all = 0xffffffff;
	struct stream *stream = argument;
	double told = -stream->latency; /* when the last events were handed over */
	struct fse_watch *watch; /* our own copy: FSEventStreamStop() empties the field, and closes the watch after us */
	int lost = 0;

	(void)pthread_sigmask(SIG_SETMASK, &all, NULL);
	(void)pthread_setname_np("FSEvents");
	pthread_mutex_lock(&stream->lock);
	watch = stream->watch;
	while (stream->running && !lost) {
		UInt64 asked;
		double now;

		if (!stream->events.count || stream->posted || told > 0) {
			pthread_mutex_unlock(&stream->lock);
			lost = fse_watch_wait(watch) != 0;
			pthread_mutex_lock(&stream->lock);
		}
		now = monotonic();
		if (!lost)
			gather(stream, stream->flags & kFSEventStreamCreateFlagNoDefer ? told + stream->latency : now + stream->latency);
		if (!stream->running)
			break;
		asked = stream->asked;
		if (lost)
			scan_all(stream, kFSEventStreamEventFlagUserDropped);
		else
			fse_watch_collect(watch);
		if (stream->events.count)
			told = monotonic();
		post(stream);
		stream->flushed = asked;
		pthread_cond_broadcast(&stream->changed);
	}
	stream->alive = 0;
	pthread_cond_broadcast(&stream->changed);
	pthread_mutex_unlock(&stream->lock);
	return NULL;
}
/* END_FSE_THREAD */

/* START_FSE_STREAM */
/* The absolute path of a CFString without slashes at the end. */
static char *path_of(CFRef string)
{
	CFIndex size = CFStringGetMaximumSizeOfFileSystemRepresentation(string);
	char *path = size > 0 ? malloc((usize)size) : NULL, *here, *whole;
	usize length, head;

	if (!path || !CFStringGetFileSystemRepresentation(string, path, size)) {
		free(path);
		return NULL;
	}
	length = strlen(path);
	while (length > 1 && path[length - 1] == '/')
		path[--length] = 0;
	if (path[0] == '/')
		return path;
	here = getcwd(NULL, 0);
	head = here ? strlen(here) : 0;
	whole = here ? malloc(head + length + 2) : NULL;
	if (whole) {
		memcpy(whole, here, head);
		if (whole[head - 1] != '/')
			whole[head++] = '/';
		memcpy(whole + head, path, length + 1);
	}
	free(here);
	free(path);
	return whole;
}

FSEventStreamRef FSEventStreamCreate(CFRef allocator, callback call, const struct context *context, CFRef paths,
                                     UInt64 since, double latency, UInt32 flags)
{
	CFIndex count = paths ? CFArrayGetCount(paths) : 0;
	struct stream *stream;

	(void)allocator;
	/* extended data are dictionaries with inode numbers in place of the paths: a caller that asked cannot use paths */
	if (!call || count <= 0 || (flags & USE_EXTENDED_DATA))
		return NULL;
	stream = calloc(1, sizeof(*stream));
	if (!stream)
		return NULL;
	stream->paths = calloc((usize)count, sizeof(*stream->paths));
	stream->given = CFArrayCreateCopy(NULL, paths);
	for (CFIndex i = 0; stream->paths && i < count; i++) {
		char *path = path_of(CFArrayGetValueAtIndex(paths, i));

		if (path)
			stream->paths[stream->count++] = path;
	}
	if (stream->count != (usize)count) {
		for (usize i = 0; i < stream->count; i++)
			free(stream->paths[i]);
		free(stream->paths);
		CFRelease(stream->given);
		free(stream);
		return NULL;
	}
	stream->references = 1;
	stream->call = call;
	stream->flags = flags;
	stream->latency = latency > 0 ? latency : 0;
	stream->latest = since;
	stream->history = since != SINCE_NOW;
	stream->lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
	stream->changed = (pthread_cond_t)PTHREAD_COND_INITIALIZER;
	if (context) {
		stream->context = *context;
		if (context->retain)
			stream->context.info = (void *)context->retain(context->info);
	}
	return stream;
}

Boolean FSEventStreamStart(FSEventStreamRef stream)
{
	Boolean started = 0;

	pthread_mutex_lock(&stream->lock);
	if (stream->running || (!stream->queue && !stream->source))
		goto out;
	if (stream->history) {
		scan_all(stream, 0);
		add_event(stream, stream->paths[0], kFSEventStreamEventFlagHistoryDone);
	}
	stream->watch = fse_watch_open(stream->paths, stream->count, stream->flags, found, stream);
	if (stream->watch) {
		stream->running = stream->alive = 1;
		if (pthread_create(&stream->thread, NULL, collect, stream) == 0) {
			started = 1;
		} else {
			stream->running = stream->alive = 0;
			fse_watch_close(stream->watch);
			stream->watch = NULL;
		}
	}
	if (!started)
		free_events(&stream->events);
out:
	pthread_mutex_unlock(&stream->lock);
	return started;
}

void FSEventStreamStop(FSEventStreamRef stream)
{
	struct fse_watch *watch;
	pthread_t thread;

	pthread_mutex_lock(&stream->lock);
	if (!stream->running) {
		pthread_mutex_unlock(&stream->lock);
		return;
	}
	stream->running = 0;
	stream->history = 1;
	free_events(&stream->events);
	thread = stream->thread;
	watch = stream->watch;
	stream->watch = NULL;
	fse_watch_wake(watch);
	pthread_cond_broadcast(&stream->changed);
	pthread_mutex_unlock(&stream->lock);
	(void)pthread_join(thread, NULL);
	fse_watch_close(watch);
}

UInt64 FSEventStreamFlushAsync(FSEventStreamRef stream)
{
	UInt64 queued;

	pthread_mutex_lock(&stream->lock);
	if (stream->running && stream->alive) {
		stream->asked++;
		fse_watch_wake(stream->watch);
		pthread_cond_broadcast(&stream->changed);
	}
	queued = stream->queued;
	pthread_mutex_unlock(&stream->lock);
	return queued;
}

void FSEventStreamFlushSync(FSEventStreamRef stream)
{
	UInt64 asked;
	void *queue;

	(void)FSEventStreamRetain(stream);
	(void)FSEventStreamFlushAsync(stream);
	pthread_mutex_lock(&stream->lock);
	asked = stream->asked;
	while (stream->running && stream->alive && stream->flushed < asked)
		(void)pthread_cond_wait(&stream->changed, &stream->lock);
	queue = stream->queue;
	if (queue)
		dispatch_retain(queue);
	pthread_mutex_unlock(&stream->lock);
	/* a wait for the queue on the queue itself would never end */
	if (queue && dispatch_get_specific(stream) != stream)
		dispatch_sync_f(queue, stream, deliver);
	else
		deliver(stream);
	if (queue)
		dispatch_release(queue);
	FSEventStreamRelease(stream);
}
/* END_FSE_STREAM */

/* START_FSE_SCHEDULE */
/* The global queues belong to everybody and refuse dispatch_queue_set_specific() with a crash. */
static int is_global(void *queue)
{
	static const UInt8 classes[] = { 0x21, 0x19, 0x15, 0x11, 0x09, 0x05 };

	for (usize i = 0; i < sizeof(classes); i++)
		if (queue == dispatch_get_global_queue(classes[i], 0) || queue == dispatch_get_global_queue(classes[i], 2))
			return 1;
	return 0;
}

/* The calls of one stream never overlap, on a concurrent queue neither: they go through a serial queue of the stream.
 * The mark on the queue tells FSEventStreamFlushSync() that it runs there already. */
void FSEventStreamSetDispatchQueue(FSEventStreamRef stream, void *target)
{
	void *queue = NULL, *old, *old_target;

	if (target) {
		queue = dispatch_queue_create("FSEvents", NULL);
		dispatch_set_target_queue(queue, target);
		dispatch_retain(target);
		dispatch_queue_set_specific(is_global(target) ? queue : target, stream, stream, NULL);
	}
	pthread_mutex_lock(&stream->lock);
	old = stream->queue;
	old_target = stream->target;
	stream->queue = queue;
	stream->target = target;
	pthread_mutex_unlock(&stream->lock);
	if (!old)
		return;
	if (old_target != target && !is_global(old_target))
		dispatch_queue_set_specific(old_target, stream, NULL, NULL);
	dispatch_release(old_target);
	dispatch_release(old);
}

void FSEventStreamScheduleWithRunLoop(FSEventStreamRef stream, CFRef loop, CFRef mode)
{
	struct source_context context = { .info = stream, .perform = deliver };
	CFIndex i = 0;

	pthread_mutex_lock(&stream->lock);
	if (!stream->source) {
		stream->source = CFRunLoopSourceCreate(NULL, 0, &context);
		stream->loops = CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
	}
	while (i < CFArrayGetCount(stream->loops) && CFArrayGetValueAtIndex(stream->loops, i) != loop)
		i++;
	if (i == CFArrayGetCount(stream->loops))
		CFArrayAppendValue(stream->loops, loop);
	CFRunLoopAddSource(loop, stream->source, mode);
	pthread_mutex_unlock(&stream->lock);
}

void FSEventStreamUnscheduleFromRunLoop(FSEventStreamRef stream, CFRef loop, CFRef mode)
{
	pthread_mutex_lock(&stream->lock);
	if (stream->source)
		CFRunLoopRemoveSource(loop, stream->source, mode);
	pthread_mutex_unlock(&stream->lock);
}

void FSEventStreamInvalidate(FSEventStreamRef stream)
{
	CFRef source, loops;

	FSEventStreamStop(stream);
	FSEventStreamSetDispatchQueue(stream, NULL);
	pthread_mutex_lock(&stream->lock);
	source = stream->source;
	loops = stream->loops;
	stream->source = stream->loops = NULL;
	pthread_mutex_unlock(&stream->lock);
	if (source) {
		CFRunLoopSourceInvalidate(source);
		CFRelease(source);
		CFRelease(loops);
	}
}

void FSEventStreamRelease(FSEventStreamRef stream)
{
	if (__atomic_sub_fetch(&stream->references, 1, __ATOMIC_SEQ_CST) != 0)
		return;
	FSEventStreamInvalidate(stream);
	if (stream->context.release)
		stream->context.release(stream->context.info);
	for (usize i = 0; i < stream->count; i++)
		free(stream->paths[i]);
	free(stream->paths);
	CFRelease(stream->given);
	(void)pthread_cond_destroy(&stream->changed);
	(void)pthread_mutex_destroy(&stream->lock);
	free(stream);
}
/* END_FSE_SCHEDULE */

/* START_FSE_PROPERTIES */
/* The number of the last event the callback got; before the first one, what the stream was created with. */
UInt64 FSEventStreamGetLatestEventId(FSEventStreamRef stream)
{
	UInt64 latest;

	pthread_mutex_lock(&stream->lock);
	latest = stream->latest;
	pthread_mutex_unlock(&stream->lock);
	return latest;
}

CFRef FSEventStreamCopyPathsBeingWatched(FSEventStreamRef stream)
{
	return CFRetain(stream->given);
}
/* END_FSE_PROPERTIES */
