/* chflags-refusal-probe: chflags, fchflags, lchflags refuse file flags with ENOTSUP (45);
 * setattrlist with ATTR_CMN_FLAGS refuses the same way; plain attributes still pass.
 * st_flags stays 0 after every refusal. Removes the temp file and link at the end.
 * PROBE-TRUNK: lchflags on a symlink and setattrlist with ATTR_CMN_FLAGS answer EINVAL (22).
 * Prints "CHFLAGS-REFUSAL <case> ok|FAIL: ..." and
 * "PROBE-OK chflags-refusal: N cases" / "PROBE-FAIL chflags-refusal: F of N cases failed";
 * on SIGALRM prints "PROBE-FAIL timeout <case>". exit 0 / 1. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int bad, total;
static const char *volatile step = "start";

static void on_alarm(int sig)
{
	static const char head[] = "PROBE-FAIL timeout ";
	(void)sig;
	write(1, head, sizeof(head) - 1);
	write(1, step, strlen(step));
	write(1, "\n", 1);
	_exit(1);
}

static void res(const char *name, int ok, const char *fmt, ...)
{
	va_list ap;
	printf("CHFLAGS-REFUSAL %s %s: ", name, ok ? "ok" : "FAIL");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	fflush(stdout);
	total++;
	if (!ok)
		bad++;
}

int main(void)
{
	char path[] = "/tmp/chflags-refusal-probe.XXXXXX";
	char link[sizeof(path) + 8];
	int fd, rc, saved;
	unsigned int flags = UF_HIDDEN;
	struct stat st;
	struct attrlist a;
	struct timespec modtime = { 1000000000, 0 };

	signal(SIGALRM, on_alarm);
	alarm(45);

	fd = mkstemp(path);
	if (fd < 0) {
		printf("PROBE-FAIL chflags-refusal: mkstemp: %s\n", strerror(errno));
		return 1;
	}
	if (write(fd, "x", 1) != 1) {
		printf("PROBE-FAIL chflags-refusal: write: %s\n", strerror(errno));
		close(fd);
		unlink(path);
		return 1;
	}

	/* chflags on regular file -> ENOTSUP (45) */
	step = "chflags";
	errno = 0;
	rc = chflags(path, flags);
	saved = errno;
	if (lstat(path, &st) != 0)
		st.st_flags = -1;
	res("chflags", rc == -1 && saved == 45 && st.st_flags == 0,
		"rc=%d errno=%d st_flags=%#x", rc, saved, (unsigned)st.st_flags);

	/* fchflags on fd -> ENOTSUP (45) */
	step = "fchflags";
	errno = 0;
	rc = fchflags(fd, flags);
	saved = errno;
	if (lstat(path, &st) != 0)
		st.st_flags = -1;
	res("fchflags", rc == -1 && saved == 45 && st.st_flags == 0,
		"rc=%d errno=%d st_flags=%#x", rc, saved, (unsigned)st.st_flags);

	/* lchflags on regular file -> ENOTSUP (45) via libc -> chflags */
	step = "lchflags-file";
	errno = 0;
	rc = lchflags(path, flags);
	saved = errno;
	if (lstat(path, &st) != 0)
		st.st_flags = -1;
	res("lchflags-file", rc == -1 && saved == 45 && st.st_flags == 0,
		"rc=%d errno=%d st_flags=%#x", rc, saved, (unsigned)st.st_flags);

	/* lchflags on symlink -> setattrlist path; trunk gives EINVAL (22) */
	step = "lchflags-link";
	snprintf(link, sizeof(link), "%s.link", path);
	if (symlink(path, link) != 0) {
		printf("PROBE-FAIL chflags-refusal: symlink: %s\n", strerror(errno));
		close(fd);
		unlink(path);
		return 1;
	}
	errno = 0;
	rc = lchflags(link, flags);
	saved = errno;
	if (lstat(link, &st) != 0)
		st.st_flags = -1;
	res("lchflags-link", rc == -1 && saved == 45 && st.st_flags == 0,
		"rc=%d errno=%d st_flags=%#x", rc, saved, (unsigned)st.st_flags);

	/* direct setattrlist with ATTR_CMN_FLAGS -> ENOTSUP (45); trunk gives EINVAL (22) */
	step = "setattrlist-flags";
	memset(&a, 0, sizeof(a));
	a.bitmapcount = ATTR_BIT_MAP_COUNT;
	a.commonattr = ATTR_CMN_FLAGS;
	errno = 0;
	rc = setattrlist(path, &a, &flags, sizeof(flags), FSOPT_NOFOLLOW);
	saved = errno;
	if (lstat(path, &st) != 0)
		st.st_flags = -1;
	res("setattrlist-flags", rc == -1 && saved == 45 && st.st_flags == 0,
		"rc=%d errno=%d st_flags=%#x", rc, saved, (unsigned)st.st_flags);

	/* the attributes the call does support are still written */
	step = "modtime-still-set";
	memset(&a, 0, sizeof(a));
	a.bitmapcount = ATTR_BIT_MAP_COUNT;
	a.commonattr = ATTR_CMN_MODTIME;
	errno = 0;
	rc = setattrlist(path, &a, &modtime, sizeof(modtime), FSOPT_NOFOLLOW);
	saved = errno;
	memset(&st, 0, sizeof(st));
	lstat(path, &st);
	res("modtime-still-set", rc == 0 && st.st_mtime == modtime.tv_sec, "rc=%d errno=%d mtime=%ld", rc, saved,
		(long)st.st_mtime);

	close(fd);
	unlink(path);
	unlink(link);
	alarm(0);

	if (bad)
		printf("PROBE-FAIL chflags-refusal: %d of %d cases failed\n", bad, total);
	else
		printf("PROBE-OK chflags-refusal: %d cases\n", total);
	return bad ? 1 : 0;
}
