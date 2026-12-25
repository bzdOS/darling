/* spell-async-probe: the answers of NSSpellChecker's asynchronous requests.
 * The guest has no spell engine, so the probe stands one in for +_currentSpellEngine and records what it is asked.
 * Plain C: handlers are structs with the layout of a global block, AppKit is reached through objc_msgSend.
 * A request answers once, from the main queue, after it has returned, with the number it returned; the correction
 * indicator answers once with no replacement.
 * Prints "SPELL <case> ok" / "PROBE-FAIL spell-async: <case>", then PROBE-OK/PROBE-FAIL; exit 0/1. */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef void *id;
typedef void *SEL;
typedef unsigned long NSUInteger;
typedef long NSInteger;
typedef unsigned long long NSTextCheckingTypes;
typedef struct { NSUInteger location, length; } NSRange;
typedef struct { double x, y, w, h; } Rect;

extern int pthread_main_np(void);

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static int (*runMode)(const void *, double, unsigned char);
static const void *defaultMode;
#define C(name) getClass(name)
#define S(name) selector(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

#define REQUEST "requestCheckingOfString:range:types:options:inSpellDocumentWithTag:completionHandler:"
#define CHECK "checkString:range:types:options:inSpellDocumentWithTag:orthography:wordCount:"

static int failed, total;
static void check(const char *name, int ok)
{
	total++;
	if (ok) {
		printf("SPELL %s ok\n", name);
	} else {
		failed++;
		printf("PROBE-FAIL spell-async: %s\n", name);
	}
	fflush(stdout);
}

struct descriptor {
	unsigned long reserved, size;
};

struct block {
	void *isa;
	int flags, reserved;
	void *invoke;
	struct descriptor *descriptor;
	volatile int calls;
	volatile int onMain;
	volatile NSInteger sequence;
	volatile NSInteger words;
	volatile long count; /* results, -1 for nil */
};

static struct descriptor descriptor = { 0, sizeof(struct block) };
static void *globalIsa;

static void answered(struct block *b, NSInteger sequence, id results, id orthography, NSInteger words)
{
	(void)orthography;
	b->sequence = sequence;
	b->words = words;
	b->count = results ? (long)SEND(NSUInteger)(results, S("count")) : -1;
	b->onMain = pthread_main_np();
	b->calls++;
}

static void corrected(struct block *b, id accepted)
{
	b->count = accepted ? 1 : -1;
	b->onMain = pthread_main_np();
	b->calls++;
}

static void makeBlock(struct block *b, void *invoke)
{
	memset(b, 0, sizeof(*b));
	b->isa = globalIsa;
	b->flags = 1 << 28; /* BLOCK_IS_GLOBAL: a copy is the block itself */
	b->invoke = invoke;
	b->descriptor = &descriptor;
}

/* the main queue runs only in a turn of the main run loop */
static void turnUntil(struct block *blocks, int n)
{
	for (int turn = 0; turn < 500; turn++) {
		int left = 0;
		for (int i = 0; i < n; i++)
			left += blocks[i].calls == 0;
		if (left == 0)
			return;
		runMode(defaultMode, 0.01, 0);
		usleep(2000);
	}
}

static void turn(void)
{
	for (int i = 0; i < 20; i++) {
		runMode(defaultMode, 0.01, 0);
		usleep(2000);
	}
}

static id nsstr(const char *s)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), s);
}

static NSInteger request(id checker, const char *text, NSUInteger at, NSUInteger length, struct block *b)
{
	NSRange range = { at, length };

	return SEND(NSInteger, id, NSRange, NSTextCheckingTypes, id, NSInteger, void *)(
	    checker, S(REQUEST), nsstr(text), range, 2ULL /* spelling */, (id)0, 0, b);
}

static volatile NSUInteger askedOffset, askedLength;
static id fakeEngine;

static id engineCheck(id self, SEL cmd, id string, NSUInteger offset, NSTextCheckingTypes types, id options,
                      id orthography, NSInteger *words)
{
	(void)self; (void)cmd; (void)types; (void)options; (void)orthography;
	askedOffset = offset;
	askedLength = SEND(NSUInteger)(string, S("length"));
	*words = 7;
	return SEND(id, id)(C("NSArray"), S("arrayWithObject:"), nsstr("marker"));
}

static id currentEngine(id self, SEL cmd)
{
	(void)self; (void)cmd;
	return fakeEngine;
}

struct thread_case {
	id checker;
	struct block *block;
	NSInteger sequence;
};

static void *requestFromThread(void *arg)
{
	struct thread_case *t = arg;
	id pool = SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));

	t->sequence = request(t->checker, "thread", 0, 6, t->block);
	SEND(void)(pool, S("drain"));
	return NULL;
}

int main(void)
{
	void *cf;
	id checker;

	if (!dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW | RTLD_GLOBAL)) {
		printf("PROBE-FAIL spell-async: dlopen AppKit: %s\n", dlerror());
		return 1;
	}
	cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	msg = dlsym(RTLD_DEFAULT, "objc_msgSend");
	getClass = (id (*)(const char *))dlsym(RTLD_DEFAULT, "objc_getClass");
	selector = (SEL (*)(const char *))dlsym(RTLD_DEFAULT, "sel_registerName");
	id (*metaOf)(id) = (id (*)(id))dlsym(RTLD_DEFAULT, "object_getClass");
	void *(*replaceMethod)(id, SEL, void *, const char *) =
	    (void *(*)(id, SEL, void *, const char *))dlsym(RTLD_DEFAULT, "class_replaceMethod");
	id (*allocateClass)(id, const char *, size_t) =
	    (id (*)(id, const char *, size_t))dlsym(RTLD_DEFAULT, "objc_allocateClassPair");
	void (*registerClass)(id) = (void (*)(id))dlsym(RTLD_DEFAULT, "objc_registerClassPair");
	globalIsa = dlsym(RTLD_DEFAULT, "_NSConcreteGlobalBlock");
	runMode = cf ? (int (*)(const void *, double, unsigned char))dlsym(cf, "CFRunLoopRunInMode") : NULL;
	const void **mode = cf ? (const void **)dlsym(cf, "kCFRunLoopDefaultMode") : NULL;
	if (!msg || !getClass || !selector || !metaOf || !replaceMethod || !allocateClass || !registerClass ||
	    !globalIsa || !runMode || !mode || !C("NSSpellChecker")) {
		printf("PROBE-FAIL spell-async: runtime symbols\n");
		return 1;
	}
	defaultMode = *mode;
	SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));
	checker = SEND(id)(C("NSSpellChecker"), S("sharedSpellChecker"));
	if (!checker) {
		printf("PROBE-FAIL spell-async: sharedSpellChecker\n");
		return 1;
	}

	/* without an engine */
	{
		struct block b;
		makeBlock(&b, answered);
		NSInteger sequence = request(checker, "helo wrld", 0, 9, &b);
		check("handler-after-return", b.calls == 0);
		turnUntil(&b, 1);
		turn();
		check("handler-once", b.calls == 1);
		check("handler-main-thread", b.onMain == 1);
		check("handler-sequence", sequence > 0 && b.sequence == sequence);
		check("handler-empty-results", b.count == 0 && b.words == 0);
	}
	{
		struct block b[3];
		makeBlock(&b[0], answered);
		makeBlock(&b[1], answered);
		makeBlock(&b[2], answered);
		NSInteger first = request(checker, "", 0, 0, &b[0]);
		NSInteger second = request(checker, "hi", 0, 999, &b[1]);
		NSInteger third = request(checker, "hi", 5, 1, &b[2]);
		turnUntil(b, 3);
		check("empty-string-answered", b[0].calls == 1 && b[0].count == 0 && b[0].sequence == first);
		check("range-past-end-answered", b[1].calls == 1 && b[1].count == 0 && b[1].sequence == second);
		check("location-past-end-answered", b[2].calls == 1 && b[2].count == 0 && b[2].sequence == third);
		check("sequence-grows", first < second && second < third);
	}
	{
		static struct block b[20];
		NSInteger sequence[20];
		int once = 1, matches = 1, grows = 1;
		for (int i = 0; i < 20; i++) {
			makeBlock(&b[i], answered);
			sequence[i] = request(checker, "test", 0, 4, &b[i]);
		}
		turnUntil(b, 20);
		turn();
		for (int i = 0; i < 20; i++) {
			once &= b[i].calls == 1;
			matches &= b[i].sequence == sequence[i];
			grows &= i == 0 || sequence[i] > sequence[i - 1];
		}
		check("twenty-once", once);
		check("twenty-numbers", matches && grows);
	}
	{
		static struct block b;
		struct thread_case t = { checker, &b, 0 };
		pthread_t thread;
		makeBlock(&b, answered);
		if (pthread_create(&thread, NULL, requestFromThread, &t) == 0)
			pthread_join(thread, NULL);
		turnUntil(&b, 1);
		check("from-thread-main-thread", b.calls == 1 && b.onMain == 1 && b.sequence == t.sequence);
	}
	/* the out parameters of the synchronous check, garbage in them before */
	{
		NSRange range = { 0, 2 };
		id orthography = (id)checker;
		NSInteger words = -5;
		id results = SEND(id, id, NSRange, NSTextCheckingTypes, id, NSInteger, id *, NSInteger *)(
		    checker, S(CHECK), nsstr("hi"), range, 2ULL, (id)0, 0, &orthography, &words);
		check("check-out-parameters", results && words == 0 && orthography == 0);
	}
	/* with an engine: it is asked for the text up to the end of the range, from the start of the range */
	{
		struct block b;
		id cls = allocateClass(C("NSObject"), "SpellAsyncEngine", 0);
		replaceMethod(cls, S("checkString:offset:types:options:orthography:wordCount:"), (void *)engineCheck,
		              "@@:@QQ@@^q");
		registerClass(cls);
		fakeEngine = SEND(id)(SEND(id)(cls, S("alloc")), S("init"));
		replaceMethod(metaOf(C("NSSpellChecker")), S("_currentSpellEngine"), (void *)currentEngine, "@@:");
		makeBlock(&b, answered);
		request(checker, "one two", 4, 3, &b);
		turnUntil(&b, 1);
		check("engine-asked-for-range", askedOffset == 4 && askedLength == 7);
		check("engine-answer-delivered", b.calls == 1 && b.count == 1 && b.words == 7);

		NSRange range = { 0, 3 };
		id results = SEND(id, id, NSRange, NSTextCheckingTypes, id, NSInteger, id *, NSInteger *)(
		    checker, S(CHECK), nsstr("one"), range, 2ULL, (id)0, 0, (id *)0, (NSInteger *)0);
		check("check-without-out-parameters", results && SEND(NSUInteger)(results, S("count")) == 1);
	}
	{
		struct block b;
		Rect rect = { 0, 0, 10, 10 };
		makeBlock(&b, corrected);
		((void (*)(id, SEL, NSInteger, id, id, Rect, id, void *))msg)(
		    checker,
		    S("showCorrectionIndicatorOfType:primaryString:alternativeStrings:forStringInRect:view:completionHandler:"),
		    0, nsstr("teh"), (id)0, rect, (id)0, &b);
		check("correction-after-return", b.calls == 0);
		turnUntil(&b, 1);
		turn();
		check("correction-once-nil", b.calls == 1 && b.count == -1 && b.onMain == 1);
	}

	if (failed) {
		printf("PROBE-FAIL spell-async: %d of %d cases\n", failed, total);
		return 1;
	}
	printf("PROBE-OK spell-async: %d cases\n", total);
	return 0;
}
