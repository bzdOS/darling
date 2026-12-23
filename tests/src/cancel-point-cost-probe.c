/* cancel-point-cost-probe: a cancelable system call of a process with a second thread costs no more than the same call
 * made while the process had one thread, as long as nothing has been marked for cancellation; the cost after
 * a mark is printed only. A cancellation is not lost when it is the first of its process: neither one that comes
 * before the target's first cancelable call nor one that comes while the target sits in such a call. The two costs are
 * compared with each other, so that neither the machine nor its load decides the verdict. Prints CPC lines and one
 * PROBE-OK / PROBE-FAIL line. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#define BATCHES 20
#define CALLS   200
/* a server round trip per call costs many times the call itself */
#define FACTOR  4.0
#define SLACK_US 3.0

static int release[2];
static int entered, gate, passed;

/* canceled before its first cancelable call */
static void *early(void *arg)
{
	(void)arg;
	while (!__atomic_load_n(&gate, __ATOMIC_ACQUIRE))
		sched_yield();
	fcntl(release[0], F_GETFD);
	pthread_testcancel();
	__atomic_store_n(&passed, 1, __ATOMIC_RELEASE);
	return NULL;
}

/* canceled while it sits in read(); ends in the call or at the check behind it */
static void *blocked(void *arg)
{
	char c;
	(void)arg;
	__atomic_store_n(&entered, 1, __ATOMIC_RELEASE);
	read(release[0], &c, 1);
	pthread_testcancel();
	__atomic_store_n(&passed, 1, __ATOMIC_RELEASE);
	return NULL;
}

static void *sleeper(void *arg)
{
	char c;
	(void)arg;
	read(release[0], &c, 1);
	return NULL;
}

/* The first cancellation of a process, in a process of its own: 0 when the thread ended canceled and never got past its
 * check, otherwise the step that failed. */
static int first_cancel(int while_blocked)
{
	pid_t pid = fork();
	if (pid == 0) {
		pthread_t t;
		void *value = NULL;

		alarm(30);
		if (pipe(release) != 0 || pthread_create(&t, NULL, while_blocked ? blocked : early, NULL) != 0)
			_exit(2);
		if (while_blocked) {
			while (!__atomic_load_n(&entered, __ATOMIC_ACQUIRE))
				sched_yield();
			usleep(200000);
		}
		if (pthread_cancel(t) != 0)
			_exit(3);
		if (while_blocked) {
			usleep(200000);
			write(release[1], "x", 1);
		} else {
			__atomic_store_n(&gate, 1, __ATOMIC_RELEASE);
		}
		if (pthread_join(t, &value) != 0)
			_exit(4);
		if (value != PTHREAD_CANCELED)
			_exit(5);
		_exit(__atomic_load_n(&passed, __ATOMIC_ACQUIRE) ? 6 : 0);
	}

	int status = 0;
	if (pid < 0 || waitpid(pid, &status, 0) != pid)
		return -1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static double now_us(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec * 1e6 + tv.tv_usec;
}

/* mean cost of one fcntl in the cheapest batch, or -1 when a call failed */
static double measure(void)
{
	double best = -1;
	for (int b = 0; b < BATCHES; b++) {
		double start = now_us();
		for (int i = 0; i < CALLS; i++) {
			if (fcntl(release[0], F_GETFD) < 0)
				return -1;
		}
		double mean = (now_us() - start) / CALLS;
		if (best < 0 || mean < best)
			best = mean;
	}
	return best;
}

int main(void)
{
	pthread_t t;

	if (pipe(release) != 0) {
		printf("PROBE-FAIL cancel-point-cost pipe errno=%d\n", errno);
		return 1;
	}
	double alone = measure();

	/* forked while this process has one thread and has marked none */
	int before_call = first_cancel(0);
	int in_call = first_cancel(1);
	printf("CPC first cancel before_call=%d in_call=%d\n", before_call, in_call);

	if (pthread_create(&t, NULL, sleeper, NULL) != 0) {
		printf("PROBE-FAIL cancel-point-cost pthread_create\n");
		return 1;
	}
	double threaded = measure();

	int cancel = pthread_cancel(t);
	double marked = measure();
	printf("CPC us_per_call alone=%.2f threaded=%.2f marked=%.2f pthread_cancel=%d\n", alone, threaded, marked, cancel);

	write(release[1], "x", 1);
	pthread_join(t, NULL);

	double limit = alone * FACTOR + SLACK_US;
	if (alone < 0 || threaded < 0 || marked < 0) {
		printf("PROBE-FAIL cancel-point-cost a cancelable call failed\n");
		return 1;
	}
	if (before_call != 0 || in_call != 0) {
		printf("PROBE-FAIL cancel-point-cost lost cancel before_call=%d in_call=%d\n", before_call, in_call);
		return 1;
	}
	if (threaded > limit) {
		printf("PROBE-FAIL cancel-point-cost %.2f us per call with a second thread, %.2f alone\n", threaded, alone);
		return 1;
	}
	printf("PROBE-OK cancel-point-cost alone=%.2f threaded=%.2f marked=%.2f\n", alone, threaded, marked);
	return 0;
}
