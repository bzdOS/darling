/* unix-address-echo-probe.c - a unix socket address comes back as bind(2) was given it.
 *
 * START_AI_HEADER
 * MODULE: tests/src/unix-address-echo-probe.c
 * PURPOSE: XNU keeps the address of a unix socket as bound and hands it back from getsockname, getpeername, accept,
 *   recvfrom and recvmsg; bind, connect, sendto and sendmsg take any spelling of the file. An emulation which rewrites
 *   the path on its way to the host shows the rewrite in the answers, or loses a part of sun_path to it.
 * INTERFACE: no arguments (the program runs itself once as "inherited <fd> <path>"). Prints "ok <check>" or
 *   "FAIL <check> ..." per check and one verdict line, exit 0 or 3:
 *   PROBE-OK unix-address-echo-probe checks=<N>
 *   PROBE-FAIL unix-address-echo-probe failed=<N>/<N>: <check> ...
 *   /tmp has to lead to /private/tmp, as on macOS.
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "unix-address-echo-probe"
#define PATH_OFFSET offsetof(struct sockaddr_un, sun_path)
#define PATH_ROOM ((int)sizeof(((struct sockaddr_un*)0)->sun_path))

extern int pthread_fchdir_np(int fd);

static int total, failed;
static char failed_names[2048];

/* START_PROBE_REPORT */
static void check(const char* prefix, const char* call, int ok, const char* format, ...) {
	int saved = errno;
	char name[64];
	va_list args;

	snprintf(name, sizeof(name), "%s_%s", prefix, call);
	++total;
	if (ok) {
		printf("ok %s\n", name);
		return;
	}
	++failed;
	strlcat(failed_names, " ", sizeof(failed_names));
	strlcat(failed_names, name, sizeof(failed_names));
	printf("FAIL %s errno=%d ", name, saved);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}
/* END_PROBE_REPORT */

/* START_PROBE_ADDRESS */
/* the length counts no terminator, as SUN_LEN() does: a name may fill sun_path to its last byte */
static socklen_t make_address(struct sockaddr_un* out, const char* path) {
	int length = (int)strlen(path);

	memset(out, 0, sizeof(*out));
	memcpy(out->sun_path, path, length < PATH_ROOM ? length : PATH_ROOM);
	out->sun_family = AF_UNIX;
	out->sun_len = (unsigned char)(PATH_OFFSET + length);
	return out->sun_len;
}

/* XNU answers with the bound length; a terminator counted in it is tolerated */
static int names(const struct sockaddr_storage* from, socklen_t length, const char* path) {
	const struct sockaddr_un* un = (const struct sockaddr_un*)from;
	size_t n = strlen(path);

	return un->sun_family == AF_UNIX && memcmp(un->sun_path, path, n) == 0
	    && (length == PATH_OFFSET + n || (length == PATH_OFFSET + n + 1 && ((const char*)un)[PATH_OFFSET + n] == '\0'));
}

static void check_echo(const char* prefix, const char* call, int answered, const struct sockaddr_storage* from,
    socklen_t length, const char* path) {
	const struct sockaddr_un* un = (const struct sockaddr_un*)from;
	int shown = answered && length > PATH_OFFSET ? (int)(length - PATH_OFFSET) : 0;

	check(prefix, call, answered && names(from, length, path), "want='%s' got='%.*s' length=%d", path, shown, un->sun_path,
	    answered ? (int)length : -1);
}

static int readable(int fd) {
	struct timeval wait = { 2, 0 };
	fd_set set;

	FD_ZERO(&set);
	FD_SET(fd, &set);
	return select(fd + 1, &set, NULL, NULL, &wait) == 1;
}
/* END_PROBE_ADDRESS */

/* START_PROBE_STREAM */
/* a listener and a named client: each learns the other's name, and the listener its own */
static void stream_round(const char* tag, const char* server, const char* client) {
	struct sockaddr_un server_address, client_address;
	struct sockaddr_storage from;
	socklen_t server_length = make_address(&server_address, server);
	socklen_t client_length = make_address(&client_address, client);
	socklen_t length;
	int listener = socket(AF_UNIX, SOCK_STREAM, 0);
	int connector = socket(AF_UNIX, SOCK_STREAM, 0);
	int accepted = -1;
	int ok, answered;

	errno = 0;
	ok = bind(listener, (struct sockaddr*)&server_address, server_length) == 0 && listen(listener, 1) == 0;
	check(tag, "bind", ok, "'%s'", server);

	memset(&from, 0, sizeof(from));
	length = sizeof(from);
	errno = 0;
	answered = ok && getsockname(listener, (struct sockaddr*)&from, &length) == 0;
	check_echo(tag, "getsockname", answered, &from, length, server);

	errno = 0;
	ok = bind(connector, (struct sockaddr*)&client_address, client_length) == 0
	    && connect(connector, (struct sockaddr*)&server_address, server_length) == 0;
	check(tag, "connect", ok, "'%s' from '%s'", server, client);

	memset(&from, 0, sizeof(from));
	length = sizeof(from);
	errno = 0;
	answered = ok && getpeername(connector, (struct sockaddr*)&from, &length) == 0;
	check_echo(tag, "getpeername", answered, &from, length, server);

	memset(&from, 0, sizeof(from));
	length = sizeof(from);
	errno = 0;
	if (ok && readable(listener)) {
		accepted = accept(listener, (struct sockaddr*)&from, &length);
	}
	check_echo(tag, "accept", accepted >= 0, &from, length, client);

	close(accepted);
	close(connector);
	close(listener);
	unlink(server);
	unlink(client);
}
/* END_PROBE_STREAM */

/* START_PROBE_DATAGRAM */
static void datagram_round(const char* tag, const char* receiver_path, const char* sender_path) {
	struct sockaddr_un receiver_address, sender_address;
	struct sockaddr_storage from;
	socklen_t receiver_length = make_address(&receiver_address, receiver_path);
	socklen_t sender_length = make_address(&sender_address, sender_path);
	socklen_t length;
	int receiver = socket(AF_UNIX, SOCK_DGRAM, 0);
	int sender = socket(AF_UNIX, SOCK_DGRAM, 0);
	struct msghdr message;
	struct iovec part;
	char text[8];
	int bound, use_message;
	ssize_t sent, taken;

	bound = bind(receiver, (struct sockaddr*)&receiver_address, receiver_length) == 0
	    && bind(sender, (struct sockaddr*)&sender_address, sender_length) == 0;

	for (use_message = 0; use_message < 2; use_message++) {
		memset(&message, 0, sizeof(message));
		part.iov_base = "ping";
		part.iov_len = 4;
		message.msg_name = &receiver_address;
		message.msg_namelen = receiver_length;
		message.msg_iov = &part;
		message.msg_iovlen = 1;
		errno = 0;
		sent = -1;
		if (bound) {
			sent = use_message ? sendmsg(sender, &message, 0)
			                   : sendto(sender, "ping", 4, 0, (struct sockaddr*)&receiver_address, receiver_length);
		}
		check(tag, use_message ? "sendmsg" : "sendto", sent == 4, "sent=%d to '%s'", (int)sent, receiver_path);

		memset(&from, 0, sizeof(from));
		length = sizeof(from);
		taken = -1;
		errno = 0;
		if (sent == 4 && readable(receiver)) {
			if (use_message) {
				part.iov_base = text;
				part.iov_len = sizeof(text);
				message.msg_name = &from;
				message.msg_namelen = sizeof(from);
				taken = recvmsg(receiver, &message, 0);
				length = message.msg_namelen;
			} else {
				taken = recvfrom(receiver, text, sizeof(text), 0, (struct sockaddr*)&from, &length);
			}
		}
		check_echo(tag, use_message ? "recvmsg" : "recvfrom", taken == 4, &from, length, sender_path);
	}

	close(sender);
	close(receiver);
	unlink(receiver_path);
	unlink(sender_path);
}
/* END_PROBE_DATAGRAM */

/* both kinds of socket under one way of writing the directory */
static void spelled_rounds(const char* tag, const char* before) {
	char first[PATH_MAX], second[PATH_MAX];

	snprintf(first, sizeof(first), "%ss", before);
	snprintf(second, sizeof(second), "%sc", before);
	stream_round(tag, first, second);
	snprintf(first, sizeof(first), "%sr", before);
	snprintf(second, sizeof(second), "%sd", before);
	datagram_round(tag, first, second);
}

/* START_PROBE_REACH */
/* a listener bound as `bound` is reached as `asked`, and its name stays the one it bound */
static void reach(const char* tag, const char* bound, const char* asked) {
	struct sockaddr_un bound_address, asked_address;
	struct sockaddr_storage from;
	socklen_t bound_length = make_address(&bound_address, bound);
	socklen_t asked_length = make_address(&asked_address, asked);
	socklen_t length = sizeof(from);
	int listener = socket(AF_UNIX, SOCK_STREAM, 0);
	int connector = socket(AF_UNIX, SOCK_STREAM, 0);
	int ok, answered;

	errno = 0;
	ok = bind(listener, (struct sockaddr*)&bound_address, bound_length) == 0 && listen(listener, 1) == 0
	    && connect(connector, (struct sockaddr*)&asked_address, asked_length) == 0;
	check(tag, "reach", ok, "bound '%s' asked '%s'", bound, asked);

	memset(&from, 0, sizeof(from));
	errno = 0;
	answered = ok && getpeername(connector, (struct sockaddr*)&from, &length) == 0;
	check_echo(tag, "peer", answered, &from, length, bound);

	close(connector);
	close(listener);
	unlink(bound);
}

/* the longest name under `dir` that binds; it has to be the name of the file made, not of a cut one */
static int longest_name(const char* dir) {
	struct sockaddr_un address;
	char path[PATH_ROOM + 1];
	struct stat made;
	int length;

	for (length = PATH_ROOM; length > (int)strlen(dir) + 1; --length) {
		int fd = socket(AF_UNIX, SOCK_STREAM, 0);
		int ok;

		memset(path, 'n', length);
		path[length] = '\0';
		memcpy(path, dir, strlen(dir));
		path[strlen(dir)] = '/';
		ok = bind(fd, (struct sockaddr*)&address, make_address(&address, path)) == 0;
		close(fd);
		if (ok) {
			ok = stat(path, &made) == 0 && S_ISSOCK(made.st_mode);
			unlink(path);
			return ok ? length : -1;
		}
	}
	return 0;
}

/* a relative address as long as sun_path: a program changes directory to get one */
static void longest_relative(void) {
	char name[PATH_ROOM + 1];

	memset(name, 'L', PATH_ROOM);
	name[PATH_ROOM] = '\0';
	reach("relative_longest", name, name);
}

/* START_PROBE_THREAD_CWD */
/* a relative name is taken from the thread's own directory when it has one */
static void thread_directory(const char* dir) {
	struct sockaddr_un address;
	char sub[PATH_MAX], made[PATH_MAX];
	struct stat found;
	int directory, fd, ok;

	snprintf(sub, sizeof(sub), "%s/sub", dir);
	snprintf(made, sizeof(made), "%s/t", sub);
	mkdir(sub, 0700);
	directory = open(sub, O_RDONLY);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	errno = 0;
	ok = directory >= 0 && pthread_fchdir_np(directory) == 0
	    && bind(fd, (struct sockaddr*)&address, make_address(&address, "t")) == 0;
	pthread_fchdir_np(-1);
	ok = ok && stat(made, &found) == 0 && stat("t", &found) != 0;
	check("thread_directory", "bind", ok, "'%s'", made);
	close(fd);
	close(directory);
	unlink(made);
	rmdir(sub);
}
/* END_PROBE_THREAD_CWD */

/* START_PROBE_INHERITED */
/* the new program reads the address before it has named a file of its own */
static void inherited(const char* path) {
	struct sockaddr_un address;
	char program[PATH_MAX], number[16];
	uint32_t size = sizeof(program);
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	int status = -1;
	pid_t child = -1;

	errno = 0;
	if (bind(fd, (struct sockaddr*)&address, make_address(&address, path)) == 0
	    && _NSGetExecutablePath(program, &size) == 0) {
		snprintf(number, sizeof(number), "%d", fd);
		child = fork();
		if (child == 0) {
			char* const arguments[] = { program, "inherited", number, (char*)path, NULL };

			execv(program, arguments);
			_exit(127);
		}
	}
	if (child > 0) {
		waitpid(child, &status, 0);
	}
	check("inherited", "getsockname", child > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0, "status=%d", status);
	close(fd);
	unlink(path);
}

static int inherited_child(int fd, const char* path) {
	struct sockaddr_storage from;
	socklen_t length = sizeof(from);

	memset(&from, 0, sizeof(from));
	if (getsockname(fd, (struct sockaddr*)&from, &length) != 0) {
		return 2;
	}
	if (names(&from, length, path)) {
		return 0;
	}
	printf("inherited got='%s' length=%d\n", ((const struct sockaddr_un*)&from)->sun_path, (int)length);
	return 1;
}
/* END_PROBE_INHERITED */
/* END_PROBE_REACH */

/* START_PROBE_MAIN */
int main(int argc, char** argv) {
	char dir[] = "/tmp/uae.XXXXXX";
	char host_dir[] = "/Volumes/SystemRoot/tmp/uae-host.XXXXXX";
	char private_dir[64], before[PATH_MAX], first[PATH_MAX], second[PATH_MAX];
	int through_link, direct;

	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc == 4 && strcmp(argv[1], "inherited") == 0) {
		return inherited_child(atoi(argv[2]), argv[3]);
	}
	alarm(45);

	if (mkdtemp(dir) == NULL || chdir(dir) != 0) {
		check("setup", "mkdtemp", 0, "'%s'", dir);
		goto verdict;
	}
	snprintf(private_dir, sizeof(private_dir), "/private%s", dir);

	/* the answers carry the spelling of bind */
	snprintf(before, sizeof(before), "%s/", dir);
	spelled_rounds("tmp", before);
	snprintf(before, sizeof(before), "%s/", private_dir);
	spelled_rounds("private", before);
	snprintf(before, sizeof(before), "%s/..%s//./", dir, dir + strlen("/tmp"));
	spelled_rounds("dotted", before);
	spelled_rounds("relative", "");
	spelled_rounds("dot_relative", "./");

	/* one file, two spellings */
	snprintf(first, sizeof(first), "%s/two", dir);
	snprintf(second, sizeof(second), "%s/two", private_dir);
	reach("other_spelling", first, second);
	reach("other_spelling_back", second, first);
	reach("relative_asked", first, "two");

	/* links and letter case which only the guest resolves */
	snprintf(first, sizeof(first), "%s/target", dir);
	snprintf(second, sizeof(second), "%s/alias", dir);
	symlink("target", second);
	reach("link_name", first, second);
	unlink(second);
	snprintf(second, sizeof(second), "%s/TARGET", dir);
	reach("other_case", first, second);

	snprintf(second, sizeof(second), "%s/absolute", dir);
	symlink(dir, second);
	snprintf(before, sizeof(before), "%s/absolute/far", dir);
	snprintf(first, sizeof(first), "%s/far", dir);
	{
		/* XNU would answer with the spelling through the link: only the reach is asked here */
		struct sockaddr_un bound_address, asked_address;
		int listener = socket(AF_UNIX, SOCK_STREAM, 0);
		int connector = socket(AF_UNIX, SOCK_STREAM, 0);
		struct stat made;
		int ok;

		errno = 0;
		ok = bind(listener, (struct sockaddr*)&bound_address, make_address(&bound_address, before)) == 0
		    && listen(listener, 1) == 0
		    && connect(connector, (struct sockaddr*)&asked_address, make_address(&asked_address, first)) == 0
		    && stat(first, &made) == 0;
		check("absolute_link", "reach", ok, "'%s'", before);
		close(connector);
		close(listener);
		unlink(first);
	}
	unlink(second);

	/* room in sun_path */
	longest_relative();
	through_link = longest_name(dir);
	direct = longest_name(private_dir);
	check("longest", "name", direct > 0 && through_link == direct, "through /tmp=%d through /private/tmp=%d", through_link,
	    direct);

	thread_directory(dir);

	snprintf(first, sizeof(first), "%s/i", dir);
	inherited(first);

	/* the way out of the guest root */
	if (mkdtemp(host_dir) == NULL) {
		check("systemroot", "mkdtemp", 0, "'%s'", host_dir);
	} else {
		snprintf(before, sizeof(before), "%s/", host_dir);
		spelled_rounds("systemroot", before);
		rmdir(host_dir);
	}

	chdir("/");
	rmdir(dir);

verdict:
	if (failed) {
		printf("PROBE-FAIL " NAME " failed=%d/%d:%s\n", failed, total, failed_names);
		return 3;
	}
	printf("PROBE-OK " NAME " checks=%d\n", total);
	return 0;
}
/* END_PROBE_MAIN */
