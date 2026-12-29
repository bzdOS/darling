/* What the two halves of the FSEvents behaviour share: fs-events-watch.c finds out what changed under a path,
 * fs-events.c collects the changes of one stream and hands them to its owner. */
#ifndef DARLING_FS_EVENTS_H
#define DARLING_FS_EVENTS_H

#include "carbon-types.h"

enum {
	kFSEventStreamCreateFlagUseCFTypes = 0x1,
	kFSEventStreamCreateFlagNoDefer = 0x2,
	kFSEventStreamCreateFlagWatchRoot = 0x4,
	kFSEventStreamCreateFlagFileEvents = 0x10,
};

enum {
	kFSEventStreamEventFlagMustScanSubDirs = 0x1,
	kFSEventStreamEventFlagUserDropped = 0x2,
	kFSEventStreamEventFlagHistoryDone = 0x10,
	kFSEventStreamEventFlagRootChanged = 0x20,
	kFSEventStreamEventFlagItemCreated = 0x100,
	kFSEventStreamEventFlagItemRemoved = 0x200,
	kFSEventStreamEventFlagItemInodeMetaMod = 0x400,
	kFSEventStreamEventFlagItemRenamed = 0x800,
	kFSEventStreamEventFlagItemModified = 0x1000,
	kFSEventStreamEventFlagItemIsFile = 0x10000,
	kFSEventStreamEventFlagItemIsDir = 0x20000,
	kFSEventStreamEventFlagItemIsSymlink = 0x40000,
};

#define HIDDEN __attribute__((visibility("hidden")))

/* START_DARWIN_ABI */
struct moment { long seconds, nanoseconds; };
int *error_(void) __asm("___error");
usize strlen(const char *);
int strcmp(const char *, const char *);
char *strdup(const char *);
/* END_DARWIN_ABI */

/* The watched trees of one stream. One thread at a time calls these, except fse_watch_wake(). */
struct fse_watch;

/* Called for every change from inside fse_watch_open() and fse_watch_collect(); the path is copied by the callee. */
typedef void (*fse_report)(void *owner, const char *path, UInt32 flags);

/* Starts to watch: a change made after the return is reported. A root that is not there is waited for. NULL: no kqueue. */
HIDDEN struct fse_watch *fse_watch_open(char *const *roots, usize count, UInt32 create_flags, fse_report report, void *owner);
/* Sleeps until something changed or fse_watch_wake() is called. -1: the kqueue is lost, nothing will be seen any more. */
HIDDEN int fse_watch_wait(struct fse_watch *watch);
/* Reports all that happened so far, without a wait. */
HIDDEN void fse_watch_collect(struct fse_watch *watch);
HIDDEN void fse_watch_wake(struct fse_watch *watch);
HIDDEN void fse_watch_close(struct fse_watch *watch);

#endif
