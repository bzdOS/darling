// Host check of who gets which reply when signal handlers nest: the generated client wrappers against a model
// of the server (rpc-reply-model-server.cpp) that routes replies with the server's own code. A signal is a
// frame, interrupt_enter and interrupt_exit (or interrupt_suspend alone for a signal which only stops the
// thread), run from inside the receive hook of the call it interrupts; a handler which leaves by longjmp sends
// no interrupt_exit. Every call of every frame which is still there has to
// come back with its own reply, and the server keeps no record of a frame which is gone.
// Built and run by rpc-own-reply-check.sh.
#include <errno.h>
#include <setjmp.h>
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
			failed("the server did not park");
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

static unsigned int traps_made;

static void trap(int frame_number) {
	unsigned int port = 0;
	// the server numbers its replies in the order the calls arrive, which is the order they are made here
	const unsigned int mine = ++traps_made;
	int status = dserver_rpc_thread_self_trap(&port);
	answered(frame_number, "thread_self_trap", status);
	if (status == 0 && port != mine) {
		failed("frame %d: thread_self_trap %u got the reply of call %u", frame_number, mine, port);
	}
}

// the handlers run on a signal stack, each one deeper than the one it interrupted
#define SIGNAL_STACK 0x7f0000000000ull
#define SIGNAL_STACK_SIZE 0xc000ull
#define ORDINARY_STACK 0x600000001000ull
static int depth;

static uint64_t frame_address(int at_depth) {
	return SIGNAL_STACK + SIGNAL_STACK_SIZE - 0x800 * at_depth;
}

static void enter(int frame_number, uint64_t at) {
	answered(frame_number, "interrupt_enter", dserver_rpc_interrupt_enter(at, SIGNAL_STACK, SIGNAL_STACK_SIZE));
}

static void leave(int frame_number, uint64_t at) {
	answered(frame_number, "interrupt_exit", dserver_rpc_interrupt_exit(at));
}

// what the handler of frame n does between its interrupt_enter and its interrupt_exit
static void (*handler)(int n);
// set by a handler which leaves by longjmp: its frame sends no interrupt_exit
static jmp_buf* leave_to;

// a signal which only stops the thread
#define SUSPEND_FRAME (-1)
// whether its reply is read while the server still holds the thread
static int suspend_overlaps;

static void frame(int n) {
	if (n == SUSPEND_FRAME) {
		if (suspend_overlaps) {
			settle = 0;
			wait_parked = 1;
		}
		answered(n, "interrupt_suspend",
			dserver_rpc_interrupt_suspend(0, 0, frame_address(depth + 1), SIGNAL_STACK, SIGNAL_STACK_SIZE));
		return;
	}

	const int outer = depth;
	const uint64_t at = frame_address(++depth);

	enter(n, at);
	if (handler) {
		handler(n);
	}
	depth = outer;
	if (leave_to) {
		jmp_buf* to = leave_to;
		leave_to = NULL;
		longjmp(*to, 1);
	}
	leave(n, at);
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

static jmp_buf into_handler;

// the nested handler leaves into the one it interrupted, which goes on and returns
static void jump_into_handler(int n) {
	if (n == 1) {
		if (setjmp(into_handler) == 0) {
			frame(2);
			failed("the nested handler returned");
		}
		depth = 1;
	} else {
		leave_to = &into_handler;
	}
}

static void nested_handler_jumps_out(void) {
	handler = jump_into_handler;
	signal_at[1] = 1;
	trap(0);
}

// the same while the outer handler waits for a call of its own: that call is abandoned, the next one is not it
static void jump_over_nested_call(int n) {
	if (n == 1) {
		if (setjmp(into_handler) == 0) {
			signal_at[receives + 1] = 2;
			trap(1);
			failed("the nested handler returned");
		}
		depth = 1;
		trap(1);
	} else {
		leave_to = &into_handler;
	}
}

static void nested_handler_jumps_over_a_call(void) {
	handler = jump_over_nested_call;
	signal_at[1] = 1;
	trap(0);
}

static void jumps_from_the_top(void) {
	jmp_buf landing;
	volatile int i;
	volatile int most = 0;

	for (i = 0; i < 2000; ++i) {
		if (setjmp(landing) == 0) {
			leave_to = &landing;
			frame(1);
		}
		if (model_server_records() > most) {
			most = model_server_records();
		}
	}
	if (most > 1) {
		failed("%d records after %d handlers left by longjmp", most, i);
	}
	trap(0);
	frame(1);
}

static void leave_over_call(int n) {
	(void)n;
	leave_to = &into_handler;
}

static void jump_over_interrupted_call(void) {
	if (setjmp(into_handler) == 0) {
		handler = leave_over_call;
		signal_at[1] = 1;
		trap(0);
		failed("the handler returned");
	}
	handler = NULL;
	trap(0);
	frame(1);
}

static void suspend_handler_jumps_out(void) {
	jmp_buf landing;

	model_server_suspend_next_enter();
	if (setjmp(landing) == 0) {
		leave_to = &landing;
		frame(1);
	}
	frame(1);
	if (model_server_parks() != 1) {
		failed("the suspend left in flight was ended %d times, not once", model_server_parks());
	}
}

static void exit_without_enter(void) {
	const int status = dserver_rpc_interrupt_exit(frame_address(1));
	if (status != -EINVAL) {
		failed("interrupt_exit without interrupt_enter: %d", status);
	}
	trap(0);
}

static void exit_of_another_frame(int n) {
	const int status = dserver_rpc_interrupt_exit(frame_address(n + 1));
	if (status != -EINVAL) {
		failed("interrupt_exit of a frame with no record: %d", status);
	}
}

static void exit_of_a_frame_never_entered(void) {
	handler = exit_of_another_frame;
	frame(1);
}

// a handler without SA_ONSTACK stays open under one on the signal stack, although its address is lower
static void signal_stack_over_ordinary(void) {
	enter(1, ORDINARY_STACK);
	frame(2);
	leave(1, ORDINARY_STACK);
}

static void left_on_the_ordinary_stack(void) {
	enter(1, ORDINARY_STACK - 0x100);
	enter(1, ORDINARY_STACK);
	if (model_server_records() != 1) {
		failed("%d records, the left one among them", model_server_records());
	}
	leave(1, ORDINARY_STACK);
}

// no signal stack and every frame below the last one: nothing shows that any of them is gone
static void deeper_than_any_signal_stack(void) {
	int i;

	for (i = 1; i <= 200; ++i) {
		answered(i, "interrupt_enter", dserver_rpc_interrupt_enter(ORDINARY_STACK - 0x100 * i, 0, 0));
	}
	if (model_server_records() != 128 || model_server_states() != 128) {
		failed("%d records and %d signal states, the bound is 128", model_server_records(), model_server_states());
	}
	if (strstr(model_server_log(), "too many open interrupt_enter records") == NULL) {
		failed("records were dropped without a word");
	}
	trap(0);
	answered(0, "interrupt_enter", dserver_rpc_interrupt_enter(ORDINARY_STACK, 0, 0));
	leave(0, ORDINARY_STACK);
}

static void suspend_over_answered_call(void) {
	signal_at[1] = SUSPEND_FRAME;
	trap(0);
	pushed_once();
}

static void suspend_over_enter(void) {
	signal_at[1] = 1;
	signal_at[2] = SUSPEND_FRAME;
	trap(0);
}

static void suspend_over_exit(void) {
	signal_at[1] = 1;
	signal_at[4] = SUSPEND_FRAME;
	trap(0);
}

static void suspend_answered_while_held(void) {
	model_server_hold_trap();
	model_server_answer_trap_in_suspend();
	signal_at[1] = SUSPEND_FRAME;
	trap(0);
}

static void suspend_foreign_then_own_held(void) {
	model_server_hold_trap();
	model_server_park_next_exit();
	model_server_leak_trap_in_suspend();
	suspend_overlaps = 1;
	signal_at[1] = SUSPEND_FRAME;
	trap(0);
	pushed_once();
	if (!model_server_parked_until_push()) {
		failed("the push did not overlap the parked interrupt_suspend");
	}
}

static void suspend_in_handler(int n) {
	(void)n;
	model_server_hold_trap();
	model_server_leak_trap_in_suspend();
	signal_at[receives + 1] = SUSPEND_FRAME;
	trap(1);
}

static void suspend_foreign_then_own_nested(void) {
	handler = suspend_in_handler;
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
	{ "interrupt_suspend over an answered call", suspend_over_answered_call },
	{ "interrupt_suspend over the handler's interrupt_enter", suspend_over_enter },
	{ "interrupt_suspend over the handler's interrupt_exit", suspend_over_exit },
	{ "interrupt_suspend: the interrupted call is answered while the thread is held", suspend_answered_while_held },
	{ "interrupt_suspend: foreign reply then own, pushed back while the thread is held", suspend_foreign_then_own_held },
	{ "interrupt_suspend: foreign reply then own, inside an outer handler's call", suspend_foreign_then_own_nested },
	{ "nested handler leaves by longjmp: the call under the outer one gets its reply", nested_handler_jumps_out },
	{ "nested handler leaves by longjmp over a call: that reply goes to no later call", nested_handler_jumps_over_a_call },
	{ "2000 handlers leave by longjmp from the top level: the records do not grow", jumps_from_the_top },
	{ "handler leaves by longjmp over the call it interrupted: the next call gets its own reply", jump_over_interrupted_call },
	{ "suspend handler leaves by longjmp: the next exit ends the suspend in flight", suspend_handler_jumps_out },
	{ "interrupt_exit without interrupt_enter is refused", exit_without_enter },
	{ "interrupt_exit of a frame with no record leaves the open one", exit_of_a_frame_never_entered },
	{ "a handler on the ordinary stack stays open under one on the signal stack", signal_stack_over_ordinary },
	{ "a handler left on the ordinary stack is dropped by the next one there", left_on_the_ordinary_stack },
	{ "handlers nested without end: the records stop at the bound, with a warning", deeper_than_any_signal_stack },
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
		if (model_server_records() != 0 || model_server_states() != 0) {
			failed("left behind: %d records, %d signal states", model_server_records(), model_server_states());
		}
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
