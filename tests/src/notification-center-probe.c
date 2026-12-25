/* notification-center-probe: NSNotificationCenter holds a weak reference to a
 * selector observer, drops dead observers and honours nil as "any" when
 * removing and matching objects. No window and no AppKit: only libobjc and
 * Foundation are loaded, and the observer classes are built at run time.
 *
 * Every case prints "pass|fail <case> -- <numbers>" and at the end
 * "PROBE-OK notification-center: N cases" or
 * "PROBE-FAIL notification-center: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef void *Class;
typedef signed char BOOL;
typedef void (^NCBlock)(id);
typedef void * __attribute__((NSObject)) owner_ref;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*push_pool)(void);
static void (*pop_pool)(void *);
static id (*allocate_class)(id, const char *, size_t);
static signed char (*add_method)(id, SEL, void *, const char *);
static signed char (*add_ivar)(id, const char *, size_t, unsigned char, const char *);
static void *(*get_ivar)(id, const char *);
static long (*ivar_get_offset)(void *);
static void (*register_class)(id);
static id (*class_get_instance_method)(id, SEL);
static void *(*method_get_implementation)(void *);

#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int total, failed;
static long off_calls, off_remove, off_center;
static void (*nsobject_dealloc)(id, SEL);
static long block_calls;
static id prune_external;
static long off_owner_center, off_owner_target;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL notification-center: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void verdict(const char *name, int ok, const char *fmt, ...)
{
	char detail[320];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(detail, sizeof(detail), fmt, ap);
	va_end(ap);
	printf("%s %s -- %s\n", ok ? "pass" : "fail", name, detail);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static id nsstr(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static long calls_of(id observer)
{
	return *(long *)((char *)observer + off_calls);
}

static void observer_notify(id self, SEL cmd, id note)
{
	(void)cmd;
	(void)note;
	*(long *)((char *)self + off_calls) += 1;
}

static void observer_dealloc(id self, SEL cmd)
{
	if (*(long *)((char *)self + off_remove))
	{
		id center = *(id *)((char *)self + off_center);
		if (center)
			SEND(void, id)(center, S("removeObserver:"), self);
	}
	if (nsobject_dealloc)
		nsobject_dealloc(self, cmd);
}

static signed char no_weak_reference(id self, SEL cmd)
{
	(void)self;
	(void)cmd;
	return 0;
}

/* The load takes a reference through this method; giving that reference while
 * dropping the last outside one makes the caller's later release run dealloc. */
static signed char prune_retain_weak(id self, SEL cmd)
{
	(void)cmd;
	id external = prune_external;
	if (external != NULL)
	{
		prune_external = NULL;
		SEND(id)(external, S("retain"));
		SEND(void)(external, S("release"));
	}
	(void)self;
	return 1;
}

static void block_owner_dealloc(id self, SEL cmd)
{
	id center = *(id *)((char *)self + off_owner_center);
	id target = *(id *)((char *)self + off_owner_target);
	if (center != NULL && target != NULL)
		SEND(void, id)(center, S("removeObserver:"), target);
	if (nsobject_dealloc)
		nsobject_dealloc(self, cmd);
}

static void bump_block(id note)
{
	(void)note;
	block_calls++;
}

static void make_classes(void)
{
	Class obs = allocate_class(C("NSObject"), "NCObserver", 0);
	if (!obs)
		die("NCObserver");
	if (!add_ivar(obs, "_calls", sizeof(long), 3, "q"))
		die("NCObserver _calls");
	if (!add_ivar(obs, "_remove_in_dealloc", sizeof(long), 3, "q"))
		die("NCObserver _remove_in_dealloc");
	if (!add_ivar(obs, "_center", sizeof(id), 3, "@"))
		die("NCObserver _center");
	if (!add_method(obs, S("notify:"), (void *)observer_notify, "v24@0:8@16"))
		die("NCObserver notify:");
	if (!add_method(obs, S("dealloc"), (void *)observer_dealloc, "v16@0:8"))
		die("NCObserver dealloc");
	register_class(obs);

	off_calls = ivar_get_offset(get_ivar(obs, "_calls"));
	off_remove = ivar_get_offset(get_ivar(obs, "_remove_in_dealloc"));
	off_center = ivar_get_offset(get_ivar(obs, "_center"));

	Class noweak = allocate_class(obs, "NCNoWeak", 0);
	if (!noweak)
		die("NCNoWeak");
	if (!add_method(noweak, S("allowsWeakReference"), (void *)no_weak_reference, "c16@0:8"))
		die("NCNoWeak allowsWeakReference");
	register_class(noweak);

	Class pruner = allocate_class(obs, "NCPruneReleaser", 0);
	if (!pruner)
		die("NCPruneReleaser");
	if (!add_method(pruner, S("retainWeakReference"), (void *)prune_retain_weak, "c16@0:8"))
		die("NCPruneReleaser retainWeakReference");
	register_class(pruner);

	Class block_owner = allocate_class(C("NSObject"), "NCBlockOwner", 0);
	if (!block_owner)
		die("NCBlockOwner");
	if (!add_ivar(block_owner, "_center", sizeof(id), 3, "@"))
		die("NCBlockOwner _center");
	if (!add_ivar(block_owner, "_target", sizeof(id), 3, "@"))
		die("NCBlockOwner _target");
	if (!add_method(block_owner, S("dealloc"), (void *)block_owner_dealloc, "v16@0:8"))
		die("NCBlockOwner dealloc");
	register_class(block_owner);
	off_owner_center = ivar_get_offset(get_ivar(block_owner, "_center"));
	off_owner_target = ivar_get_offset(get_ivar(block_owner, "_target"));

	nsobject_dealloc = (void (*)(id, SEL))method_get_implementation(
	    class_get_instance_method(C("NSObject"), S("dealloc")));
}

static id new_center(void)
{
	return SEND(id)(SEND(id)(C("NSNotificationCenter"), S("alloc")), S("init"));
}

static id new_observer(Class cls, long remove_in_dealloc, id center)
{
	id o = SEND(id)(SEND(id)(cls, S("alloc")), S("init"));
	if (!o)
		die("observer alloc");
	*(long *)((char *)o + off_calls) = 0;
	*(long *)((char *)o + off_remove) = remove_in_dealloc;
	*(id *)((char *)o + off_center) = center;
	return o;
}

static id new_block_owner(id center, id target)
{
	id owner = SEND(id)(SEND(id)(C("NCBlockOwner"), S("alloc")), S("init"));
	if (!owner)
		die("block owner alloc");
	*(id *)((char *)owner + off_owner_center) = center;
	*(id *)((char *)owner + off_owner_target) = target;
	return owner;
}

static void add_selector(id center, id observer, id name, id object)
{
	SEND(void, id, SEL, id, id)(center, S("addObserver:selector:name:object:"),
	    observer, S("notify:"), name, object);
}

static void post(id center, id name, id object)
{
	SEND(void, id, id)(center, S("postNotificationName:object:"), name, object);
}

static long observer_list_count(id center)
{
	void *ivar = get_ivar(C("NSNotificationCenter"), "_observers");
	if (!ivar)
		die("_observers ivar");
	id array = *(id *)((char *)center + ivar_get_offset(ivar));
	if (!array)
		return 0;
	return (long)SEND(unsigned long)(array, S("count"));
}

static void case_delivers(void)
{
	void *pool = push_pool();
	id center = new_center();
	id o = new_observer(C("NCObserver"), 0, NULL);
	add_selector(center, o, nsstr("NC-deliver"), NULL);
	post(center, nsstr("NC-deliver"), NULL);
	verdict("observer-receives-notification", calls_of(o) == 1,
	    "calls=%ld (want 1)", calls_of(o));
	SEND(void)(center, S("release"));
	SEND(void)(o, S("release"));
	pop_pool(pool);
}

static void case_freed_without_removal(void)
{
	void *pool = push_pool();
	id center = new_center();
	id o = new_observer(C("NCObserver"), 0, NULL);
	add_selector(center, o, nsstr("NC-freed"), NULL);
	SEND(void)(o, S("release"));
	post(center, nsstr("NC-freed"), NULL);
	long left = observer_list_count(center);
	verdict("freed-observer-not-called-alive-and-pruned", left == 0,
	    "process alive after post; observers left %ld (want 0)", left);
	SEND(void)(center, S("release"));
	pop_pool(pool);
}

static void case_recycled_address(void)
{
	void *pool = push_pool();
	id center = new_center();
	id a = new_observer(C("NCObserver"), 0, NULL);
	add_selector(center, a, nsstr("NC-recycle"), NULL);
	id old_address = a;
	SEND(void)(a, S("release"));
	id b = new_observer(C("NCObserver"), 0, NULL);
	int same = (b == old_address);
	post(center, nsstr("NC-recycle"), NULL);
	long called = calls_of(b);
	verdict("recycled-address-observer-not-called", called == 0,
	    "new observer %p old %p same=%d calls=%ld (want 0)",
	    (void *)b, (void *)old_address, same, called);
	SEND(void)(center, S("release"));
	SEND(void)(b, S("release"));
	pop_pool(pool);
}

static void case_remove_in_dealloc(void)
{
	void *pool = push_pool();
	id center = new_center();
	id o = new_observer(C("NCObserver"), 1, center);
	add_selector(center, o, nsstr("NC-dealloc"), NULL);
	long before = observer_list_count(center);
	SEND(void)(o, S("release"));
	long after = observer_list_count(center);
	post(center, nsstr("NC-dealloc"), NULL);
	verdict("remove-from-dealloc", before == 1 && after == 0,
	    "observers before %ld after %ld (want 1 then 0)", before, after);
	SEND(void)(center, S("release"));
	pop_pool(pool);
}

static void case_remove_name_nil(void)
{
	void *pool = push_pool();
	id center = new_center();
	id o = new_observer(C("NCObserver"), 0, NULL);
	id obj = nsstr("obj-name-nil");
	add_selector(center, o, nsstr("NC-name-nil"), obj);
	SEND(void, id, id, id)(center, S("removeObserver:name:object:"), o, NULL, obj);
	post(center, nsstr("NC-name-nil"), obj);
	verdict("remove-with-name-nil", calls_of(o) == 0,
	    "calls=%ld after removal with nil name (want 0)", calls_of(o));
	SEND(void)(center, S("release"));
	SEND(void)(o, S("release"));
	pop_pool(pool);
}

static void case_remove_object_nil(void)
{
	void *pool = push_pool();
	id center = new_center();
	id o = new_observer(C("NCObserver"), 0, NULL);
	id obj = nsstr("obj-object-nil");
	add_selector(center, o, nsstr("NC-object-nil"), obj);
	SEND(void, id, id, id)(center, S("removeObserver:name:object:"), o,
	    nsstr("NC-object-nil"), NULL);
	post(center, nsstr("NC-object-nil"), obj);
	verdict("remove-with-object-nil", calls_of(o) == 0,
	    "calls=%ld after removal with nil object (want 0)", calls_of(o));
	SEND(void)(center, S("release"));
	SEND(void)(o, S("release"));
	pop_pool(pool);
}

static void case_remove_both_nil(void)
{
	void *pool = push_pool();
	id center = new_center();
	id o = new_observer(C("NCObserver"), 0, NULL);
	id obj = nsstr("obj-both-nil");
	add_selector(center, o, nsstr("NC-both-nil"), obj);
	SEND(void, id, id, id)(center, S("removeObserver:name:object:"), o, NULL, NULL);
	post(center, nsstr("NC-both-nil"), obj);
	verdict("remove-with-both-nil", calls_of(o) == 0,
	    "calls=%ld after removal with nil name and object (want 0)", calls_of(o));
	SEND(void)(center, S("release"));
	SEND(void)(o, S("release"));
	pop_pool(pool);
}

static void case_object_nil_not_delivered(void)
{
	void *pool = push_pool();
	id center = new_center();
	id o = new_observer(C("NCObserver"), 0, NULL);
	id obj = nsstr("obj-for-one");
	add_selector(center, o, nsstr("NC-one-object"), obj);
	post(center, nsstr("NC-one-object"), NULL);
	long without = calls_of(o);
	post(center, nsstr("NC-one-object"), obj);
	long with = calls_of(o);
	verdict("object-nil-not-delivered-to-object-observer",
	    without == 0 && with == 1,
	    "calls after nil object %ld (want 0), after matching object %ld (want 1)",
	    without, with);
	SEND(void)(center, S("release"));
	SEND(void)(o, S("release"));
	pop_pool(pool);
}

static void case_block_remove_token(void)
{
	void *pool = push_pool();
	id center = new_center();
	NCBlock block = ^(id note) { bump_block(note); };
	block_calls = 0;
	id token = SEND(id, id, id, id, NCBlock)(center,
	    S("addObserverForName:object:queue:usingBlock:"),
	    nsstr("NC-block-token"), NULL, NULL, block);
	post(center, nsstr("NC-block-token"), NULL);
	long after_add = block_calls;
	SEND(void, id)(center, S("removeObserver:"), token);
	post(center, nsstr("NC-block-token"), NULL);
	long after_remove = block_calls;
	verdict("block-remove-by-token", after_add == 1 && after_remove == 1,
	    "block calls after add %ld (want 1), after removeObserver: %ld (want 1)",
	    after_add, after_remove);
	SEND(void)(center, S("release"));
	pop_pool(pool);
}

static void case_block_remove_named_nil(void)
{
	void *pool = push_pool();
	id center = new_center();
	NCBlock block = ^(id note) { bump_block(note); };
	long base = block_calls;
	id token = SEND(id, id, id, id, NCBlock)(center,
	    S("addObserverForName:object:queue:usingBlock:"),
	    nsstr("NC-block-nil"), NULL, NULL, block);
	post(center, nsstr("NC-block-nil"), NULL);
	long after_add = block_calls - base;
	SEND(void, id, id, id)(center, S("removeObserver:name:object:"), token, NULL, NULL);
	post(center, nsstr("NC-block-nil"), NULL);
	long after_remove = block_calls - base;
	verdict("block-remove-by-name-and-object-nil",
	    after_add == 1 && after_remove == 1,
	    "block calls after add %ld (want 1), after removeObserver:name:object: %ld (want 1)",
	    after_add, after_remove);
	SEND(void)(center, S("release"));
	pop_pool(pool);
}

/* Pruning asks the live observer through retainWeakReference, which hands the
 * caller its temporary reference and drops the last outside one; the release
 * in the check then runs dealloc and removeObserver:self. */
static void case_release_under_prune(void)
{
	void *pool = push_pool();
	id center = new_center();
	id victim = new_observer(C("NCPruneReleaser"), 1, center);
	id live = new_observer(C("NCObserver"), 0, NULL);
	id name = nsstr("NC-prune");
	add_selector(center, victim, name, NULL);
	add_selector(center, live, name, NULL);
	prune_external = victim;
	post(center, name, NULL);
	long calls = calls_of(live);
	long left = observer_list_count(center);
	verdict("release-under-prune", calls == 1 && left == 1,
	    "live calls=%ld (want 1), observers left=%ld (want 1)", calls, left);
	SEND(void)(center, S("release"));
	SEND(void)(live, S("release"));
	pop_pool(pool);
}

/* Removing the block record releases the block, whose captured owner calls
 * removeObserver: for the second observer while the removal is in flight; the
 * unrelated third observer has to stay and still receive the notification. */
static void case_block_owner_removes_in_dealloc(void)
{
	void *pool = push_pool();
	id center = new_center();
	id second = new_observer(C("NCObserver"), 0, NULL);
	id third = new_observer(C("NCObserver"), 0, NULL);
	id name = nsstr("NC-block-owner");
	add_selector(center, second, name, NULL);
	add_selector(center, third, name, NULL);
	id owner = new_block_owner(center, second);
	owner_ref captured = (owner_ref)owner;
	NCBlock block = ^(id note) {
		(void)note;
		(void)captured;
	};
	id token = SEND(id, id, id, id, NCBlock)(center,
	    S("addObserverForName:object:queue:usingBlock:"), name, NULL, NULL, block);
	SEND(void)(owner, S("release"));
	SEND(void, id)(center, S("removeObserver:"), token);
	post(center, name, NULL);
	long calls = calls_of(third);
	long left = observer_list_count(center);
	verdict("block-owner-removes-in-dealloc", calls == 1 && left == 1,
	    "third calls=%ld (want 1), observers left=%ld (want 1)", calls, left);
	SEND(void)(center, S("release"));
	SEND(void)(second, S("release"));
	SEND(void)(third, S("release"));
	pop_pool(pool);
}

static void case_no_weak_reference_receives(void)
{
	void *pool = push_pool();
	id center = new_center();
	id o = new_observer(C("NCNoWeak"), 0, NULL);
	add_selector(center, o, nsstr("NC-no-weak"), NULL);
	post(center, nsstr("NC-no-weak"), NULL);
	verdict("no-weak-reference-class-receives", calls_of(o) == 1,
	    "calls=%ld (want 1)", calls_of(o));
	SEND(void)(center, S("release"));
	SEND(void)(o, S("release"));
	pop_pool(pool);
}

/* Block records keep a nil observer, so removing nil must not match them. */
static void case_remove_nil_observer(void)
{
	void *pool = push_pool();
	id center = new_center();
	NCBlock block = ^(id note) { bump_block(note); };
	long base = block_calls;
	id token = SEND(id, id, id, id, NCBlock)(center,
	    S("addObserverForName:object:queue:usingBlock:"),
	    nsstr("NC-nil-observer"), NULL, NULL, block);
	(void)token;
	post(center, nsstr("NC-nil-observer"), NULL);
	long after_add = block_calls - base;
	SEND(void, id)(center, S("removeObserver:"), NULL);
	SEND(void, id, id, id)(center, S("removeObserver:name:object:"), NULL, NULL, NULL);
	post(center, nsstr("NC-nil-observer"), NULL);
	long after_remove = block_calls - base;
	verdict("remove-nil-observer", after_add == 1 && after_remove == 2,
	    "block calls after add %ld (want 1), after removeObserver:nil %ld (want 2)",
	    after_add, after_remove);
	SEND(void)(center, S("release"));
	pop_pool(pool);
}

static void case_many_observers_do_not_grow(void)
{
	void *pool = push_pool();
	id center = new_center();
	int i;
	for (i = 0; i < 1000; i++)
	{
		id o = new_observer(C("NCObserver"), 0, NULL);
		add_selector(center, o, NULL, NULL);
		SEND(void)(o, S("release"));
	}
	long after_loop = observer_list_count(center);
	post(center, nsstr("NC-many"), NULL);
	long after_post = observer_list_count(center);
	verdict("many-observers-list-does-not-grow",
	    after_loop <= 2 && after_post == 0,
	    "observers after 1000 add/release %ld (want <=2), after post %ld (want 0)",
	    after_loop, after_post);
	SEND(void)(center, S("release"));
	pop_pool(pool);
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation",
	    RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation)
		die("cannot load libobjc or Foundation");

	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	push_pool = need(objc, "objc_autoreleasePoolPush");
	pop_pool = need(objc, "objc_autoreleasePoolPop");
	allocate_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	add_ivar = need(objc, "class_addIvar");
	get_ivar = need(objc, "class_getInstanceVariable");
	ivar_get_offset = need(objc, "ivar_getOffset");
	register_class = need(objc, "objc_registerClassPair");
	class_get_instance_method = need(objc, "class_getInstanceMethod");
	method_get_implementation = need(objc, "method_getImplementation");

	push_pool();
	make_classes();

	case_delivers();
	case_freed_without_removal();
	case_recycled_address();
	case_remove_in_dealloc();
	case_remove_name_nil();
	case_remove_object_nil();
	case_remove_both_nil();
	case_object_nil_not_delivered();
	case_block_remove_token();
	case_block_remove_named_nil();
	case_release_under_prune();
	case_block_owner_removes_in_dealloc();
	case_no_weak_reference_receives();
	case_many_observers_do_not_grow();
	case_remove_nil_observer();

	if (failed)
		printf("PROBE-FAIL notification-center: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK notification-center: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
