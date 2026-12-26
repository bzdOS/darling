/* kqueue-stat-probe.c - fstat on a kqueue answers as XNU's kqueue_stat does: S_IFIFO,
 * st_size = pending events and st_blksize = the size of a kevent. Only libSystem is used.
 *
 * START_AI_HEADER
 * MODULE: tests/src/kqueue-stat-probe.c
 * PURPOSE: fstat on a kqueue succeeds with a cleared stat, S_IFIFO, st_size = pending events
 *   and st_blksize = the size of a kevent, while regular files, pipes and sockets stay unchanged.
 *   empty: fstat, fstat64, fstat$INODE64 on an empty queue; fstatat with an empty
 *     path answers as XNU (ENOTSUP for AT_FDONLY, ENOENT for flags 0, EINVAL for
 *     unknown flags).
 *   blksize: 32 before any kevent or after legacy kevent, 48 after kevent64,
 *     72 after kevent_qos.
 *   ready: st_size is the number of events waiting, not the last copyout count.
 *   closed: fstat on a closed descriptor reports EBADF; concurrent fstat and
 *     close keeps the queue table consistent.
 *   unchanged: a regular file, a pipe and a socket keep their original stat.
 * INTERFACE: no arguments. One line per case with errno, mode, size and blksize, then
 *   PROBE-OK kqueue-stat-probe checks=<n> failed=0 or PROBE-FAIL kqueue-stat-probe ..., exit 0 or 1.
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

extern int fstat$INODE64(int, struct stat*) __asm("_fstat$INODE64");
extern int kevent_qos(int kq, const void *changelist, int nchanges,
    void *eventlist, int nevents, void *data_out, size_t *data_available,
    unsigned int flags);

/* START_RACE_STATE */
static int race_fd;
static int race_bad_errno;

static void* race_fstat(void* arg)
{
	struct stat st;
	int i;

	(void)arg;
	for (i = 0; i < 2000; i++) {
		errno = 0;
		if (fstat(race_fd, &st) < 0 && errno != EBADF)
			race_bad_errno = errno;
	}
	return NULL;
}
/* END_RACE_STATE */

/* START_PROBE_REPORT */
static int checks, failed;

static void report(const char* name, int rv, int err, mode_t mode, off_t size, long blksize)
{
	printf("KQUEUE-STAT %s errno=%d mode=%o size=%lld blksize=%ld\n",
	    name, err, rv == 0 ? (unsigned)(mode & 0177777) : 0U,
	    rv == 0 ? (long long)size : -1LL,
	    rv == 0 ? blksize : -1L);
}
/* END_PROBE_REPORT */


static void check(const char* name, int ok)
{
	checks++;
	if (!ok) {
		failed++;
		printf("PROBE-FAIL kqueue-stat-probe %s\n", name);
	}
}

static void check_kqueue(const char* name, int rv, int err, mode_t mode, off_t size, long blksize)
{
	report(name, rv, err, mode, size, blksize);
	check(name, rv == 0 && err == 0 && S_ISFIFO(mode) &&
	    size >= 0 && blksize >= (long)sizeof(struct kevent));
}

int main(void)
{
	struct stat st;
	struct stat64 st64;
	struct kevent change;
	struct kevent64_s events[2];
	struct timespec zero = { 0, 0 };
	pthread_t thread;
	char path[] = "/tmp/kqueue-stat-probe.XXXXXX";
	char path_buf[64] = { 0 };
	int kq, pfd[2], pfd2[2], sv[2], fd, rv, err;

	kq = kqueue();
	if (kq < 0) {
		printf("PROBE-FAIL kqueue-stat-probe kqueue errno=%d\n", errno);
		return 1;
	}

/* START_EMPTY_CASES */
	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(kq, &st);
	err = errno;
	check_kqueue("empty-fstat", rv, err, st.st_mode, st.st_size, st.st_blksize);
	if (rv == 0) {
		check("empty-fstat-size", st.st_size == 0);
		check("empty-blksize-32", st.st_blksize == 32);
	}

	memset(&st64, 0, sizeof(st64));
	errno = 0;
	rv = fstat64(kq, &st64);
	err = errno;
	check_kqueue("empty-fstat64", rv, err, st64.st_mode, st64.st_size, st64.st_blksize);
	if (rv == 0)
		check("empty-fstat64-size", st64.st_size == 0);

	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat$INODE64(kq, &st);
	err = errno;
	check_kqueue("empty-fstat-inode64", rv, err, st.st_mode, st.st_size, st.st_blksize);
	if (rv == 0)
		check("empty-fstat-inode64-size", st.st_size == 0);

	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstatat(kq, "", &st, AT_FDONLY);
	err = errno;
	report("empty-fstatat-fdonly", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("empty-fstatat-fdonly", rv == -1 && err == ENOTSUP);
	check("empty-fstatat-fdonly-size", rv == -1 && st.st_size == 0);

	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstatat(kq, "", &st, 0);
	err = errno;
	report("empty-fstatat-zero", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("empty-fstatat-zero", rv == -1 && err == ENOENT);

	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstatat(kq, "", &st, 0x40000000);
	err = errno;
	report("empty-fstatat-invalid-flag", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("empty-fstatat-invalid-flag", rv == -1 && err == EINVAL);
/* END_EMPTY_CASES */


/* START_READY_CASE */
	if (pipe(pfd) < 0) {
		printf("PROBE-FAIL kqueue-stat-probe pipe errno=%d\n", errno);
		return 1;
	}
	EV_SET(&change, pfd[0], EVFILT_READ, EV_ADD, 0, 0, NULL);
	if (kevent(kq, &change, 1, NULL, 0, NULL) < 0) {
		printf("PROBE-FAIL kqueue-stat-probe kevent errno=%d\n", errno);
		return 1;
	}
	if (write(pfd[1], "x", 1) != 1) {
		printf("PROBE-FAIL kqueue-stat-probe write errno=%d\n", errno);
		return 1;
	}

	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(kq, &st);
	err = errno;
	check_kqueue("ready-fstat", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("ready-fstat-size", rv == 0 && st.st_size >= 1);
	check("ready-blksize-32", rv == 0 && st.st_blksize == 32);

	if (pipe(pfd2) < 0) {
		printf("PROBE-FAIL kqueue-stat-probe pipe2 errno=%d\n", errno);
		return 1;
	}
	EV_SET(&change, pfd2[0], EVFILT_READ, EV_ADD, 0, 0, NULL);
	if (kevent(kq, &change, 1, NULL, 0, NULL) < 0 || write(pfd2[1], "y", 1) != 1) {
		printf("PROBE-FAIL kqueue-stat-probe ready2 errno=%d\n", errno);
		return 1;
	}
	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(kq, &st);
	err = errno;
	check_kqueue("pending-two-events", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("pending-two-events-size", rv == 0 && st.st_size == 2);

	errno = 0;
	if (kevent(kq, NULL, 0, events, 2, &zero) != 2 || write(pfd2[1], "z", 1) != 1) {
		printf("PROBE-FAIL kqueue-stat-probe drain errno=%d\n", errno);
		return 1;
	}
	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(kq, &st);
	err = errno;
	check_kqueue("after-copyout-one-pending", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("after-copyout-one-pending-size", rv == 0 && st.st_size == 1);

	errno = 0;
	rv = kevent64(kq, NULL, 0, NULL, 0, 0, &zero);
	check("kevent64-call", rv == 0 && errno == 0);
	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(kq, &st);
	err = errno;
	check_kqueue("kevent64-blksize", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("kevent64-blksize-48", rv == 0 && st.st_blksize == 48);

	errno = 0;
	rv = kevent_qos(kq, NULL, 0, NULL, 0, NULL, NULL, 0);
	check("kevent-qos-call", rv == 0 && errno == 0);
	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(kq, &st);
	err = errno;
	check_kqueue("kevent-qos-blksize", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("kevent-qos-blksize-72", rv == 0 && st.st_blksize == 72);

	errno = 0;
	rv = fcntl(kq, F_GETPATH, path_buf);
	printf("KQUEUE-STAT fgetpath errno=%d path=%s\n", errno, rv == 0 ? path_buf : "-");
/* END_READY_CASE */

/* START_RACE_CASE */
	race_fd = kq;
	if (pthread_create(&thread, NULL, race_fstat, NULL) != 0) {
		printf("PROBE-FAIL kqueue-stat-probe pthread errno=%d\n", errno);
		return 1;
	}
	for (rv = 0; rv < 200; rv++) {
		int churn = kqueue();
		if (churn >= 0)
			close(churn);
	}
	close(kq);
	pthread_join(thread, NULL);
	check("delref-close-race", race_bad_errno == 0);
/* END_RACE_CASE */


/* START_CLOSED_CASE */
	close(pfd[0]);
	close(pfd[1]);
	close(pfd2[0]);
	close(pfd2[1]);

	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(kq, &st);
	err = errno;
	report("closed-fstat", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("closed-fstat", rv == -1 && err == EBADF);
/* END_CLOSED_CASE */


/* START_UNCHANGED_CASES */
	fd = mkstemp(path);
	if (fd < 0) {
		printf("PROBE-FAIL kqueue-stat-probe mkstemp errno=%d\n", errno);
		return 1;
	}
	unlink(path);
	if (write(fd, "hello", 5) != 5) {
		printf("PROBE-FAIL kqueue-stat-probe write-file errno=%d\n", errno);
		return 1;
	}
	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(fd, &st);
	err = errno;
	report("regular-file", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("regular-file", rv == 0 && err == 0 && S_ISREG(st.st_mode) && st.st_size == 5);
	close(fd);

	if (pipe(pfd) < 0) {
		printf("PROBE-FAIL kqueue-stat-probe pipe errno=%d\n", errno);
		return 1;
	}
	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(pfd[0], &st);
	err = errno;
	report("pipe", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("pipe", rv == 0 && err == 0 && S_ISFIFO(st.st_mode) && st.st_size == 0);
	close(pfd[0]);
	close(pfd[1]);

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
		printf("PROBE-FAIL kqueue-stat-probe socketpair errno=%d\n", errno);
		return 1;
	}
	memset(&st, 0, sizeof(st));
	errno = 0;
	rv = fstat(sv[0], &st);
	err = errno;
	report("socket", rv, err, st.st_mode, st.st_size, st.st_blksize);
	check("socket", rv == 0 && err == 0 && S_ISSOCK(st.st_mode));
/* END_UNCHANGED_CASES */

	close(sv[0]);
	close(sv[1]);

	if (failed)
		printf("PROBE-FAIL kqueue-stat-probe checks=%d failed=%d\n", checks, failed);
	else
		printf("PROBE-OK kqueue-stat-probe checks=%d failed=0\n", checks);
	return failed != 0;
}
