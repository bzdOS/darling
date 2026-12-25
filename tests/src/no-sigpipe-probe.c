/* no-sigpipe-probe: SO_NOSIGPIPE and F_SETNOSIGPIPE/F_GETNOSIGPIPE on sockets, pipes and FIFOs.
 * Every case runs in its own child so that death from SIGPIPE is visible as WIFSIGNALED.
 * Cases: defaults, set/get, socketpair with and without the option, accept inheritance,
 * dup and fork sharing, clearing the option, fcntl on a socket, honest refusal on a pipe
 * or FIFO, and the vendor's MSG_NOSIGNAL send flag.
 * Prints NO-SIGPIPE <case> ok|FAIL and a final PROBE-OK / PROBE-FAIL line. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "no-sigpipe-probe"

struct result
{
	int exited;
	int signal;
	int err;
	int value;
};

static int failed, total;

static void check(const char *name, int ok)
{
	printf("NO-SIGPIPE %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static struct result run_child(struct result (*fn)(void))
{
	int sp[2];
	struct result r;
	int st = 0;
	pid_t p;

	memset(&r, 0, sizeof(r));
	if (pipe(sp) != 0) {
		r.err = errno;
		return r;
	}
	p = fork();
	if (p == 0) {
		struct result got;
		close(sp[0]);
		got = fn();
		if (write(sp[1], &got, sizeof(got)) != (ssize_t)sizeof(got))
			_exit(3);
		_exit(0);
	}
	close(sp[1]);
	if (read(sp[0], &r, sizeof(r)) != (ssize_t)sizeof(r)) {
		memset(&r, 0, sizeof(r));
		r.exited = -1;
	}
	close(sp[0]);
	if (waitpid(p, &st, 0) < 0)
		return r;
	if (WIFSIGNALED(st)) {
		r.exited = 0;
		r.signal = WTERMSIG(st);
	} else if (WIFEXITED(st)) {
		r.exited = WEXITSTATUS(st);
		r.signal = 0;
	}
	return r;
}

static int get_opt(int fd, int *value)
{
	socklen_t n = sizeof(*value);
	*value = -1;
	if (getsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, value, &n) < 0)
		return errno;
	return 0;
}

static int write_one(int fd, struct result *r)
{
	char c = 'x';
	ssize_t n;

	errno = 0;
	n = write(fd, &c, 1);
	r->err = n < 0 ? errno : 0;
	r->value = (int)n;
	return r->err;
}

static int set_pair(int sv[2], int on)
{
	int v = on;
	return setsockopt(sv[0], SOL_SOCKET, SO_NOSIGPIPE, &v, sizeof(v));
}

/* START_CASE_PAIR_DEFAULTS */
static struct result case_pair_default(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		r.err = errno;
		return r;
	}
	r.err = get_opt(sv[0], &r.value);
	return r;
}
/* END_CASE_PAIR_DEFAULTS */

/* START_CASE_PAIR_SET_GET */
static struct result case_pair_set_get(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		r.err = errno;
		return r;
	}
	r.exited = set_pair(sv, 1);
	r.err = get_opt(sv[0], &r.value);
	return r;
}
/* END_CASE_PAIR_SET_GET */

/* START_CASE_PAIR_ON */
static struct result case_pair_on(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0 || set_pair(sv, 1) != 0) {
		r.err = errno;
		return r;
	}
	close(sv[1]);
	write_one(sv[0], &r);
	return r;
}
/* END_CASE_PAIR_ON */

/* START_CASE_PAIR_OFF */
static struct result case_pair_off(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		r.err = errno;
		return r;
	}
	close(sv[1]);
	write_one(sv[0], &r);
	return r;
}
/* END_CASE_PAIR_OFF */

/* START_CASE_PAIR_CLEAR */
static struct result case_pair_clear_get(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		r.err = errno;
		return r;
	}
	r.exited = set_pair(sv, 1) == 0 && set_pair(sv, 0) == 0 ? 0 : -1;
	r.err = get_opt(sv[0], &r.value);
	return r;
}

static struct result case_pair_clear_write(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0 ||
	    set_pair(sv, 1) != 0 || set_pair(sv, 0) != 0) {
		r.err = errno;
		return r;
	}
	close(sv[1]);
	write_one(sv[0], &r);
	return r;
}
/* END_CASE_PAIR_CLEAR */

/* START_CASE_TCP_ACCEPT */
static int tcp_listen(int l)
{
	int one = 1;
	struct sockaddr_in a;
	socklen_t alen = sizeof(a);

	if (setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0)
		return -1;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(l, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(l, 4) != 0)
		return -1;
	return getsockname(l, (struct sockaddr *)&a, &alen);
}

static struct result case_accept_inherit(void)
{
	struct result r;
	struct sockaddr_in a;
	socklen_t alen = sizeof(a);
	int l, c, acc, on = 1;

	memset(&r, 0, sizeof(r));
	l = socket(AF_INET, SOCK_STREAM, 0);
	if (l < 0 || tcp_listen(l) != 0)
		return r;
	if (setsockopt(l, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)) != 0) {
		r.err = errno;
		return r;
	}
	c = socket(AF_INET, SOCK_STREAM, 0);
	getsockname(l, (struct sockaddr *)&a, &alen);
	if (c < 0 || connect(c, (struct sockaddr *)&a, sizeof(a)) != 0) {
		r.err = errno;
		return r;
	}
	acc = accept(l, NULL, NULL);
	if (acc < 0) {
		r.err = errno;
		return r;
	}
	r.err = get_opt(acc, &r.value);
	return r;
}

static struct result case_tcp_on(void)
{
	struct result r;
	struct linger lg;
	struct sockaddr_in a;
	socklen_t alen = sizeof(a);
	int l, c, acc, on = 1;

	memset(&r, 0, sizeof(r));
	l = socket(AF_INET, SOCK_STREAM, 0);
	if (l < 0 || tcp_listen(l) != 0)
		return r;
	if (setsockopt(l, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)) != 0) {
		r.err = errno;
		return r;
	}
	c = socket(AF_INET, SOCK_STREAM, 0);
	getsockname(l, (struct sockaddr *)&a, &alen);
	if (c < 0 || connect(c, (struct sockaddr *)&a, sizeof(a)) != 0) {
		r.err = errno;
		return r;
	}
	acc = accept(l, NULL, NULL);
	if (acc < 0) {
		r.err = errno;
		return r;
	}
	close(l);
	lg.l_onoff = 1;
	lg.l_linger = 0;
	setsockopt(c, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
	close(c);
	usleep(100000);
	write_one(acc, &r);
	return r;
}

static struct result case_tcp_off(void)
{
	struct result r;
	struct linger lg;
	struct sockaddr_in a;
	socklen_t alen = sizeof(a);
	int l, c, acc;

	memset(&r, 0, sizeof(r));
	l = socket(AF_INET, SOCK_STREAM, 0);
	if (l < 0 || tcp_listen(l) != 0)
		return r;
	c = socket(AF_INET, SOCK_STREAM, 0);
	getsockname(l, (struct sockaddr *)&a, &alen);
	if (c < 0 || connect(c, (struct sockaddr *)&a, sizeof(a)) != 0) {
		r.err = errno;
		return r;
	}
	acc = accept(l, NULL, NULL);
	if (acc < 0) {
		r.err = errno;
		return r;
	}
	close(l);
	lg.l_onoff = 1;
	lg.l_linger = 0;
	setsockopt(c, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
	close(c);
	usleep(100000);
	write_one(acc, &r);
	return r;
}
/* END_CASE_TCP_ACCEPT */

/* START_CASE_DUP_FORK */
static struct result case_dup_get(void)
{
	struct result r;
	int sv[2], d;

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0 || set_pair(sv, 1) != 0) {
		r.err = errno;
		return r;
	}
	d = dup(sv[0]);
	if (d < 0) {
		r.err = errno;
		return r;
	}
	r.err = get_opt(d, &r.value);
	return r;
}

static struct result case_dup_write(void)
{
	struct result r;
	int sv[2], d;

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		r.err = errno;
		return r;
	}
	d = dup(sv[0]);
	if (d < 0) {
		r.err = errno;
		return r;
	}
	if (set_pair(sv, 1) != 0) {
		r.err = errno;
		return r;
	}
	close(sv[0]);
	close(sv[1]);
	write_one(d, &r);
	return r;
}

static struct result case_fork_write(void)
{
	struct result r;
	int sv[2], rep[2], st = 0;
	pid_t p;

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0 || set_pair(sv, 1) != 0 || pipe(rep) != 0) {
		r.err = errno;
		return r;
	}
	p = fork();
	if (p == 0) {
		struct result got;
		close(rep[0]);
		close(sv[1]);
		memset(&got, 0, sizeof(got));
		write_one(sv[0], &got);
		if (write(rep[1], &got, sizeof(got)) != (ssize_t)sizeof(got))
			_exit(3);
		_exit(0);
	}
	close(rep[1]);
	close(sv[0]);
	close(sv[1]);
	if (read(rep[0], &r, sizeof(r)) != (ssize_t)sizeof(r))
		memset(&r, 0, sizeof(r));
	close(rep[0]);
	waitpid(p, &st, 0);
	if (WIFSIGNALED(st)) {
		r.exited = 0;
		r.signal = WTERMSIG(st);
	}
	return r;
}
/* END_CASE_DUP_FORK */

/* START_CASE_FCNTL_SOCKET */
static struct result case_fcntl_get(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
		return r;
	r.exited = fcntl(sv[0], F_SETNOSIGPIPE, 1);
	r.err = errno;
	r.value = fcntl(sv[0], F_GETNOSIGPIPE, 0);
	return r;
}

static struct result case_fcntl_write(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0 ||
	    fcntl(sv[0], F_SETNOSIGPIPE, 1) != 0) {
		r.err = errno;
		return r;
	}
	close(sv[1]);
	write_one(sv[0], &r);
	return r;
}

static struct result case_fcntl_clear_get(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0 ||
	    fcntl(sv[0], F_SETNOSIGPIPE, 1) != 0) {
		r.err = errno;
		return r;
	}
	r.exited = fcntl(sv[0], F_SETNOSIGPIPE, 0);
	r.err = errno;
	r.value = fcntl(sv[0], F_GETNOSIGPIPE, 0);
	return r;
}

static struct result case_fcntl_clear_write(void)
{
	struct result r;
	int sv[2];

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0 ||
	    fcntl(sv[0], F_SETNOSIGPIPE, 1) != 0 || fcntl(sv[0], F_SETNOSIGPIPE, 0) != 0) {
		r.err = errno;
		return r;
	}
	close(sv[1]);
	write_one(sv[0], &r);
	return r;
}
/* END_CASE_FCNTL_SOCKET */

/* START_CASE_PIPE_FIFO */
static struct result case_pipe_refuse(void)
{
	struct result r;
	int pl[2];

	memset(&r, 0, sizeof(r));
	if (pipe(pl) != 0)
		return r;
	errno = 0;
	r.value = fcntl(pl[1], F_SETNOSIGPIPE, 1);
	r.err = errno;
	return r;
}

static struct result case_pipe_sigpipe(void)
{
	struct result r;
	int pl[2];

	memset(&r, 0, sizeof(r));
	if (pipe(pl) != 0)
		return r;
	close(pl[0]);
	write_one(pl[1], &r);
	return r;
}

static struct result case_fifo_refuse(void)
{
	struct result r;
	char dir[] = "/tmp/no-sigpipe.XXXXXX", path[128];
	int rd, wr;

	memset(&r, 0, sizeof(r));
	if (mkdtemp(dir) == NULL)
		return r;
	snprintf(path, sizeof(path), "%s/fifo", dir);
	if (mkfifo(path, 0600) != 0) {
		r.err = errno;
		return r;
	}
	rd = open(path, O_RDONLY | O_NONBLOCK);
	wr = open(path, O_WRONLY);
	if (rd < 0 || wr < 0) {
		r.err = errno;
		return r;
	}
	errno = 0;
	r.value = fcntl(wr, F_SETNOSIGPIPE, 1);
	r.err = errno;
	close(rd);
	close(wr);
	unlink(path);
	rmdir(dir);
	return r;
}
/* END_CASE_PIPE_FIFO */

/* START_CASE_MSG_NOSIGNAL */
static struct result case_send_nosignal(void)
{
	struct result r;
	int sv[2];
	char c = 'x';
	ssize_t n;

	memset(&r, 0, sizeof(r));
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		r.err = errno;
		return r;
	}
	close(sv[1]);
	errno = 0;
	n = send(sv[0], &c, 1, MSG_NOSIGNAL);
	r.err = n < 0 ? errno : 0;
	r.value = (int)n;
	return r;
}
/* END_CASE_MSG_NOSIGNAL */

int main(void)
{
	struct result r;

	setvbuf(stdout, NULL, _IONBF, 0);

	r = run_child(case_pair_default);
	check("pair-default", r.exited == 0 && r.signal == 0 && r.err == 0 && r.value == 0);

	r = run_child(case_pair_set_get);
	check("pair-set-get", r.exited == 0 && r.signal == 0 && r.err == 0 && r.value == 1);

	r = run_child(case_pair_on);
	check("pair-on", r.exited == 0 && r.signal == 0 && r.err == EPIPE);

	r = run_child(case_pair_off);
	check("pair-off", r.signal == SIGPIPE);

	r = run_child(case_pair_clear_get);
	check("pair-clear-get", r.exited == 0 && r.signal == 0 && r.err == 0 && r.value == 0);

	r = run_child(case_pair_clear_write);
	check("pair-clear-sigpipe", r.signal == SIGPIPE);

	r = run_child(case_accept_inherit);
	check("accept-inherit", r.exited == 0 && r.signal == 0 && r.err == 0 && r.value == 1);

	r = run_child(case_tcp_on);
	check("tcp-on", r.exited == 0 && r.signal == 0 && r.err == EPIPE);

	r = run_child(case_tcp_off);
	check("tcp-off", r.signal == SIGPIPE);

	r = run_child(case_dup_get);
	check("dup-get", r.exited == 0 && r.signal == 0 && r.err == 0 && r.value == 1);

	r = run_child(case_dup_write);
	check("dup-write", r.exited == 0 && r.signal == 0 && r.err == EPIPE);

	r = run_child(case_fork_write);
	check("fork-write", r.exited == 0 && r.signal == 0 && r.err == EPIPE);

	r = run_child(case_fcntl_get);
	check("fcntl-socket-get", r.exited == 0 && r.signal == 0 && r.value == 1);

	r = run_child(case_fcntl_write);
	check("fcntl-socket-write", r.exited == 0 && r.signal == 0 && r.err == EPIPE);

	r = run_child(case_fcntl_clear_get);
	check("fcntl-socket-clear", r.exited == 0 && r.signal == 0 && r.value == 0);

	r = run_child(case_fcntl_clear_write);
	check("fcntl-socket-clear-sigpipe", r.signal == SIGPIPE);

	r = run_child(case_pipe_refuse);
	check("pipe-fcntl-refuse", r.exited == 0 && r.signal == 0 && r.value == -1 && r.err == ENOTSUP);

	r = run_child(case_pipe_sigpipe);
	check("pipe-sigpipe", r.signal == SIGPIPE);

	r = run_child(case_fifo_refuse);
	check("fifo-fcntl-refuse", r.exited == 0 && r.signal == 0 && r.value == -1 && r.err == ENOTSUP);

	r = run_child(case_send_nosignal);
	check("send-nosignal", r.exited == 0 && r.signal == 0 && r.err == EPIPE);

	printf("PROBE-%s %s ok=%d fail=%d\n", failed ? "FAIL" : "OK", NAME, total - failed, failed);
	return failed ? 1 : 0;
}
