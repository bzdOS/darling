/* file-calls-true-probe.c - a guest file call must not report success when it did nothing.
 *
 * START_AI_HEADER
 * MODULE: tests/src/file-calls-true-probe.c
 * PURPOSE: fchownat/fchown/lchown/fchmodat NOFOLLOW, extended chmod fields and F_FULLFSYNC
 *   return the real result and act on the right object. A stubbed success (return 0 without the
 *   syscall, a swallowed errno, a compiled-out body, or a NOFOLLOW flag dropped on the host) is
 *   what each case is red for.
 * INTERFACE: no arguments. One line per case, then PROBE-OK or PROBE-FAIL file-calls-true-probe;
 *   exit 0 on pass, 1 on a failed case, 3 if setup could not run ("not checked" for the launcher).
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dlfcn.h>

#ifndef F_FULLFSYNC
#define F_FULLFSYNC 51
#endif
#ifndef F_BARRIERFSYNC
#define F_BARRIERFSYNC 85
#endif
#ifndef AT_FDCWD
#define AT_FDCWD -100
#endif
/* the SDK ships fchmodat/fstatat but not always the fchownat/fchown/lchown prototypes */
extern int fchownat(int, const char *, uid_t, gid_t, int);
extern int fchown(int, uid_t, gid_t);
extern int lchown(const char *, uid_t, gid_t);

static int failures;
static char dir[256];

static void note(const char *name, int ok, const char *detail)
{
	printf("%s %s %s\n", ok ? "ok" : "FAIL", name, detail ? detail : "");
	if (!ok)
		failures++;
}

static void touch(const char *p, mode_t m)
{
	int fd = open(p, O_CREAT | O_WRONLY | O_TRUNC, m);
	if (fd >= 0)
		close(fd);
	chmod(p, m);
}

static void path(char *out, size_t n, const char *name)
{
	snprintf(out, n, "%s/%s", dir, name);
}

int main(void)
{
	char target[300], link[300], other[300];
	struct stat st, lst;
	int fd, pipefd[2];
	uid_t uid = geteuid();
	gid_t gid = getegid();

	snprintf(dir, sizeof(dir), "/tmp/fct-probe-XXXXXX");
	if (!mkdtemp(dir)) {
		printf("PROBE-FAIL file-calls-true-probe mkdtemp errno=%d\n", errno);
		return 3;
	}

	/* --- chown: own ids succeed; a foreign uid as non-root is EPERM; missing path is ENOENT --- */
	path(target, sizeof(target), "own");
	touch(target, 0644);

	if (chown(target, uid, gid) == 0)
		note("chown-own-ids", 1, "0");
	else
		note("chown-own-ids", 0, strerror(errno));

	if (uid == 0) {
		/* under root the EPERM case does not apply; the foreign-uid case is a different run */
		printf("skip chown-foreign-eperm root: EPERM case is for an unprivileged guest\n");
	} else {
		errno = 0;
		int r = chown(target, 65534, gid);
		note("chown-foreign-eperm", (r == -1 && errno == EPERM),
		     (r == -1) ? strerror(errno) : "chown to foreign uid unexpectedly succeeded");
	}

	path(other, sizeof(other), "does-not-exist");
	errno = 0;
	if (chown(other, uid, gid) == -1 && errno == ENOENT)
		note("chown-missing-enoent", 1, "ENOENT");
	else
		note("chown-missing-enoent", 0, "missing file did not return ENOENT");

	/* --- fchown on an open fd: own ids -> 0; foreign uid non-root -> EPERM; closed fd -> EBADF --- */
	path(target, sizeof(target), "fchown-ok");
	touch(target, 0644);
	int ffd = open(target, O_RDONLY);
	if (ffd >= 0) {
		if (fchown(ffd, uid, gid) == 0)
			note("fchown-own-ids", 1, "0");
		else
			note("fchown-own-ids", 0, strerror(errno));

		if (uid != 0) {
			errno = 0;
			int fr = fchown(ffd, 65534, gid);
			note("fchown-foreign-eperm", (fr == -1 && errno == EPERM),
			     (fr == -1) ? strerror(errno) : "fchown to foreign uid unexpectedly succeeded");
		}
		close(ffd);
	} else {
		note("fchown-own-ids", 0, "open failed");
	}

	errno = 0;
	if (fchown(-1, uid, gid) == -1 && errno == EBADF)
		note("fchown-closed-ebadf", 1, "EBADF");
	else
		note("fchown-closed-ebadf", 0, "closed fd did not return EBADF");

	/* --- fchownat NOFOLLOW on a broken link: lchown the link itself -> 0; following -> ENOENT --- */
	path(link, sizeof(link), "broken.lnk");
	path(other, sizeof(other), "missing-target");
	symlink(other, link);

	if (lchown(link, uid, gid) == 0)
		note("lchown-broken-link", 1, "0");
	else
		note("lchown-broken-link", 0, strerror(errno));

	if (fchownat(AT_FDCWD, link, uid, gid, AT_SYMLINK_NOFOLLOW) == 0)
		note("fchownat-nofollow-broken-link", 1, "0");
	else
		note("fchownat-nofollow-broken-link", 0, strerror(errno));

	errno = 0;
	int rf = fchownat(AT_FDCWD, link, uid, gid, 0);
	note("fchownat-follow-broken-enoent", (rf == -1 && errno == ENOENT),
	     (rf == -1) ? strerror(errno) : "follow of a broken link did not fail");

	/* --- fchmodat NOFOLLOW on a link: chmod the link (lstat), leave the target mode alone --- */
	path(target, sizeof(target), "mode-target");
	path(link, sizeof(link), "mode.lnk");
	unlink(link);
	touch(target, 0600);
	symlink(target, link);
	chmod(target, 0600);

	if (fchmodat(AT_FDCWD, link, 0777, AT_SYMLINK_NOFOLLOW) == 0) {
		int link_mode_changed = 0, target_untouched = 0;
		if (lstat(link, &lst) == 0 && (lst.st_mode & 0777) == 0777)
			link_mode_changed = 1;
		if (stat(target, &st) == 0 && (st.st_mode & 0777) == 0600)
			target_untouched = 1;
		note("fchmodat-nofollow-link", (link_mode_changed && target_untouched),
		     link_mode_changed ? (target_untouched ? "link chmodded, target untouched" :
		                         "link changed but target mode also moved") :
		                         "link mode did not change under NOFOLLOW");
	} else {
		note("fchmodat-nofollow-link", 0, strerror(errno));
	}

	/* --- F_FULLFSYNC: closed fd is EBADF; a regular file is 0; a pipe matches fsync(fd) --- */
	errno = 0;
	if (fcntl(-1, F_FULLFSYNC) == -1 && errno == EBADF)
		note("fullfsync-closed-ebadf", 1, "EBADF");
	else
		note("fullfsync-closed-ebadf", 0, "closed fd did not return EBADF");

	path(target, sizeof(target), "fsync-file");
	fd = open(target, O_CREAT | O_RDWR | O_TRUNC, 0644);
	if (fd >= 0) {
		if (fcntl(fd, F_FULLFSYNC) == 0)
			note("fullfsync-file-ok", 1, "0");
		else
			note("fullfsync-file-ok", 0, strerror(errno));
		close(fd);
	} else {
		note("fullfsync-file-ok", 0, "open failed");
	}

	if (pipe(pipefd) == 0) {
		char detail[128];
		errno = 0;
		int fc_r = fcntl(pipefd[1], F_FULLFSYNC);
		int fc_e = errno;
		errno = 0;
		int fbc_r = fcntl(pipefd[1], F_BARRIERFSYNC);
		int fbc_e = errno;
		snprintf(detail, sizeof(detail),
		         "rc=%d/%d errno=%d/%d, want -1/-1 EBADF/EBADF",
		         fc_r, fbc_r, fc_e, fbc_e);
		note("fullfsync-pipe-matches-fsync",
		     (fc_r == -1 && fc_e == EBADF && fbc_r == -1 && fbc_e == EBADF),
		     detail);
		errno = 0;
		int fs_r = fsync(pipefd[1]);
		int fs_e = errno;
		snprintf(detail, sizeof(detail), "rc=%d errno=%d, want -1 ENOTSUP",
		         fs_r, fs_e);
		note("fsync-pipe-fail", (fs_r == -1 && fs_e == ENOTSUP), detail);
		int sock = socket(AF_UNIX, SOCK_STREAM, 0);
		if (sock >= 0) {
			errno = 0;
			int so_r = fsync(sock);
			int so_e = errno;
			snprintf(detail, sizeof(detail), "rc=%d errno=%d, want -1 ENOTSUP",
			         so_r, so_e);
			note("fsync-socket-enotsup", (so_r == -1 && so_e == ENOTSUP), detail);
			close(sock);
		}
		close(pipefd[0]);
		close(pipefd[1]);
	}

	/* --- extended chmod/fchmod: each field changes independently; NONE/-1 = leave unchanged.
	 * The SPI takes a filesec xsec pointer; pass NULL. KAUTH_UID/GID_NONE is ~0 - 100 = -101. --- */
	typedef int (*chmod_ext_fn)(const char *, uid_t, gid_t, int, void *);
	typedef int (*fchmod_ext_fn)(int, uid_t, gid_t, int, void *);
	const uid_t NONE_ID = (uid_t)-101;
	chmod_ext_fn chmodx = (chmod_ext_fn)dlsym(RTLD_DEFAULT, "__chmod_extended");
	fchmod_ext_fn fchmodx = (fchmod_ext_fn)dlsym(RTLD_DEFAULT, "__fchmod_extended");

	if (chmodx && fchmodx) {
		/* only mode set: NONE owner/group, new mode -> mode changes, return 0 */
		path(target, sizeof(target), "ext-mode");
		touch(target, 0600);
		errno = 0;
		int rc1 = chmodx(target, NONE_ID, NONE_ID, 0644, NULL);
		struct stat e1;
		note("ext-chmod-mode-only",
		     (rc1 == 0 && stat(target, &e1) == 0 && (e1.st_mode & 0777) == 0644),
		     rc1 == 0 ? "mode changed" : strerror(errno));

		/* mode = -1 with own uid/gid: success, mode is kept */
		chmod(target, 0600);
		errno = 0;
		int rc2 = chmodx(target, uid, gid, -1, NULL);
		struct stat e2;
		note("ext-chmod-mode-minus1-keeps",
		     (rc2 == 0 && stat(target, &e2) == 0 && (e2.st_mode & 0777) == 0600),
		     rc2 == 0 ? "mode kept" : strerror(errno));

		/* every field "don't change": NONE ids and mode -1 -> success, nothing applied */
		errno = 0;
		int rc3 = chmodx(target, NONE_ID, NONE_ID, -1, NULL);
		note("ext-chmod-all-none-ok", (rc3 == 0), rc3 == 0 ? "0" : strerror(errno));

		/* fchmod_extended on an open fd: only mode set -> fd's mode changes, return 0 */
		path(other, sizeof(other), "ext-fd");
		touch(other, 0600);
		int efd = open(other, O_RDONLY);
		if (efd >= 0) {
			errno = 0;
			int rf2 = fchmodx(efd, NONE_ID, NONE_ID, 0644, NULL);
			struct stat e3;
			note("ext-fchmod-mode-only",
			     (rf2 == 0 && fstat(efd, &e3) == 0 && (e3.st_mode & 0777) == 0644),
			     rf2 == 0 ? "fd mode changed" : strerror(errno));
			close(efd);
		} else {
			note("ext-fchmod-mode-only", 0, "open failed");
		}
	} else {
		note("ext-chmod-extended-symbols", 0,
		     "dlsym __chmod_extended/__fchmod_extended returned NULL");
	}

	/* guest root has no /bin/sh or /bin/rm: remove each entry by name, then rmdir the dir */
	const char *names[] = {
		"own", "does-not-exist", "fchown-ok", "broken.lnk", "missing-target",
		"mode-target", "mode.lnk", "fsync-file", "ext-mode", "ext-fd"
	};
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		path(other, sizeof(other), names[i]);
		unlink(other);
	}
	rmdir(dir);

	if (failures) {
		printf("PROBE-FAIL file-calls-true-probe failures=%d\n", failures);
		return 1;
	}
	printf("PROBE-OK file-calls-true-probe\n");
	return 0;
}
