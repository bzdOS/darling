/* nonblocking-connect-probe: a non-blocking connect returns EINPROGRESS at once and kqueue, poll and select report
 * how it ended: writable and SO_ERROR 0, or EV_EOF with ECONNREFUSED in fflags. Also what the network stack leans on
 * after that: the data of EVFILT_READ/WRITE, end of stream, registrations of more than 64 descriptors at once and
 * the FIONBIO/FIONREAD ioctls. Prints NBC lines and a last line PROBE-OK or PROBE-FAIL. */
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#define PAIRS 100

static int failures;
static char first_failure[200];

static void check(int ok, const char* what, long got, long extra)
{
	printf("NBC %s %s (%ld, %ld)\n", ok ? "ok  " : "FAIL", what, got, extra);
	if (!ok && failures++ == 0)
		snprintf(first_failure, sizeof(first_failure), "%s (%ld, %ld)", what, got, extra);
}

static long elapsed_ms(const struct timeval* since)
{
	struct timeval now;

	gettimeofday(&now, NULL);
	return (now.tv_sec - since->tv_sec) * 1000 + (now.tv_usec - since->tv_usec) / 1000;
}

/* a loopback TCP socket with a port of its own: listening, or only bound, which refuses every connection */
static int server(int listening, struct sockaddr_in* name)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	socklen_t length = sizeof(*name);

	memset(name, 0, sizeof(*name));
	name->sin_len = sizeof(*name);
	name->sin_family = AF_INET;
	name->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(fd, (struct sockaddr*)name, length) != 0 || getsockname(fd, (struct sockaddr*)name, &length) != 0 ||
	    (listening && listen(fd, 8) != 0))
		check(0, "server socket", errno, listening);
	return fd;
}

static int so_error(int fd)
{
	int error = -1;
	socklen_t length = sizeof(error);

	return getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) == 0 ? error : -errno;
}

/* register one filter and wait for its event: 1 with *out filled, 0 after two seconds, -errno */
static int wait_filter(int kq, int fd, int filter, struct kevent64_s* out)
{
	struct kevent64_s change;
	struct timespec limit = { 2, 0 };
	int n;

	EV_SET64(&change, fd, filter, EV_ADD, 0, 0, 0, 0, 0);
	if (kevent64(kq, &change, 1, NULL, 0, 0, NULL) != 0)
		return -errno;
	n = kevent64(kq, NULL, 0, out, 1, 0, &limit);
	EV_SET64(&change, fd, filter, EV_DELETE, 0, 0, 0, 0, 0);
	kevent64(kq, &change, 1, NULL, 0, 0, NULL);
	return n < 0 ? -errno : n;
}

static int poll_one(int fd, short events)
{
	struct pollfd entry = { fd, events, 0 };
	int n = poll(&entry, 1, 2000);

	return n == 1 ? entry.revents : n;
}

static int select_write(int fd)
{
	struct timeval limit = { 2, 0 };
	fd_set set;

	FD_ZERO(&set);
	FD_SET(fd, &set);
	return select(fd + 1, NULL, &set, NULL, &limit) == 1 && FD_ISSET(fd, &set);
}

/* a non-blocking socket with a connect to `name` started; the call must not have waited for the outcome */
static int start_connect(const struct sockaddr_in* name, const char* what)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	struct timeval begin;
	int rc, error;
	long took;

	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	gettimeofday(&begin, NULL);
	rc = connect(fd, (const struct sockaddr*)name, sizeof(*name));
	error = rc == 0 ? 0 : errno;
	took = elapsed_ms(&begin);
	printf("NBC     %s: connect rc=%d errno=%d\n", what, rc, error);
	check(rc == -1 && error == EINPROGRESS, "connect returns EINPROGRESS", error, rc);
	check(took < 1000, "connect returns at once, ms", took, 0);
	check((fcntl(fd, F_GETFL) & O_NONBLOCK) != 0, "O_NONBLOCK survives connect", fcntl(fd, F_GETFL), 0);
	return fd;
}

static void accepted(int kq)
{
	struct sockaddr_in name;
	struct kevent64_s event;
	int listener = server(1, &name);
	int client = start_connect(&name, "listening port");
	int peer, n, avail = -1;
	char buffer[16];

	memset(&event, 0, sizeof(event));
	n = wait_filter(kq, client, EVFILT_WRITE, &event);
	check(n == 1, "EVFILT_WRITE after connect", n, 0);
	check(n == 1 && !(event.flags & EV_EOF) && event.fflags == 0, "no EV_EOF, no error", event.flags, event.fflags);
	check(n == 1 && event.data > 0, "EVFILT_WRITE data is the free space", (long)event.data, 0);
	check((poll_one(client, POLLOUT) & (POLLOUT | POLLHUP | POLLERR)) == POLLOUT, "poll says POLLOUT",
	    poll_one(client, POLLOUT), 0);
	check(select_write(client), "select says writable", 0, 0);
	check(so_error(client) == 0, "SO_ERROR 0", so_error(client), 0);
	n = connect(client, (struct sockaddr*)&name, sizeof(name));
	check(n == -1 && errno == EISCONN, "second connect says EISCONN", errno, n);

	peer = accept(listener, NULL, NULL);
	check(peer >= 0, "accept", peer, errno);
	n = write(peer, "hello", 5);
	memset(&event, 0, sizeof(event));
	n = wait_filter(kq, client, EVFILT_READ, &event);
	check(n == 1 && !(event.flags & EV_EOF) && event.data == 5, "EVFILT_READ with 5 bytes", (long)event.data,
	    event.flags);
	n = ioctl(client, FIONREAD, &avail);
	check(n == 0 && avail == 5, "FIONREAD", avail, n == 0 ? 0 : errno);
	n = read(client, buffer, sizeof(buffer));
	check(n == 5, "read", n, 0);

	close(peer);
	memset(&event, 0, sizeof(event));
	n = wait_filter(kq, client, EVFILT_READ, &event);
	check(n == 1 && (event.flags & EV_EOF) && event.data == 0, "EV_EOF after the peer closed", event.flags,
	    (long)event.data);
	close(client);
	close(listener);
}

static void refused(int kq, int filter)
{
	struct sockaddr_in name;
	struct kevent64_s event;
	int bound = server(0, &name);
	int client = start_connect(&name, "port without a listener");
	int n;

	memset(&event, 0, sizeof(event));
	n = wait_filter(kq, client, filter, &event);
	check(n == 1, filter == EVFILT_WRITE ? "EVFILT_WRITE after refusal" : "EVFILT_READ after refusal", n, 0);
	check(n == 1 && (event.flags & EV_EOF), "EV_EOF on refusal", event.flags, 0);
	check(n == 1 && event.fflags == ECONNREFUSED, "fflags is ECONNREFUSED", event.fflags, ECONNREFUSED);
	n = poll_one(client, POLLOUT);
	check(n > 0 && (n & (POLLHUP | POLLERR | POLLOUT)), "poll reports the refusal", n, 0);
	check(select_write(client), "select says writable", 0, 0);
	/* last: reading SO_ERROR clears it, and none of the calls above may have done that */
	n = so_error(client);
	check(n == ECONNREFUSED, "SO_ERROR ECONNREFUSED", n, ECONNREFUSED);
	close(client);
	close(bound);
}

static void blocking_connect(void)
{
	struct sockaddr_in name;
	int listener = server(1, &name);
	int client = socket(AF_INET, SOCK_STREAM, 0);
	int rc = connect(client, (struct sockaddr*)&name, sizeof(name));

	check(rc == 0, "blocking connect still completes", rc, rc == 0 ? 0 : errno);
	close(client);
	close(listener);
}

/* more registrations at once than a small table holds; the last one must work as well as the first */
static void many_descriptors(void)
{
	static int pair[PAIRS][2];
	struct rlimit limit_fds = { 1024, 1024 };
	struct kevent64_s change, event;
	struct timespec limit = { 2, 0 };
	int kq = kqueue();
	int i, n, one = 1, added = 0, error = 0, avail = -1;

	/* two descriptors a pair and one duplicate the guest's kqueue keeps for each registration */
	if (getrlimit(RLIMIT_NOFILE, &limit_fds) == 0 && limit_fds.rlim_cur < 1024) {
		limit_fds.rlim_cur = 1024;
		setrlimit(RLIMIT_NOFILE, &limit_fds);
	}
	for (i = 0; i < PAIRS; i++) {
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair[i]) != 0) {
			check(0, "socketpair", i, errno);
			return;
		}
		EV_SET64(&change, pair[i][0], EVFILT_READ, EV_ADD, 0, 0, i + 1, 0, 0);
		if (kevent64(kq, &change, 1, NULL, 0, 0, NULL) == 0)
			added++;
		else if (error == 0)
			error = errno;
	}
	check(added == PAIRS, "EVFILT_READ on 100 sockets", added, error);

	n = ioctl(pair[PAIRS - 1][1], FIONBIO, &one);
	check(n == 0 && (fcntl(pair[PAIRS - 1][1], F_GETFL) & O_NONBLOCK), "FIONBIO", n, n == 0 ? 0 : errno);
	write(pair[PAIRS - 1][1], "abc", 3);
	memset(&event, 0, sizeof(event));
	n = kevent64(kq, NULL, 0, &event, 1, 0, &limit);
	check(n == 1 && event.udata == PAIRS && event.data == 3, "event of the last socket", (long)event.udata,
	    (long)event.data);
	n = ioctl(pair[PAIRS - 1][0], FIONREAD, &avail);
	check(n == 0 && avail == 3, "FIONREAD on a unix socket", avail, n);
	for (i = 0; i < PAIRS; i++) {
		close(pair[i][0]);
		close(pair[i][1]);
	}
	close(kq);
}

int main(void)
{
	Dl_info image;
	void* symbol = dlsym(RTLD_DEFAULT, "kevent64_impl");
	int kq;

	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(60);
	if (symbol != NULL && dladdr(symbol, &image) != 0)
		printf("NBC     kevent64_impl comes from %s\n", image.dli_fname);
	kq = kqueue();
	check(kq >= 0, "kqueue", kq, errno);

	accepted(kq);
	refused(kq, EVFILT_WRITE);
	refused(kq, EVFILT_READ);
	blocking_connect();
	many_descriptors();

	if (failures == 0)
		printf("PROBE-OK nonblocking-connect\n");
	else
		printf("PROBE-FAIL nonblocking-connect %d failed, first: %s\n", failures, first_failure);
	return failures != 0;
}
