/* s2c-nested-interrupt-probe.c - a signal handler entered on top of another one must not cost either of them a reply.
 *
 * START_AI_HEADER
 * MODULE: tests/src/s2c-nested-interrupt-probe.c
 * PURPOSE: nest interrupts of one guest thread and check that every darlingserver call still gets its own reply. The
 *   target is a single-threaded process, so every signal and every S2C call of the server lands on that one thread. Its
 *   child suspends it (signal 65), sends it SIGUSR1 and maps memory into it (S2C, by signal 66 while it runs user code).
 *   65 and 66 never nest in each other, both are blocked while either handler runs. What nests is a handler of signals
 *   1-31 and one of 65/66, in either order.
 * INTERFACE: env NEST_SECONDS (30) - how long to run. Prints one verdict line, exit 0 or 3:
 *   PROBE-RAN s2c-nested-interrupt-probe rounds=<N> handled=<N>
 *   PROBE-FAIL s2c-nested-interrupt-probe <what is wrong> ...
 *   Whether handlers did nest is known to the server alone, and the run is a pass only if its log says that they did.
 *   PROBE-ENV: DSERVER_LOG_LEVEL=debug DSERVER_LOG_STDERR=1
 *   PROBE-EVIDENCE: nested interrupt_enter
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
#include <sys/time.h>
#include <sys/wait.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/mach_traps.h>
#include <mach/thread_act.h>

#define PAGE 4096u
#define STALL_SECONDS 15
#define NAME "s2c-nested-interrupt-probe"

static double now(void) {
	struct timeval t;
	gettimeofday(&t, NULL);
	return t.tv_sec + t.tv_usec / 1e6;
}

/* START_NEST_TARGET */
static mach_port_t self_thread;
static volatile sig_atomic_t handled, bad_in_handler;

/* pure user code: only then does the server need signal 66 for an S2C call made on behalf of another process */
static void spin(double seconds) {
	double end = now() + seconds;
	while (now() < end) {
	}
}

/* one server call whose answer is known */
static int thread_name_ok(void) {
	mach_port_t port = mach_thread_self();
	int ok = port == self_thread;
	if (MACH_PORT_VALID(port)) {
		mach_port_deallocate(mach_task_self(), port);
	}
	return ok;
}

static void on_usr1(int number) {
	(void)number;
	if (!thread_name_ok()) {
		bad_in_handler = 1;
	}
	spin(0.002); /* room for 65 and 66 on top of this handler */
	if (!thread_name_ok()) {
		bad_in_handler = 1;
	}
	++handled;
}

/* a message of this round, then a receive that stays in the server until it times out: a reply that is lost or lands
 * on another call shows as a hang, a wrong number or a wrong result */
static const char* round_trip(mach_port_t port, unsigned long number) {
	struct { mach_msg_header_t header; unsigned long number; } out;
	struct { mach_msg_header_t header; unsigned long number; mach_msg_trailer_t trailer; } in;
	kern_return_t kr;

	memset(&out, 0, sizeof(out));
	out.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	out.header.msgh_size = sizeof(out);
	out.header.msgh_remote_port = port;
	out.number = number;
	do {
		kr = mach_msg(&out.header, MACH_SEND_MSG, sizeof(out), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	} while (kr == MACH_SEND_INTERRUPTED);
	if (kr != KERN_SUCCESS) {
		return "message not sent";
	}

	memset(&in, 0, sizeof(in));
	do {
		kr = mach_msg(&in.header, MACH_RCV_MSG, 0, sizeof(in), port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	} while (kr == MACH_RCV_INTERRUPTED);
	if (kr != KERN_SUCCESS) {
		return "message not received";
	}
	if (in.number != number) {
		return "wrong message received";
	}

	/* most signals arrive while this call is still running in the server */
	do {
		kr = mach_msg(&in.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(in), port, 1, MACH_PORT_NULL);
	} while (kr == MACH_RCV_INTERRUPTED);
	return kr == MACH_RCV_TIMED_OUT ? NULL : "receive on an empty port did not time out";
}

static int target(pid_t child, int progress_fd, int seconds) {
	mach_port_t port = MACH_PORT_NULL;
	const char* wrong = NULL;
	unsigned long round = 0;
	double end = now() + seconds;
	int status = 0;

	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
	    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
		wrong = "no port";
	}

	while (!wrong && now() < end) {
		wrong = round_trip(port, ++round);
		if (!wrong && (!thread_name_ok() || bad_in_handler)) {
			wrong = "wrong thread port";
		}
		spin(0.001);
		if (write(progress_fd, "p", 1) != 1 && errno != EAGAIN && errno != EINTR) {
			wrong = "the child is gone";
		}
	}
	if (wrong) {
		printf("PROBE-FAIL " NAME " %s rounds=%lu handled=%d\n", wrong, round, (int)handled);
	}

	/* stay alive until the child has finished its last operation on this process */
	close(progress_fd);
	while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
	}
	if (wrong) {
		return 3;
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || handled == 0) {
		printf("PROBE-FAIL " NAME " child status=0x%x rounds=%lu handled=%d\n", status, round, (int)handled);
		return 3;
	}
	printf("PROBE-RAN " NAME " rounds=%lu handled=%d\n", round, (int)handled);
	return 0;
}
/* END_NEST_TARGET */

/* START_NEST_DRIVER */
static volatile unsigned long progress, suspends, vmops;
static volatile int done;
static volatile kern_return_t map_error;
static mach_port_t target_task;

/* reads the target's progress and is the only thread here that never calls into the target: it can report a hang */
static void* watch(void* by_fd) {
	int fd = *(int*)by_fd;
	char buffer[256];
	double last = now();

	for (;;) {
		ssize_t got = read(fd, buffer, sizeof(buffer));
		if (got > 0) {
			progress += (unsigned long)got;
			last = now();
			continue;
		}
		if (got == 0) {
			break;
		}
		if (now() - last > STALL_SECONDS) {
			printf("PROBE-FAIL " NAME " the target stalled, rounds=%lu suspends=%lu vmops=%lu\n", progress, suspends, vmops);
			kill(getppid(), SIGKILL);
			_exit(3);
		}
		usleep(100);
	}
	done = 1;
	return NULL;
}

/* one pair of S2C calls (mmap, munmap) into the target per round of the target */
static void* mapper(void* unused) {
	unsigned long seen = 0;
	(void)unused;
	while (!done) {
		mach_vm_address_t address = 0;
		kern_return_t kr;
		if (progress == seen) {
			usleep(100);
			continue;
		}
		seen = progress;
		usleep((useconds_t)((vmops * 379) % 700));
		kr = mach_vm_allocate(target_task, &address, PAGE, VM_FLAGS_ANYWHERE);
		if (kr == KERN_SUCCESS) {
			kr = mach_vm_deallocate(target_task, address, PAGE);
		}
		if (kr != KERN_SUCCESS) {
			map_error = kr;
			break;
		}
		++vmops;
	}
	return NULL;
}

static int driver(int progress_fd) {
	thread_act_array_t threads = NULL;
	mach_msg_type_number_t count = 0;
	pthread_t watcher, mapping;
	unsigned long seen = 0, round = 0;
	kern_return_t kr;

	kr = task_for_pid(mach_task_self(), (int)getppid(), &target_task);
	if (kr != KERN_SUCCESS) {
		printf("PROBE-FAIL " NAME " task_for_pid kr=%d\n", (int)kr);
		return 3;
	}
	kr = task_threads(target_task, &threads, &count);
	if (kr != KERN_SUCCESS || count != 1) {
		printf("PROBE-FAIL " NAME " task_threads kr=%d threads=%u, one expected\n", (int)kr, (unsigned)count);
		return 3;
	}
	pthread_create(&watcher, NULL, watch, &progress_fd);
	pthread_create(&mapping, NULL, mapper, NULL);

	while (!done) {
		useconds_t gap;
		if (progress == seen) {
			usleep(50);
			continue;
		}
		seen = progress;
		gap = (useconds_t)((round * 7919) % 1500);
		if (round % 2 == 0) {
			/* SIGUSR1 handler first: the suspend lands in it or in one of its calls */
			kill(getppid(), SIGUSR1);
			usleep(gap);
			kr = thread_suspend(threads[0]);
		} else {
			/* suspend handler first: SIGUSR1 lands on top of it */
			kr = thread_suspend(threads[0]);
			usleep(gap);
			kill(getppid(), SIGUSR1);
			usleep(gap);
		}
		if (kr == KERN_SUCCESS) {
			kr = thread_resume(threads[0]);
		}
		if (kr != KERN_SUCCESS) {
			printf("PROBE-FAIL " NAME " thread_suspend/thread_resume kr=%d round=%lu\n", (int)kr, round);
			return 3;
		}
		++suspends;
		++round;
	}

	pthread_join(watcher, NULL);
	pthread_join(mapping, NULL);
	printf("NESTED driver suspends=%lu vmops=%lu\n", suspends, vmops);
	if (map_error != KERN_SUCCESS || vmops == 0 || suspends == 0) {
		printf("PROBE-FAIL " NAME " mach_vm_allocate/deallocate kr=%d vmops=%lu suspends=%lu\n", (int)map_error, vmops, suspends);
		return 3;
	}
	return 0;
}
/* END_NEST_DRIVER */

int main(void) {
	const char* seconds = getenv("NEST_SECONDS");
	struct sigaction action;
	int progress[2];
	pid_t child;

	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGPIPE, SIG_IGN);
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_usr1;
	action.sa_flags = SA_RESTART;
	if (sigaction(SIGUSR1, &action, NULL) != 0 || pipe(progress) != 0 ||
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
		_exit(driver(progress[0]));
	}
	close(progress[0]);
	self_thread = mach_thread_self();
	return target(child, progress[1], seconds ? atoi(seconds) : 30);
}
