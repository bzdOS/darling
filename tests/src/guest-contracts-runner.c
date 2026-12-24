/* guest-contracts-runner.c - runs several probes one after another in one guest.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guest-contracts-runner.c
 * PURPOSE: one guest start for many probes. Each probe is its own process in its own process group, as when the
 *   launcher starts it alone, so what it does to itself or to its group, and how it dies, does not reach the next one.
 * INTERFACE: env GUEST_CONTRACTS_PLAN - lines "<name> <limit seconds> [VAR=value ...]"; the program of <name> is
 *   /<name>-macho. Prints for each line "CONTRACT-BEGIN <name> <when>", the output of the probe and
 *   "CONTRACT-END <name> <how it ended> <when>": exit=<n>, signal=<n>, timeout=<limit>, spawn=<errno> or wait=<errno>.
 *   <when> is the clock of the day in seconds, which the host compares with its own measurements of those seconds.
 *   A line with PROBE_SERVER_KILL=<secs> among its words has to be the last: the server is killed under its probe, so
 *   what the probe leaves behind is left alone, and the runner stays until its own watch on the server has ended it.
 *   Last line "CONTRACT-DONE <count>". The verdicts are read by whoever reads the output; exit 0 when the plan ran.
 *   GUEST_CONTRACTS_DIR - where the programs are instead of the guest root (the self-test runs on the host).
 * END_AI_HEADER
 */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_WORDS 32
#define KILLED_WAIT_SECONDS 5
#define DEPARTURE_STAY_SECONDS 3

extern char** environ;

/* START_PROBE_ENVIRONMENT */
/* environ, with the VAR=value words of the plan line in place of variables of the same name */
static char** probe_environment(char** words, int count) {
	size_t base = 0, used = 0, i;
	char** env;
	int j;

	while (environ[base] != NULL)
		base++;
	env = calloc(base + (size_t)count + 1, sizeof(*env));
	if (env == NULL)
		return NULL;
	for (i = 0; i < base; i++) {
		int replaced = 0;

		for (j = 0; j < count; j++) {
			const char* equals = strchr(words[j], '=');

			if (equals != NULL && strncmp(environ[i], words[j], (size_t)(equals - words[j]) + 1) == 0)
				replaced = 1;
		}
		if (!replaced)
			env[used++] = environ[i];
	}
	for (j = 0; j < count; j++)
		env[used++] = words[j];
	env[used] = NULL;
	return env;
}
/* END_PROBE_ENVIRONMENT */

/* START_WAIT_WITHIN */
static double seconds_now(void) {
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

static double seconds_of_the_day(void) {
	struct timespec now;

	clock_gettime(CLOCK_REALTIME, &now);
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* 0 the child ended and *status is set, -1 it is still there after limit seconds, errno value when waitpid failed */
static int wait_within(pid_t pid, double limit, int* status) {
	const struct timespec pause = { 0, 20 * 1000 * 1000 };
	double until = seconds_now() + limit;

	for (;;) {
		pid_t got = waitpid(pid, status, WNOHANG);

		if (got == pid)
			return 0;
		if (got < 0 && errno != EINTR)
			return errno;
		if (seconds_now() >= until)
			return -1;
		nanosleep(&pause, NULL);
	}
}
/* END_WAIT_WITHIN */

/* START_SERVER_DEPARTURE */
/* the server is going to be killed under the probe of this line */
static int server_departs(char** words, int count) {
	int j;

	for (j = 0; j < count; j++)
		if (strncmp(words[j], "PROBE_SERVER_KILL=", 18) == 0)
			return 1;
	return 0;
}

/* the probe of a departure is over because the server is gone, and the watch of the runner is about to say so and end it.
 * By the clock: a sleep in the guest needs the server */
static void stay_for_the_watch(void) {
	const time_t until = time(NULL) + DEPARTURE_STAY_SECONDS;

	while (time(NULL) <= until)
		poll(NULL, 0, 100);
}
/* END_SERVER_DEPARTURE */

/* START_RUN_PROBE */
static void run_probe(const char* name, unsigned long limit, char** words, int count) {
	const char* dir = getenv("GUEST_CONTRACTS_DIR");
	char path[512];
	char* argv[2];
	char** env = probe_environment(words, count);
	posix_spawnattr_t attr;
	pid_t pid = -1;
	int status = 0, error, waited;
	const int departs = server_departs(words, count);

	/* every line of the runner starts its own line, whatever was written to the log before it */
	printf("\nCONTRACT-BEGIN %s %.3f\n", name, seconds_of_the_day());
	fflush(stdout);
	snprintf(path, sizeof(path), "%s/%s-macho", dir == NULL ? "" : dir, name);
	argv[0] = path;
	argv[1] = NULL;
	error = env == NULL ? ENOMEM : posix_spawnattr_init(&attr);
	if (error == 0) {
		posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
		posix_spawnattr_setpgroup(&attr, 0);
		error = posix_spawn(&pid, path, NULL, &attr, argv, env);
		posix_spawnattr_destroy(&attr);
	}
	free(env);
	if (error != 0) {
		printf("\nCONTRACT-END %s spawn=%d %.3f\n", name, error, seconds_of_the_day());
		fflush(stdout);
		return;
	}

	waited = wait_within(pid, (double)limit, &status);
	/* the whole group: what the probe left behind must not write into the output of the next one. Nothing comes after a
	 * departure, and its processes have to end by themselves */
	if (!departs)
		kill(-pid, SIGKILL);
	else if (waited == 0)
		stay_for_the_watch();
	if (waited == -1) {
		kill(pid, SIGKILL);
		/* bounded too: a process that cannot be reaped must not hold the probes after it */
		(void)wait_within(pid, KILLED_WAIT_SECONDS, &status);
		printf("\nCONTRACT-END %s timeout=%lu %.3f\n", name, limit, seconds_of_the_day());
	} else if (waited != 0) {
		printf("\nCONTRACT-END %s wait=%d %.3f\n", name, waited, seconds_of_the_day());
	} else if (WIFSIGNALED(status)) {
		printf("\nCONTRACT-END %s signal=%d %.3f\n", name, WTERMSIG(status), seconds_of_the_day());
	} else {
		printf("\nCONTRACT-END %s exit=%d %.3f\n", name, WEXITSTATUS(status), seconds_of_the_day());
	}
	fflush(stdout);
}
/* END_RUN_PROBE */

/* START_PLAN */
int main(void) {
	const char* text = getenv("GUEST_CONTRACTS_PLAN");
	char *plan, *line, *lines;
	int done = 0;

	setvbuf(stdout, NULL, _IOLBF, 0);
	/* a probe killed at its limit keeps the lines it wrote: what a wrong case said must not end with it */
	setenv("STDBUF1", "L", 0);
	plan = text == NULL ? NULL : strdup(text);
	if (plan == NULL) {
		printf("\nCONTRACT-DONE 0\n");
		return 2;
	}
	for (line = strtok_r(plan, "\n", &lines); line != NULL; line = strtok_r(NULL, "\n", &lines)) {
		char* words[MAX_WORDS];
		char *word, *rest;
		int count = 0;

		for (word = strtok_r(line, " \t", &rest); word != NULL && count < MAX_WORDS; word = strtok_r(NULL, " \t", &rest))
			words[count++] = word;
		if (count < 2)
			continue;
		run_probe(words[0], strtoul(words[1], NULL, 10), words + 2, count - 2);
		done++;
	}
	free(plan);
	printf("\nCONTRACT-DONE %d\n", done);
	return 0;
}
/* END_PLAN */
