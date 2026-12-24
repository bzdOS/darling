/* tty-ioctl-probe.c - a terminal is a terminal: its settings, its queues, its window, its process group.
 *
 * START_AI_HEADER
 * MODULE: tests/src/tty-ioctl-probe.c
 * PURPOSE: the terminal calls of a process reach the terminal and answer as XNU does. A file and a pipe are no
 *   terminals and nothing is written for them. A pseudo-terminal can be made. Settings come back as they were set
 *   (flags, character size, speeds, control characters, VMIN and VTIME of 0) and act on what goes through. Flush,
 *   drain, stop and start, window size, line discipline, controlling terminal and its process group.
 *   No break is sent: a host pseudo-terminal refuses it. The guest root of a run has no /dev/ptmx and no /dev/pts, so
 *   the pair is made of the host devices under /Volumes/SystemRoot, with the calls posix_openpt and ptsname make.
 * INTERFACE: no arguments. One line per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK tty-ioctl: all checks
 *   PROBE-FAIL tty-ioctl: <n> checks failed
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define HOST_ROOT "/Volumes/SystemRoot"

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

static void check(int ok, const char* what, long got, long wanted, int error) {
	say("tty-ioctl: %s %s: 0x%lx (wanted 0x%lx, errno %d)\n", ok ? "ok  " : "FAIL", what, got, wanted, error);
	if (!ok) {
		++failures;
	}
}

#define SAME(what, got, wanted) \
	do { \
		errno = 0; \
		long got_ = (long)(got); \
		int error_ = errno; \
		long wanted_ = (long)(wanted); \
		check(got_ == wanted_, what, got_, wanted_, error_); \
	} while (0)

#define REFUSED(what, call) \
	do { \
		errno = 0; \
		int result_ = (call); \
		int error_ = errno; \
		check(result_ == -1 && error_ == ENOTTY, what, result_, -1, error_); \
	} while (0)

/* START_NO_TERMINAL */
static void no_terminal(int fd) {
	struct termios settings, before;
	struct winsize window;

	memset(&settings, 0x5a, sizeof(settings));
	before = settings;
	SAME("no terminal: isatty", isatty(fd), 0);
	REFUSED("no terminal: tcgetattr", tcgetattr(fd, &settings));
	SAME("no terminal: settings left as they were", memcmp(&settings, &before, sizeof(settings)) == 0, 1);
	REFUSED("no terminal: tcsetattr", tcsetattr(fd, TCSANOW, &settings));
	REFUSED("no terminal: TIOCGWINSZ", ioctl(fd, TIOCGWINSZ, &window));
	REFUSED("no terminal: tcdrain", tcdrain(fd));
}
/* END_NO_TERMINAL */

static int make_pair(int* master, int* slave) {
	char name[128] = "", path[160];

	*master = open(HOST_ROOT "/dev/ptmx", O_RDWR | O_NOCTTY);
	SAME("open of the master", *master >= 0, 1);
	SAME("grantpt", grantpt(*master), 0);
	SAME("unlockpt", unlockpt(*master), 0);
	SAME("name of the slave", ioctl(*master, TIOCPTYGNAME, name), 0);
	SAME("it is a device name", strncmp(name, "/dev/", 5), 0);
	snprintf(path, sizeof(path), HOST_ROOT "%s", name);
	*slave = open(path, O_RDWR | O_NOCTTY);
	SAME("open of the slave", *slave >= 0, 1);
	return *slave >= 0 ? 0 : -1;
}

static int readable(int fd, int milliseconds) {
	struct pollfd one = { fd, POLLIN, 0 };

	return poll(&one, 1, milliseconds) > 0;
}

/* whether exactly the wanted bytes arrive on fd */
static int arrives(int fd, const char* wanted) {
	char got[64];
	size_t have = 0, length = strlen(wanted);

	while (have < length && readable(fd, 2000)) {
		ssize_t n = read(fd, got + have, sizeof(got) - have);

		if (n <= 0) {
			break;
		}
		have += (size_t)n;
	}
	return have == length && memcmp(got, wanted, length) == 0;
}

/* START_ROUND_TRIP */
static void round_trip(int slave) {
	static const tcflag_t sizes[] = { CS5, CS7, CS6 };
	struct termios set, got;
	unsigned i;

	memset(&set, 0, sizeof(set));
	SAME("isatty of the slave", isatty(slave), 1);
	SAME("tcgetattr", tcgetattr(slave, &set), 0);
	SAME("default character size", set.c_cflag & CSIZE, CS8);
	SAME("default output speed", cfgetospeed(&set), B9600);
	SAME("default input speed", cfgetispeed(&set), B9600);
	SAME("default line editing and echo", set.c_lflag & (ICANON | ECHO), ICANON | ECHO);
	SAME("default end of file character", set.c_cc[VEOF], 4);
	SAME("default VMIN", set.c_cc[VMIN], 1);
	SAME("default VTIME", set.c_cc[VTIME], 0);

	set.c_iflag = IGNBRK | INPCK | ISTRIP | IXON | IXANY | IXOFF | IUTF8;
	set.c_oflag = OPOST | ONLCR | OCRNL | ONOCR;
	set.c_cflag = CS6 | CREAD | CSTOPB | PARENB | PARODD | HUPCL | CLOCAL | CCTS_OFLOW | CRTS_IFLOW;
	set.c_lflag = ISIG | ECHOK | TOSTOP | NOFLSH | IEXTEN;
	set.c_cc[VMIN] = 0;
	set.c_cc[VTIME] = 0;
	set.c_cc[VINTR] = 1;
	set.c_cc[VQUIT] = _POSIX_VDISABLE;
	set.c_cc[VEOL] = 2;
	cfsetospeed(&set, B38400);
	cfsetispeed(&set, B9600);
	SAME("tcsetattr", tcsetattr(slave, TCSANOW, &set), 0);
	memset(&got, 0, sizeof(got));
	SAME("tcgetattr after it", tcgetattr(slave, &got), 0);
	SAME("input flags", got.c_iflag, set.c_iflag);
	SAME("output flags", got.c_oflag, set.c_oflag);
	SAME("control flags", got.c_cflag, set.c_cflag);
	SAME("local flags", got.c_lflag & ~(tcflag_t)(PENDIN | FLUSHO), set.c_lflag);
	SAME("VMIN of 0", got.c_cc[VMIN], 0);
	SAME("VTIME of 0", got.c_cc[VTIME], 0);
	SAME("interrupt character", got.c_cc[VINTR], 1);
	SAME("no quit character", got.c_cc[VQUIT], _POSIX_VDISABLE);
	SAME("second end of line character", got.c_cc[VEOL], 2);
	SAME("output speed", cfgetospeed(&got), B38400);
	SAME("input speed", cfgetispeed(&got), B9600);

	for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
		set.c_cflag = (set.c_cflag & ~(tcflag_t)CSIZE) | sizes[i];
		SAME("tcsetattr of a character size", tcsetattr(slave, TCSANOW, &set), 0);
		SAME("tcgetattr of it", tcgetattr(slave, &got), 0);
		SAME("character size", got.c_cflag & CSIZE, sizes[i]);
	}
}
/* END_ROUND_TRIP */

/* START_TRAFFIC */
static void traffic(int master, int slave) {
	struct termios set, got;
	char byte[8];
	int none = 0;

	memset(&set, 0, sizeof(set));
	memset(&got, 0, sizeof(got));
	tcgetattr(slave, &set);
	set.c_iflag = ICRNL;
	set.c_oflag = OPOST | ONLCR;
	set.c_cflag = CS8 | CREAD;
	set.c_lflag = ICANON;
	set.c_cc[VMIN] = 1;
	set.c_cc[VTIME] = 0;
	set.c_cc[VERASE] = 0x7f;
	set.c_cc[VEOF] = 4;
	cfsetspeed(&set, B115200);
	SAME("tcsetattr for the traffic", tcsetattr(slave, TCSAFLUSH, &set), 0);
	SAME("tcgetattr of it", tcgetattr(slave, &got), 0);
	SAME("speed 115200", cfgetospeed(&got), B115200);
	SAME("write of a line", write(slave, "x\n", 2), 2);
	SAME("newline sent as CR LF", arrives(master, "x\r\n"), 1);

	set.c_oflag = 0;
	SAME("tcsetattr without output processing", tcsetattr(slave, TCSADRAIN, &set), 0);
	SAME("write of a line", write(slave, "y\n", 2), 2);
	SAME("newline sent as it is", arrives(master, "y\n"), 1);
	SAME("write of a line with an erase in it", write(master, "ab\x7f\n", 4), 4);
	SAME("erase applied to the line", arrives(slave, "a\n"), 1);

	set.c_lflag = 0;
	set.c_cc[VMIN] = 0;
	SAME("tcsetattr of VMIN 0", tcsetattr(slave, TCSANOW, &set), 0);
	SAME("tcgetattr of it", tcgetattr(slave, &got), 0);
	/* with another VTIME the read would last */
	if (got.c_cc[VMIN] == 0 && got.c_cc[VTIME] == 0) {
		SAME("read with VMIN 0 returns at once", read(slave, byte, sizeof(byte)), 0);
	}

	set.c_lflag = ICANON;
	set.c_cc[VMIN] = 1;
	SAME("tcsetattr back to lines", tcsetattr(slave, TCSANOW, &set), 0);
	SAME("write of input", write(master, "zz\n", 3), 3);
	SAME("input queued", readable(slave, 2000), 1);
	SAME("tcflush of input", tcflush(slave, TCIFLUSH), 0);
	SAME("nothing left to read", readable(slave, 200), 0);
	SAME("tcflush of output", tcflush(slave, TCOFLUSH), 0);
	SAME("tcflush of both", tcflush(slave, TCIOFLUSH), 0);
	SAME("TIOCFLUSH of no direction", ioctl(slave, TIOCFLUSH, &none), 0);
	SAME("tcdrain", tcdrain(slave), 0);

	SAME("tcflow stops the output", tcflow(slave, TCOOFF), 0);
	SAME("write while stopped", write(slave, "q", 1), 1);
	SAME("held back", readable(master, 200), 0);
	SAME("tcflow starts it", tcflow(slave, TCOON), 0);
	SAME("sent after the start", arrives(master, "q"), 1);
}
/* END_TRAFFIC */

static void window_and_discipline(int master, int slave) {
	struct winsize set = { 33, 111, 0, 0 }, got = { 0, 0, 0, 0 };
	int discipline = -1;

	SAME("TIOCSWINSZ on the master", ioctl(master, TIOCSWINSZ, &set), 0);
	SAME("TIOCGWINSZ on the slave", ioctl(slave, TIOCGWINSZ, &got), 0);
	SAME("rows", got.ws_row, 33);
	SAME("columns", got.ws_col, 111);
	SAME("TIOCGETD", ioctl(slave, TIOCGETD, &discipline), 0);
	SAME("line discipline", discipline, 0);
}

/* START_CONTROLLING_TERMINAL */
/* A pair of its own: the end of a session takes its terminal away from every descriptor. */
static void controlling_terminal(void) {
	int master = -1, slave = -1, status = 0;
	pid_t child;

	if (make_pair(&master, &slave) != 0) {
		return;
	}
	child = fork();
	if (child == 0) {
		failures = 0;
		SAME("setsid", setsid() == getpid(), 1);
		SAME("TIOCSCTTY", ioctl(slave, TIOCSCTTY, 0), 0);
		SAME("tcgetpgrp", tcgetpgrp(slave), getpgrp());
		SAME("tcsetpgrp", tcsetpgrp(slave, getpgrp()), 0);
		_exit(failures == 0 ? 0 : 3);
	}
	SAME("waitpid of the session", waitpid(child, &status, 0) == child, 1);
	SAME("the child in its own session passed", WIFEXITED(status) && WEXITSTATUS(status) == 0, 1);
	close(slave);
	close(master);
}
/* END_CONTROLLING_TERMINAL */

int main(void) {
	char path[100];
	int fd, ends[2], master = -1, slave = -1;

	alarm(40);
	signal(SIGHUP, SIG_IGN);

	snprintf(path, sizeof(path), "/tmp/tty-ioctl-probe.%d", (int)getpid());
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	SAME("a file to ask", fd >= 0, 1);
	no_terminal(fd);
	close(fd);
	unlink(path);
	SAME("a pipe to ask", pipe(ends), 0);
	no_terminal(ends[0]);
	close(ends[0]);
	close(ends[1]);

	if (make_pair(&master, &slave) == 0) {
		SAME("isatty of the master", isatty(master), 1);
		round_trip(slave);
		traffic(master, slave);
		window_and_discipline(master, slave);
		close(slave);
		close(master);
	}
	controlling_terminal();

	if (failures == 0) {
		say("PROBE-OK tty-ioctl: all checks\n");
		return 0;
	}
	say("PROBE-FAIL tty-ioctl: %d checks failed\n", failures);
	return 3;
}
