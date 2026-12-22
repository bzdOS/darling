// Host check of who gets which reply when signal handlers nest: the generated client wrappers against a model
// of the server (rpc-reply-model-server.cpp) that routes replies with the server's own code. A signal is a
// frame, interrupt_enter and interrupt_exit, run from inside the receive hook of the call it interrupts.
// Every call of every frame has to come back with its reply. Built and run by rpc-own-reply-check.sh.
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <darlingserver/rpc-supplement.h>

#include "rpc-reply-model.h"

#define dserver_rpc_hooks_msghdr_t struct msghdr
#define dserver_rpc_hooks_iovec_t struct iovec
#define dserver_rpc_hooks_cmsghdr_t struct cmsghdr
#define DSERVER_RPC_HOOKS_CMSG_SPACE CMSG_SPACE
#define DSERVER_RPC_HOOKS_CMSG_FIRSTHDR CMSG_FIRSTHDR
#define DSERVER_RPC_HOOKS_SOL_SOCKET SOL_SOCKET
#define DSERVER_RPC_HOOKS_SCM_RIGHTS SCM_RIGHTS
#define DSERVER_RPC_HOOKS_CMSG_LEN CMSG_LEN
#define DSERVER_RPC_HOOKS_CMSG_DATA CMSG_DATA
#define DSERVER_RPC_HOOKS_ATTRIBUTE static
#define dserver_rpc_hooks_atomic_save_t int

static struct sockaddr_un server_address;
static int client_socket = -1;

#define dserver_rpc_hooks_get_pid getpid
#define dserver_rpc_hooks_get_tid() 4321
#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_x86_64
#define dserver_rpc_hooks_get_server_address() ((void*)&server_address)
#define dserver_rpc_hooks_get_server_address_length() sizeof(server_address)
#define dserver_rpc_hooks_memcpy memcpy
#define dserver_rpc_hooks_get_bad_message_status() (-EBADMSG)
#define dserver_rpc_hooks_get_communication_error_status() (-ECONNRESET)
#define dserver_rpc_hooks_get_broken_pipe_status() (-EPIPE)
#define dserver_rpc_hooks_close_fd close
#define dserver_rpc_hooks_get_socket() client_socket
#define dserver_rpc_hooks_get_interrupt_status() (-EINTR)
#define dserver_rpc_hooks_atomic_begin(save) ((void)(*(save) = 0))
#define dserver_rpc_hooks_atomic_end(save) ((void)(save))

static char log_text[4096];
static void log_line(const char* format, ...) {
	size_t used = strlen(log_text);
	va_list args;
	va_start(args, format);
	vsnprintf(log_text + used, sizeof(log_text) - used, format, args);
	va_end(args);
}
#define dserver_rpc_hooks_printf log_line

#include "rpc.h"

static int bad;
static void failed(const char* format, ...) {
	va_list args;
	bad = 1;
	printf("    ");
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}

// receives are counted over all frames: a signal arrives at the n-th one, before it reads anything
#define RECEIVES_MAX 32
static int signal_at[RECEIVES_MAX];
static int receives;
// nothing is read before the server is done with what was sent, unless a case needs the two to overlap: then the
// next read waits until the server is parked in the call it is working on
static int settle;
static int wait_parked;
static void frame(int n);

static long int dserver_rpc_hooks_send_message(int socket, const struct msghdr* message) {
	ssize_t ret = sendmsg(socket, message, 0);
	if (ret < 0) {
		return -errno;
	}
	model_server_sent();
	return ret;
}

static long int dserver_rpc_hooks_receive_message(int socket, struct msghdr* message) {
	ssize_t ret;
	int n = ++receives;
	if (settle && !model_server_settle()) {
		failed("the server did not settle");
	}
	if (wait_parked) {
		wait_parked = 0;
		if (!model_server_wait_parked()) {
			failed("interrupt_exit did not park");
		}
	}
	if (n < RECEIVES_MAX && signal_at[n]) {
		int next = signal_at[n];
		signal_at[n] = 0;
		frame(next);
	}
	ret = recvmsg(socket, message, 0);
	return ret < 0 ? -errno : ret;
}

// the push hooks of the guest library: the datagram is laid out by its own lines
static int pushes;
static void push_reply(const struct msghdr* reply, size_t size, int behind_exit) {
	dserver_rpc_call_push_reply_t call = {
		.header = {
			.architecture = dserver_rpc_hooks_get_architecture(),
			.pid = getpid(),
			.tid = 4321,
			.number = dserver_callnum_push_reply,
		},
		.reply = (uintptr_t)reply->msg_iov->iov_base,
		.reply_size = size,
	};
#include "push_reply_bytes.inc"
	int pipe_ends[2];
	char ack;
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct msghdr message = {
		.msg_name = &server_address,
		.msg_namelen = sizeof(server_address),
		.msg_iov = call_data,
		.msg_iovlen = sizeof(call_data) / sizeof(call_data[0]),
		.msg_control = control.space,
		.msg_controllen = sizeof(control.space),
	};

	(void)behind_exit;
	if (++pushes > 8) {
		if (pushes == 9) {
			failed("push loop: the same wrapper keeps reading what it pushed back");
		}
		usleep(10000);
	}
	if (pipe(pipe_ends) != 0) {
		exit(2);
	}
	memset(&control, 0, sizeof(control));
	control.header.cmsg_level = SOL_SOCKET;
	control.header.cmsg_type = SCM_RIGHTS;
	control.header.cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(&control.header), &pipe_ends[1], sizeof(int));
	if (sendmsg(client_socket, &message, 0) < 0) {
		failed("push: sendmsg: %s", strerror(errno));
	} else {
		model_server_sent();
		close(pipe_ends[1]);
		if (read(pipe_ends[0], &ack, 1) != 1) {
			failed("push: not acknowledged");
		}
	}
	close(pipe_ends[0]);
}

static void dserver_rpc_hooks_push_reply(int socket, const struct msghdr* reply, size_t size) {
	(void)socket;
	push_reply(reply, size, 0);
}

static void dserver_rpc_hooks_push_reply_behind_exit(int socket, const struct msghdr* reply, size_t size) {
	(void)socket;
	push_reply(reply, size, 1);
}

static void dserver_rpc_hooks_fatal(const char* what, long int code) {
	printf("    FATAL: %s code=%ld\n%s", what, code, log_text);
	exit(1);
}

#include "rpc.c"

static void answered(int frame_number, const char* what, int status) {
	if (status != 0) {
		failed("frame %d: %s: %s (%d)", frame_number, what, status == -EAGAIN ? "no reply, would wait for ever" : "error", status);
	}
}

static void trap(int frame_number) {
	unsigned int port = 0;
	int status = dserver_rpc_thread_self_trap(&port);
	answered(frame_number, "thread_self_trap", status);
	if (status == 0 && port != 1234) {
		failed("frame %d: thread_self_trap: wrong reply", frame_number);
	}
}

// what the handler of frame n does between its interrupt_enter and its interrupt_exit
static void (*handler)(int n);

static void frame(int n) {
	answered(n, "interrupt_enter", dserver_rpc_interrupt_enter());
	if (handler) {
		handler(n);
	}
	answered(n, "interrupt_exit", dserver_rpc_interrupt_exit());
}

static void over_answered_call(void) {
	signal_at[1] = 1;
	signal_at[2] = 2;
	trap(0);
}

static void three_nested_enters(void) {
	signal_at[1] = 1;
	signal_at[2] = 2;
	frame(0);
}

static void two_nested_enters(void) {
	signal_at[1] = 1;
	frame(0);
}

static void second_signal_in_exit(void) {
	signal_at[1] = 1;
	signal_at[4] = 2;
	trap(0);
}

static void answer_in_handler(int n) {
	(void)n;
	model_server_answer_trap();
}

static void held_until_exit(void) {
	model_server_hold_trap();
	handler = answer_in_handler;
	signal_at[1] = 1;
	trap(0);
}

// the reply of the interrupted call gets past the level and reaches interrupt_exit ahead of its own reply
static void leak_in_handler(int n) {
	(void)n;
	model_server_leak_trap();
}

// a foreign reply goes back once: read again by the same wrapper, it would be pushed again
static void pushed_once(void) {
	if (pushes != 1) {
		failed("the foreign reply was pushed %d times, not once", pushes);
	}
}

static void foreign_then_own(void) {
	model_server_hold_trap();
	handler = leak_in_handler;
	signal_at[1] = 1;
	trap(0);
	pushed_once();
}

static void leak_and_overlap(int n) {
	leak_in_handler(n);
	settle = 0;
	wait_parked = 1;
}

static void foreign_then_own_parked(void) {
	model_server_hold_trap();
	model_server_park_next_exit();
	handler = leak_and_overlap;
	signal_at[1] = 1;
	trap(0);
	pushed_once();
	if (!model_server_parked_until_push()) {
		failed("the push did not overlap the parked interrupt_exit");
	}
}

// the handler of frame 1 makes a call of its own, and a signal interrupts that one
static void call_in_handler(int n) {
	if (n == 1) {
		model_server_hold_trap();
		signal_at[receives + 1] = 2;
		trap(1);
	} else {
		model_server_leak_trap();
	}
}

static void foreign_then_own_nested(void) {
	handler = call_in_handler;
	frame(1);
	pushed_once();
}

static void push_without_level(void) {
	dserver_rpc_reply_thread_self_trap_t reply, back;
	struct iovec data = { &reply, sizeof(reply) };
	struct msghdr message = { .msg_iov = &data, .msg_iovlen = 1 };
	ssize_t length;

	memset(&reply, 0, sizeof(reply));
	reply.header.number = dserver_callnum_thread_self_trap;
	reply.body.port_name = 1234;
	dserver_rpc_hooks_push_reply(client_socket, &message, sizeof(reply));
	length = recv(client_socket, &back, sizeof(back), 0);
	if (length != sizeof(back) || memcmp(&back, &reply, sizeof(back)) != 0) {
		failed("the pushed reply did not come back");
	}
}

static const struct {
	const char* name;
	void (*run)(void);
} cases[] = {
	{ "signal over an answered call, second signal over the handler's interrupt_enter", over_answered_call },
	{ "three nested interrupt_enter", three_nested_enters },
	{ "two nested interrupt_enter", two_nested_enters },
	{ "signal over an answered call, second signal inside the handler's interrupt_exit", second_signal_in_exit },
	{ "reply of the interrupted call waits for interrupt_exit", held_until_exit },
	{ "interrupt_exit: foreign reply then own, pushed back after the exit is answered", foreign_then_own },
	{ "interrupt_exit: foreign reply then own, pushed back while the exit is parked", foreign_then_own_parked },
	{ "interrupt_exit: foreign reply then own, inside an outer handler's call", foreign_then_own_nested },
	{ "a reply pushed with no level open comes back", push_without_level },
};

static int bound_socket(const char* directory, const char* name, int number, struct sockaddr_un* address) {
	int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	memset(address, 0, sizeof(*address));
	address->sun_family = AF_UNIX;
	snprintf(address->sun_path, sizeof(address->sun_path), "%s/%s%d", directory, name, number);
	if (fd < 0 || bind(fd, (struct sockaddr*)address, sizeof(*address)) < 0) {
		perror("bind");
		exit(2);
	}
	return fd;
}

// each case in a process of its own: a failed one leaves levels and datagrams behind
static int run_case(const char* directory, int number) {
	struct sockaddr_un client_address;
	// a receive that waits this long is a call that is never answered
	struct timeval timeout = { MODEL_PATIENCE / 3, 0 };
	int status;
	pid_t child;

	fflush(stdout);
	child = fork();
	if (child == 0) {
		int server_socket = bound_socket(directory, "model-s", number, &server_address);
		client_socket = bound_socket(directory, "model-c", number, &client_address);
		setsockopt(client_socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
		setvbuf(stdout, NULL, _IONBF, 0);
		alarm(6 * MODEL_PATIENCE);
		settle = 1;
		model_server_start(server_socket);
		cases[number].run();
		model_server_settle();
		if (bad || getenv("VERBOSE")) {
			printf("    receives=%d pushes=%d\n%s%s", receives, pushes, log_text, model_server_log());
		}
		_exit(bad);
	}
	if (child < 0 || waitpid(child, &status, 0) != child) {
		perror("fork");
		exit(2);
	}
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int main(int argc, char** argv) {
	int count = sizeof(cases) / sizeof(cases[0]);
	int failures = 0;
	int i;

	if (argc != 2) {
		return 2;
	}
	for (i = 0; i < count; ++i) {
		int ok = run_case(argv[1], i);
		failures += !ok;
		printf("%s %s\n", ok ? "ok  " : "FAIL", cases[i].name);
	}
	printf("RPC-REPLY-MODEL-CHECK %s n=%d bad=%d\n", failures ? "FAIL" : "pass", count, failures);
	return failures != 0;
}
