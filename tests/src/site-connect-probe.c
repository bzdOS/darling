/* site-connect-probe: the socket path Chromium uses, driven against a loopback server inside this probe.
 * 48 non-blocking connects from 4 threads, kqueue EVFILT_WRITE / SO_ERROR / 64 KiB EVFILT_READ to EV_EOF,
 * immediate FIN, RST via SO_LINGER 0, refused port, unreachable IPv6, and UDP IPv6 getsockname.
 * Prints SC <case> ok|BAD ... and PROBE-OK / PROBE-FAIL. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define TOTAL 48
#define THREADS 4
#define PER_THREAD (TOTAL / THREADS)
#define PAYLOAD 65536

static int failures;
static pthread_mutex_t out_mtx = PTHREAD_MUTEX_INITIALIZER;

static void say(const char *what, int ok, long got, long want)
{
	pthread_mutex_lock(&out_mtx);
	printf("SC %-24s %s (%ld/%ld)\n", what, ok ? "ok" : "BAD", got, want);
	fflush(stdout);
	if (!ok)
		failures++;
	pthread_mutex_unlock(&out_mtx);
}

static long ms_since(const struct timeval *since)
{
	struct timeval now;

	gettimeofday(&now, NULL);
	return (now.tv_sec - since->tv_sec) * 1000 + (now.tv_usec - since->tv_usec) / 1000;
}

static int nonblock(int fd)
{
	return fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

static int so_error(int fd)
{
	int error = -1;
	socklen_t len = sizeof(error);

	if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) != 0)
		return -errno;
	return error;
}

/* START_SITE_CONNECT_CASES */
/* wait for one event on fd with a bounded deadline; returns 1, 0 on timeout, -errno */
static int wait_event(int kq, int fd, short filter, struct kevent64_s *out, int seconds)
{
	struct kevent64_s change;
	struct timespec limit = { seconds, 0 };
	int n;

	EV_SET64(&change, fd, filter, EV_ADD | EV_ONESHOT, 0, 0, 0, 0, 0);
	if (kevent64(kq, &change, 1, NULL, 0, 0, NULL) != 0)
		return -errno;
	n = kevent64(kq, NULL, 0, out, 1, 0, &limit);
	if (n == 0) {
		EV_SET64(&change, fd, filter, EV_DELETE, 0, 0, 0, 0, 0);
		kevent64(kq, &change, 1, NULL, 0, 0, NULL);
	}
	return n < 0 ? -errno : n;
}

static void send_all(int fd, const char *buf, int len)
{
	int off = 0;

	while (off < len) {
		int n = (int)send(fd, buf + off, len - off, 0);

		if (n <= 0)
			return;
		off += n;
	}
}

/* server worker: read one request line, answer with PAYLOAD bytes of a known pattern, then FIN */
static void *payload_server(void *arg)
{
	int fd = (int)(long)arg;
	char req[256];
	char block[4096];
	int i, off;

	memset(block, 'A', sizeof(block));
	if (recv(fd, req, sizeof(req), 0) <= 0) {
		close(fd);
		return NULL;
	}
	for (off = 0; off < PAYLOAD; off += sizeof(block)) {
		int chunk = PAYLOAD - off < (int)sizeof(block) ? PAYLOAD - off : (int)sizeof(block);

		for (i = 0; i < chunk; i++)
			block[i] = 'A' + ((off + i) % 26);
		send_all(fd, block, chunk);
	}
	shutdown(fd, SHUT_WR);
	close(fd);
	return NULL;
}

struct server {
	int fd;
	int port;
};

static struct server start_server(void)
{
	struct sockaddr_in name;
	struct server s;
	socklen_t len = sizeof(name);

	memset(&name, 0, sizeof(name));
	name.sin_len = sizeof(name);
	name.sin_family = AF_INET;
	name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	name.sin_port = 0;
	s.fd = socket(AF_INET, SOCK_STREAM, 0);
	if (s.fd < 0 || bind(s.fd, (struct sockaddr *)&name, sizeof(name)) != 0 ||
	    getsockname(s.fd, (struct sockaddr *)&name, &len) != 0 || listen(s.fd, TOTAL + 8) != 0) {
		say("server setup", 0, errno, 0);
		exit(2);
	}
	s.port = ntohs(name.sin_port);
	return s;
}

struct client_arg {
	int port;
	int first;
};

static void *client_thread(void *arg)
{
	struct client_arg *ca = arg;
	int kq = kqueue();
	int done = 0;
	int i;

	for (i = 0; i < PER_THREAD; i++) {
		struct sockaddr_in name;
		struct kevent64_s ev;
		int fd = socket(AF_INET, SOCK_STREAM, 0);
		int one = 1, rc, n, total = 0, off = 0;
		char buf[8192];
		struct timeval begin;

		if (kq < 0 || fd < 0) {
			say("client socket", 0, errno, 0);
			return NULL;
		}
		setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
		nonblock(fd);
		memset(&name, 0, sizeof(name));
		name.sin_len = sizeof(name);
		name.sin_family = AF_INET;
		name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		name.sin_port = htons((unsigned short)ca->port);
		gettimeofday(&begin, NULL);
		rc = connect(fd, (struct sockaddr *)&name, sizeof(name));
		if (rc != 0 && errno != EINPROGRESS) {
			say("connect EINPROGRESS", 0, errno, EINPROGRESS);
			close(fd);
			continue;
		}
		n = wait_event(kq, fd, EVFILT_WRITE, &ev, 4);
		if (n != 1 || so_error(fd) != 0) {
			say("EVFILT_WRITE + SO_ERROR", 0, so_error(fd), 0);
			close(fd);
			continue;
		}
		send_all(fd, "GET / HTTP/1.0\r\n\r\n", 18);
		for (;;) {
			n = wait_event(kq, fd, EVFILT_READ, &ev, 4);
			if (n != 1)
				break;
			n = (int)recv(fd, buf + off, sizeof(buf) - off, 0);
			if (n > 0) {
				int k;

				for (k = 0; k < n; k++)
					if (buf[off + k] != 'A' + ((total + k) % 26))
						break;
				if (k != n)
					break;
				total += n;
				off += n;
				if (off == (int)sizeof(buf))
					off = 0;
				if (total >= PAYLOAD)
					break;
			} else if (n == 0) {
				break;
			} else {
				break;
			}
		}
		if (total == PAYLOAD && ms_since(&begin) < 4000)
			done++;
		close(fd);
	}
	say("48 connections", done == PER_THREAD, done, PER_THREAD);
	if (kq >= 0)
		close(kq);
	return NULL;
}

static void *accept_payload(void *arg)
{
	struct server *s = arg;
	pthread_t th[TOTAL];
	int i;

	for (i = 0; i < TOTAL; i++) {
		int fd = accept(s->fd, NULL, NULL);

		if (fd < 0) {
			say("accept", 0, errno, 0);
			return NULL;
		}
		if (pthread_create(&th[i], NULL, payload_server, (void *)(long)fd) != 0) {
			say("server thread", 0, errno, 0);
			close(fd);
			return NULL;
		}
	}
	for (i = 0; i < TOTAL; i++)
		pthread_join(th[i], NULL);
	return NULL;
}

static void *client_runner(void *arg)
{
	client_thread(arg);
	return NULL;
}

static void many_connections(struct server *s)
{
	pthread_t clients[THREADS], acceptor;
	struct client_arg ca = { s->port, 0 };
	int i;

	if (pthread_create(&acceptor, NULL, accept_payload, s) != 0) {
		say("acceptor", 0, errno, 0);
		return;
	}
	for (i = 0; i < THREADS; i++)
		if (pthread_create(&clients[i], NULL, client_runner, &ca) != 0)
			say("client thread", 0, errno, 0);
	for (i = 0; i < THREADS; i++)
		pthread_join(clients[i], NULL);
	pthread_join(acceptor, NULL);
}

static void immediate_close(struct server *s)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in name;
	int kq = kqueue();
	struct kevent64_s ev;
	char c;
	int n, one = 1;

	memset(&name, 0, sizeof(name));
	name.sin_len = sizeof(name);
	name.sin_family = AF_INET;
	name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	name.sin_port = htons((unsigned short)s->port);
	nonblock(fd);
	if (connect(fd, (struct sockaddr *)&name, sizeof(name)) != 0 && errno != EINPROGRESS)
		say("close: connect", 0, errno, EINPROGRESS);
	wait_event(kq, fd, EVFILT_WRITE, &ev, 4);
	{
		int peer = accept(s->fd, NULL, NULL);

		if (peer >= 0)
			close(peer);
	}
	n = wait_event(kq, fd, EVFILT_READ, &ev, 4);
	if (n != 1)
		say("immediate FIN event", 0, n, 1);
	say("immediate FIN", n == 1 && recv(fd, &c, 1, 0) == 0, n, 0);
	(void)one;
	close(fd);
	close(kq);
}

static void reset_by_server(struct server *s)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in name;
	int kq = kqueue();
	struct kevent64_s ev;
	char c;
	int n;

	memset(&name, 0, sizeof(name));
	name.sin_len = sizeof(name);
	name.sin_family = AF_INET;
	name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	name.sin_port = htons((unsigned short)s->port);
	nonblock(fd);
	if (connect(fd, (struct sockaddr *)&name, sizeof(name)) != 0 && errno != EINPROGRESS)
		say("reset: connect", 0, errno, EINPROGRESS);
	wait_event(kq, fd, EVFILT_WRITE, &ev, 4);
	{
		struct linger linger;
		int peer = accept(s->fd, NULL, NULL);

		linger.l_onoff = 1;
		linger.l_linger = 0;
		setsockopt(peer, SOL_SOCKET, SO_LINGER, &linger, sizeof(linger));
		close(peer);
	}
	n = wait_event(kq, fd, EVFILT_READ, &ev, 4);
	n = recv(fd, &c, 1, 0);
	say("RST ECONNRESET", n == -1 && errno == ECONNRESET, n == -1 ? errno : n, ECONNRESET);
	close(fd);
	close(kq);
}

static void refused_port(void)
{
	struct sockaddr_in name;
	int bound = socket(AF_INET, SOCK_STREAM, 0);
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	int kq = kqueue();
	struct kevent64_s ev;
	socklen_t len = sizeof(name);
	int n, port, err;

	memset(&name, 0, sizeof(name));
	name.sin_len = sizeof(name);
	name.sin_family = AF_INET;
	name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(bound, (struct sockaddr *)&name, sizeof(name)) != 0 ||
	    getsockname(bound, (struct sockaddr *)&name, &len) != 0) {
		say("refused setup", 0, errno, 0);
		return;
	}
	port = ntohs(name.sin_port);
	close(bound);
	nonblock(fd);
	name.sin_port = htons((unsigned short)port);
	n = connect(fd, (struct sockaddr *)&name, sizeof(name));
	if (n != 0 && errno != EINPROGRESS)
		say("refused EINPROGRESS", 0, errno, EINPROGRESS);
	n = wait_event(kq, fd, EVFILT_WRITE, &ev, 4);
	err = so_error(fd); /* reading it takes it away */
	say("refused ECONNREFUSED", n == 1 && err == ECONNREFUSED, err, ECONNREFUSED);
	close(fd);
	close(kq);
}

static void unreachable_ipv6(void)
{
	struct sockaddr_in6 name;
	int fd = socket(AF_INET6, SOCK_STREAM, 0);
	int kq = kqueue();
	struct kevent64_s ev;
	int rc, err, n;

	if (fd < 0 || kq < 0) {
		say("ipv6 socket", 0, errno, 0);
		return;
	}
	memset(&name, 0, sizeof(name));
	name.sin6_len = sizeof(name);
	name.sin6_family = AF_INET6;
	name.sin6_port = htons(443);
	inet_pton(AF_INET6, "100::1", &name.sin6_addr);
	nonblock(fd);
	rc = connect(fd, (struct sockaddr *)&name, sizeof(name));
	err = rc == 0 ? 0 : errno;
	if (rc == 0 || (err != EINPROGRESS && err != ENETUNREACH && err != EHOSTUNREACH)) {
		say("ipv6 no route", 0, err, EINPROGRESS);
	} else if (err != EINPROGRESS) {
		say("ipv6 no route", 1, err, err);
	} else {
		n = wait_event(kq, fd, EVFILT_WRITE, &ev, 2);
		err = so_error(fd);
		/* a Darwin errno or an honest EINPROGRESS is fine; success is not */
		say("ipv6 no route", !(n == 1 && err == 0), err, 0);
	}
	close(fd);
	close(kq);
}

static void udp_ipv6_local(void)
{
	struct sockaddr_in6 name;
	struct sockaddr_in6 local;
	socklen_t len = sizeof(local);
	char text[128];
	int fd = socket(AF_INET6, SOCK_DGRAM, 0);

	if (fd < 0) {
		printf("SC %-24s BAD (socket errno=%d)\n", "udp6 getsockname", errno);
		failures++;
		return;
	}
	memset(&name, 0, sizeof(name));
	name.sin6_len = sizeof(name);
	name.sin6_family = AF_INET6;
	name.sin6_port = htons(53);
	inet_pton(AF_INET6, "2001:4860:4860::8888", &name.sin6_addr);
	if (connect(fd, (struct sockaddr *)&name, sizeof(name)) != 0) {
		/* a host without a way to IPv6 says so, and there is no local address to ask for */
		say("udp6 connect", errno == ENETUNREACH || errno == EHOSTUNREACH, errno, ENETUNREACH);
		close(fd);
		return;
	}
	memset(&local, 0, sizeof(local));
	if (getsockname(fd, (struct sockaddr *)&local, &len) != 0) {
		printf("SC %-24s BAD (errno=%d)\n", "udp6 getsockname", errno);
		failures++;
	} else {
		inet_ntop(AF_INET6, &local.sin6_addr, text, sizeof(text));
		printf("SC %-24s ok (local=%s)\n", "udp6 getsockname", text);
		fflush(stdout);
	}
	close(fd);
}

/* END_SITE_CONNECT_CASES */

int main(void)
{
	struct server s;

	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(55);
	s = start_server();
	many_connections(&s);
	immediate_close(&s);
	reset_by_server(&s);
	close(s.fd);
	refused_port();
	unreachable_ipv6();
	udp_ipv6_local();
	if (failures == 0)
		printf("PROBE-OK site-connect-probe\n");
	else
		printf("PROBE-FAIL site-connect-probe %d bad\n", failures);
	fflush(stdout);
	return failures != 0;
}
