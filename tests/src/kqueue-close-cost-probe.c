/* kqueue-close-cost-probe.c - closing a file costs about the same whether or not the process has a kqueue.
 *
 * START_AI_HEADER
 * MODULE: tests/src/kqueue-close-cost-probe.c
 * PURPOSE: XNU drops the knotes of a closed descriptor through that descriptor alone. Here close() tells the kqueue
 *   library, which looks at the kqueues of the process: the cost may follow how many there are, not how many
 *   descriptors the process is allowed to open.
 *   file: the median close() of a file with one kqueue open, against the median before the first kqueue.
 *   queue: the median close() of an idle kqueue, against the same.
 *   The limits are far above the cost of the work itself and far below a walk over the descriptor limit; medians, so
 *   that a busy machine does not decide.
 * INTERFACE: no arguments. One line per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK kqueue-close-cost: all checks
 *   PROBE-FAIL kqueue-close-cost: <n> checks failed
 * END_AI_HEADER
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#define ROUNDS 201

static int failed;

static long long now_us(void)
{
	struct timeval t;
	gettimeofday(&t, 0);
	return t.tv_sec * 1000000LL + t.tv_usec;
}

static int by_value(const void *a, const void *b)
{
	long long x = *(const long long *)a, y = *(const long long *)b;
	return x < y ? -1 : x > y;
}

static int new_file(void) { return dup(1); }

/* The median time of close() over descriptors which `open_one` makes */
static long long median_close(const char *what, int (*open_one)(void))
{
	static long long took[ROUNDS];
	for (int i = 0; i < ROUNDS; i++) {
		int fd = open_one();
		if (fd < 0) {
			printf("PROBE-FAIL kqueue-close-cost: no descriptor for %s: %s\n", what, strerror(errno));
			exit(3);
		}
		long long start = now_us();
		int gone = close(fd);
		took[i] = now_us() - start;
		if (gone != 0) {
			printf("PROBE-FAIL kqueue-close-cost: close of %s: %s\n", what, strerror(errno));
			exit(3);
		}
	}
	qsort(took, ROUNDS, sizeof *took, by_value);
	return took[ROUNDS / 2];
}

static void check(const char *what, long long median, long long limit)
{
	int ok = median <= limit;
	failed += !ok;
	printf("%s %s: median close %lld us, limit %lld us\n", ok ? "ok" : "FAILED", what, median, limit);
	fflush(stdout);
}

int main(void)
{
	struct rlimit files;
	getrlimit(RLIMIT_NOFILE, &files);

	long long before = median_close("a file before the first kqueue", new_file);
	printf("before the first kqueue: median close %lld us, descriptor limit %llu\n", before,
		(unsigned long long)files.rlim_max);

	int held = kqueue();
	if (held < 0) {
		printf("PROBE-FAIL kqueue-close-cost: kqueue: %s\n", strerror(errno));
		return 3;
	}
	check("file", median_close("a file", new_file), 10 * before + 50);
	check("queue", median_close("a kqueue", kqueue), 20 * before + 100);
	close(held);

	if (failed) {
		printf("PROBE-FAIL kqueue-close-cost: %d checks failed\n", failed);
		return 3;
	}
	puts("PROBE-OK kqueue-close-cost: all checks");
	return 0;
}
