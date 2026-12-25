/* constant-literals-probe.c - the objects the compiler writes for @1, @1.0, @[ ] and @{ } behave as the ordinary ones.
 * START_AI_HEADER
 * MODULE: tests/src/constant-literals-probe.c
 * PURPOSE: the number classes of these literals had five methods and no parent: retain answered nil, so a dictionary
 *   stored a NULL key and the reader of its keys crashed in CFGetTypeID; the array and dictionary classes held no
 *   elements, and the empty literals were zeroed words.
 * INTERFACE: sh build-freebsd/guest-probe.sh constant-literals-probe 90
 *   PROBE-OK constant-literals-probe cases=<N>
 *   PROBE-FAIL constant-literals-probe failed=<names> (every case has its own CLIT line above)
 * CONTRACT: the records below have the layout the compiler gives them and lie in a page that is made read only, so a
 *   write to a constant ends the probe. A constant and an ordinary object of the same content hash alike, are equal
 *   both ways and answer the CF calls alike. A name taken from a stand-in leads to the definition that the framework,
 *   asked by itself, gives for it.
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 * PROBE-LINK: usr/lib/CoreFoundationExtras.dylib
 * PROBE-LINK: usr/lib/FoundationExtras.dylib
 * PROBE-LINK: System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
 * PROBE-LINK: System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
 * END_AI_HEADER */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

typedef const void *Ref;
typedef void *id;
typedef void *SEL;
typedef long Index;
struct range { Index location, length; };

extern id objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern void objc_msgSend(void);
extern id objc_retain(id);
extern void objc_release(id);
extern id objc_autorelease(id);
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);

extern unsigned long CFGetTypeID(Ref);
extern unsigned long CFHash(Ref);
extern unsigned char CFEqual(Ref, Ref);
extern Ref CFRetain(Ref);
extern void CFRelease(Ref);
extern Ref CFCopyDescription(Ref);
extern Ref CFGetAllocator(Ref);
extern Ref kCFAllocatorSystemDefault;
extern Ref kCFBooleanTrue;
extern Ref kCFBooleanFalse;
extern char kCFTypeDictionaryKeyCallBacks[], kCFTypeDictionaryValueCallBacks[], kCFTypeArrayCallBacks[];

extern unsigned long CFNumberGetTypeID(void);
extern Ref CFNumberCreate(Ref, Index, const void *);
extern unsigned char CFNumberGetValue(Ref, Index, void *);
extern Index CFNumberGetType(Ref);
extern unsigned char CFNumberIsFloatType(Ref);
extern Index CFNumberCompare(Ref, Ref, void *);

extern unsigned long CFStringGetTypeID(void);
extern Ref CFStringCreateWithCString(Ref, const char *, unsigned);
extern Index CFStringGetLength(Ref);

extern unsigned long CFArrayGetTypeID(void);
extern Ref CFArrayCreate(Ref, const void **, Index, const void *);
extern Index CFArrayGetCount(Ref);
extern Ref CFArrayGetValueAtIndex(Ref, Index);
extern void CFArrayGetValues(Ref, struct range, const void **);
extern unsigned char CFArrayContainsValue(Ref, struct range, Ref);
extern Ref CFArrayCreateCopy(Ref, Ref);
extern Ref CFArrayCreateMutableCopy(Ref, Index, Ref);
extern void CFArrayAppendValue(Ref, Ref);

extern unsigned long CFDictionaryGetTypeID(void);
extern Ref CFDictionaryCreate(Ref, const void **, const void **, Index, const void *, const void *);
extern Index CFDictionaryGetCount(Ref);
extern Ref CFDictionaryGetValue(Ref, Ref);
extern unsigned char CFDictionaryGetValueIfPresent(Ref, Ref, const void **);
extern unsigned char CFDictionaryGetKeyIfPresent(Ref, Ref, const void **);
extern unsigned char CFDictionaryContainsKey(Ref, Ref);
extern unsigned char CFDictionaryContainsValue(Ref, Ref);
extern Index CFDictionaryGetCountOfKey(Ref, Ref);
extern Index CFDictionaryGetCountOfValue(Ref, Ref);
extern void CFDictionaryGetKeysAndValues(Ref, const void **, const void **);
extern void CFDictionaryApplyFunction(Ref, void (*)(const void *, const void *, void *), void *);
extern Ref CFDictionaryCreateCopy(Ref, Ref);
extern Ref CFDictionaryCreateMutableCopy(Ref, Index, Ref);
extern Ref CFDictionaryCreateMutable(Ref, Index, const void *, const void *);
extern void CFDictionarySetValue(Ref, Ref, Ref);

extern unsigned char CFPropertyListIsValid(Ref, Index);
extern Ref CFPropertyListCreateDeepCopy(Ref, Ref, unsigned long);
extern Ref CFPropertyListCreateData(Ref, Ref, Index, unsigned long, Ref *);
extern Ref CFPropertyListCreateWithData(Ref, Ref, unsigned long, Index *, Ref *);

#define UTF8 0x08000100
#define XML_PLIST 100
#define BINARY_PLIST 200
#define SINT32 3
#define SINT64 4
#define FLOAT32 5
#define FLOAT64 6
#define CHAR_TYPE 7
#define PAGE 4096
#define MANY 40
#define WGHT 0x77676874u /* 'wght' */
#define WDTH 0x77647468u /* 'wdth' */
#define STR(s) ((Ref)__builtin___CFStringMakeConstantString("" s ""))
/* a stand-in and the framework behind it */
#define IN_CF "/usr/lib/CoreFoundationExtras.dylib", "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
#define IN_FOUNDATION "/usr/lib/FoundationExtras.dylib", "/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation"

#define CALL(type, ...) ((type (*)(id, SEL, ...))objc_msgSend)
#define SEND(type, object, name) (((type (*)(id, SEL))objc_msgSend)((id)(object), sel_registerName(name)))
#define SEND1(type, object, name, a) (((type (*)(id, SEL, Ref))objc_msgSend)((id)(object), sel_registerName(name), (a)))
#define YES_OF(object, name, a) (SEND1(signed char, object, name, a) != 0)

/* START_RECORDS */
/* the classes are bound as a program binds them: by the symbols of the images it links against */
extern char IntegerClass[] __asm__("_OBJC_CLASS_$_NSConstantIntegerNumber");
extern char FloatClass[] __asm__("_OBJC_CLASS_$_NSConstantFloatNumber");
extern char DoubleClass[] __asm__("_OBJC_CLASS_$_NSConstantDoubleNumber");
extern char ArrayClass[] __asm__("_OBJC_CLASS_$_NSConstantArray");
extern char DictionaryClass[] __asm__("_OBJC_CLASS_$_NSConstantDictionary");
/* @[] and @{} are these two objects themselves */
extern char EmptyArray[] __asm__("___NSArray0__struct");
extern char EmptyDictionary[] __asm__("___NSDictionary0__struct");

struct integer { void *isa; const char *encoding; long long value; };
struct real32 { void *isa; float value; };
struct real64 { void *isa; double value; };
struct array { void *isa; unsigned long count; const void **objects; };
struct dictionary { void *isa; unsigned long options, count; const void **keys, **values; };

static const void *array_objects[3], *axes_objects[2];
static const void *keys1[1], *values1[1], *keys3[3], *values3[3], *keys40[MANY], *values40[MANY];
static const void *outer_keys[2], *outer_values[2];

static struct __attribute__((aligned(PAGE))) {
	struct integer one, wght, wdth, big, unsigned_big, negative, byte;
	struct real32 half;
	struct real64 point;
	struct array array, axes;
	struct dictionary dict1, dict3, dict40, outer;
} rom = {
	{ IntegerClass, "i", 1 },
	{ IntegerClass, "I", WGHT },
	{ IntegerClass, "I", WDTH },
	{ IntegerClass, "q", 9876543210LL },
	{ IntegerClass, "Q", 42 },
	{ IntegerClass, "i", -5 },
	{ IntegerClass, "c", 97 },
	{ FloatClass, 1.5f },
	{ DoubleClass, 2.2 },
	{ ArrayClass, 3, array_objects },
	{ ArrayClass, 2, axes_objects },
	{ DictionaryClass, 1, 1, keys1, values1 },
	{ DictionaryClass, 1, 3, keys3, values3 },
	{ DictionaryClass, 1, MANY, keys40, values40 },
	{ DictionaryClass, 1, 2, outer_keys, outer_values },
};
/* END_RECORDS */

static int cases;
static char failed[2048];

static void check(const char *name, int ok)
{
	cases++;
	if (!ok && strlen(failed) + strlen(name) + 2 < sizeof failed) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("CLIT %s %s\n", name, ok ? "ok" : "BAD");
	fflush(stdout);
}

static void check_of(const char *group, const char *what, int ok)
{
	char name[64];
	snprintf(name, sizeof name, "%s-%s", group, what);
	check(name, ok);
}

static id number_with(const char *selector, long long value)
{
	return ((id (*)(id, SEL, long long))objc_msgSend)(objc_getClass("NSNumber"), sel_registerName(selector), value);
}

static id number_with_double(const char *selector, double value)
{
	return ((id (*)(id, SEL, double))objc_msgSend)(objc_getClass("NSNumber"), sel_registerName(selector), value);
}

static id number_with_float(float value)
{
	return ((id (*)(id, SEL, float))objc_msgSend)(objc_getClass("NSNumber"), sel_registerName("numberWithFloat:"), value);
}

/* START_NUMBER_CASES */
/* `constant` is a record of the page, `plain` the number the framework makes of the same C value */
static void number(const char *name, const void *constant, id plain, const char *encoding, int is_float)
{
	Ref c = constant, p = plain;
	long long whole = 0, whole_plain = 1;
	double real = 0, real_plain = 1;
	unsigned char exact, exact_plain;

	check_of(name, "type-id", CFGetTypeID(c) == CFNumberGetTypeID());
	check_of(name, "number-type", CFNumberGetType(c) == CFNumberGetType(p));
	check_of(name, "float-type", (CFNumberIsFloatType(c) != 0) == is_float);
	exact = CFNumberGetValue(c, SINT64, &whole);
	exact_plain = CFNumberGetValue(p, SINT64, &whole_plain);
	check_of(name, "as-integer", exact == exact_plain && whole == whole_plain);
	exact = CFNumberGetValue(c, FLOAT64, &real);
	exact_plain = CFNumberGetValue(p, FLOAT64, &real_plain);
	check_of(name, "as-double", exact == exact_plain && real == real_plain);
	check_of(name, "value-methods", SEND(long long, c, "longLongValue") == SEND(long long, p, "longLongValue") &&
		SEND(double, c, "doubleValue") == SEND(double, p, "doubleValue") &&
		SEND(int, c, "intValue") == SEND(int, p, "intValue") &&
		(SEND(signed char, c, "boolValue") != 0) == (SEND(signed char, p, "boolValue") != 0));
	check_of(name, "objc-type", strcmp(SEND(const char *, c, "objCType"), encoding) == 0);
	check_of(name, "hash", CFHash(c) == CFHash(p) &&
		SEND(unsigned long, c, "hash") == SEND(unsigned long, p, "hash"));
	check_of(name, "equal", CFEqual(c, p) && CFEqual(p, c) && YES_OF(c, "isEqual:", p) && YES_OF(p, "isEqual:", c) &&
		YES_OF(c, "isEqualToNumber:", p) && YES_OF(p, "isEqualToNumber:", c));
	check_of(name, "compare", CFNumberCompare(c, p, 0) == 0 && CFNumberCompare(p, c, 0) == 0 &&
		SEND1(long, c, "compare:", p) == 0 && SEND1(long, p, "compare:", c) == 0);
	check_of(name, "description", CFEqual(SEND(Ref, c, "description"), SEND(Ref, p, "description")) &&
		CFEqual(SEND(Ref, c, "stringValue"), SEND(Ref, p, "stringValue")));
	Ref text = CFCopyDescription(c);
	check_of(name, "cf-description", text && CFGetTypeID(text) == CFStringGetTypeID() && CFStringGetLength(text) > 0);
	if (text)
		CFRelease(text);
	check_of(name, "lifetime", CFRetain(c) == c && objc_retain((id)c) == (id)c && SEND(id, c, "copy") == (id)c &&
		SEND(unsigned long, c, "retainCount") == ~0UL && CFGetAllocator(c) == kCFAllocatorSystemDefault);
}

static void numbers(void)
{
	number("int", &rom.one, number_with("numberWithInt:", 1), "i", 0);
	number("uint-wght", &rom.wght, number_with("numberWithUnsignedInt:", WGHT), "I", 0);
	number("longlong", &rom.big, number_with("numberWithLongLong:", 9876543210LL), "q", 0);
	number("ulonglong", &rom.unsigned_big, number_with("numberWithUnsignedLongLong:", 42), "Q", 0);
	number("negative", &rom.negative, number_with("numberWithInt:", -5), "i", 0);
	number("char", &rom.byte, number_with("numberWithChar:", 97), "c", 0);
	number("float", &rom.half, number_with_float(1.5f), "f", 1);
	number("double", &rom.point, number_with_double("numberWithDouble:", 2.2), "d", 1);

	int two = 2, zero = 0;
	Ref greater = CFNumberCreate(0, SINT32, &two), less = CFNumberCreate(0, SINT32, &zero);
	check("number-order", CFNumberCompare(&rom.one, greater, 0) == -1 && CFNumberCompare(greater, &rom.one, 0) == 1 &&
		CFNumberCompare(&rom.one, less, 0) == 1 && CFNumberCompare(less, &rom.one, 0) == -1 &&
		CFNumberCompare(&rom.one, &rom.point, 0) == -1 && CFNumberCompare(&rom.point, &rom.one, 0) == 1 &&
		SEND1(long, greater, "compare:", &rom.one) == 1 && SEND1(long, &rom.one, "compare:", greater) == -1);
	check("number-differs", !CFEqual(&rom.one, greater) && !CFEqual(greater, &rom.one) && !CFEqual(&rom.wght, &rom.wdth) &&
		!CFEqual(&rom.one, STR("1")) && !CFEqual(STR("1"), &rom.one));
	check("number-boolean", CFNumberCompare(&rom.one, &rom.negative, 0) == 1 &&
		YES_OF(&rom.one, "isEqual:", kCFBooleanTrue) && YES_OF(kCFBooleanTrue, "isEqual:", &rom.one));
}
/* cross-compare between a plain CF number and a constant literal number: the reverse path must mirror the direct one */
static void cross_numbers(void)
{
	int one = 1, two = 2;
	Ref plain_one = CFNumberCreate(0, SINT32, &one);
	Ref plain_two = CFNumberCreate(0, SINT32, &two);
	double d = 1.0;
	Ref plain_double = CFNumberCreate(0, FLOAT64, &d);

	check("cross-equal", CFEqual(plain_one, &rom.one) && CFEqual(&rom.one, plain_one) &&
		YES_OF(plain_one, "isEqual:", &rom.one) && YES_OF(&rom.one, "isEqual:", plain_one));
	check("cross-compare", CFNumberCompare(plain_one, &rom.one, 0) == 0 && CFNumberCompare(&rom.one, plain_one, 0) == 0 &&
		SEND1(long, plain_one, "compare:", &rom.one) == 0 && SEND1(long, &rom.one, "compare:", plain_one) == 0);
	check("cross-order", CFNumberCompare(plain_one, plain_two, 0) == -1 && CFNumberCompare(plain_two, plain_one, 0) == 1 &&
		CFNumberCompare(plain_one, &rom.one, 0) == 0);
	check("cross-int-float", CFEqual(plain_one, plain_double) && CFEqual(plain_double, plain_one) &&
		CFNumberCompare(plain_one, plain_double, 0) == 0);
	const void *keys[1] = { plain_one }, *vals[1] = { STR("v") };
	Ref dict = CFDictionaryCreate(0, keys, vals, 1, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	check("cross-dict-key", CFDictionaryGetValue(dict, &rom.one) == STR("v") && CFDictionaryContainsKey(dict, &rom.one));
	CFRelease(plain_one);
	CFRelease(plain_two);
	CFRelease(plain_double);
	CFRelease(dict);
}


/* CFBoolean and CFNumber are two types of CF and one kind of NSNumber: isEqual:, compare: and the CFNumber functions
 * take a boolean for the number it converts to, CFEqual does not */
static void boolean_numbers(void)
{
	int zero = 0, one = 1, two = 2;
	Ref plain_zero = CFNumberCreate(0, SINT32, &zero);
	Ref plain_one = CFNumberCreate(0, SINT32, &one);
	Ref plain_two = CFNumberCreate(0, SINT32, &two);
	double nothing = __builtin_nan("");
	Ref not_a_number = CFNumberCreate(0, FLOAT64, &nothing);

	check("boolean-equal", YES_OF(kCFBooleanTrue, "isEqual:", plain_one) && YES_OF(plain_one, "isEqual:", kCFBooleanTrue) &&
		YES_OF(kCFBooleanTrue, "isEqual:", &rom.one) && YES_OF(&rom.one, "isEqual:", kCFBooleanTrue) &&
		!CFEqual(kCFBooleanTrue, plain_one) && !CFEqual(plain_one, kCFBooleanTrue) &&
		CFHash(kCFBooleanTrue) == CFHash(plain_one));
	check("boolean-compare", SEND1(long, kCFBooleanTrue, "compare:", plain_one) == 0 &&
		SEND1(long, plain_one, "compare:", kCFBooleanTrue) == 0 &&
		SEND1(long, kCFBooleanFalse, "compare:", plain_zero) == 0 &&
		SEND1(long, plain_zero, "compare:", kCFBooleanFalse) == 0 &&
		SEND1(long, kCFBooleanTrue, "compare:", plain_two) == -1 &&
		SEND1(long, plain_two, "compare:", kCFBooleanTrue) == 1 &&
		!YES_OF(kCFBooleanTrue, "isEqual:", plain_two) && !YES_OF(plain_two, "isEqual:", kCFBooleanTrue));
	check("boolean-cf-compare", CFNumberCompare(kCFBooleanTrue, plain_one, 0) == 0 &&
		CFNumberCompare(plain_one, kCFBooleanTrue, 0) == 0 && CFNumberCompare(kCFBooleanTrue, plain_two, 0) == -1 &&
		CFNumberCompare(plain_two, kCFBooleanTrue, 0) == 1 &&
		CFNumberCompare(kCFBooleanFalse, kCFBooleanTrue, 0) == -1 &&
		CFNumberCompare(kCFBooleanTrue, &rom.one, 0) == 0 && CFNumberCompare(&rom.one, kCFBooleanTrue, 0) == 0);

	int as_int = -1;
	long long as_long = -1;
	float as_float = -1;
	double as_double = -1;
	check("boolean-value", CFNumberGetType(kCFBooleanTrue) == CHAR_TYPE &&
		CFNumberGetValue(kCFBooleanTrue, SINT32, &as_int) && as_int == 1 &&
		CFNumberGetValue(kCFBooleanTrue, SINT64, &as_long) && as_long == 1 &&
		CFNumberGetValue(kCFBooleanTrue, FLOAT32, &as_float) && as_float == 1 &&
		CFNumberGetValue(kCFBooleanTrue, FLOAT64, &as_double) && as_double == 1 &&
		CFNumberGetValue(kCFBooleanFalse, SINT32, &as_int) && as_int == 0);
	check("boolean-is-no-nan", !YES_OF(kCFBooleanTrue, "isEqual:", not_a_number) &&
		!YES_OF(not_a_number, "isEqual:", kCFBooleanTrue) &&
		CFNumberCompare(kCFBooleanTrue, not_a_number, 0) == 1 &&
		CFNumberCompare(not_a_number, kCFBooleanTrue, 0) == -1);

	CFRelease(plain_zero);
	CFRelease(plain_one);
	CFRelease(plain_two);
	CFRelease(not_a_number);
}

/* END_NUMBER_CASES */

/* START_KEY_CASES */
/* number literals as keys of an ordinary dictionary: the variation axes of a font */
static void number_keys(void)
{
	const void *keys[2] = { &rom.wght, &rom.wdth }, *values[2] = { &rom.one, &rom.point };
	Ref built = CFDictionaryCreate(0, keys, values, 2, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	const void *got_keys[2] = { 0, 0 }, *got_values[2] = { 0, 0 };
	CFDictionaryGetKeysAndValues(built, got_keys, got_values);
	check("number-keys-kept", got_keys[0] && got_keys[1] && got_values[0] && got_values[1] &&
		CFGetTypeID(got_keys[0]) == CFNumberGetTypeID() && CFGetTypeID(got_keys[1]) == CFNumberGetTypeID());

	unsigned int tag = WGHT;
	long long wide = tag;
	Ref as_int = CFNumberCreate(0, SINT32, &tag), as_long = CFNumberCreate(0, SINT64, &wide);
	check("number-keys-found", CFDictionaryGetValue(built, as_int) == &rom.one &&
		CFDictionaryGetValue(built, as_long) == &rom.one && CFDictionaryGetValue(built, &rom.wght) == &rom.one);

	const void *plain_key[1] = { as_long }, *plain_value[1] = { STR("weight") };
	Ref plain = CFDictionaryCreate(0, plain_key, plain_value, 1, kCFTypeDictionaryKeyCallBacks,
		kCFTypeDictionaryValueCallBacks);
	check("number-keys-constant-finds-plain", CFDictionaryGetValue(plain, &rom.wght) == STR("weight") &&
		CFDictionaryGetValue(plain, &rom.wdth) == 0);

	id literal = ((id (*)(id, SEL, const void **, const void **, unsigned long))objc_msgSend)(objc_getClass("NSDictionary"),
		sel_registerName("dictionaryWithObjects:forKeys:count:"), values, keys, 2);
	check("number-keys-objc", SEND(unsigned long, literal, "count") == 2 &&
		SEND1(id, literal, "objectForKey:", as_int) == (id)&rom.one &&
		SEND1(id, literal, "objectForKey:", &rom.wdth) == (id)&rom.point && CFEqual(literal, built));
}

/* a number literal put into a mutable dictionary: CF stores what the retain of the key answers */
static void number_key_set(void)
{
	Ref mutable = CFDictionaryCreateMutable(0, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	CFDictionarySetValue(mutable, &rom.wght, &rom.point);
	CFDictionarySetValue(mutable, STR("axis"), &rom.one);
	const void *keys[2] = { 0, 0 }, *values[2] = { 0, 0 };
	CFDictionaryGetKeysAndValues(mutable, keys, values);
	/* the order of the pairs is the table's own */
	const void *key = values[0] == &rom.point ? keys[0] : values[1] == &rom.point ? keys[1] : 0;

	long long tag = WGHT;
	Ref plain = CFNumberCreate(0, SINT64, &tag);
	int number = key && CFGetTypeID(key) == CFNumberGetTypeID();
	check("number-set-key", CFDictionaryGetCount(mutable) == 2 && number);
	check("number-set-equal", number && CFHash(key) == CFHash(plain) && CFEqual(key, plain) && CFEqual(plain, key) &&
		CFDictionaryGetValue(mutable, plain) == &rom.point);
	int kept = 0;
	if (number) {
		kept = CFRetain(key) == key;
		CFRelease(key);
		kept = kept && CFGetTypeID(key) == CFNumberGetTypeID() && CFHash(key) == CFHash(plain) && CFEqual(key, plain);
	}
	/* the dictionary lets its keys go: the constant stays what it was */
	CFRelease(mutable);
	check("number-set-lifetime", kept && CFHash(&rom.wght) == CFHash(plain) && CFEqual(&rom.wght, plain));
	CFRelease(plain);
}
/* END_KEY_CASES */

/* START_ARRAY_CASES */
static void arrays(void)
{
	Ref a = &rom.array;
	int one = 1;
	Ref plain_one = CFNumberCreate(0, SINT32, &one);
	const void *same[3] = { plain_one, CFStringCreateWithCString(0, "two", UTF8), number_with_double("numberWithDouble:", 2.2) };
	Ref plain = CFArrayCreate(0, same, 3, kCFTypeArrayCallBacks);
	struct range all = { 0, 3 };

	check("array-type-id", CFGetTypeID(a) == CFArrayGetTypeID());
	check("array-count", CFArrayGetCount(a) == 3 && SEND(unsigned long, a, "count") == 3);
	check("array-elements", CFArrayGetValueAtIndex(a, 0) == &rom.one && CFArrayGetValueAtIndex(a, 2) == &rom.point &&
		((id (*)(id, SEL, unsigned long))objc_msgSend)((id)a, sel_registerName("objectAtIndex:"), 1) == (id)STR("two"));
	const void *got[3] = { 0, 0, 0 };
	CFArrayGetValues(a, all, got);
	check("array-get-values", got[0] == &rom.one && got[1] == STR("two") && got[2] == &rom.point);
	check("array-contains", CFArrayContainsValue(a, all, plain_one) && YES_OF(a, "containsObject:", plain_one) &&
		!YES_OF(a, "containsObject:", STR("three")));
	check("array-equal", CFEqual(a, plain) && CFEqual(plain, a) && YES_OF(a, "isEqual:", plain) &&
		YES_OF(plain, "isEqual:", a) && CFHash(a) == CFHash(plain));

	unsigned long seen = 0;
	id walk = SEND(id, a, "objectEnumerator"), item;
	while ((item = SEND(id, walk, "nextObject")) != 0)
		seen++;
	check("array-enumerator", seen == 3);

	/* what for-in compiles to */
	unsigned long state[8] = { 0 };
	id buffer[2];
	unsigned long n, total = 0, matched = 0;
	while ((n = ((unsigned long (*)(id, SEL, void *, id *, unsigned long))objc_msgSend)((id)a,
			sel_registerName("countByEnumeratingWithState:objects:count:"), state, buffer, 2)) != 0 && total < 8) {
		unsigned long i;
		for (i = 0; i < n && i < 3; i++)
			matched += ((const void **)state[1])[i] == array_objects[total + i];
		total += n;
	}
	check("array-fast-enumeration", total == 3 && matched == 3);

	Ref copy = CFArrayCreateCopy(0, a);
	Ref mutable = CFArrayCreateMutableCopy(0, 0, a);
	CFArrayAppendValue(mutable, STR("more"));
	id objc_mutable = SEND(id, a, "mutableCopy");
	SEND1(void, objc_mutable, "addObject:", STR("more"));
	check("array-copy", copy && CFEqual(copy, a) && SEND(id, a, "copy") == (id)a);
	check("array-mutable-copy-cf", CFArrayGetCount(mutable) == 4 && CFArrayGetCount(a) == 3);
	check("array-mutable-copy-objc", SEND(unsigned long, objc_mutable, "count") == 4);
	check("array-mutable-copies-equal", CFEqual(objc_mutable, mutable) && CFEqual(mutable, objc_mutable));
	/* arrays of NSArray compare their elements by isEqual:, also with an array CF has made; two arrays of CF keep
	 * CFEqual, which holds no boolean equal to a number */
	Ref counted_one = number_with("numberWithInt:", 1);
	id yes = SEND1(id, objc_getClass("NSMutableArray"), "arrayWithObject:", kCFBooleanTrue);
	id counted = SEND1(id, objc_getClass("NSMutableArray"), "arrayWithObject:", counted_one);
	Ref cf_yes = CFArrayCreate(0, &kCFBooleanTrue, 1, kCFTypeArrayCallBacks);
	Ref cf_counted = CFArrayCreate(0, &counted_one, 1, kCFTypeArrayCallBacks);
	check("array-boolean-equals-one", YES_OF(yes, "isEqual:", counted) && YES_OF(counted, "isEqual:", yes) &&
		CFEqual(yes, counted) && CFEqual(yes, cf_counted) && CFEqual(cf_counted, yes) &&
		CFEqual(counted, cf_yes) && CFEqual(cf_yes, counted) && !CFEqual(cf_yes, cf_counted));
	CFRelease(cf_yes);
	CFRelease(cf_counted);
	Ref text = CFCopyDescription(a);
	check("array-description", text && CFGetTypeID(text) == CFStringGetTypeID() && SEND(id, a, "description") != (id)a &&
		CFEqual(SEND(Ref, a, "description"), SEND(Ref, plain, "description")));
}
/* END_ARRAY_CASES */

/* START_DICTIONARY_CASES */
struct visit { const void **keys, **values; unsigned long count, matched, calls; };

static void visit_pair(const void *key, const void *value, void *context)
{
	struct visit *v = context;
	unsigned long i;
	v->calls++;
	for (i = 0; i < v->count; i++)
		if (v->keys[i] == key && v->values[i] == value)
			v->matched++;
}

static void dictionary(const char *name, const void *constant, const void **keys, const void **values, unsigned long count,
	const char *(*key_text)(unsigned long))
{
	Ref d = constant;
	Ref plain = CFDictionaryCreate(0, keys, values, count, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	unsigned long i, found = 0, asked = 0;

	check_of(name, "type-id", CFGetTypeID(d) == CFDictionaryGetTypeID());
	check_of(name, "count", CFDictionaryGetCount(d) == (Index)count && SEND(unsigned long, d, "count") == count);
	for (i = 0; i < count; i++) {
		/* an equal string that is another object */
		Ref key = CFStringCreateWithCString(0, key_text(i), UTF8);
		const void *value = 0, *stored = 0;
		found += CFDictionaryGetValue(d, key) == values[i] && CFDictionaryGetValue(d, keys[i]) == values[i] &&
			SEND1(id, d, "objectForKey:", key) == (id)values[i];
		asked += CFDictionaryGetValueIfPresent(d, key, &value) && value == values[i] && CFDictionaryContainsKey(d, key) &&
			CFDictionaryGetKeyIfPresent(d, key, &stored) && stored == keys[i] && CFDictionaryGetCountOfKey(d, key) == 1 &&
			CFDictionaryContainsValue(d, values[i]) && CFDictionaryGetCountOfValue(d, values[i]) >= 1;
		CFRelease(key);
	}
	check_of(name, "lookup", found == count);
	check_of(name, "queries", asked == count);
	const void *value = STR("untouched");
	check_of(name, "absent", CFDictionaryGetValue(d, STR("no such key")) == 0 &&
		!CFDictionaryContainsKey(d, STR("no such key")) && !CFDictionaryGetValueIfPresent(d, STR("no such key"), &value) &&
		value == STR("untouched") && !CFDictionaryContainsValue(d, STR("no such value")));

	const void *got_keys[MANY] = { 0 }, *got_values[MANY] = { 0 };
	struct visit v = { keys, values, count, 0, 0 };
	CFDictionaryGetKeysAndValues(d, got_keys, got_values);
	for (i = 0, found = 0; i < count; i++)
		found += got_keys[i] == keys[i] && got_values[i] == values[i];
	check_of(name, "keys-and-values", found == count);
	CFDictionaryApplyFunction(d, visit_pair, &v);
	check_of(name, "apply", v.calls == count && v.matched == count);

	id walk = SEND(id, d, "keyEnumerator"), key;
	for (found = 0; (key = SEND(id, walk, "nextObject")) != 0 && found <= count; found++)
		;
	unsigned long state[8] = { 0 }, total = 0, n;
	id buffer[2];
	while ((n = ((unsigned long (*)(id, SEL, void *, id *, unsigned long))objc_msgSend)((id)d,
			sel_registerName("countByEnumeratingWithState:objects:count:"), state, buffer, 2)) != 0 && total <= count)
		total += n;
	check_of(name, "enumeration", found == count && total == count && SEND(unsigned long, SEND(id, d, "allKeys"), "count") == count &&
		SEND(unsigned long, SEND(id, d, "allValues"), "count") == count);

	check_of(name, "equal", CFEqual(d, plain) && CFEqual(plain, d) && YES_OF(d, "isEqual:", plain) &&
		YES_OF(plain, "isEqual:", d) && CFHash(d) == CFHash(plain));

	Ref copy = CFDictionaryCreateCopy(0, d);
	Ref mutable = CFDictionaryCreateMutableCopy(0, 0, d);
	CFDictionarySetValue(mutable, STR("more"), STR("more"));
	id objc_mutable = SEND(id, d, "mutableCopy");
	((void (*)(id, SEL, Ref, Ref))objc_msgSend)(objc_mutable, sel_registerName("setObject:forKey:"), STR("more"), STR("more"));
	check_of(name, "copies", copy && CFEqual(copy, d) && CFEqual(copy, plain) &&
		CFDictionaryGetCount(mutable) == (Index)count + 1 && CFDictionaryGetCount(d) == (Index)count &&
		SEND(unsigned long, objc_mutable, "count") == count + 1 && CFEqual(objc_mutable, mutable) &&
		SEND(id, d, "copy") == (id)d);
	Ref text = CFCopyDescription(d);
	check_of(name, "description", text && CFGetTypeID(text) == CFStringGetTypeID() &&
		SEND(id, d, "description") != (id)d && CFGetTypeID(SEND(Ref, d, "description")) == CFStringGetTypeID());
}

static char many_names[MANY][8];
static const char *key_one(unsigned long i) { (void)i; return "key"; }
static const char *key_three(unsigned long i) { static const char *t[3] = { "alpha", "beta", "gamma" }; return t[i]; }
static const char *key_many(unsigned long i) { return many_names[i]; }
/* END_DICTIONARY_CASES */

/* START_NESTED_CASES */
static void nested(void)
{
	Ref d = &rom.outer;
	Ref inner = CFDictionaryGetValue(d, STR("axes"));
	check("nested-read", inner == &rom.axes && CFArrayGetCount(inner) == 2 &&
		CFArrayGetValueAtIndex(inner, 0) == &rom.wght && CFDictionaryGetCount(CFDictionaryGetValue(d, STR("table"))) == 3);
	check("nested-plist-valid", CFPropertyListIsValid(d, XML_PLIST) && CFPropertyListIsValid(d, BINARY_PLIST));
	Ref deep = CFPropertyListCreateDeepCopy(0, d, 0);
	check("nested-deep-copy", deep && deep != d && CFEqual(deep, d) && CFEqual(d, deep));
	int format;
	for (format = XML_PLIST; format <= BINARY_PLIST; format += BINARY_PLIST - XML_PLIST) {
		Ref data = CFPropertyListCreateData(0, d, format, 0, 0);
		Ref back = data ? CFPropertyListCreateWithData(0, data, 0, 0, 0) : 0;
		check(format == XML_PLIST ? "nested-plist-xml" : "nested-plist-binary", back && CFEqual(back, d) && CFEqual(d, back));
	}
}
/* END_NESTED_CASES */

static void empty(void)
{
	Ref a = EmptyArray, d = EmptyDictionary;
	Ref plain_a = CFArrayCreate(0, 0, 0, kCFTypeArrayCallBacks);
	Ref plain_d = CFDictionaryCreate(0, 0, 0, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	check("empty-array", CFGetTypeID(a) == CFArrayGetTypeID() && CFArrayGetCount(a) == 0 &&
		CFEqual(a, plain_a) && CFEqual(plain_a, a) && CFRetain(a) == a && SEND(id, SEND(id, a, "objectEnumerator"), "nextObject") == 0);
	check("empty-dictionary", CFGetTypeID(d) == CFDictionaryGetTypeID() && CFDictionaryGetCount(d) == 0 &&
		CFEqual(d, plain_d) && CFEqual(plain_d, d) && CFRetain(d) == d && CFDictionaryGetValue(d, STR("key")) == 0);
}

/* What a two-level import of the name from an image gets: its own definition, or else the one it re-exports.
 * The probe links the stand-ins ahead of the frameworks, so what the linker bound here comes from a stand-in
 * too: only the framework asked by itself tells a stand-in's own definition from the framework's. */
static const void *exported(const char *path, const char *symbol)
{
	void *image = dlopen(path, RTLD_NOLOAD | RTLD_FIRST);
	return image ? dlsym(image, symbol) : 0;
}

static void stand_ins(void)
{
	static const struct { const char *name, *stand_in, *framework, *symbol; const void *bound; } names[] = {
		{ "array", IN_CF, "OBJC_CLASS_$_NSConstantArray", ArrayClass },
		{ "dictionary", IN_CF, "OBJC_CLASS_$_NSConstantDictionary", DictionaryClass },
		{ "empty-array", IN_CF, "__NSArray0__struct", EmptyArray },
		{ "empty-dictionary", IN_CF, "__NSDictionary0__struct", EmptyDictionary },
		{ "integer", IN_FOUNDATION, "OBJC_CLASS_$_NSConstantIntegerNumber", IntegerClass },
		{ "double", IN_FOUNDATION, "OBJC_CLASS_$_NSConstantDoubleNumber", DoubleClass },
	};
	unsigned long i;
	for (i = 0; i < sizeof names / sizeof names[0]; i++) {
		const void *real = exported(names[i].framework, names[i].symbol);
		check_of("stand-in", names[i].name,
			real && exported(names[i].stand_in, names[i].symbol) == real && names[i].bound == real);
	}
}

static void lifetime(void)
{
	const void *all[] = { &rom.one, &rom.half, &rom.point, &rom.array, &rom.dict3, EmptyArray, EmptyDictionary };
	unsigned long i, k, stayed = 0;
	for (k = 0; k < sizeof all / sizeof all[0]; k++) {
		void *pool = objc_autoreleasePoolPush();
		for (i = 0; i < 100000; i++) {
			CFRetain(all[k]);
			objc_release(objc_retain((id)all[k]));
			CFRelease(all[k]);
			objc_autorelease((id)all[k]);
		}
		objc_autoreleasePoolPop(pool);
		/* releases nobody asked for */
		for (i = 0; i < 1000; i++) {
			CFRelease(all[k]);
			objc_release((id)all[k]);
		}
		stayed += CFHash(all[k]) == CFHash(all[k]) && CFGetTypeID(all[k]) != 0;
	}
	check("lifetime-many", stayed == sizeof all / sizeof all[0] && SEND(long long, &rom.one, "longLongValue") == 1 &&
		CFArrayGetCount(&rom.array) == 3 && CFDictionaryGetCount(&rom.dict3) == 3);
}

int main(void)
{
	static const char *three_values[3] = { "a", "b", "c" };
	unsigned long i;

	array_objects[0] = &rom.one;
	array_objects[1] = STR("two");
	array_objects[2] = &rom.point;
	axes_objects[0] = &rom.wght;
	axes_objects[1] = &rom.wdth;
	keys1[0] = STR("key");
	values1[0] = &rom.one;
	keys3[0] = STR("alpha");
	keys3[1] = STR("beta");
	keys3[2] = STR("gamma");
	for (i = 0; i < 3; i++)
		values3[i] = CFStringCreateWithCString(0, three_values[i], UTF8);
	for (i = 0; i < MANY; i++) {
		int value = (int)i + 100;
		snprintf(many_names[i], sizeof many_names[i], "k%02lu", i);
		keys40[i] = CFStringCreateWithCString(0, many_names[i], UTF8);
		values40[i] = CFNumberCreate(0, SINT32, &value);
	}
	outer_keys[0] = STR("axes");
	outer_values[0] = &rom.axes;
	outer_keys[1] = STR("table");
	outer_values[1] = &rom.dict3;

	void *pool = objc_autoreleasePoolPush();
	check("records-read-only", mprotect(&rom, sizeof rom, PROT_READ) == 0);
	stand_ins();
	numbers();
	cross_numbers();
	boolean_numbers();
	number_keys();
	number_key_set();
	arrays();
	dictionary("dict1", &rom.dict1, keys1, values1, 1, key_one);
	dictionary("dict3", &rom.dict3, keys3, values3, 3, key_three);
	dictionary("dict40", &rom.dict40, keys40, values40, MANY, key_many);
	nested();
	empty();
	lifetime();
	objc_autoreleasePoolPop(pool);

	if (failed[0])
		printf("PROBE-FAIL constant-literals-probe failed=%s\n", failed);
	else
		printf("PROBE-OK constant-literals-probe cases=%d\n", cases);
	fflush(stdout);
	return failed[0] != 0;
}
