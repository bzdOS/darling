/* fs-events-probe: a stream of FSEvents tells its owner what changed under a directory.
 *
 * START_AI_HEADER
 * MODULE: tests/src/fs-events-probe.c
 * PURPOSE: a program that watches directories hears of every change, once, where it asked for it, and never after a stop.
 * INTERFACE: sh build-freebsd/guest-probe.sh fs-events-probe 60
 *   FSEVENTS <case> ok|FAIL
 *   PROBE-OK fs-events-probe: N cases
 *   PROBE-FAIL fs-events-probe: F of N cases failed
 * Every function is found by dlsym: a missing one fails the cases and nothing crashes. No display is needed.
 * A case waits for the event itself. That nothing came is shown by a second stream: it got a later change of the same place.
 * END_AI_HEADER
 * PROBE-TRUNK: every case fails, CoreServices has only stubs of some of these functions and FSEventStreamCreate gives NULL */
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define CORE_SERVICES "/System/Library/Frameworks/CoreServices.framework/Versions/A/CoreServices"
#define CORE_FOUNDATION "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
#define SINCE_NOW 0xffffffffffffffffull
#define UTF8 0x08000100
#define SOON 0.02  /* the latency of a stream that is only waited for */
#define LONG 30.0  /* a latency that ends after the probe did: only a flush brings the event */
#define STARTS 200 /* streams that are stopped as soon as they started */
#define STARTS_SECONDS 5 /* and no more of them than fit in this: a thread that starts and ends is slow on a busy host */
#define ENOUGH 8   /* seconds after which an event counts as lost */

enum { USE_CF_TYPES = 0x1, NO_DEFER = 0x2, WATCH_ROOT = 0x4, FILE_EVENTS = 0x10 };
enum {
	MUST_SCAN = 0x1,
	HISTORY_DONE = 0x10,
	ROOT_CHANGED = 0x20,
	CREATED = 0x100,
	REMOVED = 0x200,
	META = 0x400,
	RENAMED = 0x800,
	MODIFIED = 0x1000,
	IS_FILE = 0x10000,
	IS_DIRECTORY = 0x20000,
	IS_LINK = 0x40000
};

typedef const void *Ref;
typedef void *Stream;
typedef void (*Callback)(Stream, void *, size_t, void *, const uint32_t *, const uint64_t *);
struct context {
	long version;
	void *info;
	const void *(*retain)(const void *);
	void (*release)(const void *);
	void *describe;
};

void *dispatch_queue_create(const char *, void *);
void *dispatch_get_global_queue(long, unsigned long);
void dispatch_sync_f(void *, void *, void (*)(void *));
void dispatch_release(void *);

static struct {
	Stream (*FSEventStreamCreate)(Ref, Callback, const struct context *, Ref, uint64_t, double, uint32_t);
	Stream (*FSEventStreamRetain)(Stream);
	void (*FSEventStreamRelease)(Stream);
	unsigned char (*FSEventStreamStart)(Stream);
	void (*FSEventStreamStop)(Stream);
	void (*FSEventStreamInvalidate)(Stream);
	void (*FSEventStreamSetDispatchQueue)(Stream, void *);
	void (*FSEventStreamScheduleWithRunLoop)(Stream, Ref, Ref);
	void (*FSEventStreamUnscheduleFromRunLoop)(Stream, Ref, Ref);
	void (*FSEventStreamFlushSync)(Stream);
	uint64_t (*FSEventStreamFlushAsync)(Stream);
	uint64_t (*FSEventStreamGetLatestEventId)(Stream);
	Ref (*FSEventStreamCopyPathsBeingWatched)(Stream);
	uint64_t (*FSEventsGetCurrentEventId)(void);
	Ref (*CFArrayCreateMutable)(Ref, long, const void *);
	void (*CFArrayAppendValue)(Ref, Ref);
	long (*CFArrayGetCount)(Ref);
	Ref (*CFArrayGetValueAtIndex)(Ref, long);
	Ref (*CFStringCreateWithCString)(Ref, const char *, uint32_t);
	unsigned char (*CFStringGetCString)(Ref, char *, long, uint32_t);
	unsigned char (*CFEqual)(Ref, Ref);
	void (*CFRelease)(Ref);
	Ref (*CFRunLoopGetCurrent)(void);
	int (*CFRunLoopRunInMode)(Ref, double, unsigned char);
	const void *kCFTypeArrayCallBacks;
	const Ref *kCFRunLoopDefaultMode;
} f;

static int failed, total;
static char home[] = "/tmp/fs-events-probe.XXXXXX";

static void check(const char *name, int ok)
{
	printf("FSEVENTS %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	failed += !ok;
}

static void on_hang(int number)
{
	static const char text[] = "PROBE-FAIL timeout fs-events-probe: a call did not come back\n";
	(void)number;
	write(1, text, sizeof(text) - 1);
	_exit(1);
}

/* 0: a function is missing, no case can run. */
static int load(void)
{
	int all = dlopen(CORE_FOUNDATION, RTLD_NOW) && dlopen(CORE_SERVICES, RTLD_NOW);
#define LOAD(name) all &= (f.name = (__typeof__(f.name))dlsym(RTLD_DEFAULT, #name)) != NULL
	LOAD(FSEventStreamCreate);
	LOAD(FSEventStreamRetain);
	LOAD(FSEventStreamRelease);
	LOAD(FSEventStreamStart);
	LOAD(FSEventStreamStop);
	LOAD(FSEventStreamInvalidate);
	LOAD(FSEventStreamSetDispatchQueue);
	LOAD(FSEventStreamScheduleWithRunLoop);
	LOAD(FSEventStreamUnscheduleFromRunLoop);
	LOAD(FSEventStreamFlushSync);
	LOAD(FSEventStreamFlushAsync);
	LOAD(FSEventStreamGetLatestEventId);
	LOAD(FSEventStreamCopyPathsBeingWatched);
	LOAD(FSEventsGetCurrentEventId);
	LOAD(CFArrayCreateMutable);
	LOAD(CFArrayAppendValue);
	LOAD(CFArrayGetCount);
	LOAD(CFArrayGetValueAtIndex);
	LOAD(CFStringCreateWithCString);
	LOAD(CFStringGetCString);
	LOAD(CFEqual);
	LOAD(CFRelease);
	LOAD(CFRunLoopGetCurrent);
	LOAD(CFRunLoopRunInMode);
	LOAD(kCFTypeArrayCallBacks);
	LOAD(kCFRunLoopDefaultMode);
	return all;
}

/* START_PROBE_FILES: every name is taken from the directory of the probe */
static const char *at(const char *name)
{
	static char paths[4][300];
	static int next;
	char *path = paths[next++ % 4];

	snprintf(path, sizeof(paths[0]), "%s/%s", home, name);
	return path;
}

/* Writes one more byte into a file, a new one if there is none. */
static void touch(const char *name)
{
	int file = open(at(name), O_WRONLY | O_CREAT | O_APPEND, 0600);

	if (file < 0 || write(file, "x", 1) != 1)
		printf("cannot write %s: %s\n", name, strerror(errno));
	close(file);
}

static void forget(const char *path)
{
	DIR *directory = opendir(path);
	struct dirent *entry;
	struct stat status;
	char inner[600];

	while (directory && (entry = readdir(directory)) != NULL) {
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		snprintf(inner, sizeof(inner), "%s/%s", path, entry->d_name);
		if (lstat(inner, &status) == 0 && S_ISDIR(status.st_mode))
			forget(inner);
		else
			unlink(inner);
	}
	if (directory)
		closedir(directory);
	rmdir(path);
}

static double seconds(void)
{
	struct timeval now;

	gettimeofday(&now, NULL);
	return (double)now.tv_sec + (double)now.tv_usec / 1e6;
}
/* END_PROBE_FILES */

/* START_PROBE_SEEN: what one stream told */
struct event {
	char path[200];
	uint32_t flags;
	int call;
};

struct seen {
	pthread_mutex_t lock;
	pthread_cond_t more;
	Stream stream;
	uint32_t flags;
	int calls, count, from; /* from: where a search begins */
	int inside, overlapped, unordered;
	int retained, released;
	int flush_inside, close_inside; /* what the next call has to do */
	uint64_t first, last;
	pthread_t thread;
	struct event events[400];
};

static void told(Stream stream, void *info, size_t count, void *paths, const uint32_t *flags, const uint64_t *ids)
{
	struct seen *seen = info;
	int flush, finish;

	pthread_mutex_lock(&seen->lock);
	seen->overlapped |= seen->inside++ != 0;
	seen->thread = pthread_self();
	seen->calls++;
	for (size_t i = 0; i < count && seen->count < (int)(sizeof(seen->events) / sizeof(seen->events[0])); i++) {
		struct event *event = &seen->events[seen->count++];

		if (seen->flags & USE_CF_TYPES)
			f.CFStringGetCString(f.CFArrayGetValueAtIndex(paths, (long)i), event->path, sizeof(event->path), UTF8);
		else
			snprintf(event->path, sizeof(event->path), "%s", ((char **)paths)[i]);
		event->flags = flags[i];
		event->call = seen->calls;
		seen->unordered |= ids[i] <= seen->last;
		seen->last = ids[i];
		if (!seen->first)
			seen->first = ids[i];
	}
	flush = seen->flush_inside;
	finish = seen->close_inside;
	seen->flush_inside = seen->close_inside = 0;
	pthread_mutex_unlock(&seen->lock);
	if (flush)
		f.FSEventStreamFlushSync(stream);
	if (finish) {
		f.FSEventStreamStop(stream);
		f.FSEventStreamInvalidate(stream);
		f.FSEventStreamRelease(stream);
	}
	pthread_mutex_lock(&seen->lock);
	seen->inside--;
	pthread_cond_broadcast(&seen->more);
	pthread_mutex_unlock(&seen->lock);
}

static const void *keep(const void *info)
{
	((struct seen *)(uintptr_t)info)->retained++;
	return info;
}

static void let_go(const void *info)
{
	((struct seen *)(uintptr_t)info)->released++;
}

/* A path of a directory may end with a slash. */
static int ends_with(const char *path, const char *tail)
{
	size_t length = strlen(path), end = strlen(tail);

	length -= length > 0 && path[length - 1] == '/';
	return length >= end && !strncmp(path + length - end, tail, end);
}

/* The number of the call that told of `tail` with all the flags since begin(), 0: none did. The lock is held. */
static int search(const struct seen *seen, const char *tail, uint32_t flags)
{
	for (int i = seen->from; i < seen->count; i++)
		if ((seen->events[i].flags & flags) == flags && ends_with(seen->events[i].path, tail))
			return seen->events[i].call;
	return 0;
}

static int has(struct seen *seen, const char *tail, uint32_t flags)
{
	int call;

	pthread_mutex_lock(&seen->lock);
	call = search(seen, tail, flags);
	pthread_mutex_unlock(&seen->lock);
	return call;
}

static int comes(struct seen *seen, const char *tail, uint32_t flags)
{
	double end = seconds() + ENOUGH;
	struct timespec limit = { (time_t)end, 0 };
	int call, late = 0;

	if (!seen->stream)
		return 0;
	pthread_mutex_lock(&seen->lock);
	while (!(call = search(seen, tail, flags)) && !late)
		late = pthread_cond_timedwait(&seen->more, &seen->lock, &limit) == ETIMEDOUT;
	if (!call) {
		printf("no event %s 0x%x among these:\n", tail, flags);
		for (int i = seen->from; i < seen->count; i++)
			printf("  call %d 0x%x %s\n", seen->events[i].call, seen->events[i].flags, seen->events[i].path);
	}
	pthread_mutex_unlock(&seen->lock);
	return call;
}

static void begin(struct seen *seen)
{
	pthread_mutex_lock(&seen->lock);
	seen->from = seen->count;
	pthread_mutex_unlock(&seen->lock);
}

static int calls(struct seen *seen)
{
	int count;

	pthread_mutex_lock(&seen->lock);
	count = seen->calls;
	pthread_mutex_unlock(&seen->lock);
	return count;
}
/* END_PROBE_SEEN */

/* START_PROBE_STREAM */
static Ref path_array(const char *first, const char *second)
{
	Ref array = f.CFArrayCreateMutable(NULL, 0, f.kCFTypeArrayCallBacks);

	for (int i = 0; i < 2; i++) {
		const char *name = i ? second : first;
		Ref path = name ? f.CFStringCreateWithCString(NULL, *name ? at(name) : home, UTF8) : NULL;

		if (path) {
			f.CFArrayAppendValue(array, path);
			f.CFRelease(path);
		}
	}
	return array;
}

/* A stream that is not scheduled yet. second: NULL or one more directory. */
static struct seen *create(const char *first, const char *second, uint32_t flags, double latency)
{
	struct seen *seen = calloc(1, sizeof(*seen));
	struct context context = { .info = seen, .retain = keep, .release = let_go };
	Ref paths = path_array(first, second);

	pthread_mutex_init(&seen->lock, NULL);
	pthread_cond_init(&seen->more, NULL);
	seen->flags = flags;
	seen->stream = f.FSEventStreamCreate(NULL, told, &context, paths, SINCE_NOW, latency, flags);
	memset(&context, 0xff, sizeof(context)); /* the stream has a copy of its own */
	f.CFRelease(paths);
	return seen;
}

static struct seen *on_queue(void *queue, const char *first, uint32_t flags, double latency)
{
	struct seen *seen = create(first, NULL, flags, latency);

	if (seen->stream) {
		f.FSEventStreamSetDispatchQueue(seen->stream, queue);
		if (!f.FSEventStreamStart(seen->stream))
			printf("the stream of \"%s\" did not start\n", first);
	}
	return seen;
}

static void nothing(void *unused)
{
	(void)unused;
}

/* After this no call is on its way through the queue. */
static void drain(void *queue)
{
	dispatch_sync_f(queue, NULL, nothing);
}

/* The number of times the information of the stream was let go. */
static int finish(struct seen *seen)
{
	int released;

	if (seen->stream) {
		f.FSEventStreamStop(seen->stream);
		f.FSEventStreamInvalidate(seen->stream);
		f.FSEventStreamRelease(seen->stream);
	}
	released = seen->released;
	free(seen);
	return released;
}
/* END_PROBE_STREAM */

/* START_PROBE_CASES */
static void files(void *queue)
{
	struct seen *seen = create("", NULL, FILE_EVENTS, SOON);
	uint64_t before = f.FSEventsGetCurrentEventId();
	Ref watched, given = path_array("", NULL);

	check("create", seen->stream != NULL && seen->retained == 1);
	if (!seen->stream) {
		free(seen);
		return;
	}
	f.FSEventStreamSetDispatchQueue(seen->stream, queue);
	check("start", f.FSEventStreamStart(seen->stream) != 0);
	touch("a");
	check("file-created", comes(seen, "/a", CREATED | IS_FILE));
	begin(seen);
	touch("a");
	check("file-written", comes(seen, "/a", MODIFIED | IS_FILE));
	begin(seen);
	chmod(at("a"), 0644);
	check("file-mode", comes(seen, "/a", META | IS_FILE));
	begin(seen);
	rename(at("a"), at("b"));
	check("file-renamed", comes(seen, "/b", RENAMED | IS_FILE) && comes(seen, "/a", RENAMED | IS_FILE));
	begin(seen);
	touch("b");
	check("file-written-after-rename", comes(seen, "/b", MODIFIED));
	symlink("b", at("link"));
	check("link-created", comes(seen, "/link", CREATED | IS_LINK));
	mkdir(at("sub"), 0700);
	check("directory-created", comes(seen, "/sub", CREATED | IS_DIRECTORY));
	touch("sub/c");
	check("file-in-a-new-directory", comes(seen, "/sub/c", CREATED | IS_FILE));
	begin(seen);
	unlink(at("sub/c"));
	check("file-removed", comes(seen, "/sub/c", REMOVED | IS_FILE));
	rmdir(at("sub"));
	check("directory-removed", comes(seen, "/sub", REMOVED | IS_DIRECTORY));
	drain(queue);
	check("numbers", !seen->unordered && seen->first > before && seen->last <= f.FSEventsGetCurrentEventId() &&
	      f.FSEventStreamGetLatestEventId(seen->stream) == seen->last);
	watched = f.FSEventStreamCopyPathsBeingWatched(seen->stream);
	check("paths-being-watched", watched && f.CFEqual(watched, given));
	if (watched)
		f.CFRelease(watched);
	f.CFRelease(given);
	check("information-released", finish(seen) == 1);
}

static void latency(void *queue)
{
	struct seen *seen = on_queue(queue, "", FILE_EVENTS, 1.0);
	char name[20], tail[20];
	int one = 0;

	/* a machine that needs half of the latency for twenty files tells nothing about the latency: once more */
	for (int turn = 0; turn < 5 && !one; turn++) {
		double start = seconds();
		int quick, call;

		for (int i = 0; i < 20; i++) {
			snprintf(name, sizeof(name), "burst%d.%d", turn, i);
			touch(name);
		}
		quick = seconds() - start < 0.5;
		snprintf(tail, sizeof(tail), "/burst%d.19", turn);
		call = comes(seen, tail, CREATED);
		one = call != 0;
		for (int i = 0; one && i < 19; i++) {
			snprintf(tail, sizeof(tail), "/burst%d.%d", turn, i);
			one = has(seen, tail, CREATED) == call;
		}
		if (quick || !call)
			break;
	}
	check("one-call-for-a-burst", one);
	finish(seen);
}

static void flushes(void *queue)
{
	struct seen *seen = on_queue(queue, "", FILE_EVENTS, LONG);

	touch("flushed");
	f.FSEventStreamFlushSync(seen->stream);
	check("flush", has(seen, "/flushed", CREATED));
	seen->flush_inside = 1;
	touch("flushed-inside");
	f.FSEventStreamFlushSync(seen->stream);
	check("flush-inside-the-callback", has(seen, "/flushed-inside", CREATED));
	touch("flushed-later");
	(void)f.FSEventStreamFlushAsync(seen->stream);
	check("flush-without-a-wait", comes(seen, "/flushed-later", CREATED));
	finish(seen);
}

static void ways_to_tell(void *queue)
{
	struct seen *seen = on_queue(queue, "", FILE_EVENTS | USE_CF_TYPES, SOON);

	touch("text");
	check("cf-types", comes(seen, "/text", CREATED));
	finish(seen);

	mkdir(at("plain"), 0700);
	seen = on_queue(queue, "", 0, SOON);
	touch("plain/x");
	check("directories-only", comes(seen, "/plain", 0) && !has(seen, "/plain/x", 0));
	finish(seen);

	/* a global queue runs many blocks at a time, the calls of a stream still come one by one */
	seen = on_queue(dispatch_get_global_queue(0, 0), "", FILE_EVENTS | NO_DEFER, 0);
	for (int i = 0; i < 20; i++)
		touch(i & 1 ? "odd" : "even");
	check("global-queue", comes(seen, "/odd", CREATED) && comes(seen, "/even", CREATED));
	touch("global");
	f.FSEventStreamFlushSync(seen->stream);
	check("global-queue-flush", has(seen, "/global", CREATED) && !seen->overlapped && !seen->unordered);
	finish(seen);
}

static void two_paths(void *queue)
{
	struct seen *seen;

	mkdir(at("one"), 0700);
	mkdir(at("two"), 0700);
	seen = create("one", "two", FILE_EVENTS, SOON);
	f.FSEventStreamSetDispatchQueue(seen->stream, queue);
	f.FSEventStreamStart(seen->stream);
	touch("one/x");
	touch("two/y");
	check("two-paths", comes(seen, "/one/x", CREATED) && comes(seen, "/two/y", CREATED));
	finish(seen);
}

/* Runs the loop of this thread until the event came. */
static int loop_until(struct seen *seen, Ref mode, const char *tail)
{
	double end = seconds() + ENOUGH;

	while (!has(seen, tail, CREATED) && seconds() < end)
		if (f.CFRunLoopRunInMode(mode, 0.2, 1) == 1 /* the mode is empty */)
			usleep(10000);
	return has(seen, tail, CREATED);
}

static void run_loop(void)
{
	Ref loop = f.CFRunLoopGetCurrent(), usual = *f.kCFRunLoopDefaultMode;
	Ref other = f.CFStringCreateWithCString(NULL, "ProbeMode", UTF8);
	struct seen *a = create("", NULL, FILE_EVENTS, SOON), *b = create("", NULL, FILE_EVENTS, SOON);
	int silent;

	f.FSEventStreamScheduleWithRunLoop(a->stream, loop, usual);
	f.FSEventStreamScheduleWithRunLoop(b->stream, loop, other);
	f.FSEventStreamStart(a->stream);
	f.FSEventStreamStart(b->stream);
	touch("loop");
	check("run-loop", loop_until(a, usual, "/loop") && pthread_equal(a->thread, pthread_self()));
	silent = b->calls == 0;
	check("run-loop-other-mode", loop_until(b, other, "/loop") && silent);
	f.FSEventStreamUnscheduleFromRunLoop(a->stream, loop, usual);
	f.FSEventStreamScheduleWithRunLoop(b->stream, loop, usual);
	silent = a->calls;
	touch("loop-again");
	check("run-loop-unscheduled", loop_until(b, usual, "/loop-again") && a->calls == silent);
	finish(a);
	finish(b);
	f.CFRelease(other);
	unlink(at("loop"));
	unlink(at("loop-again"));
}

static void stops(void *queue)
{
	struct seen *control = on_queue(queue, "", FILE_EVENTS, SOON), *seen = on_queue(queue, "", FILE_EVENTS, LONG);
	time_t started;
	int before;

	touch("before-stop");
	(void)comes(control, "/before-stop", CREATED);
	f.FSEventStreamStop(seen->stream);
	touch("after-stop");
	check("stop", comes(control, "/after-stop", CREATED) && (drain(queue), calls(seen) == 0));
	/* what happened between a stop and a start is not known: the owner is told to look for itself */
	f.FSEventStreamStart(seen->stream);
	f.FSEventStreamFlushSync(seen->stream);
	check("start-again", has(seen, home, MUST_SCAN) && has(seen, "", HISTORY_DONE));
	touch("started-again");
	f.FSEventStreamFlushSync(seen->stream);
	check("events-after-start-again", has(seen, "/started-again", CREATED));
	before = calls(seen);
	f.FSEventStreamInvalidate(seen->stream);
	touch("after-invalidate");
	check("invalidate", comes(control, "/after-invalidate", CREATED) && (drain(queue), calls(seen) == before));
	finish(seen);

	seen = on_queue(queue, "", FILE_EVENTS, SOON);
	seen->close_inside = 1;
	touch("last");
	check("release-inside-the-callback", comes(seen, "/last", CREATED) && (drain(queue), seen->released == 1));
	touch("after-release");
	check("nothing-after-release", comes(control, "/after-release", CREATED) && (drain(queue), calls(seen) == 1));
	seen->stream = NULL;
	finish(seen);

	/* the stop may come before the thread of the stream has run at all; a stream that takes it badly crashes here */
	started = time(NULL);
	for (before = 0; before < STARTS && time(NULL) - started < STARTS_SECONDS; before++) {
		seen = on_queue(queue, "", FILE_EVENTS, LONG);
		f.FSEventStreamStop(seen->stream);
		finish(seen);
	}
	touch("after-many-stops");
	check("stop-right-after-start", comes(control, "/after-many-stops", CREATED));
	finish(control);
}

static void roots(void *queue)
{
	struct seen *seen;

	mkdir(at("base"), 0700);
	seen = on_queue(queue, "base", FILE_EVENTS | WATCH_ROOT, SOON);
	rename(at("base"), at("moved"));
	check("root-moved-away", comes(seen, "/base", ROOT_CHANGED));
	begin(seen);
	mkdir(at("base"), 0700);
	check("root-came-back", comes(seen, "/base", ROOT_CHANGED));
	touch("base/x");
	check("file-in-the-new-root", comes(seen, "/base/x", CREATED));
	finish(seen);

	seen = on_queue(queue, "late/deep", FILE_EVENTS, SOON);
	mkdir(at("late"), 0700);
	mkdir(at("late/deep"), 0700);
	touch("late/deep/x");
	check("root-made-after-start", comes(seen, "/late/deep/x", CREATED));
	finish(seen);
}

static void too_many(void *queue)
{
	struct seen *seen;
	char name[40];

	mkdir(at("many"), 0700);
	for (int i = 0; i < 300; i++) {
		snprintf(name, sizeof(name), "many/%d", i);
		mkdir(at(name), 0700);
	}
	seen = on_queue(queue, "many", FILE_EVENTS, SOON);
	check("more-directories-than-watches", comes(seen, "/many", MUST_SCAN));
	touch("many/top");
	check("the-root-is-still-watched", comes(seen, "/many/top", CREATED));
	finish(seen);
}

static int descriptors(void)
{
	int count = 0;

	for (int i = 0; i < 1024; i++)
		count += fcntl(i, F_GETFD) != -1;
	return count;
}
/* END_PROBE_CASES */

int main(void)
{
	void *queue = dispatch_queue_create("fs-events-probe", NULL);
	int open_before;

	signal(SIGALRM, on_hang);
	alarm(50);
	check("functions", load());
	if (failed || !mkdtemp(home)) {
		printf("PROBE-FAIL fs-events-probe: %d of %d cases failed\n", failed, total);
		return 1;
	}
	files(queue);
	if (!failed) { /* else the others would only repeat it, slowly */
		run_loop(); /* the loop makes the ports of its modes once and keeps them: not a leak of the stream */
		open_before = descriptors();
		latency(queue);
		flushes(queue);
		ways_to_tell(queue);
		two_paths(queue);
		run_loop();
		stops(queue);
		roots(queue);
		too_many(queue);
		drain(queue);
		check("descriptors", descriptors() <= open_before);
	}
	forget(home);
	dispatch_release(queue);
	if (failed)
		printf("PROBE-FAIL fs-events-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK fs-events-probe: %d cases\n", total);
	return failed != 0;
}
