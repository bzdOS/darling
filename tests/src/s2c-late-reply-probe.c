/* s2c-late-reply-probe.c - the reply of an S2C call the server gave up must not answer the next one.
 *
 * START_AI_HEADER
 * MODULE: tests/src/s2c-late-reply-probe.c
 * PURPOSE: a child protects memory of its single-threaded parent (mach_vm_protect, an S2C mprotect in the parent) while
 *   it sends the parent SIGUSR1. A signal that lands between the parent receiving the S2C call and answering it makes the
 *   server give the call up; its reply comes later. The next signal waits until the parent's own code has moved: a
 *   delivery costs more than the gap between two signals, and signals sent by the clock alone would keep the parent in
 *   its handler for good. Every round protects a page that may be protected and then one that
 *   may not (a shared mapping of a file opened read-only cannot be made writable; an unmapped address would not do, the
 *   host accepts it): the second call must fail. If it succeeds, it got the reply of another call.
 * INTERFACE: env LATE_SECONDS (30) - how long to run. Prints one verdict line, exit 0 or 3:
 *   PROBE-RAN s2c-late-reply-probe rounds=<N>
 *   PROBE-FAIL s2c-late-reply-probe <what is wrong> ...
 *   The server runs a held call again, so the caller sees only its result: whether any reply came late is known to the
 *   server alone, and the run is a pass only if its log says that one was dropped.
 *   PROBE-ENV: DSERVER_LOG_LEVEL=info DSERVER_LOG_STDERR=1
 *   PROBE-EVIDENCE: Dropped the late reply of S2C call
 * END_AI_HEADER
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/mach_traps.h>

#define PAGE 4096u
#define STALL_SECONDS 15
#define NAME "s2c-late-reply-probe"

static double now(void) {
	struct timeval t;
	gettimeofday(&t, NULL);
	return t.tv_sec + t.tv_usec / 1e6;
}

/* the steps the target made outside its handler, shared with the driver */
static volatile unsigned long* steps;

/* START_LATE_TARGET */
static void server_call(void) {
	mach_port_t port = mach_thread_self();
	if (MACH_PORT_VALID(port)) {
		mach_port_deallocate(mach_task_self(), port);
	}
}

static void on_usr1(int number) {
	(void)number;
	server_call();
}

/* in user code the server needs signal 66 for its S2C call, inside a server call it uses that call: run both */
static int target(pid_t child, int progress_fd) {
	int status = 0;

	for (;;) {
		double end = now() + 0.0005;
		while (now() < end) {
		}
		server_call();
		++*steps;
		if (write(progress_fd, "p", 1) != 1 && errno != EAGAIN && errno != EINTR) {
			break; /* the child is done: it closed its end */
		}
		if (waitpid(child, &status, WNOHANG) == child) {
			child = 0;
			break;
		}
	}

	while (child && waitpid(child, &status, 0) < 0 && errno == EINTR) {
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : 3;
}
/* END_LATE_TARGET */

/* START_LATE_DRIVER */
static volatile unsigned long rounds;
static volatile int done;

/* mapped before the fork, so the child knows its address in the parent */
static mach_vm_address_t forbidden;

static mach_vm_address_t map_forbidden(void) {
	char path[] = "/tmp/s2c-late-reply.XXXXXX";
	char page[PAGE];
	void* address = MAP_FAILED;
	int fd = mkstemp(path), read_only;

	memset(page, 0, sizeof(page));
	if (fd >= 0) {
		if (write(fd, page, sizeof(page)) == (ssize_t)sizeof(page) && (read_only = open(path, O_RDONLY)) >= 0) {
			address = mmap(NULL, PAGE, PROT_READ, MAP_SHARED, read_only, 0);
			close(read_only);
		}
		close(fd);
		unlink(path);
	}
	return address == MAP_FAILED ? 0 : (mach_vm_address_t)(uintptr_t)address;
}

/* reads the target's progress and never calls into the target, so it can report a hang */
static void* watch(void* by_fd) {
	int fd = *(int*)by_fd;
	char buffer[256];
	double last = now();

	while (!done) {
		if (read(fd, buffer, sizeof(buffer)) > 0) {
			last = now();
			continue;
		}
		if (now() - last > STALL_SECONDS) {
			printf("PROBE-FAIL " NAME " the target stalled, rounds=%lu\n", rounds);
			kill(getppid(), SIGKILL);
			_exit(3);
		}
		usleep(100);
	}
	return NULL;
}

/* one signal per step of the target; the gap walks, so that some land in the few microseconds it holds an S2C call */
static void* signaller(void* unused) {
	unsigned long n = 0, seen;
	(void)unused;
	while (!done) {
		seen = *steps;
		kill(getppid(), SIGUSR1);
		while (!done && *steps == seen) {
			usleep(20);
		}
		usleep((useconds_t)(20 + (n++ * 37) % 400));
	}
	return NULL;
}

static int driver(int progress_fd, int seconds) {
	mach_port_t task = MACH_PORT_NULL;
	mach_vm_address_t page = 0;
	pthread_t watcher, signals;
	double end;
	kern_return_t kr, refused;

	kr = task_for_pid(mach_task_self(), (int)getppid(), &task);
	if (kr == KERN_SUCCESS) {
		kr = mach_vm_allocate(task, &page, PAGE, VM_FLAGS_ANYWHERE);
	}
	if (kr != KERN_SUCCESS) {
		printf("PROBE-FAIL " NAME " task_for_pid/mach_vm_allocate kr=%d\n", (int)kr);
		return 3;
	}
	kr = mach_vm_protect(task, page, PAGE, FALSE, VM_PROT_READ | VM_PROT_WRITE);
	refused = mach_vm_protect(task, forbidden, PAGE, FALSE, VM_PROT_READ | VM_PROT_WRITE);
	if (kr != KERN_SUCCESS || refused == KERN_SUCCESS) {
		printf("PROBE-FAIL " NAME " without signals: allowed kr=%d forbidden kr=%d\n", (int)kr, (int)refused);
		return 3;
	}

	pthread_create(&watcher, NULL, watch, &progress_fd);
	pthread_create(&signals, NULL, signaller, NULL);

	for (end = now() + seconds; now() < end; ++rounds) {
		/* a held call is run again by the server, so no interrupt may make an allowed protection fail */
		kr = mach_vm_protect(task, page, PAGE, FALSE, VM_PROT_READ | VM_PROT_WRITE);
		if (kr != KERN_SUCCESS) {
			done = 1;
			printf("PROBE-FAIL " NAME " an allowed protection failed kr=%d, rounds=%lu\n", (int)kr, rounds);
			return 3;
		}
		if (mach_vm_protect(task, forbidden, PAGE, FALSE, VM_PROT_READ | VM_PROT_WRITE) == KERN_SUCCESS) {
			done = 1;
			printf("PROBE-FAIL " NAME " a forbidden protection succeeded, rounds=%lu\n", rounds);
			return 3;
		}
	}

	done = 1;
	pthread_join(signals, NULL);
	pthread_join(watcher, NULL);
	return 0;
}
/* END_LATE_DRIVER */

int main(void) {
	const char* seconds = getenv("LATE_SECONDS");
	struct sigaction action;
	int progress[2], result;
	pid_t child;

	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGPIPE, SIG_IGN);
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_usr1;
	action.sa_flags = SA_RESTART;
	forbidden = map_forbidden();
	steps = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	if (!forbidden || steps == MAP_FAILED || sigaction(SIGUSR1, &action, NULL) != 0 || pipe(progress) != 0 ||
	    fcntl(progress[0], F_SETFL, O_NONBLOCK) != 0 || fcntl(progress[1], F_SETFL, O_NONBLOCK) != 0) {
		printf("PROBE-FAIL " NAME " setup errno=%d\n", errno);
		return 3;
	}

	child = fork();
	if (child < 0) {
		printf("PROBE-FAIL " NAME " fork errno=%d\n", errno);
		return 3;
	}
	if (child == 0) {
		close(progress[1]);
		result = driver(progress[0], seconds ? atoi(seconds) : 30);
		if (result == 0) {
			printf("PROBE-RAN " NAME " rounds=%lu\n", rounds);
		}
		_exit(result);
	}
	close(progress[0]);
	return target(child, progress[1]);
}
