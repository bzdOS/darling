// Host check of the generated RPC client wrappers: no guest, no server.
// The hooks below are stubs; the send hook plays the server and queues datagrams on the client's socket
// before the wrapper starts to receive. Built and run by rpc-own-reply-check.sh.
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <darlingserver/rpc-supplement.h>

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
static int server_socket_fd = -1;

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

static void serve(const void* call, size_t length);
static int interruptions;

static long int dserver_rpc_hooks_send_message(int socket, const struct msghdr* message) {
	ssize_t ret = sendmsg(socket, message, 0);
	if (ret < 0) {
		return -errno;
	}
	serve(message->msg_iov->iov_base, message->msg_iov->iov_len);
	return ret;
}

static long int dserver_rpc_hooks_receive_message(int socket, struct msghdr* message) {
	ssize_t ret;
	if (interruptions > 0) {
		--interruptions;
		return -EINTR;
	}
	ret = recvmsg(socket, message, 0);
	return ret < 0 ? -errno : ret;
}

#define PUSHED_MAX 8
static struct pushed {
	int number;
	size_t length;
	int descriptors;
	int behind_exit;
} pushed[PUSHED_MAX];
static int pushed_count;

static void dserver_rpc_hooks_push_reply(int socket, const struct msghdr* reply, size_t size) {
	const struct cmsghdr* cmsg = CMSG_FIRSTHDR(reply);
	(void)socket;
	if (pushed_count >= PUSHED_MAX) {
		abort();
	}
	memcpy(&pushed[pushed_count].number, reply->msg_iov->iov_base, sizeof(int));
	pushed[pushed_count].length = size;
	pushed[pushed_count].descriptors = (cmsg && cmsg->cmsg_type == SCM_RIGHTS) ? (int)((cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int)) : 0;
	pushed[pushed_count].behind_exit = 0;
	++pushed_count;
}

static void dserver_rpc_hooks_push_reply_behind_exit(int socket, const struct msghdr* reply, size_t size) {
	dserver_rpc_hooks_push_reply(socket, reply, size);
	pushed[pushed_count - 1].behind_exit = 1;
}

// a reply that leaves the protocol unusable: the real hooks abort, here the wrapper is left the same way
static jmp_buf fatal_jump;
static int fatal_armed;
static int fatal_count;

static void dserver_rpc_hooks_fatal(const char* what, long int code) {
	++fatal_count;
	log_line("FATAL: %s code=%ld\n", what, code);
	if (!fatal_armed) {
		fputs(log_text, stdout);
		exit(1);
	}
	longjmp(fatal_jump, 1);
}

#include "rpc.c"

// one datagram the fake server answers with
struct datagram {
	unsigned char bytes[256];
	size_t length;
	int with_descriptor;
	// append to the reply the token the request carried, or a value no frame of this process has
	enum { token_none, token_own, token_other } token;
};

static struct datagram script[8];
static int script_length;

static void queue(const void* bytes, size_t length, int with_descriptor, int token) {
	struct datagram* d = &script[script_length++];
	memset(d->bytes, 0, sizeof(d->bytes));
	memcpy(d->bytes, bytes, length);
	d->length = length;
	d->with_descriptor = with_descriptor;
	d->token = token;
}

// a complete reply of the given call, zeroed past the header
static void queue_reply(int number, size_t length, int code, int with_descriptor, int token) {
	unsigned char bytes[256] = {0};
	dserver_rpc_replyhdr_t header = {0};
	header.number = number;
	header.code = code;
	memcpy(bytes, &header, sizeof(header));
	queue(bytes, length, with_descriptor, token);
}

// the last request, the token included
static size_t request_length;
static char request_bytes[1024];

static void serve(const void* call, size_t length) {
	char* buffer = request_bytes;
	struct sockaddr_un from;
	socklen_t from_length = sizeof(from);
	int descriptor = open("/dev/null", O_RDONLY);
	ssize_t received;
	int i;

	(void)call;
	(void)length;
	received = recvfrom(server_socket_fd, buffer, sizeof(request_bytes), 0, (struct sockaddr*)&from, &from_length);
	if (received < 0) {
		perror("fake server: recvfrom");
		exit(2);
	}
	request_length = received;

	for (i = 0; i < script_length; ++i) {
		struct datagram* d = &script[i];
		unsigned char bytes[sizeof(d->bytes) + sizeof(uint64_t)];
		struct iovec iov = { bytes, d->length };
		union {
			struct cmsghdr header;
			char space[CMSG_SPACE(sizeof(int))];
		} control;
		struct msghdr message = { 0 };

		memcpy(bytes, d->bytes, d->length);
		// only a request with a token gets one back
		if (d->token != token_none && request_length == sizeof(dserver_rpc_call_interrupt_enter_t) + sizeof(uint64_t)) {
			uint64_t token;
			memcpy(&token, buffer + sizeof(dserver_rpc_callhdr_t), sizeof(token));
			if (d->token == token_other) {
				token += 4096;
			}
			memcpy(bytes + d->length, &token, sizeof(token));
			iov.iov_len += sizeof(token);
		}

		message.msg_name = &from;
		message.msg_namelen = from_length;
		message.msg_iov = &iov;
		message.msg_iovlen = 1;
		if (d->with_descriptor) {
			memset(&control, 0, sizeof(control));
			message.msg_control = control.space;
			message.msg_controllen = sizeof(control.space);
			control.header.cmsg_level = SOL_SOCKET;
			control.header.cmsg_type = SCM_RIGHTS;
			control.header.cmsg_len = CMSG_LEN(sizeof(int));
			memcpy(CMSG_DATA(&control.header), &descriptor, sizeof(int));
		}
		if (sendmsg(server_socket_fd, &message, 0) < 0) {
			perror("fake server: sendmsg");
			exit(2);
		}
	}

	close(descriptor);
}

static int open_descriptors(void) {
	int count = 0;
	int i;
	for (i = 0; i < 256; ++i) {
		if (fcntl(i, F_GETFD) >= 0) {
			++count;
		}
	}
	return count;
}

static int socket_is_empty(void) {
	char buffer[256];
	ssize_t ret = recv(client_socket, buffer, sizeof(buffer), MSG_DONTWAIT);
	int empty = ret < 0;
	while (ret >= 0) {
		ret = recv(client_socket, buffer, sizeof(buffer), MSG_DONTWAIT);
	}
	return empty;
}

static int cases;
static int failures;
static int descriptors_before;

static void begin(void) {
	script_length = 0;
	pushed_count = 0;
	interruptions = 0;
	fatal_armed = 0;
	fatal_count = 0;
	log_text[0] = '\0';
	descriptors_before = open_descriptors();
}

static void expect(const char* name, int condition, const char* what) {
	if (!condition) {
		printf("  %s: not true: %s\n", name, what);
	}
}

#define CHECK(condition) do { if (!(condition)) { ok = 0; expect(name, 0, #condition); } } while (0)

static void end(const char* name, int ok) {
	int leaked = open_descriptors() - descriptors_before;
	if (leaked != 0) {
		ok = 0;
		printf("  %s: descriptors left open: %d\n", name, leaked);
	}
	++cases;
	if (!ok) {
		++failures;
	}
	printf("%s %s\n", ok ? "ok  " : "FAIL", name);
	if (!ok || getenv("VERBOSE")) {
		fputs(log_text, stdout);
	}
}

// what a datagram left over by another wait looks like: 8 bytes that claim to be a get_tracer reply,
// which is longer than that
static void queue_stray(void) {
	int bytes[2] = { dserver_callnum_get_tracer, (int)getpid() };
	queue(bytes, sizeof(bytes), 0, token_none);
}

static void check_interrupt_enter(void) {
	const char* name = "interrupt_enter: stray, short, another call's reply, outer frame's reply, own";
	int ok = 1;
	int status;

	begin();
	interruptions = 1;
	queue_stray();
	queue("abc", 3, 0, token_none);
	queue_reply(dserver_callnum_mach_msg_overwrite, sizeof(dserver_rpc_reply_mach_msg_overwrite_t), 0, 0, token_none);
	queue_reply(dserver_callnum_interrupt_enter, sizeof(dserver_rpc_reply_interrupt_enter_t), 77, 0, token_other);
	queue_reply(dserver_callnum_interrupt_enter, sizeof(dserver_rpc_reply_interrupt_enter_t), 0, 0, token_own);
	status = dserver_rpc_interrupt_enter(0x7000, 0x1000, 0x8000);

	CHECK(status == 0);
	// the header, the token, then the frame and the signal stack, where the server class reads them
	const dserver_call_interrupt_enter_t sent = { .frame = 0x7000, .stack_base = 0x1000, .stack_size = 0x8000 };
	CHECK(memcmp(request_bytes + sizeof(dserver_rpc_callhdr_t) + sizeof(uint64_t), &sent, sizeof(sent)) == 0);
	CHECK(pushed_count == 2);
	CHECK(pushed[0].number == dserver_callnum_mach_msg_overwrite);
	CHECK(pushed[0].length == sizeof(dserver_rpc_reply_mach_msg_overwrite_t));
	CHECK(pushed[1].number == dserver_callnum_interrupt_enter);
	// handed back with its token, so the outer frame still recognizes it
	CHECK(pushed[1].length == sizeof(dserver_rpc_reply_interrupt_enter_t) + sizeof(uint64_t));
	CHECK(request_length == sizeof(dserver_rpc_call_interrupt_enter_t) + sizeof(uint64_t));
	CHECK(socket_is_empty());
	CHECK(strstr(log_text, "STRAY MESSAGE IGNORED: number=6 (expected 14)") != NULL);
	end(name, ok);
}

static void check_interrupt_exit(void) {
	const char* name = "interrupt_exit: another call's reply, own";
	int ok = 1;
	int status;

	begin();
	queue_reply(dserver_callnum_mach_msg_overwrite, sizeof(dserver_rpc_reply_mach_msg_overwrite_t), 0, 0, token_none);
	queue_reply(dserver_callnum_interrupt_exit, sizeof(dserver_rpc_reply_interrupt_exit_t), 0, 0, token_none);
	status = dserver_rpc_interrupt_exit(0x7000);

	CHECK(status == 0);
	const dserver_call_interrupt_exit_t sent = { .frame = 0x7000 };
	CHECK(request_length == sizeof(dserver_rpc_call_interrupt_exit_t));
	CHECK(memcmp(request_bytes + sizeof(dserver_rpc_callhdr_t), &sent, sizeof(sent)) == 0);
	CHECK(pushed_count == 1);
	CHECK(pushed[0].number == dserver_callnum_mach_msg_overwrite);
	CHECK(pushed[0].behind_exit == 1);
	CHECK(socket_is_empty());
	end(name, ok);
}

static void check_pushed_descriptor(void) {
	const char* name = "interrupt_enter: stray, another call's reply with a descriptor, own";
	int ok = 1;
	int status;

	begin();
	// a message without ancillary data first: the next receive must offer the whole control buffer again
	queue_stray();
	queue_reply(dserver_callnum_kqchan_mach_port_open, sizeof(dserver_rpc_reply_kqchan_mach_port_open_t), 0, 1, token_none);
	queue_reply(dserver_callnum_interrupt_enter, sizeof(dserver_rpc_reply_interrupt_enter_t), 0, 0, token_own);
	status = dserver_rpc_interrupt_enter(0, 0, 0);

	CHECK(status == 0);
	CHECK(pushed_count == 1);
	CHECK(pushed[0].descriptors == 1);
	CHECK(socket_is_empty());
	end(name, ok);
}

// the descriptor comes with the first datagram of the wait: the server gets its own copy, the client closes this one
static void check_pushed_descriptor_first(void) {
	const char* name = "interrupt_enter: another call's reply with a descriptor first, own";
	int ok = 1;
	int status;

	begin();
	queue_reply(dserver_callnum_kqchan_mach_port_open, sizeof(dserver_rpc_reply_kqchan_mach_port_open_t), 0, 1, token_none);
	queue_reply(dserver_callnum_interrupt_enter, sizeof(dserver_rpc_reply_interrupt_enter_t), 0, 0, token_own);
	status = dserver_rpc_interrupt_enter(0, 0, 0);

	CHECK(status == 0);
	CHECK(pushed_count == 1);
	CHECK(pushed[0].descriptors == 1);
	CHECK(socket_is_empty());
	end(name, ok);
}

static void check_ordinary_call(void) {
	const char* name = "thread_self_trap: stray, short, stray with a descriptor, own";
	int ok = 1;
	int status;
	unsigned int port = 0;
	dserver_rpc_reply_thread_self_trap_t own;

	begin();
	queue_stray();
	queue("abc", 3, 0, token_none);
	queue("0123456789abcdefghij", 20, 1, token_none);
	memset(&own, 0, sizeof(own));
	own.header.number = dserver_callnum_thread_self_trap;
	own.body.port_name = 1234;
	queue(&own, sizeof(own), 0, token_none);
	status = dserver_rpc_thread_self_trap(&port);

	CHECK(status == 0);
	CHECK(port == 1234);
	CHECK(pushed_count == 0);
	CHECK(socket_is_empty());
	end(name, ok);
}

// only the two calls around a handler may meet another call's reply: loud error, nothing handed back to the server
static void check_invariant(void) {
	const char* name = "thread_self_trap: complete reply of another call is an error";
	int ok = 1;
	int status;
	unsigned int port = 0;

	begin();
	queue_reply(dserver_callnum_mach_msg_overwrite, sizeof(dserver_rpc_reply_mach_msg_overwrite_t), 0, 0, token_none);
	status = dserver_rpc_thread_self_trap(&port);

	CHECK(status == dserver_rpc_hooks_get_communication_error_status());
	CHECK(pushed_count == 0);
	CHECK(strstr(log_text, "BAD RECEIVE MESSAGE: number=38 (expected 35)") != NULL);
	CHECK(socket_is_empty());
	end(name, ok);
}

// a server from before the token answers with the bare reply: the client says why and stops, it does not wait
static void check_old_server(void) {
	const char* name = "interrupt_enter: an older server replies without the token";
	volatile int ok = 1;

	begin();
	queue_reply(dserver_callnum_interrupt_enter, sizeof(dserver_rpc_reply_interrupt_enter_t), 0, 0, token_none);
	fatal_armed = 1;
	if (setjmp(fatal_jump) == 0) {
		dserver_rpc_interrupt_enter(0, 0, 0);
	}
	fatal_armed = 0;

	CHECK(fatal_count == 1);
	CHECK(pushed_count == 0);
	CHECK(socket_is_empty());
	CHECK(strstr(log_text, "BAD RECEIVE MESSAGE: no frame token") != NULL);
	CHECK(strstr(log_text, "FATAL: interrupt_enter reply without frame token, old server") != NULL);
	end(name, ok);
}

// the wait ends when the socket does: no reply and no server must not loop
static void check_server_gone(void) {
	const char* name = "thread_self_trap: server socket closed";
	int ok = 1;
	int status;
	unsigned int port = 0;

	close(server_socket_fd);
	begin();
	status = dserver_rpc_thread_self_trap(&port);

	CHECK(status < 0);
	CHECK(socket_is_empty());
	end(name, ok);
}

static int bound_socket(const char* directory, const char* name, struct sockaddr_un* address) {
	int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	memset(address, 0, sizeof(*address));
	address->sun_family = AF_UNIX;
	snprintf(address->sun_path, sizeof(address->sun_path), "%s/%s", directory, name);
	if (fd < 0 || bind(fd, (struct sockaddr*)address, sizeof(*address)) < 0) {
		perror("bind");
		exit(2);
	}
	return fd;
}

int main(int argc, char** argv) {
	struct sockaddr_un client_address;
	struct timeval timeout = { 2, 0 };

	if (argc != 2) {
		return 2;
	}
	server_socket_fd = bound_socket(argv[1], "server", &server_address);
	client_socket = bound_socket(argv[1], "client", &client_address);
	// a wrapper that skips its own reply would otherwise wait for ever
	setsockopt(client_socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

	check_interrupt_enter();
	check_interrupt_exit();
	check_pushed_descriptor();
	check_pushed_descriptor_first();
	check_ordinary_call();
	check_invariant();
	check_old_server();
	check_server_gone();

	printf("RPC-OWN-REPLY-CHECK %s n=%d bad=%d\n", failures ? "FAIL" : "pass", cases, failures);
	return failures != 0;
}
