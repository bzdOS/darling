/* crashpad-handshake-probe.c - a crash handler is started and answers the way Chrome expects.
 *
 * The client makes a socket pair, forks, the child calls setsid() and posix_spawn() with
 * POSIX_SPAWN_CLOEXEC_DEFAULT (only 0, 1, 2 and the write end survive) and exits. The handler
 * prepares its report directory, writes an 8-byte token, checks in a Mach service and writes its
 * name. The client looks the name up and sends the token with a receive right. End of file in
 * place of the token means the handler ended first.
 *
 *   xattr   set and get an extended attribute (the report directory is marked this way)
 *   mimic   the chain above with this probe as the handler; the handler names each step it takes
 *   chain   only when a real handler binary is present (CPH_HELPER, or a path below):
 *           the same chain up to the service name
 *   direct  the same binary spawned by this process, so that waitpid() tells how it ended
 *
 * chain/direct report how far the handler got: 0 nothing, 1 the token, 2 the token and the name.
 * The mimic phase needs a bootstrap server (launchd) in the run.
 *
 * Output: CPH-* lines, then  PROBE-OK crashpad-handshake-probe ...  or  PROBE-FAIL ...  */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>

extern char **environ;

#define TOKEN_WAIT_MS 15000
#define EXIT_WAIT_MS 8000
#define NAME_MAX_LEN 120
#define CHECKIN_ID 0x63706831

struct checkin_msg {
	mach_msg_header_t header;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t port;
	uint64_t token;
};

static const char *volatile phase = "start";

/* START_HANG_GUARD */
static void on_hang(int sig)
{
	const char *p = phase;
	(void)sig;
	write(2, "PROBE-FAIL timeout crashpad-handshake-probe hang phase=", 55);
	write(2, p, strlen(p));
	write(2, "\n", 1);
	_exit(3);
}
/* END_HANG_GUARD */

static long now_ms(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec * 1000L + tv.tv_usec / 1000;
}

/* bytes read before end of file or the time limit; *timed_out tells the two apart */
static ssize_t read_upto(int fd, void *buf, size_t len, int limit_ms, int *timed_out)
{
	size_t got = 0;
	long end = now_ms() + limit_ms;

	*timed_out = 0;
	while (got < len) {
		struct pollfd p = { fd, POLLIN, 0 };
		long left = end - now_ms();
		int rc = left > 0 ? poll(&p, 1, (int)left) : 0;

		if (rc < 0 && errno == EINTR)
			continue;
		if (rc < 0)
			return -1;
		if (rc == 0) {
			*timed_out = 1;
			break;
		}
		ssize_t n = read(fd, (char *)buf + got, len - got);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return -1;
		if (n == 0)
			break;
		got += n;
	}
	return (ssize_t)got;
}

/* START_HANDLER: the steps a handler takes, in order; stderr only, stdout goes to /dev/null */
#define STEP(name, ok) do { \
		int ok_ = (ok); \
		fprintf(stderr, "CPH-STEP %s %s errno=%d\n", (name), ok_ ? "ok" : "FAILED", ok_ ? 0 : errno); \
		if (!ok_) failed++; \
	} while (0)

static void on_crash_signal(int sig) { _exit(100 + sig); }

static int handler_main(int fd, const char *dir)
{
	static const int crash_signals[] = { SIGILL, SIGTRAP, SIGABRT, SIGEMT, SIGFPE, SIGBUS,
	                                     SIGSEGV, SIGSYS, SIGQUIT, SIGXCPU, SIGXFSZ };
	struct sigaction sa;
	char path[512], name[NAME_MAX_LEN];
	int failed = 0, ok = 1;

	alarm(30);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_crash_signal;
	sigemptyset(&sa.sa_mask);
	for (unsigned i = 0; i < sizeof(crash_signals) / sizeof(crash_signals[0]); i++)
		ok &= sigaction(crash_signals[i], &sa, NULL) == 0;
	STEP("sigaction", ok);
	STEP("fd-valid", fcntl(fd, F_GETFD) >= 0);

	snprintf(path, sizeof(path), "%s/mimic-db", dir);
	STEP("mkdir", mkdir(path, 0755) == 0 || errno == EEXIST);
	STEP("setxattr", setxattr(path, "com.example.probe.database", "1", 1, 0, 0) == 0);
	snprintf(path, sizeof(path), "%s/mimic-db/settings.dat", dir);
	int s = open(path, O_RDWR | O_CREAT, 0644);
	STEP("open-settings", s >= 0);
	STEP("flock", s >= 0 && flock(s, LOCK_EX) == 0);
	STEP("write-settings", s >= 0 && write(s, "probe", 5) == 5);
	STEP("unlock", s >= 0 && flock(s, LOCK_UN) == 0);
	if (s >= 0)
		close(s);

	int null_fd = open("/dev/null", O_RDWR);
	STEP("close-stdio", null_fd >= 0 && dup2(null_fd, 0) == 0 && dup2(null_fd, 1) == 1);

	uint64_t token;
	arc4random_buf(&token, sizeof(token));
	STEP("write-token", write(fd, &token, sizeof(token)) == (ssize_t)sizeof(token));

	snprintf(name, sizeof(name), "org.chromium.crashpad.child_port_handshake.%d.probe", getpid());
	mach_port_t service = MACH_PORT_NULL, set = MACH_PORT_NULL;
	kern_return_t kr = bootstrap_check_in(bootstrap_port, name, &service);
	fprintf(stderr, "CPH-STEP bootstrap_check_in kr=%d port=%u\n", kr, service);
	if (kr != KERN_SUCCESS)
		return 10;
	uint32_t len = strlen(name);
	STEP("write-name", write(fd, &len, sizeof(len)) == (ssize_t)sizeof(len) &&
	     write(fd, name, len) == (ssize_t)len);

	STEP("port-set", mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_PORT_SET, &set) == KERN_SUCCESS &&
	     mach_port_insert_member(mach_task_self(), service, set) == KERN_SUCCESS);
	int kq = kqueue();
	STEP("kqueue", kq >= 0);
	struct kevent ch[2], ev;
	EV_SET(&ch[0], set, EVFILT_MACHPORT, EV_ADD | EV_CLEAR, 0, 0, NULL);
	EV_SET(&ch[1], fd, EVFILT_WRITE, EV_ADD | EV_CLEAR, 0, 0, NULL);
	STEP("kevent-add", kevent(kq, ch, 2, NULL, 0, NULL) == 0);

	long end = now_ms() + EXIT_WAIT_MS;
	while (now_ms() < end) {
		struct timespec ts = { 1, 0 };
		int n = kevent(kq, NULL, 0, &ev, 1, &ts);
		if (n <= 0 || ev.filter != EVFILT_MACHPORT)
			continue;
		union {
			struct checkin_msg m;
			char space[sizeof(struct checkin_msg) + 128];
		} in;
		memset(&in, 0, sizeof(in));
		kr = mach_msg(&in.m.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(in), set, 1000, MACH_PORT_NULL);
		fprintf(stderr, "CPH-STEP receive kr=%#x id=%#x token_match=%d\n", kr, in.m.header.msgh_id,
		        in.m.token == token);
		if (kr != MACH_MSG_SUCCESS || in.m.header.msgh_id != CHECKIN_ID || in.m.token != token)
			return 11;
		STEP("write-done", write(fd, "K", 1) == 1);
		return failed ? 12 : 0;
	}
	fprintf(stderr, "CPH-STEP receive FAILED no event\n");
	return 13;
}
/* END_HANDLER */

/* START_SPAWN: the client's side. argv[fd_arg] receives the number of the write end.
 * chain: fork, setsid, posix_spawn, the intermediate child exits (returns 0 in *pid).
 * direct: posix_spawn from this process (returns the handler's pid). */
static int spawn_handler(const char *tag, char **argv, int fd_arg, const char *fd_fmt, int chain, pid_t *pid)
{
	static char fd_text[64];
	posix_spawnattr_t attr;
	posix_spawn_file_actions_t fa;
	int sv[2], one = 1, rc, status = 0;

	*pid = 0;
	if (socketpair(AF_UNIX, SOCK_STREAM, PF_UNSPEC, sv) != 0) {
		fprintf(stderr, "CPH-%s socketpair errno=%d\n", tag, errno);
		return -1;
	}
	if (shutdown(sv[1], SHUT_RD) != 0 || shutdown(sv[0], SHUT_WR) != 0)
		fprintf(stderr, "CPH-%s shutdown errno=%d\n", tag, errno);
	if (setsockopt(sv[1], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) != 0)
		fprintf(stderr, "CPH-%s SO_NOSIGPIPE errno=%d\n", tag, errno);
	snprintf(fd_text, sizeof(fd_text), fd_fmt, sv[1]);
	argv[fd_arg] = fd_text;

	posix_spawnattr_init(&attr);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
	posix_spawn_file_actions_init(&fa);
	for (int fd = 0; fd <= 2; fd++)
		posix_spawn_file_actions_addinherit_np(&fa, fd);
	posix_spawn_file_actions_addinherit_np(&fa, sv[1]);

	long t0 = now_ms();
	if (chain) {
		pid_t mid = fork();
		if (mid == 0) {
			if (setsid() == -1)
				_exit(70);
			rc = posix_spawn(NULL, argv[0], &fa, &attr, argv, environ);
			_exit(rc == 0 ? 0 : 71);
		}
		if (mid < 0) {
			fprintf(stderr, "CPH-%s fork errno=%d\n", tag, errno);
			return -1;
		}
		while (waitpid(mid, &status, 0) < 0 && errno == EINTR)
			;
		fprintf(stderr, "CPH-%s spawned fd=%d intermediate_status=%#x ms=%ld\n", tag, sv[1], status, now_ms() - t0);
	} else {
		rc = posix_spawn(pid, argv[0], &fa, &attr, argv, environ);
		fprintf(stderr, "CPH-%s spawned fd=%d rc=%d pid=%d ms=%ld\n", tag, sv[1], rc, (int)*pid, now_ms() - t0);
		if (rc != 0) {
			*pid = 0;
			close(sv[1]);
			close(sv[0]);
			return -1;
		}
	}
	posix_spawn_file_actions_destroy(&fa);
	posix_spawnattr_destroy(&attr);
	close(sv[1]);
	return sv[0];
}

/* token, name length, name; returns 0 nothing, 1 token only, 2 all three with the name in *name */
static int read_hello(const char *tag, int fd, uint64_t *token, char *name, size_t name_size)
{
	int timed_out;
	uint32_t len = 0;
	long t0 = now_ms();
	ssize_t n = read_upto(fd, token, sizeof(*token), TOKEN_WAIT_MS, &timed_out);

	fprintf(stderr, "CPH-%s token_bytes=%zd timed_out=%d ms=%ld\n", tag, n, timed_out, now_ms() - t0);
	if (n != (ssize_t)sizeof(*token))
		return 0;
	n = read_upto(fd, &len, sizeof(len), TOKEN_WAIT_MS, &timed_out);
	if (n != (ssize_t)sizeof(len) || len == 0 || len >= name_size) {
		fprintf(stderr, "CPH-%s name_length_bytes=%zd len=%u\n", tag, n, len);
		return 1;
	}
	n = read_upto(fd, name, len, TOKEN_WAIT_MS, &timed_out);
	name[n > 0 ? n : 0] = '\0';
	fprintf(stderr, "CPH-%s name_bytes=%zd name=%s\n", tag, n, name);
	return n == (ssize_t)len ? 2 : 1;
}
/* END_SPAWN */

static int send_checkin(const char *name, uint64_t token)
{
	mach_port_t service = MACH_PORT_NULL, right = MACH_PORT_NULL;
	struct checkin_msg m;
	kern_return_t kr = bootstrap_look_up(bootstrap_port, name, &service);

	fprintf(stderr, "CPH-mimic bootstrap_look_up kr=%d port=%u\n", kr, service);
	if (kr != KERN_SUCCESS)
		return 0;
	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &right) != KERN_SUCCESS)
		return 0;
	memset(&m, 0, sizeof(m));
	m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
	m.header.msgh_remote_port = service;
	m.header.msgh_size = sizeof(m);
	m.header.msgh_id = CHECKIN_ID;
	m.body.msgh_descriptor_count = 1;
	m.port.name = right;
	m.port.disposition = MACH_MSG_TYPE_MOVE_RECEIVE;
	m.port.type = MACH_MSG_PORT_DESCRIPTOR;
	m.token = token;
	kr = mach_msg(&m.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(m), 0, MACH_PORT_NULL, 5000, MACH_PORT_NULL);
	fprintf(stderr, "CPH-mimic send kr=%#x\n", kr);
	return kr == MACH_MSG_SUCCESS;
}

static void describe_end(pid_t pid, char *out, size_t size)
{
	int status = 0;
	long end = now_ms() + EXIT_WAIT_MS;

	for (;;) {
		pid_t r = waitpid(pid, &status, WNOHANG);
		if (r == pid)
			break;
		if (r < 0 && errno != EINTR) {
			snprintf(out, size, "waitpid-errno-%d", errno);
			return;
		}
		if (now_ms() > end) {
			kill(pid, SIGKILL);
			waitpid(pid, &status, 0);
			snprintf(out, size, "still-running");
			return;
		}
		usleep(20000);
	}
	if (WIFEXITED(status))
		snprintf(out, size, "exit:%d", WEXITSTATUS(status));
	else if (WIFSIGNALED(status))
		snprintf(out, size, "signal:%d", WTERMSIG(status));
	else
		snprintf(out, size, "status:%#x", status);
}

int main(int argc, char **argv)
{
	static char dir[] = "/tmp/cph.XXXXXX";
	static const char *const helper_paths[] = {
		"/chrome_crashpad_handler",
		"/Frameworks/Google Chrome for Testing Framework.framework/Versions/Current/Helpers/chrome_crashpad_handler",
	};
	char name[NAME_MAX_LEN + 1], self[1024], db_arg[512], metrics_arg[512], end_text[64] = "-";
	uint64_t token = 0;
	pid_t pid;
	int fd, timed_out, xattr_ok = 0, mimic_ok = 0;

	if (argc == 4 && strcmp(argv[1], "--handler") == 0)
		return handler_main(atoi(argv[2]), argv[3]);

	setvbuf(stderr, NULL, _IOLBF, 0);
	signal(SIGALRM, on_hang);
	alarm(70);
	if (!mkdtemp(dir)) {
		printf("PROBE-FAIL crashpad-handshake-probe mkdtemp errno=%d\n", errno);
		return 1;
	}

	phase = "xattr";
	{
		char value[8];
		int set = setxattr(dir, "com.example.probe", "1", 1, 0, 0);
		int set_errno = set ? errno : 0;
		ssize_t got = getxattr(dir, "com.example.probe", value, sizeof(value), 0, 0);
		int get_errno = got < 0 ? errno : 0;
		ssize_t none = getxattr(dir, "com.example.absent", value, sizeof(value), 0, 0);
		int none_errno = none < 0 ? errno : 0;

		xattr_ok = set == 0 && got == 1 && none < 0 && none_errno == ENOATTR;
		fprintf(stderr, "CPH-xattr set=%d/%d get=%zd/%d absent=%zd/%d\n", set, set_errno, got, get_errno,
		        none, none_errno);
	}

	phase = "mimic";
	{
		uint32_t size = sizeof(self);
		extern int _NSGetExecutablePath(char *, uint32_t *);
		if (_NSGetExecutablePath(self, &size) != 0)
			snprintf(self, sizeof(self), "%s", argv[0]);
		char *av[] = { self, "--handler", NULL, dir, NULL };
		fd = spawn_handler("mimic", av, 2, "%d", 1, &pid);
		if (fd >= 0 && read_hello("mimic", fd, &token, name, sizeof(name)) == 2 && send_checkin(name, token)) {
			char done = 0;
			mimic_ok = read_upto(fd, &done, 1, TOKEN_WAIT_MS, &timed_out) == 1 && done == 'K';
		}
		if (fd >= 0)
			close(fd);
	}

	const char *helper = getenv("CPH_HELPER");
	if (!helper)
		helper = access(helper_paths[0], X_OK) == 0 ? helper_paths[0] : helper_paths[1];
	int have_real = access(helper, X_OK) == 0;
	int chain_ok = 0, direct_ok = 0;
	if (have_real) {
		snprintf(db_arg, sizeof(db_arg), "--database=%s/chain-db", dir);
		snprintf(metrics_arg, sizeof(metrics_arg), "--metrics-dir=%s", dir);
		char *av[] = { (char *)helper, "--monitor-self-annotation=ptype=crashpad-handler", db_arg, metrics_arg,
		               "--annotation=prod=probe", NULL, NULL };

		phase = "chain";
		fd = spawn_handler("chain", av, 5, "--handshake-fd=%d", 1, &pid);
		if (fd >= 0) {
			chain_ok = read_hello("chain", fd, &token, name, sizeof(name));
			close(fd);
		}

		phase = "direct";
		snprintf(db_arg, sizeof(db_arg), "--database=%s/direct-db", dir);
		fd = spawn_handler("direct", av, 5, "--handshake-fd=%d", 0, &pid);
		if (fd >= 0) {
			direct_ok = read_hello("direct", fd, &token, name, sizeof(name));
			close(fd);
			if (pid > 0)
				describe_end(pid, end_text, sizeof(end_text));
		}
	}

	int ok = xattr_ok && mimic_ok && (!have_real || (chain_ok == 2 && direct_ok == 2));
	printf("%s crashpad-handshake-probe xattr=%d mimic=%d real=%s chain=%d direct=%d direct_end=%s\n",
	       ok ? "PROBE-OK" : "PROBE-FAIL", xattr_ok, mimic_ok, have_real ? "present" : "absent", chain_ok,
	       direct_ok, end_text);
	return ok ? 0 : 1;
}
