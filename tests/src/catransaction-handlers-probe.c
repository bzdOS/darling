/* catransaction-handlers-probe.c - +[CATransaction addCommitHandler:forPhase:] runs every handler it was given.
 *
 * START_AI_HEADER
 * MODULE: tests/src/catransaction-handlers-probe.c
 * PURPOSE: the handlers are stack blocks with captured variables, registered from a frame that is gone at commit time.
 *   order      three handlers of one transaction run on its commit, by phase
 *   nested     the commit of an inner transaction runs nothing, the outermost one does
 *   many       40 handlers of one transaction all run
 *   reentrant  a handler registers another one while running: the rest of the list and the new one all run
 *   thread     the outermost commit of a thread runs its handlers while another thread has a transaction open
 * INTERFACE: needs /usr/lib/darling-extras.dylib inserted (DARLING_INSERT_EXTRA). Prints one line, exit 0 or 3:
 *   PROBE-OK catransaction-handlers-probe order=abc nested=1 many=40 reentrant=111 thread=1
 *   PROBE-FAIL catransaction-handlers-probe <the same fields, or what could not be set up>
 * END_AI_HEADER
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define NAME "catransaction-handlers-probe"
#define MANY 40

typedef void* obj;
typedef void* selector;

static obj (*get_class)(const char*);
static selector (*sel)(const char*);
static void* msg;
static void* stack_block_isa;
static obj ca;

struct descriptor { unsigned long reserved, size; };
struct block { void* isa; int flags, reserved; void (*invoke)(struct block*); const struct descriptor* descriptor; int* hits; char tag; };
static const struct descriptor desc = { 0, sizeof(struct block) };
static char order[128];
static int norder, late;

static void transaction(const char* name) { ((void (*)(obj, selector))msg)(ca, sel(name)); }

static __attribute__((noinline)) void add(void (*invoke)(struct block*), int* hits, char tag, long phase) {
	struct block b = { stack_block_isa, 0, 0, invoke, &desc, hits, tag };
	((void (*)(obj, selector, obj, long))msg)(ca, sel("addCommitHandler:forPhase:"), &b, phase);
}

static void hit(struct block* b) {
	(*b->hits)++;
	if (norder < (int)sizeof(order) - 1)
		order[norder++] = b->tag;
}

static void hit_and_add(struct block* b) {
	hit(b);
	add(hit, &late, 'r', 2);
}

static void* other_thread(void* hits) {
	transaction("begin");
	add(hit, hits, 't', 0);
	transaction("commit");
	return 0;
}

static int fail_setup(const char* what) {
	printf("PROBE-FAIL " NAME " setup: %s\n", what);
	fflush(stdout);
	return 3;
}

/* START_CATRANSACTION_HANDLER_SCENARIOS */
int main(void) {
	int h = 0, inner = 0, many = 0, p = 0, q = 0, mine = 0, theirs = 0, i, nested, thread, ok;
	char first[4];
	pthread_t t;

	if (!dlopen("/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation", RTLD_NOW) ||
	    !dlopen("/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore", RTLD_NOW))
		return fail_setup("dlopen");
	get_class = (obj (*)(const char*))dlsym(RTLD_DEFAULT, "objc_getClass");
	sel = (selector (*)(const char*))dlsym(RTLD_DEFAULT, "sel_registerName");
	msg = dlsym(RTLD_DEFAULT, "objc_msgSend");
	stack_block_isa = dlsym(RTLD_DEFAULT, "_NSConcreteStackBlock");
	if (!get_class || !sel || !msg || !stack_block_isa)
		return fail_setup("runtime symbols");
	ca = get_class("CATransaction");
	if (!ca || !((signed char (*)(obj, selector, selector))msg)(ca, sel("respondsToSelector:"), sel("addCommitHandler:forPhase:")))
		return fail_setup("no +addCommitHandler:forPhase:");

	transaction("begin");
	add(hit, &h, 'c', 2);
	add(hit, &h, 'a', 0);
	add(hit, &h, 'b', 1);
	transaction("commit");
	strncpy(first, order, 3);
	first[3] = 0;

	transaction("begin");
	transaction("begin");
	add(hit, &inner, 'n', 0);
	transaction("commit");
	nested = inner == 0;
	transaction("commit");
	nested = nested && inner == 1;

	transaction("begin");
	for (i = 0; i < MANY; i++)
		add(hit, &many, 'm', 1);
	transaction("commit");

	transaction("begin");
	add(hit_and_add, &p, 'p', 0);
	add(hit, &q, 'q', 1);
	transaction("commit");
	transaction("begin");
	transaction("commit");

	transaction("begin");
	add(hit, &mine, 'o', 0);
	if (pthread_create(&t, 0, other_thread, &theirs))
		return fail_setup("pthread_create");
	pthread_join(t, 0);
	thread = theirs == 1 && mine == 0;
	transaction("commit");
	thread = thread && mine == 1;

	ok = !strcmp(first, "abc") && nested && many == MANY && p == 1 && q == 1 && late == 1 && thread;
	printf("%s " NAME " order=%s nested=%d many=%d reentrant=%d%d%d thread=%d\n", ok ? "PROBE-OK" : "PROBE-FAIL",
		first, nested, many, p, q, late, thread);
	fflush(stdout);
	return ok ? 0 : 3;
}
/* END_CATRANSACTION_HANDLER_SCENARIOS */
