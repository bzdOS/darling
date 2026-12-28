/* resource-manager-probe: the relocatable memory, the file references and the resource files of CarbonCore.
 *
 * START_AI_HEADER
 * MODULE: tests/src/resource-manager-probe.c
 * PURPOSE: a program written for the resource manager starts, reads the resources of a file and survives a broken fork.
 * INTERFACE: sh build-freebsd/guest-probe.sh resource-manager-probe 60
 *   RESOURCE <case> ok|FAIL
 *   PROBE-OK resource-manager-probe: N cases
 *   PROBE-FAIL resource-manager-probe: F of N cases failed
 * Every function is found by dlsym: a missing one fails its own case and the others go on. No display is needed.
 * END_AI_HEADER
 * PROBE-TRUNK: every case fails, CoreServices exports none of these functions */
#include <dlfcn.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#define CORE_SERVICES "/System/Library/Frameworks/CoreServices.framework/Versions/A/CoreServices"
#define TYPE(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

typedef char **Handle;
typedef struct { uint8_t hidden[80]; } FSRef;
typedef struct { uint16_t length, unicode[255]; } HFSUniStr255;

enum {
	eofErr = -39,
	fnfErr = -43,
	wrPermErr = -61,
	resNotFound = -192,
	resFNotFound = -193,
	mapReadErr = -199,
	errFSRefsDifferent = -1420,
	errFSBadForkName = -1402,
	pathTooLongErr = -2110
};

static int failed, total;

static void check(const char *name, int ok)
{
	printf("RESOURCE %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	failed += !ok;
}

static void on_hang(int number)
{
	static const char text[] = "PROBE-FAIL timeout resource-manager-probe: a call did not come back\n";
	(void)number;
	write(1, text, sizeof(text) - 1);
	_exit(1);
}

/* The functions under test, all from one image. */
static struct {
	Handle (*NewHandle)(long);
	void (*DisposeHandle)(Handle);
	long (*GetHandleSize)(Handle);
	void (*SetHandleSize)(Handle, long);
	int16_t (*MemError)(void);
	int32_t (*FSPathMakeRef)(const uint8_t *, FSRef *, unsigned char *);
	int32_t (*FSRefMakePath)(const FSRef *, uint8_t *, uint32_t);
	int16_t (*FSGetResourceForkName)(HFSUniStr255 *);
	int16_t (*FSOpenResourceFile)(const FSRef *, unsigned long, const uint16_t *, int8_t, int *);
	int16_t (*FSCompareFSRefs)(const FSRef *, const FSRef *);
	int (*FSOpenResFile)(const FSRef *, int8_t);
	int32_t (*FSPathMakeRefWithOptions)(const uint8_t *, uint32_t, FSRef *, unsigned char *);
	void (*GetResInfo)(Handle, int16_t *, uint32_t *, uint8_t *);
	int (*CurResFile)(void);
	void (*UseResFile)(int);
	Handle (*GetResource)(uint32_t, int16_t);
	Handle (*Get1IndResource)(uint32_t, int16_t);
	Handle (*GetIndResource)(uint32_t, int16_t);
	int16_t (*Count1Resources)(uint32_t);
	int16_t (*CountResources)(uint32_t);
	void (*ReleaseResource)(Handle);
	void (*DetachResource)(Handle);
	void (*SetResLoad)(unsigned char);
	void (*LoadResource)(Handle);
	void (*CloseResFile)(int);
	Handle (*Get1Resource)(uint32_t, int16_t);
	int16_t (*ResError)(void);
} f;

static void load(void)
{
	void *lib = dlopen(CORE_SERVICES, RTLD_NOW);
#define LOAD(name) (f.name = lib ? (__typeof__(f.name))dlsym(lib, #name) : NULL)
	LOAD(NewHandle);
	LOAD(DisposeHandle);
	LOAD(GetHandleSize);
	LOAD(SetHandleSize);
	LOAD(MemError);
	LOAD(FSPathMakeRef);
	LOAD(FSRefMakePath);
	LOAD(FSGetResourceForkName);
	LOAD(FSOpenResourceFile);
	LOAD(FSCompareFSRefs);
	LOAD(FSOpenResFile);
	LOAD(FSPathMakeRefWithOptions);
	LOAD(GetResInfo);
	LOAD(CurResFile);
	LOAD(UseResFile);
	LOAD(GetResource);
	LOAD(Get1IndResource);
	LOAD(GetIndResource);
	LOAD(Count1Resources);
	LOAD(CountResources);
	LOAD(ReleaseResource);
	LOAD(DetachResource);
	LOAD(SetResLoad);
	LOAD(LoadResource);
	LOAD(CloseResFile);
	LOAD(Get1Resource);
	LOAD(ResError);
}

static uint8_t *put16(uint8_t *to, unsigned value)
{
	to[0] = value >> 8;
	to[1] = value;
	return to + 2;
}

static uint8_t *put32(uint8_t *to, uint32_t value)
{
	return put16(put16(to, value >> 16), value & 0xffff);
}

/* A fork with one resource, all numbers big-endian:
 *   header: offset of the data, offset of the map, length of the data, length of the map
 *   data:   length of the resource, its bytes
 *   map:    16 + 4 + 2 reserved bytes, attributes (2), offset of the type list (2) and of the names (2) from the map
 *   types:  count - 1 (2); for each: type (4), count - 1 (2), offset of its references from the type list (2)
 *   reference: id (2), offset of the name or -1 (2), attributes (1), offset in the data (3), reserved (4) */
static size_t one_resource(uint8_t *fork, uint32_t type, int16_t number, const void *bytes, uint32_t length)
{
	uint32_t data = 16, map = data + 4 + length, map_length = 28 + 2 + 8 + 12;
	uint8_t *at = put32(put32(put32(put32(fork, data), map), 4 + length), map_length);

	memcpy(put32(at, length), bytes, length);
	at = fork + map;
	memset(at, 0, map_length);
	put16(put16(at + 24, 28), map_length);
	at = put16(at + 28, 0);
	at = put16(put16(put32(at, type), 0), 10);
	put32(put16(put16(at, (uint16_t)number), 0xffff), 0);
	return map + map_length;
}

static void memory(void)
{
	Handle h;
	int ok = 0;

	if (f.NewHandle && f.GetHandleSize && f.SetHandleSize && f.DisposeHandle && (h = f.NewHandle(5))) {
		memcpy(*h, "hello", 5);
		ok = f.GetHandleSize(h) == 5;
		f.SetHandleSize(h, 70000);
		ok = ok && f.GetHandleSize(h) == 70000 && !memcmp(*h, "hello", 5);
		f.DisposeHandle(h);
	}
	check("handle-size", ok);
	ok = f.GetHandleSize && f.MemError && f.GetHandleSize(NULL) == 0 && f.MemError() == -109;
	check("handle-null", ok);
}

#define VERS TYPE('v', 'e', 'r', 's')
#define SIZE TYPE('S', 'I', 'Z', 'E')
#define ATTRIBUTE "com.apple.ResourceFork"

static const uint8_t version[] = { 1, 0x23, 0x80, 0, 0, 0, 3, '1', '.', '2', 3, '1', '.', '2' };

/* An empty file; its path is the answer, good until the call after the next three. */
static const char *make_file(const char *home, const char *name)
{
	static char paths[4][600];
	static int next;
	char *path = paths[next++ % 4];
	FILE *file;

	snprintf(path, sizeof(paths[0]), "%s/%s", home, name);
	file = fopen(path, "w");
	if (file)
		fclose(file);
	return path;
}

static int ref_of(const char *path, FSRef *ref)
{
	memset(ref, 0xa5, sizeof(*ref)); /* what the function does not write must not matter */
	return f.FSPathMakeRef ? f.FSPathMakeRef((const uint8_t *)path, ref, NULL) : 1;
}

static int open_fork(const char *path, int8_t permission, int *file)
{
	HFSUniStr255 name;
	FSRef ref;

	*file = 77;
	if (!f.FSGetResourceForkName || !f.FSOpenResourceFile || ref_of(path, &ref) || f.FSGetResourceForkName(&name))
		return 1;
	return f.FSOpenResourceFile(&ref, name.length, name.unicode, permission, file);
}

/* The number of the open file, or -1. */
static int open_with(const char *path, const uint8_t *fork, size_t length)
{
	int file;

	if (setxattr(path, ATTRIBUTE, fork, length, 0, 0) != 0 || open_fork(path, 1, &file) != 0)
		return -1;
	return file;
}

static int holds(Handle handle, const void *bytes, size_t length)
{
	return handle && *handle && f.GetHandleSize && f.GetHandleSize(handle) == (long)length && !memcmp(*handle, bytes, length);
}

static int have_reading(void)
{
	return f.Get1Resource && f.GetResource && f.Get1IndResource && f.GetIndResource && f.Count1Resources && f.CountResources &&
	    f.CloseResFile && f.CurResFile && f.UseResFile && f.ResError && f.ReleaseResource && f.DetachResource &&
	    f.SetResLoad && f.LoadResource && f.GetResInfo && f.DisposeHandle && f.FSOpenResFile;
}

/* ---- references ---- */

static void references(const char *home)
{
	const char *path = make_file(home, "file"), *other = make_file(home, "other");
	char real[1024] = "", link[600], out[1024], tiny[4] = "abc";
	unsigned char directory = 7;
	FSRef ref, again, third;
	int ok, i, good = 0;

	realpath(path, real);
	ok = ref_of(path, &ref) == 0 && f.FSRefMakePath && f.FSRefMakePath(&ref, (uint8_t *)out, sizeof(out)) == 0 && !strcmp(out, real);
	check("path-ref-path", ok);

	ok = f.FSCompareFSRefs && ref_of(path, &ref) == 0 && ref_of(path, &again) == 0 && ref_of(other, &third) == 0 &&
	    f.FSCompareFSRefs(&ref, &again) == 0 && f.FSCompareFSRefs(&ref, &third) == errFSRefsDifferent;
	check("equal-and-different", ok);

	ok = f.FSRefMakePath && ref_of(path, &ref) == 0 && f.FSRefMakePath(&ref, (uint8_t *)tiny, 3) == pathTooLongErr && tiny[3] == 0 &&
	    f.FSRefMakePath(&ref, (uint8_t *)out, (uint32_t)strlen(real)) == pathTooLongErr &&
	    f.FSRefMakePath(&ref, (uint8_t *)out, (uint32_t)strlen(real) + 1) == 0;
	check("small-buffer", ok);

	ok = f.FSPathMakeRef && f.FSPathMakeRef((const uint8_t *)home, &again, &directory) == 0 && directory == 1 &&
	    f.FSPathMakeRef((const uint8_t *)path, &again, &directory) == 0 && directory == 0;
	snprintf(link, sizeof(link), "%s/missing", home);
	check("directory-and-missing", ok && ref_of(link, &again) == fnfErr);

	/* a link names its target, unless the caller wants the link */
	snprintf(link, sizeof(link), "%s/link", home);
	ok = symlink(path, link) == 0 && ref_of(link, &again) == 0 && f.FSRefMakePath && f.FSCompareFSRefs &&
	    f.FSCompareFSRefs(&ref, &again) == 0 && f.FSRefMakePath(&again, (uint8_t *)out, sizeof(out)) == 0 && !strcmp(out, real);
	ok = ok && f.FSPathMakeRefWithOptions && f.FSPathMakeRefWithOptions((const uint8_t *)link, 1, &third, NULL) == 0 &&
	    f.FSCompareFSRefs(&ref, &third) == errFSRefsDifferent && f.FSRefMakePath(&third, (uint8_t *)out, sizeof(out)) == 0 &&
	    !strcmp(strrchr(out, '/'), "/link");
	check("link", ok);
	unlink(link);

	/* the other file takes the place of this one: both exist until then, so their numbers differ */
	ok = ref_of(path, &ref) == 0 && rename(other, path) == 0 && f.FSRefMakePath &&
	    f.FSRefMakePath(&ref, (uint8_t *)out, sizeof(out)) == fnfErr;
	check("replaced-file", ok);
	unlink(path);

	static FSRef many[100];
	for (i = 0; i < 100; i++) {
		snprintf(link, sizeof(link), "%s/many-%d", home, i);
		fclose(fopen(link, "w"));
		good += ref_of(link, &many[i]) == 0;
	}
	for (i = 0; i < 100; i++) {
		snprintf(link, sizeof(link), "/many-%d", i);
		good += f.FSRefMakePath && f.FSRefMakePath(&many[i], (uint8_t *)out, sizeof(out)) == 0 && !strcmp(strrchr(out, '/'), link);
		snprintf(link, sizeof(link), "%s/many-%d", home, i);
		unlink(link);
	}
	check("hundred-files", good == 200);
}

/* ---- opening ---- */

static void opening(const char *home)
{
	static const uint16_t strange[] = { 'X' };
	const char *path = make_file(home, "opened");
	uint8_t fork[256];
	size_t length = one_resource(fork, VERS, 1, version, sizeof(version));
	FSRef ref;
	FILE *out;
	int file, ok;

	ok = have_reading() && open_fork(path, 1, &file) == eofErr && file == -1 && f.ResError() == eofErr;
	check("no-fork", ok);
	ok = have_reading() && setxattr(path, ATTRIBUTE, fork, length, 0, 0) == 0 && open_fork(path, 2, &file) == wrPermErr && file == -1 &&
	    open_fork(path, 3, &file) == wrPermErr && open_fork(path, 4, &file) == wrPermErr && f.ResError() == wrPermErr;
	check("writing-refused", ok);
	ok = have_reading() && ref_of(path, &ref) == 0 && f.FSOpenResourceFile(&ref, 1, strange, 1, &file) == errFSBadForkName && file == -1;
	check("strange-fork-name", ok);

	ok = have_reading() && (file = f.FSOpenResFile(&ref, 1)) != -1 && f.ResError() == 0 && f.CurResFile() == file &&
	    holds(f.Get1Resource(VERS, 1), version, sizeof(version));
	if (ok)
		f.CloseResFile(file);
	check("vers-of-the-fork", ok);

	/* a .rsrc file keeps the same bytes in its data */
	path = make_file(home, "file.rsrc");
	out = fopen(path, "w");
	fwrite(fork, 1, length, out);
	fclose(out);
	ok = have_reading() && ref_of(path, &ref) == 0 && f.FSOpenResFile(&ref, 1) == -1 && f.ResError() == eofErr &&
	    f.FSOpenResourceFile(&ref, 0, NULL, 1, &file) == 0 && holds(f.Get1Resource(VERS, 1), version, sizeof(version));
	if (ok)
		f.CloseResFile(file);
	check("rsrc-from-the-data", ok);
	unlink(path);
	snprintf((char *)fork, sizeof(fork), "%s/opened", home);
	unlink((char *)fork);
}

/* ---- the current file and the ones before it ---- */

static void several_files(const char *home)
{
	static const uint8_t one[] = "first", two[] = "second";
	uint8_t fork[256];
	const char *a = make_file(home, "a"), *b = make_file(home, "b");
	int first = -1, second = -1, ok;
	Handle handle;

	ok = have_reading() && f.CurResFile() == -1 && !f.Get1Resource(VERS, 1) && f.ResError() == resFNotFound;
	check("nothing-open", ok);
	if (have_reading()) {
		first = open_with(a, fork, one_resource(fork, VERS, 1, one, sizeof(one)));
		second = open_with(b, fork, one_resource(fork, VERS, 2, two, sizeof(two)));
	}
	ok = first > 0 && second > 0 && f.CurResFile() == second && !f.Get1Resource(VERS, 1) && f.ResError() == resNotFound &&
	    holds(f.Get1Resource(VERS, 2), two, sizeof(two)) && holds(f.GetResource(VERS, 1), one, sizeof(one)) && f.ResError() == 0;
	ok = ok && f.Count1Resources(VERS) == 1 && f.CountResources(VERS) == 2 && f.CountResources(SIZE) == 0 &&
	    holds(f.GetIndResource(VERS, 2), one, sizeof(one)) && !f.Get1IndResource(VERS, 2) && !f.GetIndResource(VERS, 0);
	check("current-and-earlier", ok);

	/* the search starts at the current file and does not see the later one */
	ok = ok && (f.UseResFile(first), f.ResError() == 0) && f.CurResFile() == first && !f.GetResource(VERS, 2) && f.CountResources(VERS) == 1 &&
	    (f.UseResFile(12345), f.ResError() == resFNotFound) && f.CurResFile() == first;
	check("use-res-file", ok);

	ok = ok && (f.UseResFile(second), f.CloseResFile(second), f.CurResFile() == first) && (f.CloseResFile(second), f.ResError() == resFNotFound);
	check("close-gives-the-earlier", ok);

	handle = ok ? f.Get1Resource(VERS, 1) : NULL;
	ok = handle && f.Get1Resource(VERS, 1) == handle && f.GetIndResource(VERS, 1) == handle;
	check("same-handle-twice", ok);
	if (ok) {
		**handle = 'F'; /* the copy of the program, not the file */
		f.ReleaseResource(handle);
		handle = f.Get1Resource(VERS, 1);
		ok = holds(handle, one, sizeof(one));
		f.DetachResource(handle);
		ok = ok && f.ResError() == 0 && f.Get1Resource(VERS, 1) != handle;
		f.DetachResource(handle);
		ok = ok && f.ResError() == resNotFound;
		f.DisposeHandle(handle);
	}
	check("release-and-detach", ok);
	if (ok) {
		f.ReleaseResource(f.Get1Resource(VERS, 1));
		f.SetResLoad(0);
		handle = f.Get1Resource(VERS, 1);
		ok = handle && !*handle;
		f.SetResLoad(1);
		f.LoadResource(handle);
		ok = ok && f.ResError() == 0 && holds(handle, one, sizeof(one));
	}
	check("load-later", ok);
	if (first > 0)
		f.CloseResFile(first);
	ok = first > 0 && f.CurResFile() == -1 && (f.UseResFile(-1), f.ResError() == 0);
	check("all-closed", ok);
	unlink(a);
	unlink(b);
}

/* ---- a fork of two types with two resources each ----
 * data at 16, the map after it; in the map: types at 28, references at 28 + 18, names at the end. */

static const char *const words[4] = { "one", "two!", "three", "4" };

static size_t four_resources(uint8_t *fork)
{
	uint8_t data[64], *at = data, *map, *types;
	uint32_t offsets[4], data_length, i;

	for (i = 0; i < 4; i++) {
		offsets[i] = (uint32_t)(at - data);
		at = put32(at, (uint32_t)strlen(words[i]));
		memcpy(at, words[i], strlen(words[i]));
		at += strlen(words[i]);
	}
	data_length = (uint32_t)(at - data);
	put32(put32(put32(put32(fork, 16), 16 + data_length), data_length), 28 + 18 + 48 + 5);
	memcpy(fork + 16, data, data_length);
	map = fork + 16 + data_length;
	memset(map, 0, 28);
	put16(put16(map + 24, 28), 28 + 18 + 48);
	types = map + 28;
	at = put16(types, 1);
	at = put16(put16(put32(at, VERS), 1), 18);
	at = put16(put16(put32(at, SIZE), 1), 18 + 24);
	for (i = 0; i < 4; i++) {
		at = put16(at, (uint16_t)(i == 2 ? -1 : (int)i + 1));
		at = put16(at, i == 1 ? 0 : 0xffff);
		at = put32(put32(at, offsets[i]), 0);
	}
	*at++ = 4;
	memcpy(at, "a\0bc", 4);
	return (size_t)(at + 4 - fork);
}

static void two_types(const char *home)
{
	const char *path = make_file(home, "two-types");
	uint8_t fork[512], name[256];
	size_t length = four_resources(fork);
	int file = have_reading() ? open_with(path, fork, length) : -1, ok;
	int16_t number = 0;
	uint32_t type = 0;
	Handle handle;

	ok = file > 0 && f.Count1Resources(VERS) == 2 && f.Count1Resources(SIZE) == 2 && holds(f.Get1Resource(VERS, 1), "one", 3) &&
	    holds(f.Get1Resource(VERS, 2), "two!", 4) && holds(f.Get1Resource(SIZE, -1), "three", 5) && holds(f.Get1Resource(SIZE, 4), "4", 1) &&
	    holds(f.Get1IndResource(SIZE, 1), "three", 5) && !f.Get1Resource(VERS, -1);
	check("two-types", ok);

	handle = ok ? f.Get1Resource(VERS, 2) : NULL;
	if (ok) {
		f.GetResInfo(handle, &number, &type, name);
		ok = f.ResError() == 0 && number == 2 && type == VERS && name[0] == 4 && !memcmp(name + 1, "a\0bc", 4);
		f.GetResInfo(f.Get1Resource(SIZE, -1), &number, &type, name);
		ok = ok && number == -1 && type == SIZE && name[0] == 0;
		f.GetResInfo(NULL, &number, &type, name);
		ok = ok && f.ResError() == resNotFound;
	}
	check("resource-info", ok);
	if (file > 0)
		f.CloseResFile(file);

	/* no types at all: a whole fork with nothing in it */
	length = one_resource(fork, VERS, 1, version, sizeof(version));
	put16(fork + 16 + 4 + sizeof(version) + 28, 0xffff);
	file = have_reading() ? open_with(path, fork, length) : -1;
	ok = file > 0 && f.Count1Resources(VERS) == 0 && f.ResError() == 0;
	check("empty-fork", ok);
	if (file > 0)
		f.CloseResFile(file);
	unlink(path);
}

/* ---- forks that do not hold together: each is one change of the good one ---- */

static void broken(const char *home)
{
	enum { DATA = 16, MAP = DATA + 4 + sizeof(version), TYPES = MAP + 28, REFERENCE = TYPES + 10 };
	static const struct { const char *name; int at, bytes; uint32_t value; } changes[] = {
		{ "data-past-the-end", 0, 4, 0xfffffff0 },
		{ "map-past-the-end", 4, 4, 0x7fffffff },
		{ "map-length", 12, 4, 0xffffffff },
		{ "map-too-short", 12, 4, 27 },
		{ "types-past-the-end", MAP + 24, 2, 0xfffe },
		{ "types-count", TYPES, 2, 0xfffe },
		{ "references-count", TYPES + 6, 2, 0xffff },
		{ "references-past-the-end", TYPES + 8, 2, 0xfff0 },
		{ "name-past-the-end", REFERENCE + 2, 2, 0x7000 },
		{ "resource-past-the-end", REFERENCE + 4, 4, 0xfffff0 },
		{ "resource-length", DATA, 4, 0xffffffff },
		{ "resource-length-by-one", DATA, 4, sizeof(version) + 1 },
	};
	const char *path = make_file(home, "broken");
	uint8_t fork[256], wrong[256];
	size_t length = one_resource(fork, VERS, 1, version, sizeof(version)), i;
	char name[80];
	int file;

	for (i = 0; i < sizeof(changes) / sizeof(changes[0]); i++) {
		memcpy(wrong, fork, length);
		if (changes[i].bytes == 4)
			put32(wrong + changes[i].at, changes[i].value);
		else
			put16(wrong + changes[i].at, changes[i].value);
		snprintf(name, sizeof(name), "broken-%s", changes[i].name);
		check(name, have_reading() && setxattr(path, ATTRIBUTE, wrong, length, 0, 0) == 0 && open_fork(path, 1, &file) == mapReadErr &&
		    file == -1 && f.ResError() == mapReadErr && f.CurResFile() == -1);
	}
	check("broken-header", have_reading() && setxattr(path, ATTRIBUTE, fork, 15, 0, 0) == 0 && open_fork(path, 1, &file) == mapReadErr);
	check("broken-cut-off", have_reading() && setxattr(path, ATTRIBUTE, fork, length - 1, 0, 0) == 0 && open_fork(path, 1, &file) == mapReadErr);
	/* the unchanged one opens: the refusals above are about the changes */
	file = have_reading() ? open_with(path, fork, length) : -1;
	check("whole-after-broken", file > 0 && holds(f.Get1Resource(VERS, 1), version, sizeof(version)));
	if (file > 0)
		f.CloseResFile(file);
	unlink(path);
}

int main(void)
{
	char home[] = "/tmp/resource-probe.XXXXXX";

	signal(SIGALRM, on_hang);
	alarm(40);
	load();
	memory();
	if (mkdtemp(home)) {
		references(home);
		opening(home);
		several_files(home);
		two_types(home);
		broken(home);
		rmdir(home);
	} else {
		check("temporary-directory", 0);
	}
	if (failed)
		printf("PROBE-FAIL resource-manager-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK resource-manager-probe: %d cases\n", total);
	return failed != 0;
}
