/* open-flags-probe.c - what the flags of open(2) do on the way from the guest to the host.
 *
 * START_AI_HEADER
 * MODULE: tests/src/open-flags-probe.c
 * PURPOSE: open(2) keeps what each flag means. O_NOFOLLOW on a symbolic link is ELOOP, and O_NOFOLLOW_ANY is ELOOP for a
 *   link anywhere in the path. O_SYMLINK opens the link itself, and any other file as if the flag were not there.
 *   O_EXLOCK and O_SHLOCK take the lock at the open, before O_TRUNC touches the file. O_SYNC and O_DSYNC come back from
 *   F_GETFL. The descriptor of a link takes fchmod() and futimes(), which copyfile() calls on it.
 * INTERFACE: no arguments. One line per case, then PROBE-OK or PROBE-FAIL open-flags-probe; exit 0 or 1.
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

/* newer than the SDK the probes are built with */
#define NOFOLLOW_ANY 0x20000000

#define COPY_ALL 0x0f
#define COPY_NOFOLLOW ((1u << 18) | (1u << 19))
extern int copyfile(const char* from, const char* to, void* state, uint32_t flags);

static int failures;

static void check(const char* name, int ok, const char* detail)
{
	printf("open-flags %s %s %s\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	if (!ok)
		failures++;
}

/* The open has to be refused with this errno. */
static void refused(const char* name, const char* path, int flags, int wanted)
{
	int fd = open(path, flags, 0666);

	check(name, fd < 0 && errno == wanted, fd < 0 ? strerror(errno) : "opened");
	if (fd >= 0)
		close(fd);
}

/* Returns the descriptor. */
static int opened(const char* name, const char* path, int flags)
{
	int fd = open(path, flags, 0666);

	check(name, fd >= 0, fd >= 0 ? "opened" : strerror(errno));
	return fd;
}

static void getfl(const char* name, const char* path, int flag, int other)
{
	int fd = open(path, O_RDWR | flag);
	int flags = fd < 0 ? -1 : fcntl(fd, F_GETFL);
	char detail[64];

	snprintf(detail, sizeof(detail), "F_GETFL %#x", flags);
	check(name, flags != -1 && (flags & flag) && !(flags & other), detail);
	if (fd >= 0)
		close(fd);
}

static void links(void)
{
	struct timeval times[2] = {{1000000000, 0}, {1000000000, 0}};
	struct stat st;
	char text[16] = "";
	ssize_t length;
	int fd;

	refused("nofollow-relative-link", "relative", O_RDONLY | O_NOFOLLOW, ELOOP);
	refused("nofollow-absolute-link", "absolute", O_RDONLY | O_NOFOLLOW, ELOOP);
	refused("nofollow-dangling-link", "dangling", O_RDONLY | O_NOFOLLOW, ELOOP);
	refused("nofollow-and-symlink", "relative", O_RDONLY | O_NOFOLLOW | O_SYMLINK, ELOOP);
	close(opened("nofollow-directory", "directory", O_RDONLY | O_NOFOLLOW | O_DIRECTORY));
	close(opened("nofollow-link-on-the-way", "way/inner", O_RDONLY | O_NOFOLLOW));

	refused("nofollow-any-last", "relative", O_RDONLY | NOFOLLOW_ANY, ELOOP);
	refused("nofollow-any-on-the-way", "way/inner", O_RDONLY | NOFOLLOW_ANY, ELOOP);
	close(opened("nofollow-any-no-link", "directory/inner", O_RDONLY | NOFOLLOW_ANY));
	refused("nofollow-any-and-nofollow", "target", O_RDONLY | NOFOLLOW_ANY | O_NOFOLLOW, EINVAL);

	fd = opened("symlink-of-a-file", "target", O_RDONLY | O_SYMLINK);
	length = read(fd, text, sizeof(text) - 1);
	check("symlink-of-a-file-reads", length == 5 && strcmp(text, "hello") == 0, length < 0 ? strerror(errno) : text);
	close(fd);

	fd = opened("symlink-of-a-link", "relative", O_RDONLY | O_SYMLINK);
	check("symlink-is-the-link", fstat(fd, &st) == 0 && S_ISLNK(st.st_mode), "fstat");
	check("symlink-fchmod", fchmod(fd, 0700) == 0, strerror(errno));
	check("symlink-futimes", futimes(fd, times) == 0, strerror(errno));
	check("symlink-times-of-the-link", lstat("relative", &st) == 0 && st.st_mtime == 1000000000, "lstat");
	check("symlink-target-untouched",
			stat("target", &st) == 0 && st.st_mtime != 1000000000 && (st.st_mode & 0777) != 0700, "stat");
	close(fd);

	check("copyfile-of-a-link", copyfile("relative", "copy", NULL, COPY_ALL | COPY_NOFOLLOW) == 0, strerror(errno));
	length = readlink("copy", text, sizeof(text) - 1);
	text[length < 0 ? 0 : length] = 0;
	check("copyfile-makes-a-link", strcmp(text, "target") == 0, text);
}

static void locks(void)
{
	struct stat st;
	int first, second;

	first = opened("exlock", "lock", O_RDWR | O_CREAT | O_EXLOCK | O_NONBLOCK);
	check("exlock-content", write(first, "hello", 5) == 5, "write");
	refused("exlock-twice", "lock", O_RDWR | O_EXLOCK | O_NONBLOCK, EWOULDBLOCK);
	refused("shlock-under-exlock", "lock", O_RDONLY | O_SHLOCK | O_NONBLOCK, EWOULDBLOCK);
	refused("trunc-under-exlock", "lock", O_RDWR | O_TRUNC | O_EXLOCK | O_NONBLOCK, EWOULDBLOCK);
	check("trunc-refused-keeps-content", stat("lock", &st) == 0 && st.st_size == 5, "stat");
	close(first);

	first = opened("shlock", "lock", O_RDONLY | O_SHLOCK | O_NONBLOCK);
	second = opened("shlock-twice", "lock", O_RDONLY | O_SHLOCK | O_NONBLOCK);
	refused("exlock-under-shlock", "lock", O_RDWR | O_EXLOCK | O_NONBLOCK, EWOULDBLOCK);
	close(first);
	close(second);

	first = opened("trunc-with-exlock", "lock", O_RDWR | O_TRUNC | O_EXLOCK | O_NONBLOCK);
	check("trunc-with-exlock-truncates", fstat(first, &st) == 0 && st.st_size == 0, "fstat");
	close(first);
}

int main(void)
{
	char dir[] = "/tmp/open-flags-probe.XXXXXX";
	char target[64];
	int fd;

	if (!mkdtemp(dir) || chdir(dir) != 0)
	{
		printf("PROBE-FAIL open-flags-probe: no directory: %s\n", strerror(errno));
		return 1;
	}
	snprintf(target, sizeof(target), "%s/target", dir);
	fd = open("target", O_RDWR | O_CREAT | O_EXCL, 0644);
	if (fd < 0 || write(fd, "hello", 5) != 5 || close(fd) != 0 || mkdir("directory", 0755) != 0 ||
			close(open("directory/inner", O_RDWR | O_CREAT, 0644)) != 0 || symlink("target", "relative") != 0 ||
			symlink(target, "absolute") != 0 || symlink("nowhere", "dangling") != 0 || symlink("directory", "way") != 0)
	{
		printf("PROBE-FAIL open-flags-probe: no files: %s\n", strerror(errno));
		return 1;
	}

	links();
	locks();
	getfl("sync-in-getfl", "target", O_SYNC, O_DSYNC);
	getfl("dsync-in-getfl", "target", O_DSYNC, O_SYNC);

	unlink("copy");
	unlink("lock");
	unlink("way");
	unlink("dangling");
	unlink("absolute");
	unlink("relative");
	unlink("directory/inner");
	rmdir("directory");
	unlink("target");
	chdir("/");
	rmdir(dir);

	if (failures)
	{
		printf("PROBE-FAIL open-flags-probe: %d cases failed\n", failures);
		return 1;
	}
	printf("PROBE-OK open-flags-probe: all cases\n");
	return 0;
}
