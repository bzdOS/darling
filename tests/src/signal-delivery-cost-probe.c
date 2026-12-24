/*
 * signal-delivery-cost-probe: a process signals itself many times and measures what one
 * delivery costs. The delivery path must not print per signal unless tracing is asked for:
 * with the diagnostic output on every delivery the mean is in the order of 150 ms.
 *
 * The limit (50 ms mean) is a third of that figure and far above what the handful of
 * server calls of a quiet delivery takes, so it separates the two without depending on
 * how loaded the machine is. PROBE_LIMIT_US overrides it.
 *
 * After the measurement one SIGFPE is sent to the process itself: a synchronous-class
 * signal must still leave its one "sigexc: fault" line in the log with tracing off.
 */
#include <pthread.h>
#include <signal.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#define DELIVERIES 200
#define DEFAULT_LIMIT_US 50000LL
/* a slow run is cut short and judged on what it delivered */
#define MEASURE_BUDGET_US 40000000LL
#define ONE_DELIVERY_US 5000000LL
#define HANG_SECONDS 90

static volatile sig_atomic_t delivered;
static volatile sig_atomic_t faults;

/* START_HANG_GUARD */
/* A thread, not alarm(): signals are the thing under test. */
static void* hang_guard(void* unused) {
	static const char verdict[] = "PROBE-FAIL timeout signal-delivery-cost hang: no verdict in time\n";

	sleep(HANG_SECONDS);
	write(1, verdict, sizeof(verdict) - 1);
	_exit(3);
	return unused;
}
/* END_HANG_GUARD */

static void count_delivery(int signo) {
	(void)signo;
	++delivered;
}

static void count_fault(int signo) {
	(void)signo;
	++faults;
}

static long long now_us(void) {
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return (long long)tv.tv_sec * 1000000 + tv.tv_usec;
}

/* sends the signal to the calling thread and waits for its handler; 0 when it never ran */
static int send_and_wait(int signo, volatile sig_atomic_t* counter) {
	sig_atomic_t expected = *counter + 1;
	long long deadline;

	if (pthread_kill(pthread_self(), signo) != 0) {
		return 0;
	}
	deadline = now_us() + ONE_DELIVERY_US;
	while (*counter < expected) {
		if (now_us() > deadline) {
			return 0;
		}
		sched_yield();
	}
	return 1;
}

int main(void) {
	const char* limit_text = getenv("PROBE_LIMIT_US");
	long long limit = limit_text ? atoll(limit_text) : DEFAULT_LIMIT_US;
	struct sigaction action;
	pthread_t guard;
	long long start, spent, mean;
	int sent;

	setvbuf(stdout, NULL, _IONBF, 0);
	pthread_create(&guard, NULL, hang_guard, NULL);

	memset(&action, 0, sizeof(action));
	sigemptyset(&action.sa_mask);
	action.sa_handler = count_delivery;
	if (sigaction(SIGUSR1, &action, NULL) != 0) {
		printf("PROBE-FAIL signal-delivery-cost sigaction SIGUSR1\n");
		return 1;
	}

	/* the first delivery pays for one-time setup and is not measured */
	if (!send_and_wait(SIGUSR1, &delivered)) {
		printf("PROBE-FAIL signal-delivery-cost first signal was not delivered\n");
		return 1;
	}

	/* START_MEASURE */
	start = now_us();
	spent = 0;
	for (sent = 0; sent < DELIVERIES && spent < MEASURE_BUDGET_US; ++sent) {
		if (!send_and_wait(SIGUSR1, &delivered)) {
			printf("PROBE-FAIL signal-delivery-cost signal %d of %d was not delivered\n", sent + 1, DELIVERIES);
			return 1;
		}
		spent = now_us() - start;
	}
	mean = spent / sent;
	/* END_MEASURE */
	printf("signal-delivery-cost: deliveries=%d total_us=%lld mean_us=%lld limit_us=%lld\n",
		sent, spent, mean, limit);

	action.sa_handler = count_fault;
	if (sigaction(SIGFPE, &action, NULL) != 0 || !send_and_wait(SIGFPE, &faults)) {
		printf("PROBE-FAIL signal-delivery-cost SIGFPE was not delivered\n");
		return 1;
	}

	if (mean >= limit) {
		printf("PROBE-FAIL signal-delivery-cost mean_us=%lld is not below limit_us=%lld\n", mean, limit);
		return 1;
	}
	printf("PROBE-OK signal-delivery-cost mean_us=%lld limit_us=%lld deliveries=%d\n", mean, limit, sent);
	return 0;
}
