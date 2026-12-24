/* fork-wait-probe.c - when fork() returns in the parent, darlingserver already knows the child,
 * and fork() does not block when the child dies.
 *
 * The check: the child blocks on a pipe, the parent asks for its task by pid right after fork().
 * The server knows a process only after the child's check-in, so a lookup that fails at once and
 * succeeds a moment later means fork() returned early.
 *
 *   plain    rounds of fork
 *   threads  new threads are created and joined before every fork
 *   vfork    a few vfork() calls, then the same check on fork
 *   signals  another thread keeps one SIGUSR1 in flight at the forking thread while it forks
 *   spawn-missing  posix_spawn of a missing program under the same signals must report an error
 *            (early = success was returned before the child's exec failed)
 *   parallel several threads fork at once
 *   spawn    posix_spawn keeps returning
 *   quick    the child exits at once, the parent must go on
 *   death    (only with FORK_WAIT_EARLY_DEATH=1, runs last) the child aborts inside fork before
 *            its check-in: it cannot open its server socket under a lowered descriptor limit
 *
 * Output: FWAIT-T lines per phase, then  PROBE-OK fork-wait-probe ...  or  PROBE-FAIL ...
 * A failed quick round also prints one FWAIT-F line with the part of it that failed.  */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach/mach_traps.h>

extern char **environ;

#define ROUNDS 40
#define THREADS_PER_ROUND 4
#define PARALLEL 4
/* a phase under signals is as slow as the guest's signal delivery: it stops at the time limit,
 * and fewer rounds than the minimum say nothing, so they count as broken */
#define STORM_MS 30000
#define STORM_MIN_ROUNDS 10

static const char *volatile phase = "start";
static volatile int phase_round;
static int bad_total;
static volatile sig_atomic_t signals_seen;

/* START_HANG_GUARD */
static void on_hang(int sig)
{
	const char *p = phase;
	(void)sig;
	write(1, "PROBE-FAIL timeout fork-wait-probe hang phase=", 46);
	write(1, p, strlen(p));
	char num[8] = " r=000\n";
	int r = phase_round;
	num[3] = '0' + r / 100 % 10; num[4] = '0' + r / 10 % 10; num[5] = '0' + r % 10;
	write(1, num, 7);
	_exit(3);
}
/* END_HANG_GUARD */

static long now_ms(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec * 1000L + tv.tv_usec / 1000;
}

static int known(pid_t pid)
{
	mach_port_t task = MACH_PORT_NULL;
	if (task_for_pid(mach_task_self(), pid, &task) != KERN_SUCCESS)
		return 0;
	mach_port_deallocate(mach_task_self(), task);
	return 1;
}

static void read_byte(int fd)
{
	char c;
	while (read(fd, &c, 1) < 0 && errno == EINTR)
		;
}

static int reap(pid_t pid, int *status)
{
	pid_t r;
	while ((r = waitpid(pid, status, 0)) < 0 && errno == EINTR)
		;
	return r == pid;
}

/* START_STORM: SIGUSR1 aimed at one thread while `storm_on` is set.
 * The next signal goes out only after the last one was handled: signals sent faster than
 * the guest handles them would keep the target in its handler, and it would never fork */
static volatile int storm_on, storm_quit;
static volatile unsigned storm_ticks;
static volatile sig_atomic_t storm_sent;
static pthread_t storm_target;

static void on_usr1(int sig) { (void)sig; signals_seen++; }

static void *storm(void *arg)
{
	(void)arg;
	while (!storm_quit) {
		if (storm_on && signals_seen == storm_sent) {
			storm_sent++;
			if (pthread_kill(storm_target, SIGUSR1) != 0)
				storm_sent--;
		}
		__sync_add_and_fetch(&storm_ticks, 1);
		usleep(200);
	}
	return NULL;
}
/* END_STORM */

struct tally { int rounds, early, never, broken; };

/* START_ONE_FORK: fork, look the child up at once, then let it go */
static void one_fork(struct tally *t, int stormed)
{
	int hold[2], status = 0;
	char c = 0;

	t->rounds++;
	if (pipe(hold) != 0) { t->broken++; return; }
	if (stormed) storm_on = 1;
	pid_t pid = fork();
	if (pid == 0) {
		close(hold[1]);
		read_byte(hold[0]);
		_exit(0);
	}
	if (stormed) {
		/* no signal may land in the lookup below: two ticks pass only after
		 * an iteration that started with the storm off, and the last signal
		 * sent has been handled */
		storm_on = 0;
		__sync_synchronize();
		unsigned seen = storm_ticks;
		while (storm_ticks - seen < 2 || signals_seen != storm_sent)
			;
	}
	close(hold[0]);
	if (pid < 0) {
		t->broken++;
		close(hold[1]);
		return;
	}
	if (!known(pid)) {
		int i, tries = t->never < 2 ? 400 : 4; /* a broken lookup must not eat the run */
		for (i = 0; i < tries && !known(pid); i++)
			usleep(5000);
		if (i < tries) t->early++;
		else t->never++;
	}
	while (write(hold[1], &c, 1) < 0 && errno == EINTR)
		;
	close(hold[1]);
	if (!reap(pid, &status) || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
		t->broken++;
}
/* END_ONE_FORK */

static void report(const char *name, const struct tally *t)
{
	int bad = t->early + t->never + t->broken;
	printf("FWAIT-T %s rounds=%d early=%d never=%d broken=%d%s\n", name, t->rounds, t->early, t->never, t->broken,
	       bad ? " BAD" : "");
	bad_total += bad;
}

static void *noop_thread(void *arg) { return arg; }

static void *parallel_forks(void *arg)
{
	struct tally *t = arg;
	for (int i = 0; i < ROUNDS / 2; i++)
		one_fork(t, 0);
	return NULL;
}

/* START_EARLY_DEATH */
static void on_alarm_noop(int sig) { (void)sig; }

static void early_death(void)
{
	struct rlimit saved, low, nocore = { 0, 0 };
	int status = 0;

	phase = "death";
	if (getrlimit(RLIMIT_NOFILE, &saved) != 0) {
		printf("FWAIT-T death skipped: getrlimit errno=%d\n", errno);
		return;
	}
	low = saved;
	low.rlim_cur = 64;
	setrlimit(RLIMIT_CORE, &nocore);
	/* the aborting child must die by default action, not run a guest handler */
	signal(SIGABRT, SIG_DFL);
	signal(SIGALRM, on_alarm_noop);
	if (setrlimit(RLIMIT_NOFILE, &low) != 0) {
		printf("FWAIT-T death skipped: setrlimit errno=%d\n", errno);
		return;
	}
	/* if only a signal can release the parent, this one does and the time shows it */
	alarm(8);
	long t0 = now_ms();
	pid_t pid = fork();
	long waited = now_ms() - t0;
	if (pid == 0)
		_exit(0); /* reached only if the limit did not stop the child */
	alarm(0);
	setrlimit(RLIMIT_NOFILE, &saved);
	signal(SIGALRM, on_hang);
	alarm(60);
	if (pid < 0) {
		printf("FWAIT-T death skipped: fork errno=%d\n", errno);
		return;
	}
	reap(pid, &status);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
		printf("FWAIT-T death skipped: the child survived the limit\n");
		return;
	}
	printf("FWAIT-T death fork_ms=%ld child_status=0x%x %s\n", waited, status,
	       waited < 3000 ? "ok" : "BAD parent-stuck-until-signal");
	if (waited >= 3000)
		bad_total++;
}
/* END_EARLY_DEATH */

int main(void)
{
	struct sigaction sa;
	pthread_t stormer, thr[PARALLEL];
	int status, i, j;

	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGALRM, on_hang);
	alarm(120);

	struct tally plain = {0};
	phase = "plain";
	for (i = 0; i < ROUNDS; i++)
		one_fork(&plain, 0);
	report("plain", &plain);

	struct tally threads = {0};
	phase = "threads";
	for (i = 0; i < ROUNDS; i++) {
		for (j = 0; j < THREADS_PER_ROUND; j++) {
			if (pthread_create(&thr[0], NULL, noop_thread, NULL) == 0)
				pthread_join(thr[0], NULL);
			else
				threads.broken++;
		}
		one_fork(&threads, 0);
	}
	report("threads", &threads);

	struct tally vforked = {0};
	phase = "vfork";
	for (i = 0; i < ROUNDS / 4; i++) {
		for (j = 0; j < 3; j++) {
			pid_t pid = vfork();
			if (pid == 0)
				_exit(0);
			if (pid < 0 || !reap(pid, &status))
				vforked.broken++;
		}
		one_fork(&vforked, 0);
	}
	report("vfork", &vforked);

	struct tally stormy = {0};
	phase = "signals";
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_usr1;
	sa.sa_flags = SA_RESTART;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGUSR1, &sa, NULL);
	storm_target = pthread_self();
	if (pthread_create(&stormer, NULL, storm, NULL) == 0) {
		long until = now_ms() + STORM_MS;
		for (i = 0; i < ROUNDS * 3 && now_ms() < until; i++) {
			phase_round = i;
			one_fork(&stormy, 1);
		}
		if (stormy.rounds < STORM_MIN_ROUNDS)
			stormy.broken++;
	} else {
		stormy.broken++;
	}
	report("signals", &stormy);
	printf("FWAIT-T signals delivered=%d\n", (int)signals_seen);

	/* posix_spawn waits for the child's exec on a pipe; without SA_RESTART
	 * the same signals interrupt that read */
	struct tally missing = {0};
	char *gone[] = { "/nonexistent-fork-wait", NULL };
	pid_t gone_pid = 0;
	phase = "spawn-missing";
	if (posix_spawn(&gone_pid, gone[0], NULL, NULL, gone, environ) == 0)
		missing.broken++; /* no error even undisturbed: the check says nothing */
	sa.sa_flags = 0;
	sigaction(SIGUSR1, &sa, NULL);
	long missing_until = now_ms() + STORM_MS;
	for (i = 0; i < ROUNDS && !missing.broken && now_ms() < missing_until; i++) {
		phase_round = i;
		missing.rounds++;
		storm_on = 1;
		int rc = posix_spawn(&gone_pid, gone[0], NULL, NULL, gone, environ);
		storm_on = 0;
		if (rc == 0)
			missing.early++;
	}
	if (missing.rounds < STORM_MIN_ROUNDS)
		missing.broken++;
	storm_quit = 1;
	if (stormy.rounds)
		pthread_join(stormer, NULL);
	while (waitpid(-1, &status, WNOHANG) > 0)
		;
	report("spawn-missing", &missing);

	struct tally each[PARALLEL], parallel = {0};
	phase = "parallel";
	memset(each, 0, sizeof(each));
	for (i = 0; i < PARALLEL; i++)
		if (pthread_create(&thr[i], NULL, parallel_forks, &each[i]) != 0) {
			parallel.broken++;
			thr[i] = NULL;
		}
	for (i = 0; i < PARALLEL; i++) {
		if (thr[i] != NULL)
			pthread_join(thr[i], NULL);
		parallel.rounds += each[i].rounds;
		parallel.early += each[i].early;
		parallel.never += each[i].never;
		parallel.broken += each[i].broken;
	}
	report("parallel", &parallel);

	struct tally spawned = {0};
	phase = "spawn";
	for (i = 0; i < 5; i++) {
		char *argv[] = { "/usr/bin/true", NULL };
		pid_t pid = 0;
		spawned.rounds++;
		status = -1;
		if (posix_spawn(&pid, argv[0], NULL, NULL, argv, environ) != 0 || !reap(pid, &status) ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			spawned.broken++;
	}
	report("spawn", &spawned);

	struct tally quick = {0};
	phase = "quick";
	/* START_QUICK: a round fails for one of four reasons, and the line says which and what was seen */
	for (i = 0; i < ROUNDS; i++) {
		quick.rounds++;
		phase_round = i;
		long t0 = now_ms();
		pid_t pid = fork();
		if (pid == 0)
			_exit(7);
		int err = pid < 0 ? errno : 0;
		long forked = now_ms() - t0;
		pid_t waited = 0;
		int interrupted = 0;
		status = 0;
		if (pid >= 0) {
			while ((waited = waitpid(pid, &status, 0)) < 0 && errno == EINTR)
				interrupted++;
			if (waited != pid)
				err = errno;
		}
		long ms = now_ms() - t0;
		const char *why = pid < 0 ? "fork" : waited != pid ? "waitpid" :
			!WIFEXITED(status) || WEXITSTATUS(status) != 7 ? "status" : ms > 3000 ? "slow" : NULL;
		if (why != NULL) {
			quick.broken++;
			/* after the verdict: is there still a process or a zombie under this pid, and does a status turn up later */
			int gone = pid > 0 && kill(pid, 0) != 0 ? errno : 0;
			int later = 0;
			pid_t again = 0;
			if (pid > 0) {
				usleep(200000);
				again = waitpid(pid, &later, WNOHANG);
			}
			printf("FWAIT-F quick round=%d why=%s pid=%d waitpid=%d errno=%d status=0x%x fork_ms=%ld ms=%ld "
			       "eintr=%d kill0=%d again=%d/0x%x\n", i, why, (int)pid, (int)waited, err, status, forked, ms,
			       interrupted, gone, (int)again, later);
		}
	}
	/* END_QUICK */
	report("quick", &quick);

	if (getenv("FORK_WAIT_EARLY_DEATH") != NULL)
		early_death();

	phase = "done";
	alarm(0);
	printf("%s fork-wait-probe bad=%d\n", bad_total ? "PROBE-FAIL" : "PROBE-OK", bad_total);
	return bad_total != 0;
}
