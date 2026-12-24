/* kqueue-listen-probe: the path of a local HTTP server. A listening socket and then the accepted one are watched with
 * EVFILT_READ by a thread that blocks in kevent64 with no timeout, on the same queue as the Mach port that wakes it.
 * The client is a thread of the server first, then another process. Cases: a connection made before the watch and one
 * made while the thread waits, level-triggered repetition, two in the backlog, the request read after accept (EAGAIN
 * before it arrives), the reply, EV_ONESHOT and end of stream. A watch also has to survive what happens to
 * descriptor numbers: one dup2'ed over, and one that another thread is closing. Prints KQL lines and a last line
 * PROBE-OK or PROBE-FAIL; a wait that never returns is reported by a watchdog with the name of the step. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define ROUNDS 20
#define HANG_SECONDS 15
#define LISTENER 0x11
#define PEER 0x22

struct order {
	int port;
	int delay_ms;
	char op; /* 'c' connect, 'q' quit */
};

struct client {
	const char* name;
	int orders;  /* write end */
	int answers; /* read end */
};

static int failures;
static char first_failure[200];
static const char* volatile step = "setup";
static volatile int steps;
static int kq;
static mach_port_t wake_port;
static char wake_buffer[256];
static int wakes_sent, wakes_seen;

static void check(int ok, const char* what, long got, long extra)
{
	if (!ok) {
		printf("KQL FAIL %s: %s (%ld, %ld)\n", step, what, got, extra);
		if (failures++ == 0)
			snprintf(first_failure, sizeof(first_failure), "%s: %s (%ld, %ld)", step, what, got, extra);
	}
}

static void begin(const char* name)
{
	step = name;
	steps++;
}

static void* watchdog(void* unused)
{
	int seen = -1;

	for (;;) {
		sleep(HANG_SECONDS);
		if (seen == steps) {
			printf("PROBE-FAIL timeout kqueue-listen nothing came back for %d s in step: %s\n", HANG_SECONDS, step);
			_exit(1);
		}
		seen = steps;
	}
	return NULL;
}

/* START_CLIENT */
/* connects when told, sends the request when told and then waits for the reply */
static void client_loop(int orders, int answers)
{
	struct order order;

	while (read(orders, &order, sizeof(order)) == sizeof(order) && order.op == 'c') {
		struct sockaddr_in name;
		char reply[4], go, result;
		int fd, got = 0, n;

		usleep(order.delay_ms * 1000);
		fd = socket(AF_INET, SOCK_STREAM, 0);
		memset(&name, 0, sizeof(name));
		name.sin_len = sizeof(name);
		name.sin_family = AF_INET;
		name.sin_port = order.port;
		name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		result = connect(fd, (struct sockaddr*)&name, sizeof(name)) == 0 ? 'c' : 'e';
		write(answers, &result, 1);
		if (result == 'c' && read(orders, &go, 1) == 1) {
			result = 'f';
			if (write(fd, "ping", 4) == 4) {
				while (got < 4 && (n = read(fd, reply + got, 4 - got)) > 0)
					got += n;
				if (got == 4 && memcmp(reply, "pong", 4) == 0)
					result = 'p';
			}
			write(answers, &result, 1);
		}
		close(fd);
	}
}

static int client_pipes[2];

static void* client_thread(void* unused)
{
	client_loop(client_pipes[0], client_pipes[1]);
	return NULL;
}

static void tell(const struct client* client, int port, int delay_ms)
{
	struct order order = { port, delay_ms, 'c' };

	check(write(client->orders, &order, sizeof(order)) == sizeof(order), "order to the client", errno, 0);
}

static char answer(const struct client* client)
{
	char result = 0;

	return read(client->answers, &result, 1) == 1 ? result : 0;
}
/* END_CLIENT */

/* START_PUMP */
static void watch(int fd, int flags, uint64_t cookie)
{
	struct kevent64_s change;

	EV_SET64(&change, fd, EVFILT_READ, flags, 0, 0, cookie, 0, 0);
	check(kevent64(kq, &change, 1, NULL, 0, 0, NULL) == 0, flags & EV_DELETE ? "delete" : "register", errno, fd);
}

static void send_wake(void)
{
	mach_msg_header_t message;
	kern_return_t kr;

	memset(&message, 0, sizeof(message));
	message.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	message.msgh_size = sizeof(message);
	message.msgh_remote_port = wake_port;
	kr = mach_msg(&message, MACH_SEND_MSG, sizeof(message), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	check(kr == 0, "wake message", kr, 0);
	wakes_sent++;
}

/* The next event of a socket, waited for the way a message pump waits: no timeout, wake messages taken on the way.
 * With `immediate` only what is pending now: 0 when no socket has anything. */
static int next_event(struct kevent64_s* event, int immediate)
{
	for (;;) {
		int n;

		memset(event, 0, sizeof(*event));
		n = kevent64(kq, NULL, 0, event, 1, immediate ? KEVENT_FLAG_IMMEDIATE : 0, NULL);
		if (n != 1)
			return n < 0 ? -errno : n;
		if (event->filter != EVFILT_MACHPORT)
			return 1;
		wakes_seen++;
	}
}

/* events of the listener may come first while it has more connections queued */
static int peer_event(struct kevent64_s* event)
{
	int n;

	do
		n = next_event(event, 0);
	while (n == 1 && event->udata == LISTENER);
	return n;
}
/* END_PUMP */

static int listening_socket(int* port)
{
	struct sockaddr_in name;
	socklen_t length = sizeof(name);
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	int one = 1;

	memset(&name, 0, sizeof(name));
	name.sin_len = sizeof(name);
	name.sin_family = AF_INET;
	name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	check(bind(fd, (struct sockaddr*)&name, length) == 0 && listen(fd, 8) == 0 &&
	          getsockname(fd, (struct sockaddr*)&name, &length) == 0,
	    "listening socket", errno, fd);
	*port = name.sin_port;
	return fd;
}

static int accept_one(int listener)
{
	struct sockaddr_storage name;
	socklen_t length = sizeof(name);
	int peer;

	memset(&name, 0, sizeof(name));
	peer = accept(listener, (struct sockaddr*)&name, &length);
	if (peer < 0) {
		/* the client would be left waiting for its go: nothing after this can be measured */
		printf("PROBE-FAIL kqueue-listen accept errno=%d in step: %s\n", errno, step);
		_exit(1);
	}
	check(name.ss_family == AF_INET && length == sizeof(struct sockaddr_in), "address from accept", name.ss_family,
	    length);
	length = sizeof(name);
	check(getpeername(peer, (struct sockaddr*)&name, &length) == 0 && name.ss_family == AF_INET, "getpeername", errno,
	    name.ss_family);
	check((fcntl(peer, F_GETFL) & O_NONBLOCK) != 0, "the accepted socket inherits O_NONBLOCK", fcntl(peer, F_GETFL), 0);
	return peer;
}

/* one request and its reply on an accepted connection, then the close of the client */
static void exchange(const struct client* client, int peer, int oneshot)
{
	struct kevent64_s event;
	char request[4];
	int n, got = 0;

	n = read(peer, request, 4);
	check(n == -1 && errno == EAGAIN, "read before the request says EAGAIN", n, errno);
	watch(peer, EV_ADD | (oneshot ? EV_ONESHOT : 0), PEER);
	check(write(client->orders, "g", 1) == 1, "go", errno, 0);

	n = peer_event(&event);
	check(n == 1 && event.udata == PEER && event.ident == (uint64_t)peer && event.filter == EVFILT_READ,
	    "event of the request", n, (long)event.ident);
	check(n == 1 && !(event.flags & EV_ERROR), "no EV_ERROR", event.flags, (long)event.data);
	if (oneshot) {
		check(n == 1 && (event.flags & EV_ONESHOT), "EV_ONESHOT comes back in the event", event.flags, 0);
		n = next_event(&event, 1);
		check(n == 0 || event.udata != PEER, "a one-shot watch fires once", n, (long)event.udata);
		watch(peer, EV_ADD, PEER);
	}
	while (got < 4) {
		n = read(peer, request + got, 4 - got);
		if (n > 0)
			got += n;
		else if (!(n < 0 && errno == EAGAIN) || peer_event(&event) != 1)
			break;
	}
	check(got == 4 && memcmp(request, "ping", 4) == 0, "request", got, errno);
	check(write(peer, "pong", 4) == 4, "reply", errno, 0);
	check(answer(client) == 'p', "the client got the reply", 0, 0);

	n = peer_event(&event);
	check(n == 1 && event.udata == PEER && (event.flags & EV_EOF), "EV_EOF after the client closed", n, event.flags);
	n = read(peer, request, 4);
	check(n == 0, "end of stream", n, errno);
	watch(peer, EV_DELETE, PEER);
	close(peer);
}

static void listener_event(int listener)
{
	struct kevent64_s event;
	int n = next_event(&event, 0);

	check(n == 1 && event.udata == LISTENER && event.ident == (uint64_t)listener && event.filter == EVFILT_READ,
	    "event of the listening socket", n, (long)event.ident);
	check(n == 1 && !(event.flags & (EV_EOF | EV_ERROR)), "no EV_EOF, no error", event.flags, (long)event.data);
}

static void serve(const struct client* client, int listener, int oneshot)
{
	exchange(client, accept_one(listener), oneshot);
}

static void cases(const struct client* client)
{
	static char names[3][64];
	struct kevent64_s event;
	int port, listener = listening_socket(&port);
	int i, n;

	snprintf(names[0], sizeof(names[0]), "%s: connected before the watch", client->name);
	snprintf(names[1], sizeof(names[1]), "%s: connects while the thread waits", client->name);
	snprintf(names[2], sizeof(names[2]), "%s: repeated connections", client->name);
	printf("KQL %s\n", client->name);

	begin(names[0]);
	tell(client, port, 0);
	check(answer(client) == 'c', "connect", errno, 0);
	watch(listener, EV_ADD, LISTENER);
	listener_event(listener);
	n = next_event(&event, 1);
	check(n == 1 && event.udata == LISTENER, "reported again until accept", n, (long)event.udata);
	serve(client, listener, 0);
	n = next_event(&event, 1);
	check(n == 0, "nothing pending after accept", n, (long)event.udata);

	begin(names[1]);
	send_wake();
	tell(client, port, 500);
	listener_event(listener);
	check(answer(client) == 'c', "connect", errno, 0);
	serve(client, listener, 0);

	for (i = 0; i < ROUNDS; i++) {
		begin(names[2]);
		if (i % 3 == 0)
			send_wake();
		tell(client, port, i % 2 ? 20 : 0);
		listener_event(listener);
		check(answer(client) == 'c', "connect", errno, i);
		serve(client, listener, i % 2);
	}
	watch(listener, EV_DELETE, LISTENER);
	close(listener);
}

static void backlog_of_two(const struct client* first, const struct client* second)
{
	struct kevent64_s event;
	int port, listener = listening_socket(&port);
	int peers[2], n;

	begin("two connections queued");
	watch(listener, EV_ADD, LISTENER);
	tell(first, port, 0);
	check(answer(first) == 'c', "first connect", errno, 0);
	tell(second, port, 0);
	check(answer(second) == 'c', "second connect", errno, 0);
	listener_event(listener);
	peers[0] = accept_one(listener);
	listener_event(listener);
	peers[1] = accept_one(listener);
	n = accept(listener, NULL, NULL);
	check(n == -1 && errno == EAGAIN, "no third connection", n, errno);
	n = next_event(&event, 1);
	check(n == 0, "nothing pending after both accepts", n, (long)event.udata);
	/* the queue is served in the order of the connects */
	exchange(first, peers[0], 0);
	exchange(second, peers[1], 0);
	watch(listener, EV_DELETE, LISTENER);
	close(listener);
}

/* START_NUMBERS_IN_MOTION */
/* A watch belongs to the file it was made for, not to its number: dropping one file by close or dup2 must not take
 * the watch of the file that has the number next. */

#define BUSY_SAMPLE 2000
#define BUSY_LIMIT (1 << 20)
#define BUSY_SECONDS 1.5

struct busy_queue {
	int kq;
	int pipes[2];
	struct kevent64_s* changes;
	int count;
	volatile int ready, go, entered, left;
};

struct closer {
	int fd;
	volatile int ready, go, closing;
};

static double now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1e6;
}

static void watch_on(int queue, int fd, const char* what)
{
	struct kevent64_s change;

	EV_SET64(&change, fd, EVFILT_READ, EV_ADD, 0, 0, 0, 0, 0);
	check(kevent64(queue, &change, 1, NULL, 0, 0, NULL) == 0, what, errno, fd);
}

static void expect_event(int queue, int fd, const char* what)
{
	struct timespec limit = { 3, 0 };
	struct kevent64_s event;
	int n;

	memset(&event, 0, sizeof(event));
	n = kevent64(queue, NULL, 0, &event, 1, 0, &limit);
	check(n == 1 && event.ident == (uint64_t)fd, what, n, n == 1 ? (long)event.ident : errno);
}

static void watch_after_dup2(void)
{
	int first[2], second[2], queue;

	begin("a watch on a number that dup2 gave to another file");
	queue = kqueue();
	check(pipe(first) == 0 && pipe(second) == 0, "pipes", errno, 0);
	watch_on(queue, first[0], "watch of the first file");
	check(dup2(second[0], first[0]) == first[0], "dup2", errno, first[0]);
	watch_on(queue, first[0], "watch of the second file");
	check(write(second[1], "x", 1) == 1, "write", errno, 0);
	expect_event(queue, first[0], "event of the second file");
	close(first[0]);
	close(first[1]);
	close(second[0]);
	close(second[1]);
	close(queue);
}

/* keeps the lock of a queue for as long as its change list takes */
static void* hold_queue(void* arg)
{
	struct busy_queue* busy = arg;

	busy->ready = 1;
	while (!busy->go)
		usleep(1000);
	busy->entered = 1;
	check(kevent64(busy->kq, busy->changes, busy->count, NULL, 0, 0, NULL) == 0, "changes of the busy queue", errno, 0);
	busy->left = 1;
	return NULL;
}

static void* close_number(void* arg)
{
	struct closer* closer = arg;

	closer->ready = 1;
	while (!closer->go)
		usleep(1000);
	closer->closing = 1;
	check(close(closer->fd) == 0, "close of the old descriptor", errno, closer->fd);
	return NULL;
}

/* The order of a server that starts while other threads close files: a socket is made, bound and watched before a
 * close() of another thread has returned. That close is kept unfinished by a queue which is busy with changes. */
static void watch_during_close(void)
{
	struct busy_queue busy = { 0 };
	struct closer closer = { 0 };
	struct sockaddr_in name;
	pthread_t holder, closing;
	int queue, listener, client, port, i, reused, at_once;
	double took;

	begin("a listening socket watched during a close of another thread");
	/* close() goes through the queues in the order of their numbers: the busy one comes first */
	busy.kq = kqueue();
	queue = kqueue();
	check(busy.kq >= 0 && queue > busy.kq, "order of the queues", busy.kq, queue);
	check(pipe(busy.pipes) == 0, "pipe", errno, 0);
	watch_on(busy.kq, busy.pipes[0], "watch of the busy queue");
	busy.changes = calloc(BUSY_LIMIT, sizeof(*busy.changes));
	if (busy.changes == NULL) {
		check(0, "memory for the changes", errno, 0);
		return;
	}
	for (i = 0; i < BUSY_LIMIT; i++)
		EV_SET64(&busy.changes[i], busy.pipes[0], EVFILT_READ, i % 2 ? EV_ENABLE : EV_DISABLE, 0, 0, 0, 0, 0);
	took = now();
	check(kevent64(busy.kq, busy.changes, BUSY_SAMPLE, NULL, 0, 0, NULL) == 0, "sample of changes", errno, 0);
	took = now() - took;
	busy.count = BUSY_LIMIT;
	if (took * BUSY_LIMIT > BUSY_SECONDS * BUSY_SAMPLE)
		busy.count = ((int)(BUSY_SAMPLE * BUSY_SECONDS / took) | 1) + 1;

	pthread_create(&holder, NULL, hold_queue, &busy);
	pthread_create(&closing, NULL, close_number, &closer);
	while (!busy.ready || !closer.ready)
		usleep(1000);
	/* opened after the threads are up, so that the lowest free number stays the one it leaves */
	closer.fd = dup(busy.pipes[1]);
	check(closer.fd >= 0, "dup", errno, 0);
	busy.go = 1;
	while (!busy.entered)
		usleep(1000);
	usleep(20000);
	closer.go = 1;
	while (!closer.closing)
		usleep(1000);
	/* XNU frees the number at once; an implementation may keep it until the close is done */
	for (i = 0; i < 100 && fcntl(closer.fd, F_GETFD) != -1; i++)
		usleep(2000);
	at_once = i < 100;

	listener = listening_socket(&port);
	watch_on(queue, listener, "watch of the listening socket");
	reused = listener == closer.fd;
	check(!reused || !busy.left, "the busy queue was let go before the watch, nothing was measured", busy.count, 0);
	printf("KQL the number of the closed descriptor: %s, %s by the listening socket (%d changes)\n",
	    at_once ? "free at once" : "kept during the close", reused ? "taken" : "not taken", busy.count);
	pthread_join(closing, NULL);
	pthread_join(holder, NULL);

	client = socket(AF_INET, SOCK_STREAM, 0);
	memset(&name, 0, sizeof(name));
	name.sin_len = sizeof(name);
	name.sin_family = AF_INET;
	name.sin_port = port;
	name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	check(connect(client, (struct sockaddr*)&name, sizeof(name)) == 0, "connect", errno, 0);
	expect_event(queue, listener, "event of the listening socket");

	close(client);
	close(listener);
	close(busy.pipes[0]);
	close(busy.pipes[1]);
	close(busy.kq);
	close(queue);
	free(busy.changes);
}
/* END_NUMBERS_IN_MOTION */

int main(void)
{
	struct client thread = { "client thread", -1, -1 }, process = { "client process", -1, -1 };
	int to_process[2], from_process[2], to_thread[2], from_thread[2];
	struct kevent64_s change;
	struct order quit = { 0, 0, 'q' };
	pthread_t id, guard;
	pid_t pid;

	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	/* the client process is forked before there are threads or queues */
	if (pipe(to_process) != 0 || pipe(from_process) != 0) {
		printf("PROBE-FAIL kqueue-listen pipe errno=%d\n", errno);
		return 1;
	}
	pid = fork();
	if (pid == 0) {
		close(to_process[1]);
		close(from_process[0]);
		client_loop(to_process[0], from_process[1]);
		_exit(0);
	}
	close(to_process[0]);
	close(from_process[1]);
	process.orders = to_process[1];
	process.answers = from_process[0];
	check(pid > 0, "fork", pid, errno);

	check(pipe(to_thread) == 0 && pipe(from_thread) == 0, "pipes of the client thread", errno, 0);
	client_pipes[0] = to_thread[0];
	client_pipes[1] = from_thread[1];
	thread.orders = to_thread[1];
	thread.answers = from_thread[0];
	pthread_create(&guard, NULL, watchdog, NULL);
	pthread_create(&id, NULL, client_thread, NULL);

	kq = kqueue();
	check(mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &wake_port) == 0 &&
	          mach_port_insert_right(mach_task_self(), wake_port, wake_port, MACH_MSG_TYPE_MAKE_SEND) == 0,
	    "wake port", wake_port, 0);
	EV_SET64(&change, wake_port, EVFILT_MACHPORT, EV_ADD, MACH_RCV_MSG, 0, 0, (uintptr_t)wake_buffer,
	    sizeof(wake_buffer));
	check(kevent64(kq, &change, 1, NULL, 0, 0, NULL) == 0, "watch of the wake port", errno, 0);

	cases(&thread);
	cases(&process);
	backlog_of_two(&thread, &process);
	watch_after_dup2();
	watch_during_close();

	begin("end");
	printf("KQL wake messages sent %d, taken %d\n", wakes_sent, wakes_seen);
	write(thread.orders, &quit, sizeof(quit));
	write(process.orders, &quit, sizeof(quit));
	pthread_join(id, NULL);
	if (pid > 0)
		waitpid(pid, NULL, 0);

	if (failures == 0)
		printf("PROBE-OK kqueue-listen\n");
	else
		printf("PROBE-FAIL kqueue-listen %d failed, first: %s\n", failures, first_failure);
	return failures != 0;
}
