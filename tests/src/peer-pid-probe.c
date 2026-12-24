/* peer-pid-probe.c - LOCAL_PEERPID names the process that has the other end, of any connected local socket.
 *
 * START_AI_HEADER
 * MODULE: tests/src/peer-pid-probe.c
 * PURPOSE: XNU (uipc_usrreq.c) answers from the socket connected to the asked one: the process which last used it,
 *   for a stream and a datagram socket alike, and ENOTCONN when there is none.
 *   socket pairs of one process: its own pid, at both ends, datagram included.
 *   no peer: an unconnected socket, and a pair whose other end is closed, give ENOTCONN.
 *   fork: the pair made by the parent, the other end used and kept by the child: the child's pid, stream and datagram.
 *   accept: the parent listens and connects, the child accepts: the child's pid.
 * INTERFACE: no arguments. One line per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK peer-pid: all checks
 *   PROBE-FAIL peer-pid: <n> checks failed
 * END_AI_HEADER
 */
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;

static void say(const char* format, ...) __attribute__((format(printf, 1, 2)));

static void say(const char* format, ...) {
	char line[300];
	va_list arguments;
	int n;

	va_start(arguments, format);
	n = vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	if (n >= (int)sizeof(line)) {
		n = (int)sizeof(line) - 1;
		line[n - 1] = '\n';
	}
	(void)!write(STDOUT_FILENO, line, (size_t)n);
}

/* the answer is the pid wanted, or wanted is 0 and the answer is the error */
static void expect(int fd, int option, pid_t wanted, int error_wanted, const char* what) {
	pid_t got = -1;
	socklen_t length = sizeof(got);
	int error = getsockopt(fd, SOL_LOCAL, option, &got, &length) == 0 ? 0 : errno;
	int ok = error == error_wanted && (error != 0 || got == wanted);

	say("peer-pid: %s %s (errno %d, pid %d, wanted errno %d, pid %d)\n", ok ? "ok  " : "FAIL", what, error,
		(int)got, error_wanted, (int)wanted);
	if (!ok) {
		++failures;
	}
}

static void own_pair(int type, const char* what) {
	int ends[2];

	if (socketpair(AF_UNIX, type, 0, ends) != 0) {
		say("peer-pid: FAIL %s: socketpair: %d\n", what, errno);
		++failures;
		return;
	}
	expect(ends[0], LOCAL_PEERPID, getpid(), 0, what);
	expect(ends[1], LOCAL_PEERPID, getpid(), 0, what);
	expect(ends[0], LOCAL_PEEREPID, getpid(), 0, what);
	close(ends[1]);
	if (type == SOCK_STREAM) {
		expect(ends[0], LOCAL_PEERPID, 0, ENOTCONN, "stream pair, the other end closed");
	}
	close(ends[0]);
}

/* the child takes the second end, uses it and keeps it until the parent has asked */
static void forked_pair(int type, const char* what) {
	int ends[2], hold[2];
	char byte = 'c';
	pid_t child;

	if (socketpair(AF_UNIX, type, 0, ends) != 0 || pipe(hold) != 0) {
		say("peer-pid: FAIL %s: setup: %d\n", what, errno);
		++failures;
		return;
	}
	child = fork();
	if (child == 0) {
		close(hold[1]);
		close(ends[0]);
		(void)!write(ends[1], &byte, 1);
		(void)!read(hold[0], &byte, 1);
		_exit(0);
	}
	close(hold[0]);
	close(ends[1]);
	if (child > 0 && read(ends[0], &byte, 1) == 1) {
		expect(ends[0], LOCAL_PEERPID, child, 0, what);
	} else {
		say("peer-pid: FAIL %s: no child: %d\n", what, errno);
		++failures;
	}
	close(hold[1]);
	waitpid(child, NULL, 0);
	close(ends[0]);
}

static void accepted(void) {
	struct sockaddr_un address;
	int listener, connection, hold[2];
	char byte = 'c';
	pid_t child;

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	snprintf(address.sun_path, sizeof(address.sun_path), "/tmp/peer-pid-probe.%d", (int)getpid());
	unlink(address.sun_path);
	listener = socket(AF_UNIX, SOCK_STREAM, 0);
	if (bind(listener, (struct sockaddr*)&address, sizeof(address)) != 0 || listen(listener, 1) != 0 || pipe(hold) != 0) {
		say("peer-pid: FAIL accept: setup: %d\n", errno);
		++failures;
		return;
	}
	child = fork();
	if (child == 0) {
		int accepted_end;

		close(hold[1]);
		accepted_end = accept(listener, NULL, NULL);
		(void)!write(accepted_end, &byte, 1);
		(void)!read(hold[0], &byte, 1);
		_exit(0);
	}
	close(hold[0]);
	connection = socket(AF_UNIX, SOCK_STREAM, 0);
	if (child > 0 && connect(connection, (struct sockaddr*)&address, sizeof(address)) == 0 &&
		read(connection, &byte, 1) == 1) {
		expect(connection, LOCAL_PEERPID, child, 0, "accepted by the child");
	} else {
		say("peer-pid: FAIL accept: no connection: %d\n", errno);
		++failures;
	}
	close(hold[1]);
	waitpid(child, NULL, 0);
	close(connection);
	close(listener);
	unlink(address.sun_path);
}

int main(void) {
	int lonely;

	alarm(30);
	signal(SIGPIPE, SIG_IGN);
	own_pair(SOCK_STREAM, "stream pair of one process");
	own_pair(SOCK_DGRAM, "datagram pair of one process");
	lonely = socket(AF_UNIX, SOCK_DGRAM, 0);
	expect(lonely, LOCAL_PEERPID, 0, ENOTCONN, "unconnected datagram socket");
	close(lonely);
	lonely = socket(AF_UNIX, SOCK_STREAM, 0);
	expect(lonely, LOCAL_PEERPID, 0, ENOTCONN, "unconnected stream socket");
	close(lonely);
	forked_pair(SOCK_STREAM, "stream pair, the other end in the child");
	forked_pair(SOCK_DGRAM, "datagram pair, the other end in the child");
	accepted();
	if (failures == 0) {
		say("PROBE-OK peer-pid: all checks\n");
		return 0;
	}
	say("PROBE-FAIL peer-pid: %d checks failed\n", failures);
	return 3;
}
