/* CoreServices behaviour: resource files, opened for reading.
 *
 * Contract: opening checks every offset and length of the fork against its size, so what comes later reads without checks;
 * a fork that does not hold together is mapReadErr. A resource is copied out of the fork when it is asked for, and until it
 * is released or detached every call gives the same Handle. Writing is refused with wrPermErr. One lock guards the files,
 * and ResError() is the thread's own. */
#include "carbon-types.h"

/* START_DARWIN_ABI */
int open_(const char *, int, ...) __asm("_open");
int close_(int) __asm("_close");
long read_(int, void *, usize) __asm("_read");
long lseek_(int, long, int) __asm("_lseek");
long getxattr_(const char *, const char *, void *, usize, UInt32, int) __asm("_getxattr");
enum { kReadOnly = 0, kCloseOnExec = 0x1000000, kFromStart = 0, kFromEnd = 2 };
/* END_DARWIN_ABI */

/* memory of the same image */
Handle NewEmptyHandle(void);
void SetHandleSize(Handle, Size);
void DisposeHandle(Handle);
OSErr FSGetResourceForkName(HFSUniStr255 *);

enum {
	kHeaderLength = 16,
	kMapLength = 28,
	kTypeLength = 8,
	kReferenceLength = 12,
	kNone = 0xffff, /* no name; as the count of the types, no types */
	kMaxFork = 0x7fffffff,
};

struct resource {
	ResType type;
	ResID number;
	const UInt8 *name; /* in the fork: its length, then its bytes; NULL without a name */
	const UInt8 *bytes; /* in the fork */
	UInt32 length;
	Handle handle; /* NULL until somebody asks for it */
};

struct resource_file {
	struct resource_file *before; /* opened earlier */
	ResFileRefNum number;
	UInt8 *fork;
	usize fork_length;
	struct resource *resources;
	usize count;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct resource_file *newest, *current;
static ResFileRefNum last_number;
static int load_at_once = 1;

static OSErr answer(OSErr status)
{
	carbon_errors()->res = status;
	return status;
}

OSErr ResError(void)
{
	return carbon_errors()->res;
}

static UInt32 u16(const UInt8 *at)
{
	return (UInt32)at[0] << 8 | at[1];
}

static UInt32 u32(const UInt8 *at)
{
	return u16(at) << 16 | u16(at + 2);
}

static int fits(usize limit, usize at, usize length)
{
	return at <= limit && length <= limit - at;
}

/* ---- reading a fork ---- */

static OSErr read_resource_fork(const char *path, struct resource_file *file)
{
	static const char attribute[] = "com.apple.ResourceFork";
	long length = getxattr_(path, attribute, NULL, 0, 0, 0);

	if (length <= 0)
		return eofErr;
	if (length > kMaxFork)
		return mapReadErr;
	file->fork = malloc((usize)length);
	if (!file->fork)
		return memFullErr;
	length = getxattr_(path, attribute, file->fork, (usize)length, 0, 0);
	if (length <= 0)
		return mapReadErr;
	file->fork_length = (usize)length;
	return noErr;
}

static OSErr read_data_fork(const char *path, struct resource_file *file)
{
	int from = open_(path, kReadOnly | kCloseOnExec);
	OSErr status = noErr;
	long length, got = 0;

	if (from < 0)
		return fnfErr;
	length = lseek_(from, 0, kFromEnd);
	if (length <= 0)
		status = eofErr;
	else if (length > kMaxFork || lseek_(from, 0, kFromStart) != 0)
		status = mapReadErr;
	else if (!(file->fork = malloc((usize)length)))
		status = memFullErr;
	while (status == noErr && file->fork_length < (usize)length) {
		got = read_(from, file->fork + file->fork_length, (usize)length - file->fork_length);
		if (got <= 0)
			status = mapReadErr;
		else
			file->fork_length += (usize)got;
	}
	close_(from);
	return status;
}

/* One reference of the map. */
static int parse_reference(const UInt8 *at, const UInt8 *data, usize data_length, const UInt8 *names, usize names_length,
	struct resource *resource)
{
	usize name = u16(at + 2), offset = u32(at + 4) & 0xffffff;

	if (!fits(data_length, offset, 4) || !fits(data_length, offset + 4, u32(data + offset)))
		return 0;
	if (name != kNone && (!fits(names_length, name, 1) || !fits(names_length, name + 1, names[name])))
		return 0;
	resource->number = (ResID)u16(at);
	resource->name = name == kNone ? NULL : names + name;
	resource->length = u32(data + offset);
	resource->bytes = data + offset + 4;
	return 1;
}

static OSErr parse(struct resource_file *file)
{
	const UInt8 *fork = file->fork, *data, *map, *types, *names;
	usize data_length, map_length, types_at, names_at, types_length, count, total = 0, i, j;

	if (file->fork_length < kHeaderLength)
		return mapReadErr;
	data_length = u32(fork + 8);
	map_length = u32(fork + 12);
	if (!fits(file->fork_length, u32(fork), data_length) || !fits(file->fork_length, u32(fork + 4), map_length) ||
	    map_length < kMapLength)
		return mapReadErr;
	data = fork + u32(fork);
	map = fork + u32(fork + 4);
	types_at = u16(map + 24);
	names_at = u16(map + 26);
	if (!fits(map_length, types_at, 2))
		return mapReadErr;
	types = map + types_at;
	types_length = map_length - types_at;
	count = u16(types) == kNone ? 0 : u16(types) + 1;
	if (!fits(types_length, 2, count * kTypeLength))
		return mapReadErr;
	for (i = 0; i < count; i++) {
		const UInt8 *type = types + 2 + i * kTypeLength;
		usize references = u16(type + 4) + 1;

		if (!fits(types_length, u16(type + 6), references * kReferenceLength))
			return mapReadErr;
		total += references;
	}
	/* lists that lie on one another would make millions of resources out of a small map */
	if (total > map_length / kReferenceLength)
		return mapReadErr;
	/* without a name in the map nobody looks where the names would be */
	names = names_at <= map_length ? map + names_at : map;
	file->resources = calloc(total ? total : 1, sizeof(*file->resources));
	if (!file->resources)
		return memFullErr;
	for (i = 0; i < count; i++) {
		const UInt8 *type = types + 2 + i * kTypeLength;
		const UInt8 *reference = types + u16(type + 6);

		for (j = 0; j <= u16(type + 4); j++, reference += kReferenceLength) {
			struct resource *resource = &file->resources[file->count];

			if (!parse_reference(reference, data, data_length, names,
			    names_at <= map_length ? map_length - names_at : 0, resource))
				return mapReadErr;
			resource->type = u32(type);
			file->count++;
		}
	}
	return noErr;
}

static void discard(struct resource_file *file)
{
	usize i;

	for (i = 0; i < file->count; i++)
		if (file->resources[i].handle)
			DisposeHandle(file->resources[i].handle);
	free(file->resources);
	free(file->fork);
	free(file);
}

/* ---- open files ---- */

/* -1 for a name that is neither of the two */
static int is_resource_fork(UniCharCount length, const UniChar *name)
{
	HFSUniStr255 resource;

	if (!length)
		return 0;
	FSGetResourceForkName(&resource);
	return length == resource.length && !memcmp(name, resource.unicode, length * sizeof(*name)) ? 1 : -1;
}

static OSErr open_file(const FSRef *ref, int resource_fork, SInt8 permission, ResFileRefNum *number)
{
	struct resource_file *file;
	char *path;
	OSStatus status;

	if (permission != fsCurPerm && permission != fsRdPerm)
		return wrPermErr;
	status = carbon_ref_path(ref, &path);
	if (status != noErr)
		return (OSErr)status;
	file = calloc(1, sizeof(*file));
	if (!file)
		status = memFullErr;
	else
		status = resource_fork ? read_resource_fork(path, file) : read_data_fork(path, file);
	free(path);
	if (status == noErr)
		status = parse(file);
	if (status != noErr) {
		if (file)
			discard(file);
		return (OSErr)status;
	}
	pthread_mutex_lock(&lock);
	file->number = ++last_number;
	file->before = newest;
	newest = current = file;
	*number = file->number;
	pthread_mutex_unlock(&lock);
	return noErr;
}

OSErr FSOpenResourceFile(const FSRef *ref, UniCharCount length, const UniChar *name, SInt8 permission, ResFileRefNum *number)
{
	int resource_fork;

	if (!number || (length && !name))
		return answer(paramErr);
	*number = kResFileNotOpened;
	resource_fork = is_resource_fork(length, name);
	return answer(resource_fork < 0 ? errFSBadForkName : open_file(ref, resource_fork, permission, number));
}

ResFileRefNum FSOpenResFile(const FSRef *ref, SInt8 permission)
{
	ResFileRefNum number = kResFileNotOpened;

	answer(open_file(ref, 1, permission, &number));
	return number;
}

/* With the lock held: where the pointer to this file is, or the NULL at the end. */
static struct resource_file **place_of(ResFileRefNum number)
{
	struct resource_file **place = &newest;

	while (*place && (*place)->number != number)
		place = &(*place)->before;
	return place;
}

void CloseResFile(ResFileRefNum number)
{
	struct resource_file **place, *file;

	pthread_mutex_lock(&lock);
	place = place_of(number);
	file = *place;
	if (file) {
		*place = file->before;
		if (current == file)
			current = file->before;
	}
	pthread_mutex_unlock(&lock);
	if (file)
		discard(file);
	answer(file ? noErr : resFNotFound);
}

ResFileRefNum CurResFile(void)
{
	ResFileRefNum number;

	pthread_mutex_lock(&lock);
	number = current ? current->number : kResFileNotOpened;
	pthread_mutex_unlock(&lock);
	answer(noErr);
	return number;
}

/* kResFileNotOpened is what CurResFile() gave before any file was open: going back to it is no error. */
void UseResFile(ResFileRefNum number)
{
	struct resource_file *file;

	pthread_mutex_lock(&lock);
	file = *place_of(number);
	if (file || number == kResFileNotOpened)
		current = file;
	pthread_mutex_unlock(&lock);
	answer(file || number == kResFileNotOpened ? noErr : resFNotFound);
}

void UpdateResFile(ResFileRefNum number)
{
	int open;

	pthread_mutex_lock(&lock);
	open = *place_of(number) != NULL;
	pthread_mutex_unlock(&lock);
	answer(open ? noErr : resFNotFound);
}

/* ---- resources ---- */

/* With the lock held. */
static OSErr fill(struct resource *resource)
{
	if (*resource->handle)
		return noErr;
	SetHandleSize(resource->handle, (Size)resource->length);
	if (!*resource->handle)
		return memFullErr;
	memcpy(*resource->handle, resource->bytes, resource->length);
	return noErr;
}

static Handle get(ResType type, int by_index, int wanted, int only_current)
{
	struct resource_file *file;
	struct resource *found = NULL;
	Handle handle = NULL;
	OSErr status = noErr;
	int seen = 0;
	usize i;

	pthread_mutex_lock(&lock);
	for (file = current; file && !found; file = only_current ? NULL : file->before)
		for (i = 0; i < file->count && !found; i++)
			if (file->resources[i].type == type &&
			    (by_index ? ++seen == wanted : file->resources[i].number == wanted))
				found = &file->resources[i];
	if (!found) {
		status = current ? resNotFound : resFNotFound;
	} else {
		if (!found->handle)
			found->handle = NewEmptyHandle();
		if (!found->handle)
			status = memFullErr;
		else if (load_at_once)
			status = fill(found);
		if (status == noErr)
			handle = found->handle;
	}
	pthread_mutex_unlock(&lock);
	answer(status);
	return handle;
}

Handle Get1Resource(ResType type, ResID number)
{
	return get(type, 0, number, 1);
}

Handle GetResource(ResType type, ResID number)
{
	return get(type, 0, number, 0);
}

Handle Get1IndResource(ResType type, ResourceIndex index)
{
	return get(type, 1, index, 1);
}

Handle GetIndResource(ResType type, ResourceIndex index)
{
	return get(type, 1, index, 0);
}

static ResourceCount count(ResType type, int only_current)
{
	struct resource_file *file;
	OSErr status;
	int total = 0;
	usize i;

	pthread_mutex_lock(&lock);
	status = current ? noErr : resFNotFound;
	for (file = current; file; file = only_current ? NULL : file->before)
		for (i = 0; i < file->count; i++)
			total += file->resources[i].type == type;
	pthread_mutex_unlock(&lock);
	answer(status);
	return total > 0x7fff ? 0x7fff : (ResourceCount)total;
}

ResourceCount Count1Resources(ResType type)
{
	return count(type, 1);
}

ResourceCount CountResources(ResType type)
{
	return count(type, 0);
}

/* With the lock held: the resource this Handle belongs to, in any open file. */
static struct resource *owner_of(Handle handle)
{
	struct resource_file *file;
	usize i;

	for (file = handle ? newest : NULL; file; file = file->before)
		for (i = 0; i < file->count; i++)
			if (file->resources[i].handle == handle)
				return &file->resources[i];
	return NULL;
}

void GetResInfo(Handle handle, ResID *number, ResType *type, UInt8 *name)
{
	struct resource *resource;

	pthread_mutex_lock(&lock);
	resource = owner_of(handle);
	if (resource) {
		if (number)
			*number = resource->number;
		if (type)
			*type = resource->type;
		if (name && resource->name)
			memcpy(name, resource->name, (usize)resource->name[0] + 1);
		else if (name)
			name[0] = 0;
	}
	pthread_mutex_unlock(&lock);
	answer(resource ? noErr : resNotFound);
}

/* The Handle stops being a resource. */
static int let_go(Handle handle)
{
	struct resource *resource;

	pthread_mutex_lock(&lock);
	resource = owner_of(handle);
	if (resource)
		resource->handle = NULL;
	pthread_mutex_unlock(&lock);
	answer(resource ? noErr : resNotFound);
	return resource != NULL;
}

void ReleaseResource(Handle handle)
{
	if (let_go(handle))
		DisposeHandle(handle);
}

void DetachResource(Handle handle)
{
	let_go(handle);
}

void LoadResource(Handle handle)
{
	struct resource *resource;
	OSErr status;

	pthread_mutex_lock(&lock);
	resource = owner_of(handle);
	status = resource ? fill(resource) : resNotFound;
	pthread_mutex_unlock(&lock);
	answer(status);
}

/* false: Get... gives an empty Handle, and LoadResource fills it. */
void SetResLoad(Boolean load)
{
	pthread_mutex_lock(&lock);
	load_at_once = load != 0;
	pthread_mutex_unlock(&lock);
	answer(noErr);
}
