/* cancel-points-probe.c - waitid, fsync and fdatasync are cancellation points; waitid$NOCANCEL and fsync$NOCANCEL
 * are not. A thread waits for its cancel in pthread_mutex_lock, which is no cancellation point: the cancel is then
 * pending when the call under test starts, and nothing before that call can take it.
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define JOIN_SECONDS 5
#define RETURNED ((void*)0xc01)
#define REFUSED ((void*)0xc02)

extern int waitid_nocancel(idtype_t, id_t, siginfo_t*, int) __asm("_waitid$NOCANCEL");
extern int fsync_nocancel(int) __asm("_fsync$NOCANCEL");
extern int fdatasync(int);

enum call { WAITID, WAITID_NOCANCEL, FSYNC, FSYNC_NOCANCEL, FDATASYNC };

static int checks, failed;

static void check(const char* name, int good, const char* detail, long value) {
	checks++;
	if (!good)
		failed++;
	printf("CANCEL-POINT %s %s %s=%ld\n", good ? "ok" : "FAIL", name, detail, value);
}

struct work {
	pthread_mutex_t gate, lock;
	pthread_cond_t over;
	enum call call;
	pid_t child;
	int fd, entered, joined;
	pthread_t thread;
	void* result;
};

static void* worker(void* argument) {
	struct work* w = argument;
	siginfo_t info;
	int status;

	pthread_mutex_lock(&w->gate);
	pthread_mutex_unlock(&w->gate);
	w->entered = 1;
	switch (w->call) {
	case WAITID: status = waitid(P_PID, (id_t)w->child, &info, WEXITED); break;
	case WAITID_NOCANCEL: status = waitid_nocancel(P_PID, (id_t)w->child, &info, WEXITED); break;
	case FSYNC: status = fsync(w->fd); break;
	case FSYNC_NOCANCEL: status = fsync_nocancel(w->fd); break;
	default: status = fdatasync(w->fd); break;
	}
	return status == 0 ? RETURNED : REFUSED;
}

static void* joiner(void* argument) {
	struct work* w = argument;
	void* result = NULL;

	pthread_join(w->thread, &result);
	pthread_mutex_lock(&w->lock);
	w->result = result;
	w->joined = 1;
	pthread_cond_signal(&w->over);
	pthread_mutex_unlock(&w->lock);
	return NULL;
}

/* 1 when the thread ended within JOIN_SECONDS; a thread that stays keeps its struct work */
static int ended(struct work* w) {
	struct timespec until;
	pthread_t helper;
	int joined;

	if (pthread_create(&helper, NULL, joiner, w) != 0)
		return 0;
	pthread_detach(helper);
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += JOIN_SECONDS;
	pthread_mutex_lock(&w->lock);
	while (!w->joined && pthread_cond_timedwait(&w->over, &w->lock, &until) != ETIMEDOUT)
		;
	joined = w->joined;
	pthread_mutex_unlock(&w->lock);
	return joined;
}

/* `asleep`: the thread is let into the call first and the cancel comes to the call that waits */
static void run(const char* name, enum call call, int asleep, void* wanted) {
	struct work* w = calloc(1, sizeof(*w));
	char path[] = "/tmp/cancel-points.XXXXXX";
	int hold[2] = { -1, -1 }, waits = call == WAITID || call == WAITID_NOCANCEL;
	char byte;

	pthread_mutex_init(&w->gate, NULL);
	pthread_mutex_init(&w->lock, NULL);
	pthread_cond_init(&w->over, NULL);
	w->call = call;
	w->fd = -1;
	if (waits) {
		if (pipe(hold) != 0 || (w->child = fork()) < 0) {
			check(name, 0, "child-errno", errno);
			return;
		}
		if (w->child == 0) {
			close(hold[1]);
			_exit(read(hold[0], &byte, 1) < 0);
		}
	} else {
		w->fd = mkstemp(path);
		unlink(path);
		if (w->fd < 0 || write(w->fd, "x", 1) != 1) {
			check(name, 0, "file-errno", errno);
			return;
		}
	}

	pthread_mutex_lock(&w->gate);
	if (pthread_create(&w->thread, NULL, worker, w) != 0) {
		check(name, 0, "thread-errno", errno);
		return;
	}
	if (asleep) {
		/* the child stays alive, so the call cannot end by itself: too short a sleep changes what is measured
		 * (a pending cancel in place of a cancel of a wait) and not the verdict */
		pthread_mutex_unlock(&w->gate);
		usleep(200000);
		pthread_cancel(w->thread);
	} else {
		pthread_cancel(w->thread);
		pthread_mutex_unlock(&w->gate);
	}
	if (call == WAITID_NOCANCEL) {
		usleep(200000);
		close(hold[1]);
		hold[1] = -1;
	}

	if (!ended(w))
		check(name, 0, "joined", 0);
	else
		check(name, w->entered && w->result == wanted, "result", (long)w->result);
	if (waits) {
		if (hold[1] >= 0)
			close(hold[1]);
		close(hold[0]);
		waitpid(w->child, NULL, 0);
	} else {
		close(w->fd);
	}
}

int main(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	run("waitid-pending", WAITID, 0, PTHREAD_CANCELED);
	run("waitid-asleep", WAITID, 1, PTHREAD_CANCELED);
	run("waitid-nocancel-pending", WAITID_NOCANCEL, 0, RETURNED);
	run("waitid-nocancel-asleep", WAITID_NOCANCEL, 1, RETURNED);
	run("fsync-pending", FSYNC, 0, PTHREAD_CANCELED);
	run("fsync-nocancel-pending", FSYNC_NOCANCEL, 0, RETURNED);
	run("fdatasync-pending", FDATASYNC, 0, PTHREAD_CANCELED);
	printf("%s bad=%d checks=%d\n", failed ? "PROBE-FAIL" : "PROBE-OK", failed, checks);
	return failed != 0;
}
