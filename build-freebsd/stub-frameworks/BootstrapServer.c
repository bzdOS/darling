/* BootstrapServer - usr/lib/darling-bootstrapd, the name server of a guest that runs without launchd.
 * darling-bootstrap.dylib (BootstrapShim.c) starts it from the first process of the guest and waits for it to exit:
 *   darling-bootstrapd  forks, exits 0 once its child serves and 1 when the child gave up;
 *   the child           has a session of its own and no parent in the guest, so nobody finds it among its children or in
 *                       its process group. It installs its port as the bootstrap port of the process that asked for a
 *                       server, whose descendants inherit it, and ends when no right to that port is left.
 * It is a process, as launchd is, because a crash handler or a debugger stops its client with task_suspend() and goes
 * on to look names up. A server thread inside the client stops with it, and the two wait for each other forever.
 *
 * The two routines of the launchd job subsystem that libbootstrap uses (layouts of the generated jobUser.c, pack(4)):
 *   check_in2 (402)  a receive right for a name nobody serves goes to the caller, the send right stays in the table;
 *   look_up2 (404)   the send right of a served name, else BOOTSTRAP_UNKNOWN_SERVICE.
 * Every other routine gets MIG_BAD_ID. A name whose owner is gone is free again. */
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/message.h>
#include <mach/notify.h>
#include <servers/bootstrap.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#define NAMELEN 128
#define MAXSVC 256
#define CHECK_IN2 402
#define LOOK_UP2 404
#define REPLY_ID(id) ((id) + 100)

#pragma pack(push, 4)
typedef struct { mach_msg_header_t Head; NDR_record_t NDR; char servicename[NAMELEN]; uint64_t flags; } CheckInReq;
typedef struct { mach_msg_header_t Head; NDR_record_t NDR; char servicename[NAMELEN]; int targetpid; unsigned char instanceid[16]; uint64_t flags; } LookUpReq;
typedef struct { mach_msg_header_t Head; mach_msg_body_t body; mach_msg_port_descriptor_t port; NDR_record_t NDR; unsigned char instanceid[16]; } CheckInRep;
typedef struct { mach_msg_header_t Head; mach_msg_body_t body; mach_msg_port_descriptor_t port; } LookUpRep;
typedef struct { mach_msg_header_t Head; NDR_record_t NDR; kern_return_t RetCode; } ErrRep;
#pragma pack(pop)

/* START_BOOTSTRAP_NAMES */
static struct { char name[NAMELEN]; mach_port_t send; } services[MAXSVC];

/* The owner holds the receive right, so the table's send right turns into a dead name when the owner ends. */
static int served(int i)
{
	mach_port_type_t type = 0;

	if (services[i].send == MACH_PORT_NULL)
		return 0;
	if (mach_port_type(mach_task_self(), services[i].send, &type) == KERN_SUCCESS && !(type & MACH_PORT_TYPE_DEAD_NAME))
		return 1;
	mach_port_deallocate(mach_task_self(), services[i].send);
	services[i].send = MACH_PORT_NULL;
	return 0;
}

static int find_name(const char *name)
{
	int i;

	for (i = 0; i < MAXSVC; i++)
		if (services[i].send != MACH_PORT_NULL && strncmp(services[i].name, name, NAMELEN) == 0 && served(i))
			return i;
	return -1;
}

static int free_slot(void)
{
	int i;

	for (i = 0; i < MAXSVC; i++)
		if (services[i].send == MACH_PORT_NULL)
			return i;
	for (i = 0; i < MAXSVC; i++)
		if (!served(i))
			return i;
	return -1;
}
/* END_BOOTSTRAP_NAMES */

/* START_BOOTSTRAP_REPLIES */
/* Never waits: a client that is stopped or does not read its reply port must not hold up the others. */
static void reply(const mach_msg_header_t *request, mach_msg_header_t *head, mach_msg_size_t size)
{
	head->msgh_bits |= MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(request->msgh_bits), 0);
	head->msgh_size = size;
	head->msgh_remote_port = request->msgh_remote_port;
	head->msgh_id = REPLY_ID(request->msgh_id);
	if (mach_msg(head, MACH_SEND_MSG | MACH_SEND_TIMEOUT, size, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) != MACH_MSG_SUCCESS)
		mach_msg_destroy(head);
}

static void reply_error(const mach_msg_header_t *request, kern_return_t kr)
{
	ErrRep r;

	memset(&r, 0, sizeof r);
	r.NDR = NDR_record;
	r.RetCode = kr;
	reply(request, &r.Head, sizeof r);
}

static void check_in(CheckInReq *q)
{
	CheckInRep r;
	mach_port_t port;
	int i;

	q->servicename[NAMELEN - 1] = '\0';
	if (find_name(q->servicename) >= 0) {
		reply_error(&q->Head, BOOTSTRAP_NAME_IN_USE);
		return;
	}
	if ((i = free_slot()) < 0 || mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS) {
		reply_error(&q->Head, BOOTSTRAP_NO_MEMORY);
		return;
	}
	if (mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
		mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
		reply_error(&q->Head, BOOTSTRAP_NO_MEMORY);
		return;
	}
	memcpy(services[i].name, q->servicename, NAMELEN);
	services[i].send = port;
	memset(&r, 0, sizeof r);
	r.Head.msgh_bits = MACH_MSGH_BITS_COMPLEX;
	r.body.msgh_descriptor_count = 1;
	r.port.name = port;
	r.port.disposition = MACH_MSG_TYPE_MOVE_RECEIVE;
	r.port.type = MACH_MSG_PORT_DESCRIPTOR;
	r.NDR = NDR_record;
	reply(&q->Head, &r.Head, sizeof r);
}

static void look_up(LookUpReq *q)
{
	LookUpRep r;
	int i;

	q->servicename[NAMELEN - 1] = '\0';
	if ((i = find_name(q->servicename)) < 0) {
		reply_error(&q->Head, BOOTSTRAP_UNKNOWN_SERVICE);
		return;
	}
	memset(&r, 0, sizeof r);
	r.Head.msgh_bits = MACH_MSGH_BITS_COMPLEX;
	r.body.msgh_descriptor_count = 1;
	r.port.name = services[i].send;
	r.port.disposition = MACH_MSG_TYPE_COPY_SEND;
	r.port.type = MACH_MSG_PORT_DESCRIPTOR;
	reply(&q->Head, &r.Head, sizeof r);
}
/* END_BOOTSTRAP_REPLIES */

/* START_BOOTSTRAP_SERVE: returns when nobody can ask any more, or when the kernel side of the guest is gone */
static void serve(mach_port_t port)
{
	static union { mach_msg_header_t head; CheckInReq in; LookUpReq up; char room[2048]; } rq;
	mach_msg_return_t mr;

	for (;;) {
		memset(&rq, 0, sizeof rq);
		mr = mach_msg(&rq.head, MACH_RCV_MSG, 0, sizeof rq, port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		/* these lose one message, not the port */
		if (mr == MACH_RCV_TOO_LARGE || mr == MACH_RCV_INTERRUPTED ||
		    (mr & ~MACH_MSG_MASK) == MACH_RCV_HEADER_ERROR || (mr & ~MACH_MSG_MASK) == MACH_RCV_BODY_ERROR)
			continue;
		if (mr != MACH_MSG_SUCCESS)
			return;
		/* the kernel holds the only send-once right there is; an ordinary send right cannot end the server */
		if (rq.head.msgh_id == MACH_NOTIFY_NO_SENDERS &&
		    MACH_MSGH_BITS_LOCAL(rq.head.msgh_bits) == MACH_MSG_TYPE_PORT_SEND_ONCE)
			return;
		if (rq.head.msgh_id == CHECK_IN2 && rq.head.msgh_size >= sizeof rq.in)
			check_in(&rq.in);
		else if (rq.head.msgh_id == LOOK_UP2 && rq.head.msgh_size >= sizeof rq.up)
			look_up(&rq.up);
		else
			reply_error(&rq.head, MIG_BAD_ID);
		if (rq.head.msgh_bits & MACH_MSGH_BITS_COMPLEX) {
			/* the reply used up the reply right; what else the message carried is of no use here */
			rq.head.msgh_remote_port = MACH_PORT_NULL;
			mach_msg_destroy(&rq.head);
		}
	}
}
/* END_BOOTSTRAP_SERVE */

/* START_BOOTSTRAP_INSTALL */
static int gave_up(const char *what, long code)
{
	fprintf(stderr, "darling-bootstrapd: %s: 0x%lx\n", what, code);
	return 1;
}

static int run_server(pid_t client, int ready)
{
	mach_port_t port = MACH_PORT_NULL, task = MACH_PORT_NULL, previous = MACH_PORT_NULL;
	kern_return_t kr;
	int null;

	setsid();
	if ((kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port)) != KERN_SUCCESS ||
	    (kr = mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND)) != KERN_SUCCESS)
		return gave_up("no server port", kr);
	if ((kr = mach_port_request_notification(mach_task_self(), port, MACH_NOTIFY_NO_SENDERS, 1, port,
	                                         MACH_MSG_TYPE_MAKE_SEND_ONCE, &previous)) != KERN_SUCCESS)
		return gave_up("no notification of the last client", kr);
	if ((kr = task_for_pid(mach_task_self(), client, &task)) != KERN_SUCCESS)
		return gave_up("no task of the client", kr);
	if ((kr = task_set_special_port(task, TASK_BOOTSTRAP_PORT, port)) != KERN_SUCCESS)
		return gave_up("the client did not take the bootstrap port", kr);
	/* from here on only clients hold send rights */
	mach_port_deallocate(mach_task_self(), task);
	mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, -1);
	/* a reader of the guest's output waits for the end of file, which must not depend on the server */
	if ((null = open("/dev/null", O_RDWR)) >= 0) {
		dup2(null, STDERR_FILENO);
		if (null > STDERR_FILENO)
			close(null);
	} else
		close(STDERR_FILENO);
	write(ready, "", 1);
	close(ready);
	serve(port);
	return 0;
}

int main(void)
{
	pid_t client = getppid(), child;
	int ready[2];
	ssize_t n;
	char c;

	signal(SIGPIPE, SIG_IGN);
	if (pipe(ready) != 0)
		return gave_up("pipe", errno);
	if ((child = fork()) < 0)
		return gave_up("fork", errno);
	if (child == 0) {
		close(ready[0]);
		_exit(run_server(client, ready[1]));
	}
	close(ready[1]);
	while ((n = read(ready[0], &c, 1)) < 0 && errno == EINTR)
		continue;
	_exit(n == 1 ? 0 : 1);
}
/* END_BOOTSTRAP_INSTALL */
