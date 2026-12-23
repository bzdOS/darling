/* fileport-makefd-probe.c - a descriptor that travels as a Mach port comes back as a descriptor of the same open file.
 * START_AI_HEADER
 * MODULE: tests/src/fileport-makefd-probe.c
 * PURPOSE: fileport_makeport() and fileport_makefd() are how one process hands a file, a pipe or a socket to another
 *   over Mach messages; a multi-process application starts its helpers this way.
 * INTERFACE: sh build-freebsd/guest-probe.sh fileport-makefd-probe 60
 *   PROBE-OK fileport-makefd: <N> cases
 *   PROBE-FAIL fileport-makefd: <case> ... (every failed case has its own FPM line above)
 * CONTRACT (XNU sys_fileport_makefd): the new descriptor shares the file offset, is close-on-exec, and lives on after
 *   the port; a port that is not a fileport is EINVAL; nobody keeps the file once the descriptors and the port are gone.
 * END_AI_HEADER */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <mach/mach.h>

extern int fileport_makeport(int fd, mach_port_t *port);
extern int fileport_makefd(mach_port_t port);
extern kern_return_t bootstrap_check_in(mach_port_t bp, const char *name, mach_port_t *sp);
extern kern_return_t bootstrap_look_up(mach_port_t bp, const char *name, mach_port_t *sp);

static int cases;
static char failed[256];

static void check(const char *name, int ok, long value)
{
	cases++;
	if (!ok && strlen(failed) < 200) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("FPM %s %s value=%ld errno=%d\n", name, ok ? "ok" : "bad", value, errno);
	fflush(stdout);
}

/* START_ONE_PROCESS */
static void same_file(void)
{
	char path[] = "/tmp/fileport-makefd.XXXXXX", buf[8] = "";
	mach_port_t port = MACH_PORT_NULL;
	int fd = mkstemp(path), fd1, fd2, flags;

	if (fd < 0 || write(fd, "0123456789", 10) != 10 || lseek(fd, 3, SEEK_SET) != 3) {
		check("setup", 0, fd);
		return;
	}
	unlink(path);
	check("makeport", fileport_makeport(fd, &port) == 0 && port != MACH_PORT_NULL, port);
	close(fd);

	errno = 0;
	fd1 = fileport_makefd(port);
	check("makefd", fd1 >= 0, fd1);
	fd2 = fileport_makefd(port);
	check("makefd-twice", fd2 >= 0 && fd2 != fd1, fd2);
	flags = fcntl(fd1, F_GETFD);
	check("close-on-exec", fd1 >= 0 && flags == FD_CLOEXEC, flags);

	mach_port_deallocate(mach_task_self(), port);
	check("outlives-port", read(fd1, buf, 2) == 2 && memcmp(buf, "34", 2) == 0, buf[0]);
	check("shared-offset", read(fd2, buf, 2) == 2 && memcmp(buf, "56", 2) == 0, buf[0]);
	close(fd1);
	close(fd2);
}

static void not_a_fileport(void)
{
	mach_port_t port = MACH_PORT_NULL;
	int rc;

	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
	mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
	errno = 0;
	rc = fileport_makefd(port);
	check("plain-port", rc == -1 && errno == EINVAL, rc);
	errno = 0;
	rc = fileport_makefd(mach_task_self());
	check("task-port", rc == -1 && errno == EINVAL, rc);
	errno = 0;
	rc = fileport_makefd(MACH_PORT_NULL);
	check("null-port", rc == -1 && errno == EINVAL, rc);
	errno = 0;
	rc = fileport_makefd(MACH_PORT_DEAD);
	check("dead-port", rc == -1 && errno == EINVAL, rc);
}

/* the reader sees the end of the pipe only when no copy of the write end is left anywhere */
static void nothing_left(void)
{
	mach_port_t port = MACH_PORT_NULL;
	int ends[2], again, i;
	char byte;
	long got = -1;

	if (pipe(ends) != 0 || fileport_makeport(ends[1], &port) != 0) {
		check("pipe-setup", 0, port);
		return;
	}
	again = fileport_makefd(port);
	close(ends[1]);
	check("pipe-write", again >= 0 && write(again, "x", 1) == 1 && read(ends[0], &byte, 1) == 1 && byte == 'x', again);
	close(again);
	mach_port_deallocate(mach_task_self(), port);
	fcntl(ends[0], F_SETFL, O_NONBLOCK);
	for (i = 0; i < 100 && got != 0; i++) {
		got = read(ends[0], &byte, 1);
		if (got != 0) {
			usleep(50000);
		}
	}
	check("nothing-left", got == 0, got);
	close(ends[0]);
}
/* END_ONE_PROCESS */

/* START_TWO_PROCESSES */
typedef struct {
	mach_msg_header_t header;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t file;
} file_message_t;

static int send_file(const char *service, int fd)
{
	mach_port_t to = MACH_PORT_NULL, port = MACH_PORT_NULL;
	file_message_t message;

	if (bootstrap_look_up(bootstrap_port, service, &to) != KERN_SUCCESS) {
		return 2;
	}
	if (fileport_makeport(fd, &port) != 0) {
		return 3;
	}
	memset(&message, 0, sizeof message);
	message.header.msgh_bits = MACH_MSGH_BITS_COMPLEX | MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	message.header.msgh_size = sizeof message;
	message.header.msgh_remote_port = to;
	message.body.msgh_descriptor_count = 1;
	message.file.name = port;
	message.file.disposition = MACH_MSG_TYPE_MOVE_SEND;
	message.file.type = MACH_MSG_PORT_DESCRIPTOR;
	return mach_msg(&message.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof message, 0, MACH_PORT_NULL, 5000,
		MACH_PORT_NULL) == MACH_MSG_SUCCESS ? 0 : 4;
}

/* the child makes the pipe, so the parent can only have it through the port, and is gone before the parent reads */
static void other_process(void)
{
	struct { file_message_t message; char trailer[128]; } in;
	mach_port_t service_port = MACH_PORT_NULL;
	char service[64], buf[8] = "";
	kern_return_t kr;
	int status = -1, fd;
	pid_t child;

	snprintf(service, sizeof service, "fileport-makefd-probe.%d", (int)getpid());
	kr = bootstrap_check_in(bootstrap_port, service, &service_port);
	check("bootstrap", kr == KERN_SUCCESS, kr);
	if (kr != KERN_SUCCESS) {
		return;
	}
	child = fork();
	if (child == 0) {
		int ends[2];

		if (pipe(ends) != 0 || write(ends[1], "hand", 4) != 4) {
			_exit(1);
		}
		_exit(send_file(service, ends[0]));
	}
	memset(&in, 0, sizeof in);
	kr = mach_msg(&in.message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof in, service_port, 15000,
		MACH_PORT_NULL);
	while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
	}
	check("message", kr == MACH_MSG_SUCCESS && status == 0, kr ? kr : status);
	if (kr != MACH_MSG_SUCCESS) {
		return;
	}
	errno = 0;
	fd = fileport_makefd(in.message.file.name);
	check("other-process", fd >= 0 && read(fd, buf, 4) == 4 && memcmp(buf, "hand", 4) == 0, fd);
	close(fd);
}
/* END_TWO_PROCESSES */

int main(void)
{
	same_file();
	not_a_fileport();
	nothing_left();
	other_process();
	if (failed[0]) {
		printf("PROBE-FAIL fileport-makefd:%s\n", failed);
	} else {
		printf("PROBE-OK fileport-makefd: %d cases\n", cases);
	}
	fflush(stdout);
	return failed[0] != 0;
}
