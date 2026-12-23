/* msg-x-probe.c - several datagrams in one call.
 *
 * START_AI_HEADER
 * MODULE: tests/src/msg-x-probe.c
 * PURPOSE: recvmsg_x and sendmsg_x (XNU bsd/kern/uipc_syscalls.c) on loopback UDP: counts, lengths and addresses,
 *   only the first receive blocks, a truncated datagram ends the batch, bad arguments are refused, and sending a
 *   descriptor under GUARD_SOCKET_IPC kills the sender (XNU bsd/kern/kern_guarded.c, fd_guard_ast) and sends nothing.
 * INTERFACE: no arguments. One line per failed check, then one verdict line, exit 0 or 3:
 *   PROBE-OK msg-x: all checks
 *   PROBE-FAIL msg-x: <n> of <m> checks
 * END_AI_HEADER
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "msg-x"
#define DATA_FILE "/tmp/msg-x-probe.dat"
#define SLOTS 5
#define GUARD_DUP (1u << 1)
#define GUARD_SOCKET_IPC (1u << 2)

/* struct msghdr_x of XNU bsd/sys/socket.h, which the public SDK does not declare */
struct message_x {
	void* name;
	socklen_t namelen;
	struct iovec* iov;
	int iovlen;
	void* control;
	socklen_t controllen;
	int flags;
	size_t datalen;
};

extern ssize_t recvmsg_x(int s, struct message_x* messages, unsigned int count, int flags);
extern ssize_t sendmsg_x(int s, struct message_x* messages, unsigned int count, int flags);
extern int guarded_open_np(const char* path, const uint64_t* guard, unsigned int guardflags, int flags, ...);
extern int guarded_close_np(int fd, const uint64_t* guard);

static int checks;
static int failures;

/* START_HELPERS */
static void check(int ok, const char* what, long value) {
	checks++;
	if (ok)
		return;
	failures++;
	printf("  failed: %s (value %ld, errno %d)\n", what, value, errno);
}

struct batch {
	struct message_x message[SLOTS];
	struct iovec iov[SLOTS];
	struct sockaddr_in from[SLOTS];
	char data[SLOTS][16];
};

/* room for length bytes in every slot, with an address buffer when receiving */
static void prepare(struct batch* batch, size_t length, int want_names) {
	memset(batch, 0, sizeof(*batch));
	for (int i = 0; i < SLOTS; i++) {
		batch->iov[i].iov_base = batch->data[i];
		batch->iov[i].iov_len = length;
		batch->message[i].iov = &batch->iov[i];
		batch->message[i].iovlen = 1;
		if (want_names) {
			batch->message[i].name = &batch->from[i];
			batch->message[i].namelen = sizeof(batch->from[i]);
		}
	}
}

static void put(struct batch* batch, int slot, const char* text) {
	batch->iov[slot].iov_len = strlen(text);
	memcpy(batch->data[slot], text, strlen(text));
}

static int udp_pair(int* sender, int* receiver) {
	struct sockaddr_in address;
	socklen_t length = sizeof(address);

	*sender = socket(AF_INET, SOCK_DGRAM, 0);
	*receiver = socket(AF_INET, SOCK_DGRAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_len = sizeof(address);
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	return *sender >= 0 && *receiver >= 0
		&& bind(*receiver, (struct sockaddr*)&address, sizeof(address)) == 0
		&& getsockname(*receiver, (struct sockaddr*)&address, &length) == 0
		&& connect(*sender, (struct sockaddr*)&address, sizeof(address)) == 0;
}
/* END_HELPERS */

/* START_BATCHES */
static void batches(int sender, int receiver) {
	static const char* const words[3] = { "a", "bb", "ccc" };
	struct batch out, in;
	ssize_t result;

	prepare(&out, 16, 0);
	for (int i = 0; i < 3; i++)
		put(&out, i, words[i]);
	errno = 0;
	result = sendmsg_x(sender, out.message, 3, 0);
	check(result == 3, "three datagrams are sent", result);
	for (int i = 0; i < 3; i++)
		check(out.message[i].datalen == strlen(words[i]), "the length sent is reported", (long)out.message[i].datalen);
	usleep(200000);

	prepare(&in, 16, 1);
	errno = 0;
	result = recvmsg_x(receiver, in.message, SLOTS, 0);
	check(result == 3, "one call takes all three and does not wait for more", result);
	for (int i = 0; i < 3; i++) {
		check(in.message[i].datalen == strlen(words[i]) && memcmp(in.data[i], words[i], strlen(words[i])) == 0,
			"each datagram keeps its own buffer and length", (long)in.message[i].datalen);
		check(in.message[i].namelen == sizeof(struct sockaddr_in) && in.from[i].sin_family == AF_INET
			&& in.from[i].sin_addr.s_addr == htonl(INADDR_LOOPBACK), "each sender address arrives",
			(long)in.message[i].namelen);
	}
	check(in.message[3].datalen == 0, "an unused slot reports no data", (long)in.message[3].datalen);

	prepare(&in, 16, 0);
	errno = 0;
	result = recvmsg_x(receiver, in.message, SLOTS, MSG_DONTWAIT);
	check(result == -1 && errno == EAGAIN, "an empty socket does not block with MSG_DONTWAIT", result);

	prepare(&out, 16, 0);
	put(&out, 0, "12345678");
	put(&out, 1, "xy");
	result = sendmsg_x(sender, out.message, 2, 0);
	check(result == 2, "two datagrams are sent", result);
	usleep(200000);

	prepare(&in, 4, 0);
	result = recvmsg_x(receiver, in.message, SLOTS, 0);
	check(result == 1 && (in.message[0].flags & MSG_TRUNC) != 0 && in.message[0].datalen == 4,
		"a truncated datagram ends the batch", result);
	prepare(&in, 4, 0);
	result = recvmsg_x(receiver, in.message, SLOTS, 0);
	check(result == 1 && in.message[0].datalen == 2 && in.message[0].flags == 0, "the next one is still there", result);
}
/* END_BATCHES */

/* START_REFUSALS */
static void refusals(int sender, int receiver) {
	struct batch batch;
	ssize_t result;
	int file;

	prepare(&batch, 1, 0);
	errno = 0;
	result = sendmsg_x(sender, batch.message, 0, 0);
	check(result == -1 && errno == EINVAL, "sending no messages", result);
	errno = 0;
	result = recvmsg_x(receiver, batch.message, 0, 0);
	check(result == -1 && errno == EINVAL, "receiving no messages", result);
	errno = 0;
	result = recvmsg_x(receiver, batch.message, 1, MSG_OOB);
	check(result == -1 && errno == EOPNOTSUPP, "a receive flag outside the set", result);

	batch.message[1].flags = 1;
	errno = 0;
	result = sendmsg_x(sender, batch.message, 2, 0);
	check(result == -1 && errno == EINVAL, "flags set on a message to send", result);
	errno = 0;
	result = recvmsg_x(receiver, batch.message, 2, MSG_DONTWAIT);
	check(result == -1 && errno == EINVAL, "flags set on a message to receive", result);
	errno = 0;
	result = recvmsg_x(receiver, batch.message, 1, MSG_DONTWAIT);
	check(result == -1 && errno == EAGAIN, "a refused call sent nothing", result);

	batch.message[1].flags = 0;
	file = open(DATA_FILE, O_CREAT | O_RDWR | O_TRUNC, 0644);
	errno = 0;
	result = sendmsg_x(file, batch.message, 1, 0);
	check(file >= 0 && result == -1 && errno == ENOTSOCK, "a file is not a socket", result);
	close(file);
	unlink(DATA_FILE);
}
/* END_REFUSALS */

/* START_GUARDED_RIGHTS */
/* the sender: exits 1 if the guarded file did not open, 2 if the call returned */
static void send_guarded(int socket) {
	static const uint64_t guard = 0x1122334455667788ull;
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct batch batch;
	int fd = guarded_open_np(DATA_FILE, &guard, GUARD_DUP | GUARD_SOCKET_IPC, O_CREAT | O_RDWR | O_CLOEXEC, 0644);

	if (fd < 0)
		_exit(1);

	memset(&control, 0, sizeof(control));
	control.header.cmsg_level = SOL_SOCKET;
	control.header.cmsg_type = SCM_RIGHTS;
	control.header.cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(&control.header), &fd, sizeof(fd));
	prepare(&batch, 1, 0);
	batch.message[0].control = control.space;
	batch.message[0].controllen = sizeof(control.space);
	sendmsg_x(socket, batch.message, 1, 0);
	_exit(2);
}

static void guarded_rights(void) {
	int pair[2];
	int status = 0;
	char byte;
	ssize_t result;
	pid_t child;

	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) != 0) {
		check(0, "a socket pair", -1);
		return;
	}

	child = fork();
	if (child == 0)
		send_guarded(pair[0]);
	check(child > 0 && waitpid(child, &status, 0) == child, "a child that sends", child);
	check(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "sending a guarded descriptor kills the sender", status);

	errno = 0;
	result = recv(pair[1], &byte, sizeof(byte), MSG_DONTWAIT);
	check(result == -1 && errno == EAGAIN, "a guarded descriptor does not travel", result);

	close(pair[0]);
	close(pair[1]);
	unlink(DATA_FILE);
}
/* END_GUARDED_RIGHTS */

int main(void) {
	int sender, receiver;

	setvbuf(stdout, NULL, _IOLBF, 0);
	// a receive that blocks by mistake ends the probe instead of hanging it
	alarm(30);

	if (udp_pair(&sender, &receiver)) {
		batches(sender, receiver);
		refusals(sender, receiver);
	} else {
		check(0, "a loopback pair", -1);
	}
	guarded_rights();

	if (failures) {
		printf("PROBE-FAIL " NAME ": %d of %d checks\n", failures, checks);
		return 3;
	}
	printf("PROBE-OK " NAME ": all checks\n");
	return 0;
}
