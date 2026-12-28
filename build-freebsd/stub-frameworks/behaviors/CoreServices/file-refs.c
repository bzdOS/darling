/* CoreServices behaviour: references to files (FSRef) and the names of the two forks.
 *
 * Contract: an FSRef holds the device and the number of the file; the path does not fit into its 80 bytes and lives in a
 * table of this process. A path that leads to another file by now is fnfErr, never the old path. A reference of another
 * process, or of a file that was moved, is fnfErr too: neither the kernel nor the table can find such a file. */
#include "carbon-types.h"

/* START_DARWIN_ABI */
struct moment { long seconds, nanoseconds; };
struct file_status {
	SInt32 device;
	UInt16 mode, links;
	UInt64 number;
	UInt32 user, group;
	SInt32 special;
	struct moment access, change, status, birth;
	long size, blocks;
	SInt32 block_size;
	UInt32 flags, generation;
	SInt32 spare;
	long spares[2];
};
_Static_assert(sizeof(struct file_status) == 144, "struct stat");
int lstat_(const char *, struct file_status *) __asm("_lstat$INODE64");
char *realpath_(const char *, char *) __asm("_realpath$DARWIN_EXTSN");
usize strlen(const char *);
char *strrchr(const char *, int);
int strcmp(const char *, const char *);
/* END_DARWIN_ABI */

enum {
	kFileKind = 0170000,
	kDirectory = 0040000,
	kDoNotFollowLeafSymlink = 1,
	kBuckets = 1024,
};

struct ref_body {
	UInt64 number;
	SInt32 device;
};

struct known_file {
	struct known_file *next;
	struct ref_body body;
	char *path;
};

static pthread_mutex_t files_lock = PTHREAD_MUTEX_INITIALIZER;
static struct known_file *files[kBuckets];

static int same_file(const struct ref_body *a, const struct ref_body *b)
{
	return a->number == b->number && a->device == b->device;
}

/* With files_lock held. */
static struct known_file *find_file(const struct ref_body *body)
{
	struct known_file *file = files[body->number % kBuckets];

	while (file && !same_file(&file->body, body))
		file = file->next;
	return file;
}

/* Takes the path over. A file found under a new path is remembered under that one. */
static OSStatus remember(const struct ref_body *body, char *path)
{
	struct known_file *file;
	OSStatus status = noErr;

	pthread_mutex_lock(&files_lock);
	file = find_file(body);
	if (file) {
		free(file->path);
		file->path = path;
	} else if ((file = malloc(sizeof(*file)))) {
		file->body = *body;
		file->path = path;
		file->next = files[body->number % kBuckets];
		files[body->number % kBuckets] = file;
	} else {
		free(path);
		status = memFullErr;
	}
	pthread_mutex_unlock(&files_lock);
	return status;
}

static char *copy_text(const char *text, usize length)
{
	char *copy = malloc(length + 1);

	if (copy) {
		memcpy(copy, text, length);
		copy[length] = 0;
	}
	return copy;
}

/* The path without links and dots. The last name may be a link that is to be kept: then only its directory is resolved. */
static char *resolve(const char *path, int follow)
{
	const char *slash = strrchr(path, '/');
	const char *leaf = slash ? slash + 1 : path;
	char *directory, *real, *full;
	usize start, length;

	if (follow || !*leaf || !strcmp(leaf, ".") || !strcmp(leaf, ".."))
		return realpath_(path, NULL);
	directory = slash ? copy_text(path, (usize)(leaf - path)) : copy_text(".", 1);
	real = directory ? realpath_(directory, NULL) : NULL;
	free(directory);
	if (!real)
		return NULL;
	start = strlen(real);
	length = strlen(leaf);
	full = malloc(start + 1 + length + 1);
	if (full) {
		memcpy(full, real, start);
		if (start > 1)
			full[start++] = '/';
		memcpy(full + start, leaf, length + 1);
	}
	free(real);
	return full;
}

OSStatus FSPathMakeRefWithOptions(const UInt8 *path, UInt32 options, FSRef *ref, Boolean *is_directory)
{
	struct file_status status;
	struct ref_body body;
	char *full;

	if (!path || !ref)
		return paramErr;
	full = resolve((const char *)path, !(options & kDoNotFollowLeafSymlink));
	if (!full)
		return fnfErr;
	memset(&status, 0, sizeof(status));
	if (lstat_(full, &status) != 0) {
		free(full);
		return fnfErr;
	}
	memset(&body, 0, sizeof(body));
	body.number = status.number;
	body.device = status.device;
	memset(ref, 0, sizeof(*ref));
	memcpy(ref, &body, sizeof(body));
	if (is_directory)
		*is_directory = (status.mode & kFileKind) == kDirectory;
	return remember(&body, full);
}

OSStatus FSPathMakeRef(const UInt8 *path, FSRef *ref, Boolean *is_directory)
{
	return FSPathMakeRefWithOptions(path, 0, ref, is_directory);
}

OSStatus carbon_ref_path(const FSRef *ref, char **path)
{
	struct file_status status;
	struct known_file *file;
	struct ref_body body, now;
	int known;

	*path = NULL;
	if (!ref)
		return paramErr;
	memcpy(&body, ref, sizeof(body));
	pthread_mutex_lock(&files_lock);
	file = find_file(&body);
	known = file != NULL;
	if (known)
		*path = copy_text(file->path, strlen(file->path));
	pthread_mutex_unlock(&files_lock);
	if (!known)
		return fnfErr;
	if (!*path)
		return memFullErr;
	memset(&status, 0, sizeof(status));
	if (lstat_(*path, &status) == 0) {
		now.number = status.number;
		now.device = status.device;
		if (same_file(&now, &body))
			return noErr;
	}
	free(*path);
	*path = NULL;
	return fnfErr;
}

OSStatus FSRefMakePath(const FSRef *ref, UInt8 *path, UInt32 size)
{
	char *full;
	usize length;
	OSStatus status;

	if (!path)
		return paramErr;
	status = carbon_ref_path(ref, &full);
	if (status != noErr)
		return status;
	length = strlen(full) + 1;
	if (length <= size)
		memcpy(path, full, length);
	else
		status = pathTooLongErr;
	free(full);
	return status;
}

OSErr FSCompareFSRefs(const FSRef *first, const FSRef *second)
{
	struct ref_body a, b;

	if (!first || !second)
		return paramErr;
	memcpy(&a, first, sizeof(a));
	memcpy(&b, second, sizeof(b));
	if (a.device != b.device)
		return diffVolErr;
	return a.number == b.number ? noErr : errFSRefsDifferent;
}

OSErr FSGetDataForkName(HFSUniStr255 *name)
{
	if (!name)
		return paramErr;
	memset(name, 0, sizeof(*name));
	return noErr;
}

OSErr FSGetResourceForkName(HFSUniStr255 *name)
{
	static const char fork[] = "RESOURCE_FORK";
	OSErr status = FSGetDataForkName(name);

	if (status == noErr)
		while (fork[name->length]) {
			name->unicode[name->length] = (UniChar)fork[name->length];
			name->length++;
		}
	return status;
}
