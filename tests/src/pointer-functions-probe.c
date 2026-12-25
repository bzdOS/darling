/* pointer-functions-probe: reference-count contract for the Foundation pointer
 * tables -- NSMapTable, NSHashTable, NSPointerArray, the legacy NSCreate* C
 * interface, table/set copies and keyed unarchiving. No window and no AppKit:
 * only libobjc and Foundation are loaded, and every class is built at run time.
 *
 * A runtime counter class prints retainCount before/after insert and after
 * removal, plus alloc/dealloc/copy counts. Every case prints expected and got.
 * Prints "pass|fail <case> -- <numbers>" and at the end
 * "PROBE-OK pointer-functions: N cases" /
 * "PROBE-FAIL pointer-functions: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef void *Class;
typedef void *IMP;
typedef signed char BOOL;
#define YES 1
#define NO 0

/* NSPointerFunctionsOptions (Foundation/NSPointerFunctions.h): memory low bits,
 * personality next, CopyIn at bit 16. */
#define PF_STRONG 0UL
#define PF_WEAK 5UL
#define PF_OBJECT 0UL
#define PF_COPYIN (1UL << 16)

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*push_pool)(void);
static void (*pop_pool)(void *);
static id (*obj_get_class)(id);
static id (*class_get_superclass)(id);
static void *(*class_get_instance_method)(id, SEL);
static void *(*method_get_implementation)(void *);
static id (*allocate_class)(id, const char *, size_t);
static signed char (*add_method)(id, SEL, void *, const char *);
static signed char (*add_ivar)(id, const char *, size_t, unsigned char, const char *);
static void *(*get_ivar)(id, const char *);
static long (*ivar_get_offset)(void *);
static void (*register_class)(id);

#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int total, failed;
static long g_alloc, g_dealloc, g_copy;
static long decoded_made;
static long child_offset;
static void (*nsobject_dealloc)(id, SEL);

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL pointer-functions: %s: %s\n", what, why ? why : "");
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

static unsigned long retain_count(id o)
{
	return o ? SEND(unsigned long)(o, S("retainCount")) : 0UL;
}

static id nsstr(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

/* ---- counter item: counts alloc (via new_item), dealloc and copy ---------- */

static void item_dealloc(id self, SEL cmd)
{
	g_dealloc++;
	if (child_offset) {
		id child = *(id *)((char *)self + child_offset);
		if (child) {
			*(id *)((char *)self + child_offset) = NULL;
			SEND(void)(child, S("release"));
		}
	}
	if (nsobject_dealloc)
		nsobject_dealloc(self, cmd);
}

static id item_copy(id self, SEL cmd, void *zone)
{
	(void)zone;
	g_copy++;
	id copy = SEND(id)(SEND(id)(obj_get_class(self), S("alloc")), S("init"));
	return copy; /* +1: copy owns the new instance */
}

static id new_item(void)
{
	g_alloc++;
	return SEND(id)(SEND(id)(C("PFItem"), S("alloc")), S("init")); /* +1, caller owns */
}

/* ---- keyed-unarchiver item: initWithCoder retains the decoded child ------ */

static id coded_init_with_coder(id self, SEL cmd, id coder)
{
	decoded_made++;
	id child = SEND(id, id)(coder, S("decodeObjectForKey:"), nsstr("child"));
	if (child) {
		SEND(id)(child, S("retain")); /* own what the coder returned; the probe that
		                               * skipped this released a child it never held */
		*(id *)((char *)self + child_offset) = child;
	}
	return self;
}

static void coded_encode_with_coder(id self, SEL cmd, id coder)
{
	id child = *(id *)((char *)self + child_offset);
	if (child)
		SEND(void, id, id)(coder, S("encodeObject:forKey:"), child, nsstr("child"));
}

static void coded_set_child(id self, SEL cmd, id child)
{
	SEND(id)(child, S("retain"));
	id old = *(id *)((char *)self + child_offset);
	*(id *)((char *)self + child_offset) = child;
	if (old)
		SEND(void)(old, S("release"));
}

static void make_classes(void)
{
	void *item = allocate_class(C("NSObject"), "PFItem", 0);
	if (!item)
		die("PFItem");
	if (!add_ivar(item, "_child", sizeof(id), 3 /* log2 alignment: 3 for an 8-byte pointer ivar */, "@"))
		die("PFItem _child");
	void *ivar = get_ivar(item, "_child");
	if (!ivar)
		die("PFItem _child ivar");
	child_offset = ivar_get_offset(ivar);
	add_method(item, S("dealloc"), (void *)item_dealloc, "v16@0:8");
	add_method(item, S("copyWithZone:"), (void *)item_copy, "@24@0:8^v16");
	add_method(item, S("initWithCoder:"), (void *)coded_init_with_coder, "@24@0:8@16");
	add_method(item, S("encodeWithCoder:"), (void *)coded_encode_with_coder, "v24@0:8@16");
	add_method(item, S("setChild:"), (void *)coded_set_child, "v24@0:8@16");
	register_class(item);

	nsobject_dealloc = (void (*)(id, SEL))method_get_implementation(
	    class_get_instance_method(C("NSObject"), S("dealloc")));
}

/* ---- modern NSMapTable ---------------------------------------------------- */

static void case_map_strong(void)
{
	void *pool = push_pool();
	id map = SEND(id, unsigned long, unsigned long, unsigned long)(
	    SEND(id)(C("NSMapTable"), S("alloc")),
	    S("initWithKeyOptions:valueOptions:capacity:"), PF_STRONG | PF_OBJECT,
	    PF_STRONG | PF_OBJECT, 0UL);

	id k = new_item();
	id v = new_item();
	unsigned long k0 = retain_count(k), v0 = retain_count(v);

	SEND(void, id, id)(map, S("setObject:forKey:"), v, k);
	unsigned long k1 = retain_count(k), v1 = retain_count(v);
	verdict("map-strong-insert-retains-once", k1 == k0 + 1 && v1 == v0 + 1,
	    "key %lu->%lu value %lu->%lu after insert (want +1 each)", k0, k1, v0, v1);

	id v2 = new_item();
	SEND(void, id, id)(map, S("setObject:forKey:"), v2, k); /* same key: replace value */
	unsigned long v_old = retain_count(v), v2_now = retain_count(v2), k_now = retain_count(k);
	verdict("map-strong-replace-returns-old-value", v_old == v0 && v2_now == 2 && k_now == k1,
	    "old value %lu (want %lu), new value %lu (want 2), key %lu unchanged",
	    v_old, v0, v2_now, k_now);

	SEND(void, id)(map, S("removeObjectForKey:"), k);
	unsigned long k_rm = retain_count(k), v2_rm = retain_count(v2);
	verdict("map-strong-remove-releases-key-and-value", k_rm == k0 && v2_rm == 1,
	    "key %lu->%lu value %lu after remove (want back to own count)", k1, k_rm, v2_rm);

	/* re-insert then removeAllObjects */
	SEND(void, id, id)(map, S("setObject:forKey:"), v, k);
	SEND(void)(map, S("removeAllObjects"));
	unsigned long k_all = retain_count(k), v_all = retain_count(v);
	verdict("map-strong-remove-all-returns-count", k_all == k0 && v_all == v0,
	    "key %lu value %lu after removeAll (want %lu/%lu)", k_all, v_all, k0, v0);

	SEND(void)(map, S("release"));
	SEND(void)(k, S("release"));
	SEND(void)(v, S("release"));
	SEND(void)(v2, S("release"));
	pop_pool(pool);
}

static void case_map_copyin(void)
{
	void *pool = push_pool();
	unsigned long copy_before = g_copy, dealloc_before = g_dealloc;

	id map = SEND(id, unsigned long, unsigned long, unsigned long)(
	    SEND(id)(C("NSMapTable"), S("alloc")),
	    S("initWithKeyOptions:valueOptions:capacity:"),
	    PF_STRONG | PF_OBJECT | PF_COPYIN, PF_STRONG | PF_OBJECT, 0UL);

	id key = new_item();
	id val = new_item();
	unsigned long key_before = retain_count(key);
	SEND(void, id, id)(map, S("setObject:forKey:"), val, key);

	unsigned long key_after = retain_count(key);
	long copies = g_copy - copy_before;
	verdict("map-copyin-original-key-not-retained", key_after == key_before && copies == 1,
	    "original key %lu->%lu, copies=%ld (want unchanged, exactly one copy)",
	    key_before, key_after, copies);

	/* removeAllObjects drops the stored copy without a lookup: the copy is a distinct
	 * object and is only equal to the original if copyWithZone: copies the value. */
	SEND(void)(map, S("removeAllObjects"));
	long freed = g_dealloc - dealloc_before;
	verdict("map-copyin-copy-freed-on-remove", freed >= 1 && retain_count(key) == key_before,
	    "dealloc delta %ld after removeAll (the copy is released), original key count %lu",
	    freed, retain_count(key));

	SEND(void)(map, S("release"));
	SEND(void)(key, S("release"));
	SEND(void)(val, S("release"));
	pop_pool(pool);
}

static void case_map_weak(void)
{
	void *pool = push_pool();

	/* strong key, weak value: the weak side is not retained and reads nil after dealloc */
	id sw = SEND(id, unsigned long, unsigned long, unsigned long)(
	    SEND(id)(C("NSMapTable"), S("alloc")),
	    S("initWithKeyOptions:valueOptions:capacity:"), PF_STRONG | PF_OBJECT,
	    PF_WEAK | PF_OBJECT, 0UL);
	id k = new_item();
	id wv = new_item();
	unsigned long wv0 = retain_count(wv);
	SEND(void, id, id)(sw, S("setObject:forKey:"), wv, k);
	unsigned long wv1 = retain_count(wv);
	SEND(void)(wv, S("release")); /* our last strong ref; weak value must not keep it */
	id got = SEND(id, id)(sw, S("objectForKey:"), k);
	verdict("map-weak-value-not-retained-and-nils", wv1 == wv0 && got == NULL,
	    "weak value count %lu->%lu after insert, objectForKey after release=%p (want nil)",
	    wv0, wv1, (void *)got);
	SEND(void)(sw, S("release"));
	SEND(void)(k, S("release"));

	/* weak key, strong value: the weak key is not retained either */
	id ws = SEND(id, unsigned long, unsigned long, unsigned long)(
	    SEND(id)(C("NSMapTable"), S("alloc")),
	    S("initWithKeyOptions:valueOptions:capacity:"), PF_WEAK | PF_OBJECT,
	    PF_STRONG | PF_OBJECT, 0UL);
	id wk = new_item();
	id sv = new_item();
	unsigned long wk0 = retain_count(wk);
	SEND(void, id, id)(ws, S("setObject:forKey:"), sv, wk);
	unsigned long wk1 = retain_count(wk);
	verdict("map-weak-key-not-retained", wk1 == wk0,
	    "weak key count %lu->%lu after insert (want unchanged)", wk0, wk1);
	SEND(void)(ws, S("release"));
	SEND(void)(wk, S("release"));
	SEND(void)(sv, S("release"));
	pop_pool(pool);
}

/* ---- modern NSHashTable --------------------------------------------------- */

static void case_hash_strong(void)
{
	void *pool = push_pool();
	id h = SEND(id, unsigned long, unsigned long)(
	    SEND(id)(C("NSHashTable"), S("alloc")), S("initWithOptions:capacity:"),
	    PF_STRONG | PF_OBJECT, 0UL);

	id o = new_item();
	unsigned long o0 = retain_count(o);
	SEND(void, id)(h, S("addObject:"), o);
	unsigned long o1 = retain_count(o);
	SEND(void, id)(h, S("addObject:"), o); /* repeat add of the same object */
	unsigned long o2 = retain_count(o);
	verdict("hash-strong-add-once-and-repeat-no-growth", o1 == o0 + 1 && o2 == o1,
	    "count %lu->%lu after add, %lu after repeat (want +1 then flat)", o0, o1, o2);

	SEND(void, id)(h, S("removeObject:"), o);
	unsigned long o3 = retain_count(o);
	verdict("hash-strong-remove-returns-count", o3 == o0,
	    "count %lu after remove (want %lu)", o3, o0);

	SEND(void, id)(h, S("addObject:"), o);
	SEND(void)(h, S("removeAllObjects"));
	unsigned long o4 = retain_count(o);
	verdict("hash-strong-remove-all-returns-count", o4 == o0,
	    "count %lu after removeAll (want %lu)", o4, o0);

	SEND(void)(h, S("release"));
	SEND(void)(o, S("release"));
	pop_pool(pool);
}

static void case_hash_weak(void)
{
	void *pool = push_pool();
	id h = SEND(id)(C("NSHashTable"), S("weakObjectsHashTable"));
	id o = new_item();
	unsigned long o0 = retain_count(o);
	SEND(void, id)(h, S("addObject:"), o);
	unsigned long o1 = retain_count(o);
	SEND(void)(o, S("release")); /* weak hash must be the only other holder, and it is weak */
	unsigned long n = SEND(unsigned long)(SEND(id)(h, S("allObjects")), S("count"));
	verdict("hash-weak-no-growth-and-gone-after-dealloc", o1 == o0 && n == 0,
	    "count %lu->%lu after weak add, allObjects count %lu after release (want 0)",
	    o0, o1, n);
	/* h is the autoreleased weakObjectsHashTable result; the pool owns it, do not release. */
	pop_pool(pool);
}

/* ---- table / set copy ----------------------------------------------------- */

static void case_copy_collections(void)
{
	void *pool = push_pool();
	id map = SEND(id, unsigned long, unsigned long, unsigned long)(
	    SEND(id)(C("NSMapTable"), S("alloc")),
	    S("initWithKeyOptions:valueOptions:capacity:"), PF_STRONG | PF_OBJECT,
	    PF_STRONG | PF_OBJECT, 0UL);
	id k = new_item(), v = new_item();
	SEND(void, id, id)(map, S("setObject:forKey:"), v, k);
	unsigned long v_before = retain_count(v);
	id map_copy = SEND(id)(map, S("copy"));
	unsigned long v_copied = retain_count(v);
	SEND(void)(map_copy, S("release"));
	unsigned long v_after = retain_count(v);
	verdict("map-copy-retains-each-once-and-release-returns",
	    v_copied == v_before + 1 && v_after == v_before,
	    "value %lu before copy, %lu with copy, %lu after copy release",
	    v_before, v_copied, v_after);
	SEND(void)(map, S("release"));
	SEND(void)(k, S("release"));
	SEND(void)(v, S("release"));

	id h = SEND(id, unsigned long, unsigned long)(
	    SEND(id)(C("NSHashTable"), S("alloc")), S("initWithOptions:capacity:"),
	    PF_STRONG | PF_OBJECT, 0UL);
	id o = new_item();
	SEND(void, id)(h, S("addObject:"), o);
	unsigned long o_before = retain_count(o);
	id h_copy = SEND(id)(h, S("copy"));
	unsigned long o_copied = retain_count(o);
	SEND(void)(h_copy, S("release"));
	unsigned long o_after = retain_count(o);
	verdict("hash-copy-retains-each-once-and-release-returns",
	    o_copied == o_before + 1 && o_after == o_before,
	    "object %lu before copy, %lu with copy, %lu after copy release",
	    o_before, o_copied, o_after);
	SEND(void)(h, S("release"));
	SEND(void)(o, S("release"));
	pop_pool(pool);
}

/* ---- NSPointerArray strong ------------------------------------------------ */

static void case_pointer_array(void)
{
	void *pool = push_pool();
	id pa = SEND(id, unsigned long)(
	    SEND(id)(C("NSPointerArray"), S("alloc")), S("initWithOptions:"),
	    PF_STRONG | PF_OBJECT);

	id a = new_item(), b = new_item(), c = new_item();
	unsigned long a0 = retain_count(a);

	SEND(void, void *)(pa, S("addPointer:"), (void *)a);
	unsigned long a1 = retain_count(a);
	SEND(void, void *, unsigned long)(pa, S("insertPointer:atIndex:"), (void *)b, 0UL);
	unsigned long b1 = retain_count(b);
	SEND(void, unsigned long, void *)(pa, S("replacePointerAtIndex:withPointer:"), 0UL, (void *)c);
	unsigned long b_rep = retain_count(b), c1 = retain_count(c);
	SEND(void, unsigned long)(pa, S("removePointerAtIndex:"), 0UL); /* removes c at 0 */
	unsigned long c_rm = retain_count(c);

	verdict("pointer-array-add-insert-replace-remove-balanced",
	    a1 == a0 + 1 && b1 == 2 && b_rep == 1 && c1 == 2 && c_rm == 1,
	    "a %lu->%lu add; b insert=%lu replace=%lu; c acquire=%lu remove=%lu",
	    a0, a1, b1, b_rep, c1, c_rm);

	/* shrink to zero and release: a strong array must relinquish the items it still holds */
	SEND(void, unsigned long)(pa, S("setCount:"), 0UL);
	SEND(void)(pa, S("release"));
	unsigned long a_end = retain_count(a), b_end = retain_count(b), c_end = retain_count(c);
	verdict("pointer-array-setcount-zero-and-release-free-items",
	    a_end == a0 && b_end == 1 && c_end == 1,
	    "after setCount:0 + release: a %lu (want %lu), b %lu, c %lu",
	    a_end, a0, b_end, c_end);

	SEND(void)(a, S("release"));
	SEND(void)(b, S("release"));
	SEND(void)(c, S("release"));
	pop_pool(pool);
}

/* ---- NSPointerArray setCount: shrink, grow, compact, coder ---------------- */

static id new_strong_pointer_array(void)
{
	id pa = SEND(id, unsigned long)(
	    SEND(id)(C("NSPointerArray"), S("alloc")), S("initWithOptions:"),
	    PF_STRONG | PF_OBJECT);
	return pa;
}

static void case_pointer_array_shrink(void)
{
	void *pool = push_pool();
	id pa = new_strong_pointer_array();

	id x = new_item(), y = new_item(), z = new_item();
	SEND(void, void *)(pa, S("addPointer:"), (void *)x);
	SEND(void, void *)(pa, S("addPointer:"), (void *)y);
	SEND(void, void *)(pa, S("addPointer:"), (void *)z);

	SEND(void, unsigned long)(pa, S("setCount:"), 1UL); /* shorten 3 -> 1 */
	unsigned long n = SEND(unsigned long)(pa, S("count"));
	unsigned long xc = retain_count(x), yc = retain_count(y), zc = retain_count(z);
	verdict("pointer-array-setcount-shrink-releases-tail",
	    n == 1 && xc == 2 && yc == 1 && zc == 1,
	    "count %lu after 3->1; kept x %lu (want 2), released y %lu z %lu (want 1 each)",
	    n, xc, yc, zc);

	SEND(void)(pa, S("release"));
	SEND(void)(x, S("release"));
	SEND(void)(y, S("release"));
	SEND(void)(z, S("release"));
	pop_pool(pool);
}

static void case_pointer_array_grow(void)
{
	void *pool = push_pool();
	id pa = new_strong_pointer_array();

	id a = new_item(), b = new_item(), c = new_item();
	SEND(void, void *)(pa, S("addPointer:"), (void *)a);
	SEND(void, void *)(pa, S("addPointer:"), (void *)b);
	SEND(void, void *)(pa, S("addPointer:"), (void *)c);

	SEND(void, unsigned long)(pa, S("setCount:"), 40UL); /* grow past capacity 16 */
	unsigned long n = SEND(unsigned long)(pa, S("count"));
	id p0 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 0UL);
	id p1 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 1UL);
	id p2 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 2UL);
	id s3 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 3UL);
	id s20 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 20UL);
	id s39 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 39UL);

	id d = new_item();
	SEND(void, void *)(pa, S("addPointer:"), (void *)d); /* after grow, appends at index 40 */
	unsigned long n41 = SEND(unsigned long)(pa, S("count"));
	id at40 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 40UL);

	verdict("pointer-array-setcount-grow-zeros-and-appends",
	    n == 40 && p0 == a && p1 == b && p2 == c && s3 == NULL && s20 == NULL && s39 == NULL
	    && n41 == 41 && at40 == d,
	    "grow count %lu (want 40), old %p/%p/%p, nil %p %p %p; addPointer -> count %lu at40=%p d=%p",
	    n, (void *)p0, (void *)p1, (void *)p2, (void *)s3, (void *)s20, (void *)s39,
	    n41, (void *)at40, (void *)d);

	SEND(void)(pa, S("release"));
	SEND(void)(a, S("release"));
	SEND(void)(b, S("release"));
	SEND(void)(c, S("release"));
	SEND(void)(d, S("release"));
	pop_pool(pool);
}

static void case_pointer_array_grow_compact(void)
{
	void *pool = push_pool();
	id pa = new_strong_pointer_array();

	id a = new_item(), b = new_item(), c = new_item();
	SEND(void, void *)(pa, S("addPointer:"), (void *)a);
	SEND(void, void *)(pa, S("addPointer:"), (void *)b);
	SEND(void, void *)(pa, S("addPointer:"), (void *)c);

	SEND(void, unsigned long)(pa, S("setCount:"), 40UL); /* nil tail, marks compaction */
	SEND(void)(pa, S("compact"));                        /* removes the nil tail */
	unsigned long n = SEND(unsigned long)(pa, S("count"));
	id p0 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 0UL);
	id p1 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 1UL);
	id p2 = SEND(id, unsigned long)(pa, S("pointerAtIndex:"), 2UL);

	verdict("pointer-array-setcount-grow-compact-restores-count",
	    n == 3 && p0 == a && p1 == b && p2 == c,
	    "grow to 40 then compact: count %lu (want 3), objects %p/%p/%p",
	    n, (void *)p0, (void *)p1, (void *)p2);

	SEND(void)(pa, S("release"));
	SEND(void)(a, S("release"));
	SEND(void)(b, S("release"));
	SEND(void)(c, S("release"));
	pop_pool(pool);
}

static void case_pointer_array_coder(void)
{
	void *pool = push_pool();
	id pa = new_strong_pointer_array();
	id s0 = nsstr("alpha"), s1 = nsstr("beta"), s2 = nsstr("gamma"), s3 = nsstr("delta");
	SEND(void, void *)(pa, S("addPointer:"), (void *)s0);
	SEND(void, void *)(pa, S("addPointer:"), (void *)s1);
	SEND(void, void *)(pa, S("addPointer:"), (void *)s2);
	SEND(void, void *)(pa, S("addPointer:"), (void *)s3);
	unsigned long before = SEND(unsigned long)(pa, S("count"));

	id data = SEND(id, id)(C("NSKeyedArchiver"), S("archivedDataWithRootObject:"), pa);
	id back = data ? SEND(id, id)(C("NSKeyedUnarchiver"), S("unarchiveObjectWithData:"), data) : NULL;
	unsigned long n = back ? SEND(unsigned long)(back, S("count")) : 0UL;

	int same = 0;
	if (back && n == before)
	{
		same = 1;
		const char *want[4] = {"alpha", "beta", "gamma", "delta"};
		for (unsigned long i = 0; i < 4; i++)
		{
			id got = SEND(id, unsigned long)(back, S("pointerAtIndex:"), i);
			const char *got_c = got ? SEND(const char *)(got, S("UTF8String")) : NULL;
			if (got_c == NULL || strcmp(got_c, want[i]) != 0)
			{
				same = 0;
			}
		}
	}

	verdict("pointer-array-coder-roundtrip",
	    data != NULL && back != NULL && n == before && same,
	    "archived=%p back=%p count %lu->%lu same=%d (want 4 equal elements, no nil first half)",
	    (void *)data, (void *)back, before, n, same);

	SEND(void)(pa, S("release"));
	pop_pool(pool);
}

/* ---- legacy C interface --------------------------------------------------- */

typedef struct {
	void *hash, *isEqual, *retain, *release, *describe;
	const void *notAKeyMarker;
} PFMapKeyCb;
typedef struct {
	void *retain, *release, *describe;
} PFMapValCb;
typedef struct {
	void *hash, *isEqual, *retain, *release, *describe;
} PFHashCb;

static void *(*p_NSCreateMapTable)(PFMapKeyCb, PFMapValCb, unsigned long);
static void (*p_NSMapInsert)(void *, const void *, const void *);
static void (*p_NSMapInsertKnownAbsent)(void *, const void *, const void *);
static void *(*p_NSMapInsertIfAbsent)(void *, const void *, const void *);
static void (*p_NSMapRemove)(void *, const void *);
static void (*p_NSFreeMapTable)(void *);
static void *(*p_NSMapGet)(void *, const void *);
static void *(*p_NSCreateHashTable)(PFHashCb, unsigned long);
static void (*p_NSHashInsert)(void *, const void *);
static void (*p_NSHashRemove)(void *, const void *);
static void (*p_NSFreeHashTable)(void *);

static void case_legacy_c(void *foundation)
{
	PFMapKeyCb key_cb = *(PFMapKeyCb *)need(foundation, "NSObjectMapKeyCallBacks");
	PFMapValCb val_cb = *(PFMapValCb *)need(foundation, "NSObjectMapValueCallBacks");
	PFHashCb hash_cb = *(PFHashCb *)need(foundation, "NSObjectHashCallBacks");

	p_NSCreateMapTable = need(foundation, "NSCreateMapTable");
	p_NSMapInsert = need(foundation, "NSMapInsert");
	p_NSMapInsertKnownAbsent = need(foundation, "NSMapInsertKnownAbsent");
	p_NSMapInsertIfAbsent = need(foundation, "NSMapInsertIfAbsent");
	p_NSMapRemove = need(foundation, "NSMapRemove");
	p_NSFreeMapTable = need(foundation, "NSFreeMapTable");
	p_NSMapGet = need(foundation, "NSMapGet");
	p_NSCreateHashTable = need(foundation, "NSCreateHashTable");
	p_NSHashInsert = need(foundation, "NSHashInsert");
	p_NSHashRemove = need(foundation, "NSHashRemove");
	p_NSFreeHashTable = need(foundation, "NSFreeHashTable");

	void *pool = push_pool();

	void *map = p_NSCreateMapTable(key_cb, val_cb, 0UL);
	id k = new_item(), v = new_item();
	unsigned long k0 = retain_count(k), v0 = retain_count(v);
	p_NSMapInsert(map, (const void *)k, (const void *)v);
	unsigned long k1 = retain_count(k), v1 = retain_count(v);
	void *got = p_NSMapGet(map, (const void *)k);
	verdict("legacy-map-insert-retains-and-gets", k1 == k0 + 1 && v1 == v0 + 1 && got == v,
	    "key %lu->%lu value %lu->%lu, get=%p want %p", k0, k1, v0, v1, got, (void *)v);

	id k2 = new_item(), v2 = new_item();
	p_NSMapInsertKnownAbsent(map, (const void *)k2, (const void *)v2);
	unsigned long k2r = retain_count(k2);
	id k3 = new_item(), v3 = new_item();
	p_NSMapInsertIfAbsent(map, (const void *)k3, (const void *)v3);
	unsigned long k3r = retain_count(k3);
	verdict("legacy-map-insert-known-absent-and-if-absent-retain", k2r == 2 && k3r == 2,
	    "known-absent key count %lu, if-absent key count %lu (want 2 each)", k2r, k3r);

	p_NSMapRemove(map, (const void *)k);
	unsigned long k_rm = retain_count(k), v_rm = retain_count(v);
	verdict("legacy-map-remove-releases", k_rm == k0 && v_rm == v0,
	    "key %lu value %lu after remove (want %lu/%lu)", k_rm, v_rm, k0, v0);
	p_NSFreeMapTable(map); /* releases k2/v2/k3/v3 still in the table */
	unsigned long k2f = retain_count(k2), v2f = retain_count(v2);
	verdict("legacy-map-free-releases-remaining", k2f == 1 && v2f == 1,
	    "k2 %lu v2 %lu after free (want own count 1)", k2f, v2f);
	SEND(void)(k, S("release"));
	SEND(void)(v, S("release"));
	SEND(void)(k2, S("release"));
	SEND(void)(v2, S("release"));
	SEND(void)(k3, S("release"));
	SEND(void)(v3, S("release"));

	void *ht = p_NSCreateHashTable(hash_cb, 0UL);
	id o = new_item();
	unsigned long o0 = retain_count(o);
	p_NSHashInsert(ht, (const void *)o);
	unsigned long o1 = retain_count(o);
	p_NSHashRemove(ht, (const void *)o);
	unsigned long o2 = retain_count(o);
	verdict("legacy-hash-insert-remove-balanced", o1 == o0 + 1 && o2 == o0,
	    "object %lu->%lu insert, %lu remove (want +1 then back)", o0, o1, o2);
	p_NSFreeHashTable(ht);
	SEND(void)(o, S("release"));

	pop_pool(pool);
}

/* ---- keyed unarchiver: simple, nested, array of three --------------------- */

static id coded_root(id child)
{
	id root = SEND(id)(SEND(id)(C("PFItem"), S("alloc")), S("init"));
	if (child)
		coded_set_child(root, S("setChild:"), child);
	return root;
}

static void decode_scenario(const char *name, id root)
{
	id data = SEND(id, id)(C("NSKeyedArchiver"), S("archivedDataWithRootObject:"), root);
	long made_before = decoded_made;
	long dealloc_before = g_dealloc;
	if (data) {
		void *pool = push_pool();
		SEND(id, id)(C("NSKeyedUnarchiver"), S("unarchiveObjectWithData:"), data);
		pop_pool(pool); /* the decoded graph is autoreleased and frees here */
	}
	long made = decoded_made - made_before;
	long freed = g_dealloc - dealloc_before;
	verdict(name, data != NULL && made > 0 && made == freed,
	    "archived=%p made=%ld freed=%ld after pool (want made==freed)",
	    (void *)data, made, freed);
}

static void case_unarchive(void)
{
	id simple = coded_root(NULL);
	id nested = coded_root(coded_root(NULL));
	id a = coded_root(NULL), b = coded_root(NULL), c = coded_root(NULL);
	id three[3] = {a, b, c};
	id array = SEND(id, const id *, unsigned long)(C("NSArray"),
	    S("arrayWithObjects:count:"), three, 3);

	decode_scenario("unarchive-simple", simple);
	decode_scenario("unarchive-nested", nested);
	decode_scenario("unarchive-array-of-three", array);
	/* source fixtures stay owned by this process until exit; the contract is the
	 * decoded graph, which each scenario's pool creates and frees. */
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
	obj_get_class = need(objc, "object_getClass");
	class_get_superclass = need(objc, "class_getSuperclass");
	class_get_instance_method = need(objc, "class_getInstanceMethod");
	method_get_implementation = need(objc, "method_getImplementation");
	allocate_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	add_ivar = need(objc, "class_addIvar");
	get_ivar = need(objc, "class_getInstanceVariable");
	ivar_get_offset = need(objc, "ivar_getOffset");
	register_class = need(objc, "objc_registerClassPair");

	push_pool();
	make_classes();

	case_map_strong();
	case_map_copyin();
	case_map_weak();
	case_hash_strong();
	case_hash_weak();
	case_copy_collections();
	case_pointer_array();
	case_pointer_array_shrink();
	case_pointer_array_grow();
	case_pointer_array_grow_compact();
	case_pointer_array_coder();
	case_legacy_c(foundation);
	case_unarchive();

	if (failed)
		printf("PROBE-FAIL pointer-functions: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK pointer-functions: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
