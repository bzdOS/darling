/* CoreServices behaviour: what changed under a path, found out by a kqueue.
 *
 * Contract: every directory of a tree has an EVFILT_VNODE watch. Such a watch says "the entries changed" and names none,
 * so a directory is read again and compared with what it held. A write into a file does not change its directory: the
 * files that changed last have watches of their own, and so have the first files of a tree until others change.
 * Limits: a watch costs a descriptor, and the host gives a user a few hundred of them for all processes. A stream takes
 * MAX_WATCHES at most, the directories nearest to the root first, MAX_FILES of them for files. A tree with more
 * directories is reported by kFSEventStreamEventFlagMustScanSubDirs on its root, never by silence. A write into a file
 * without a watch is found with the next change of its directory.
 * Symbolic links inside a tree are not followed, as on macOS. */
#include "fs-events.h"

#define MAX_WATCHES 128
#define MAX_FILES 32
#define BATCH 32

/* START_DARWIN_ABI */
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
struct directory_entry { UInt64 number, offset; UInt16 length, name_length; UInt8 type; char name[1024]; };
_Static_assert(__builtin_offsetof(struct directory_entry, name) == 21, "struct dirent");
struct change { unsigned long ident; SInt16 filter; UInt16 flags; UInt32 notes; long data; void *owner; };
_Static_assert(sizeof(struct change) == 32, "struct kevent");
enum { S_IFMT = 0xf000, S_IFDIR = 0x4000, S_IFREG = 0x8000, S_IFLNK = 0xa000 };
enum { O_NONBLOCK = 0x4, O_CLOEXEC = 0x1000000, F_SETFD = 2, FD_CLOEXEC = 1 };
enum { ENOENT = 2, EINTR = 4, EACCES = 13, ENOTDIR = 20 };
enum { EVFILT_VNODE = -4, EVFILT_USER = -10, EV_ADD = 0x1, EV_DELETE = 0x2, EV_CLEAR = 0x20 };
enum { NOTE_DELETE = 0x1, NOTE_WRITE = 0x2, NOTE_EXTEND = 0x4, NOTE_ATTRIB = 0x8, NOTE_RENAME = 0x20, NOTE_TRIGGER = 0x1000000 };
int open_(const char *, int, ...) __asm("_open");
int close_(int) __asm("_close");
int fcntl_(int, int, ...) __asm("_fcntl");
int kqueue_(void) __asm("_kqueue");
int kevent_(int, const struct change *, int, struct change *, int, const struct moment *) __asm("_kevent");
int lstat_(const char *, struct file_status *) __asm("_lstat$INODE64");
char *realpath_(const char *, char *) __asm("_realpath$DARWIN_EXTSN");
void *opendir_(const char *) __asm("_opendir$INODE64");
struct directory_entry *readdir_(void *) __asm("_readdir$INODE64");
int closedir_(void *) __asm("_closedir");
char *strrchr(const char *, int);
void qsort(void *, usize, usize, int (*)(const void *, const void *));
void *bsearch(const void *, const void *, usize, usize, int (*)(const void *, const void *));
/* END_DARWIN_ABI */

struct node;

struct entry {
	char *name;
	struct file_status was;
	struct node *node; /* its watch, or NULL */
	int fresh; /* one of the marks below, only while its directory is compared */
};

enum { FRESH = 1, CHANGED, RENAMED };

enum role {
	ABOVE,     /* a directory on the way to a root: only tells that the root may be another one by now */
	DIRECTORY,
	SINGLE,    /* a file */
};

struct node {
	struct node *next;
	struct node *parent; /* the directory that holds it; NULL for a root and for ABOVE */
	struct root *root;
	char *path;
	enum role role;
	int fd;
	UInt32 notes;        /* what the kqueue said and nobody looked at yet */
	UInt64 used;         /* a file: when it changed last. The oldest one gives its watch away */
	struct entry *entries;
	usize count;
	int listed;          /* the entries were read */
	int news;            /* the directory came into being under the watch: what it holds is a change */
};

struct root {
	char *given;
	char *path; /* without symbolic links; NULL while the root is not there */
	struct file_status was;
};

struct fse_watch {
	int queue;
	UInt32 flags;
	fse_report report;
	void *owner;
	struct node *nodes;
	usize watches, files;
	UInt64 clock;
	struct root *roots;
	usize count;
};

/* START_FSE_PATHS */
static int is_type(const struct file_status *status, UInt16 type)
{
	return (status->mode & S_IFMT) == type;
}

static int same_file(const struct file_status *a, const struct file_status *b)
{
	return a->number == b->number && a->device == b->device && (a->mode & S_IFMT) == (b->mode & S_IFMT);
}

static char *joined(const char *directory, const char *name)
{
	usize head = strlen(directory), tail = strlen(name);
	char *path = malloc(head + tail + 2);

	if (!path)
		return NULL;
	memcpy(path, directory, head);
	if (head == 0 || path[head - 1] != '/')
		path[head++] = '/';
	memcpy(path + head, name, tail + 1);
	return path;
}
/* END_FSE_PATHS */

/* START_FSE_TELL */
/* A stream of directories names the directory, with a slash at the end; a stream of files names the item. */
static void tell_item(struct fse_watch *watch, const char *path, const struct file_status *status, UInt32 what)
{
	UInt32 kind = is_type(status, S_IFDIR) ? kFSEventStreamEventFlagItemIsDir :
	              is_type(status, S_IFREG) ? kFSEventStreamEventFlagItemIsFile :
	              is_type(status, S_IFLNK) ? kFSEventStreamEventFlagItemIsSymlink : 0;

	if (watch->flags & kFSEventStreamCreateFlagFileEvents)
		watch->report(watch->owner, path, what | kind);
}

static void tell_directory(struct fse_watch *watch, const char *path, UInt32 flags)
{
	char *slashed = joined(path, "");

	if (slashed)
		watch->report(watch->owner, slashed, flags);
	free(slashed);
}

static void tell_entry(struct fse_watch *watch, const struct node *directory, const struct entry *entry, UInt32 what)
{
	char *path;

	if (!(watch->flags & kFSEventStreamCreateFlagFileEvents)) {
		tell_directory(watch, directory->path, 0);
		return;
	}
	path = joined(directory->path, entry->name);
	if (path)
		tell_item(watch, path, &entry->was, what);
	free(path);
}

static void tell_root(struct fse_watch *watch, const struct root *root, UInt32 what)
{
	if (watch->flags & kFSEventStreamCreateFlagFileEvents)
		tell_item(watch, root->path, &root->was, what);
	else if (is_type(&root->was, S_IFDIR))
		tell_directory(watch, root->path, 0);
	else
		watch->report(watch->owner, root->path, 0);
}

static void tell_scan(struct fse_watch *watch, const struct root *root)
{
	tell_directory(watch, root->path ? root->path : root->given, kFSEventStreamEventFlagMustScanSubDirs);
}
/* END_FSE_TELL */

/* START_FSE_NODES */
static int by_name(const void *a, const void *b)
{
	return strcmp(((const struct entry *)a)->name, ((const struct entry *)b)->name);
}

static struct entry *entry_of(const struct node *node)
{
	struct entry key = { 0 };

	if (!node->parent)
		return NULL;
	key.name = strrchr(node->path, '/') + 1;
	return bsearch(&key, node->parent->entries, node->parent->count, sizeof(key), by_name);
}

static void free_entries(struct entry *entries, usize count)
{
	for (usize i = 0; i < count; i++)
		free(entries[i].name);
	free(entries);
}

/* Ends a watch and those of everything below it. */
static void drop_node(struct fse_watch *watch, struct node *node)
{
	struct change end = { .ident = (unsigned long)node->fd, .filter = EVFILT_VNODE, .flags = EV_DELETE };
	struct entry *entry = entry_of(node);
	struct node **link = &watch->nodes;

	for (usize i = 0; i < node->count; i++)
		if (node->entries[i].node)
			drop_node(watch, node->entries[i].node);
	if (entry && entry->node == node)
		entry->node = NULL;
	while (*link != node)
		link = &(*link)->next;
	*link = node->next;
	(void)kevent_(watch->queue, &end, 1, NULL, 0, NULL);
	(void)close_(node->fd);
	watch->watches--;
	watch->files -= node->role == SINGLE;
	free_entries(node->entries, node->count);
	free(node->path);
	free(node);
}

static int drop_oldest_file(struct fse_watch *watch)
{
	struct node *oldest = NULL;

	for (struct node *node = watch->nodes; node; node = node->next)
		if (node->role == SINGLE && node->parent && (!oldest || node->used < oldest->used))
			oldest = node;
	if (oldest)
		drop_node(watch, oldest);
	return oldest != NULL;
}

enum outcome { WATCHED, NOT_THERE, NO_ROOM };

/* Watches a path and puts the node at the end of the list: grow() reads the directories nearest to the root first. */
static enum outcome add_node(struct fse_watch *watch, struct root *root, struct node *parent, const char *path,
                             enum role role, UInt32 notes, int news, int evict)
{
	int full = watch->watches >= MAX_WATCHES || (role == SINGLE && watch->files >= MAX_FILES);
	struct change start = { .filter = EVFILT_VNODE, .flags = EV_ADD | EV_CLEAR, .notes = notes };
	struct node *node, **end = &watch->nodes;
	int error;

	if (full && !(evict && drop_oldest_file(watch)))
		return NO_ROOM;
	node = calloc(1, sizeof(*node));
	if (!node)
		return NO_ROOM;
	node->path = strdup(path);
	node->fd = node->path ? open_(path, O_NONBLOCK | O_CLOEXEC) : -1;
	if (node->fd < 0) {
		error = node->path ? *error_() : 0;
		free(node->path);
		free(node);
		return error == ENOENT || error == ENOTDIR || error == EACCES ? NOT_THERE : NO_ROOM;
	}
	start.ident = (unsigned long)node->fd;
	start.owner = node;
	if (kevent_(watch->queue, &start, 1, NULL, 0, NULL) < 0) {
		(void)close_(node->fd);
		free(node->path);
		free(node);
		return NO_ROOM;
	}
	node->root = root;
	node->parent = parent;
	node->role = role;
	node->news = news;
	node->used = ++watch->clock;
	while (*end)
		end = &(*end)->next;
	*end = node;
	watch->watches++;
	watch->files += role == SINGLE;
	return WATCHED;
}

/* Gives an entry the watch it needs. Must follow the read of its directory: entry is one of directory->entries. */
static void watch_entry(struct fse_watch *watch, struct node *directory, struct entry *entry, int news, int evict)
{
	int inside = is_type(&entry->was, S_IFDIR);
	enum outcome outcome;
	char *path;

	if (!inside && !is_type(&entry->was, S_IFREG))
		return;
	path = joined(directory->path, entry->name);
	outcome = !path ? NO_ROOM : inside ?
	          add_node(watch, directory->root, directory, path, DIRECTORY, NOTE_WRITE | NOTE_EXTEND, news, 1) :
	          add_node(watch, directory->root, directory, path, SINGLE, NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB, 0, evict);
	free(path);
	if (outcome == WATCHED) {
		struct node *last = watch->nodes;

		while (last->next)
			last = last->next;
		entry->node = last;
	}
	if (inside && outcome == NO_ROOM)
		tell_scan(watch, directory->root);
}
/* END_FSE_NODES */

/* START_FSE_DIRECTORY */
/* The entries of a directory in the order of their names. -1: it cannot be read. */
static int read_entries(const char *path, struct entry **entries, usize *count)
{
	void *directory = opendir_(path);
	struct directory_entry *found;
	struct entry *list = NULL;
	usize used = 0, room = 0;

	if (!directory)
		return -1;
	while ((found = readdir_(directory)) != NULL) {
		struct entry entry = { 0 };
		char *full;
		int gone;

		if (strcmp(found->name, ".") == 0 || strcmp(found->name, "..") == 0)
			continue;
		full = joined(path, found->name);
		gone = !full || lstat_(full, &entry.was) != 0;
		free(full);
		if (gone)
			continue;
		if (used == room) {
			struct entry *more = realloc(list, (room = room ? room * 2 : 16) * sizeof(*list));

			if (!more)
				break;
			list = more;
		}
		entry.name = strdup(found->name);
		if (!entry.name)
			break;
		list[used++] = entry;
	}
	(void)closedir_(directory);
	if (found) {
		free_entries(list, used);
		return -1;
	}
	if (used)
		qsort(list, used, sizeof(*list), by_name);
	*entries = list;
	*count = used;
	return 0;
}

static int same_moment(const struct moment *a, const struct moment *b)
{
	return a->seconds == b->seconds && a->nanoseconds == b->nanoseconds;
}

/* What happened to an entry that kept its name and its file. */
static UInt32 difference(const struct file_status *was, const struct file_status *now)
{
	if (is_type(now, S_IFDIR)) /* its own watch tells what it holds */
		return 0;
	if (was->size != now->size || !same_moment(&was->change, &now->change))
		return kFSEventStreamEventFlagItemModified;
	return same_moment(&was->status, &now->status) ? 0 : kFSEventStreamEventFlagItemInodeMetaMod;
}

/* The entry of `gone` that is the same file as `entry`: the file was renamed. */
static struct entry *moved_from(struct entry *gone, usize count, const struct entry *entry)
{
	for (usize i = 0; i < count; i++)
		if (gone[i].fresh && same_file(&gone[i].was, &entry->was))
			return &gone[i];
	return NULL;
}

/* A directory reads its entries again and tells what is new, what is gone and what is another file. */
static void directory_changed(struct fse_watch *watch, struct node *node)
{
	struct entry *old = node->entries, *now;
	usize old_count = node->count, count, i = 0, j = 0;
	int first = !node->listed;

	if (read_entries(node->path, &now, &count) != 0)
		return; /* gone or closed to us: its parent tells */
	/* START_FSE_COMPARE: `fresh` marks what has no pair, among the old entries as well */
	while (i < old_count || j < count) {
		int order = i == old_count ? 1 : j == count ? -1 : strcmp(old[i].name, now[j].name);

		if (order == 0 && same_file(&old[i].was, &now[j].was)) {
			UInt32 what = difference(&old[i].was, &now[j].was);

			now[j].node = old[i].node;
			old[i].node = NULL;
			if (what)
				tell_entry(watch, node, &now[j], what);
			/* a changed file without a watch gets one below */
			now[j].fresh = what && !now[j].node ? CHANGED : 0;
			i++;
			j++;
			continue;
		}
		if (order <= 0)
			old[i++].fresh = FRESH;
		if (order >= 0)
			now[j++].fresh = FRESH;
	}
	/* END_FSE_COMPARE */
	for (i = 0; i < old_count; i++)
		if (old[i].node)
			drop_node(watch, old[i].node);
	node->entries = now;
	node->count = count;
	node->listed = 1;
	for (j = 0; j < count; j++) {
		struct entry *from;

		if (now[j].fresh != FRESH || (first && !node->news))
			continue;
		from = moved_from(old, old_count, &now[j]);
		if (from) {
			tell_entry(watch, node, from, kFSEventStreamEventFlagItemRenamed);
			from->fresh = 0;
			now[j].fresh = RENAMED;
		}
		tell_entry(watch, node, &now[j], from ? kFSEventStreamEventFlagItemRenamed : kFSEventStreamEventFlagItemCreated);
	}
	for (i = 0; i < old_count; i++)
		if (old[i].fresh)
			tell_entry(watch, node, &old[i], kFSEventStreamEventFlagItemRemoved);
	for (j = 0; j < count; j++) {
		int fresh = now[j].fresh;

		now[j].fresh = 0;
		if (fresh)
			watch_entry(watch, node, &now[j], fresh == FRESH && (!first || node->news), !first);
	}
	free_entries(old, old_count);
}

static void file_changed(struct fse_watch *watch, struct node *node, UInt32 notes)
{
	struct entry *entry = entry_of(node);
	struct file_status *was = entry ? &entry->was : &node->root->was, now;
	UInt32 what;

	if (lstat_(node->path, &now) != 0 || !same_file(was, &now))
		return; /* the directory tells */
	what = notes & (NOTE_WRITE | NOTE_EXTEND) ? kFSEventStreamEventFlagItemModified : difference(was, &now);
	*was = now;
	node->used = ++watch->clock;
	if (what && entry)
		tell_entry(watch, node->parent, entry, what);
	else if (what)
		tell_root(watch, node->root, what);
}

/* Reads the directories that were not read yet, those nearest to a root first. */
static void grow(struct fse_watch *watch)
{
	for (struct node *node = watch->nodes; node; node = node->next)
		if (node->role == DIRECTORY && !node->listed) {
			directory_changed(watch, node);
			node->listed = 1;
		}
}
/* END_FSE_DIRECTORY */

/* START_FSE_ROOT */
static void drop_root(struct fse_watch *watch, struct root *root, int above_only)
{
	struct node *node = watch->nodes;

	while (node) {
		if (node->root == root && !node->parent && (!above_only || node->role == ABOVE)) {
			drop_node(watch, node);
			node = watch->nodes;
		} else {
			node = node->next;
		}
	}
}

/* Reports what the kqueue already said for a root before its watches are dropped: a node must not go away
 * with changes nobody looked at. With report 0 (a watch being closed) the notes are only taken off: a
 * stopped stream is not called back, and the watch holds no lock of its owner. */
static void drain_root(struct fse_watch *watch, struct root *root, int report)
{
	struct node *node = watch->nodes;

	while (node) {
		UInt32 notes;
		enum role role;

		if (node->root != root || !node->notes) {
			node = node->next;
			continue;
		}
		notes = node->notes;
		role = node->role;
		node->notes = 0;
		if (report && role == DIRECTORY)
			directory_changed(watch, node);
		else if (report && role == SINGLE)
			file_changed(watch, node, notes);
		node = watch->nodes; /* a directory read again may drop or add nodes */
	}
}

/* Watches the directories on the way to a root. The lowest one that is there also tells when it gets an entry. */
static void watch_above(struct fse_watch *watch, struct root *root)
{
	UInt32 notes = NOTE_WRITE | NOTE_EXTEND | NOTE_DELETE | NOTE_RENAME;
	char *path = strdup(root->given), *slash;

	while (path && (slash = strrchr(path, '/')) != NULL) {
		int top = slash == path;

		slash[top] = 0;
		if (add_node(watch, root, NULL, path, ABOVE, notes, 0, 1) == WATCHED)
			notes = NOTE_DELETE | NOTE_RENAME;
		if (top)
			break;
	}
	free(path);
}

/* Finds out what the path of a root names now. -1: nothing. */
static int find_root(const struct root *root, char **path, struct file_status *status)
{
	*path = realpath_(root->given, NULL);
	if (*path && lstat_(*path, status) == 0)
		return 0;
	free(*path);
	*path = NULL;
	return -1;
}

/* Watches a root, or the way to it while it is not there. news: what is inside came after the watch began. */
static void open_root(struct fse_watch *watch, struct root *root, int news)
{
	const UInt32 notes = NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_DELETE | NOTE_RENAME;
	struct file_status status;
	char *path;

	for (;;) {
		enum outcome outcome = NOT_THERE;

		if (find_root(root, &root->path, &root->was) == 0)
			outcome = add_node(watch, root, NULL, root->path, is_type(&root->was, S_IFDIR) ? DIRECTORY : SINGLE, notes, news, 1);
		if (root->path && outcome != WATCHED)
			tell_scan(watch, root);
		if (!root->path || (watch->flags & kFSEventStreamCreateFlagWatchRoot))
			watch_above(watch, root);
		/* a root that came after the first look and before the watch above it would be waited for in vain */
		if (root->path || find_root(root, &path, &status) != 0)
			return;
		free(path);
		drain_root(watch, root, 1);
		drop_root(watch, root, 0);
		news = 1;
	}
}

/* Something happened to a root or above it: the path may name another file by now, or none. */
static void check_root(struct fse_watch *watch, struct root *root)
{
	struct file_status now;
	char *path;
	int there = find_root(root, &path, &now) == 0;
	int same = there ? root->path && strcmp(path, root->path) == 0 && same_file(&root->was, &now) : !root->path;

	free(path);
	if (same) {
		drop_root(watch, root, 1);
		if (!there || (watch->flags & kFSEventStreamCreateFlagWatchRoot))
			watch_above(watch, root);
		if (there || find_root(root, &path, &now) != 0)
			return;
		free(path); /* it came just now */
	}
	drain_root(watch, root, 1);
	if (watch->flags & kFSEventStreamCreateFlagWatchRoot)
		watch->report(watch->owner, root->given, kFSEventStreamEventFlagRootChanged);
	if (root->path)
		tell_root(watch, root, kFSEventStreamEventFlagItemRemoved);
	drop_root(watch, root, 0);
	free(root->path);
	root->path = NULL;
	open_root(watch, root, 1);
	if (root->path)
		tell_root(watch, root, kFSEventStreamEventFlagItemCreated);
}
/* END_FSE_ROOT */

/* START_FSE_QUEUE */
/* Takes what the kqueue holds and leaves it in the nodes: a node may be dropped only after all of it was taken. */
static int take(struct fse_watch *watch, const struct moment *limit)
{
	struct change taken[BATCH];
	int count = kevent_(watch->queue, NULL, 0, taken, BATCH, limit);

	for (int i = 0; i < count; i++)
		if (taken[i].filter == EVFILT_VNODE)
			((struct node *)taken[i].owner)->notes |= taken[i].notes;
	return count;
}

int fse_watch_wait(struct fse_watch *watch)
{
	return take(watch, NULL) < 0 && *error_() != EINTR ? -1 : 0;
}

void fse_watch_collect(struct fse_watch *watch)
{
	static const struct moment at_once;
	struct node *node;

	/* a watch that is written all the time must not keep us here */
	for (int turn = 0; turn <= MAX_WATCHES / BATCH; turn++)
		if (take(watch, &at_once) < BATCH)
			break;
	for (usize i = 0; i < watch->count; i++)
		for (node = watch->nodes; node; node = node->next)
			if (node->root == &watch->roots[i] && !node->parent &&
			    (node->role == ABOVE ? node->notes : node->notes & (NOTE_DELETE | NOTE_RENAME))) {
				check_root(watch, &watch->roots[i]);
				break;
			}
	node = watch->nodes;
	while (node) {
		UInt32 notes = node->notes;

		if (!notes) {
			node = node->next;
			continue;
		}
		node->notes = 0;
		if (node->role == DIRECTORY)
			directory_changed(watch, node);
		else if (node->role == SINGLE)
			file_changed(watch, node, notes);
		node = watch->nodes; /* any node may be gone by now */
	}
	grow(watch);
}

void fse_watch_wake(struct fse_watch *watch)
{
	const struct change wake = { .filter = EVFILT_USER, .notes = NOTE_TRIGGER };

	(void)kevent_(watch->queue, &wake, 1, NULL, 0, NULL);
}

struct fse_watch *fse_watch_open(char *const *roots, usize count, UInt32 create_flags, fse_report report, void *owner)
{
	const struct change wake = { .filter = EVFILT_USER, .flags = EV_ADD | EV_CLEAR };
	struct fse_watch *watch = calloc(1, sizeof(*watch));

	if (!watch)
		return NULL;
	watch->queue = kqueue_();
	watch->roots = calloc(count, sizeof(*watch->roots));
	if (watch->queue < 0 || !watch->roots || kevent_(watch->queue, &wake, 1, NULL, 0, NULL) < 0) {
		if (watch->queue >= 0)
			(void)close_(watch->queue);
		free(watch->roots);
		free(watch);
		return NULL;
	}
	(void)fcntl_(watch->queue, F_SETFD, FD_CLOEXEC);
	watch->flags = create_flags;
	watch->report = report;
	watch->owner = owner;
	watch->count = count;
	for (usize i = 0; i < count; i++) {
		watch->roots[i].given = roots[i];
		open_root(watch, &watch->roots[i], 0);
	}
	grow(watch);
	return watch;
}

void fse_watch_close(struct fse_watch *watch)
{
	for (usize i = 0; i < watch->count; i++) {
		drain_root(watch, &watch->roots[i], 0);
		drop_root(watch, &watch->roots[i], 0);
		free(watch->roots[i].path);
	}
	(void)close_(watch->queue);
	free(watch->roots);
	free(watch);
}
/* END_FSE_QUEUE */
