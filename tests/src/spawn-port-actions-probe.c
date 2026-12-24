/* spawn-port-actions-probe: the port actions of posix_spawn attributes. Every kind reaches the new image before its
 * first code, with XNU's verdicts: a special port, an exception port and the registered ports are read back there and
 * a message sent to each arrives at the receive right it was made from; a right that died arrives as a dead name; a
 * name that holds no send right and a port the task may not be given refuse the launch and leave no child; a kind
 * that cannot be done says so. SETEXEC changes the caller only when the new image starts: a launch that fails leaves
 * it its ports, its group, its session and no request to start suspended, and one that starts has the group and the
 * session asked for, with port actions or without. Prints SPA lines and one PROBE-OK / PROBE-FAIL line. */
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mach/mach.h>

extern char **environ;
#ifndef POSIX_SPAWN_SETEXEC
#define POSIX_SPAWN_SETEXEC 0x0040
#endif
#ifndef POSIX_SPAWN_CLOEXEC_DEFAULT
#define POSIX_SPAWN_CLOEXEC_DEFAULT 0x4000
#endif
#ifndef POSIX_SPAWN_START_SUSPENDED
#define POSIX_SPAWN_START_SUSPENDED 0x0080
#endif
#ifndef POSIX_SPAWN_SETPGROUP
#define POSIX_SPAWN_SETPGROUP 0x0002
#endif
#ifndef POSIX_SPAWN_SETSID
#define POSIX_SPAWN_SETSID 0x0400
#endif
#ifndef TASK_PORT_REGISTER_MAX
#define TASK_PORT_REGISTER_MAX 3 /* the kernel's limit, which its user headers do not carry */
#endif

extern int posix_spawnattr_setspecialport_np(posix_spawnattr_t *, mach_port_t, int);
extern int posix_spawnattr_setexceptionports_np(posix_spawnattr_t *, exception_mask_t, mach_port_t,
		exception_behavior_t, thread_state_flavor_t);
extern int posix_spawnattr_setauditsessionport_np(posix_spawnattr_t *, mach_port_t);
extern int posix_spawnattr_set_importancewatch_port_np(posix_spawnattr_t *, int, mach_port_t[]);
extern int posix_spawnattr_set_registered_ports_np(posix_spawnattr_t *, mach_port_t[], uint32_t);
extern int posix_spawnattr_set_ptrauth_task_port_np(posix_spawnattr_t *, mach_port_t);
extern int posix_spawnattr_setsuidcredport_np(posix_spawnattr_t *, mach_port_t);
extern int posix_spawnattr_set_subsystem_root_path_np(posix_spawnattr_t *, char *);

#define MASK (EXC_MASK_BREAKPOINT | EXC_MASK_BAD_INSTRUCTION)
#define TAG_BASE 0x53504100 /* what the children send; anything else at a port is the business of libSystem */
#define PORTS 4
#define ACCESS_SLOT 9 /* TASK_ACCESS_PORT */
#define HOST_SLOT 2 /* TASK_HOST_PORT */
#define KERNEL_SLOT 1 /* TASK_KERNEL_PORT */
#define DEBUG_CONTROL_SLOT 10 /* TASK_DEBUG_CONTROL_PORT */
#define BAD_IMAGE "/tmp/spawn-port-actions.bad" /* there and readable, and no kind of program */

static const char *self;
static char failed[1024];
static int cases;

static void check(const char *name, int ok, long value)
{
	cases++;
	printf("SPA %s %s value=%ld\n", name, ok ? "ok" : "bad", value);
	fflush(stdout);
	if (!ok && strlen(failed) + strlen(name) + 2 < sizeof(failed)) {
		strcat(failed, " ");
		strcat(failed, name);
	}
}

/* ---- what a new image reads ---- */

static int send_tag(mach_port_t port, int tag)
{
	mach_msg_header_t msg;

	memset(&msg, 0, sizeof(msg));
	msg.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	msg.msgh_size = sizeof(msg);
	msg.msgh_remote_port = port;
	msg.msgh_id = TAG_BASE + tag;
	return mach_msg(&msg, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(msg), 0, MACH_PORT_NULL, 2000,
			MACH_PORT_NULL);
}

static int holds_send(mach_port_t name)
{
	mach_port_type_t type = 0;

	return MACH_PORT_VALID(name) && mach_port_type(mach_task_self(), name, &type) == KERN_SUCCESS
			&& (type & MACH_PORT_TYPE_SEND);
}

/* A right of the kind asked for stands under the name, and what goes there arrives: the receiver checks the rest */
static int reach(const char *what, mach_port_t name, int tag)
{
	int ok = holds_send(name) && send_tag(name, tag) == MACH_MSG_SUCCESS;

	printf("SPA child %s name=0x%x %s\n", what, name, ok ? "ok" : "bad");
	return ok ? 0 : 1;
}

static mach_port_t special(int which)
{
	mach_port_t port = MACH_PORT_NULL;

	if (task_get_special_port(mach_task_self(), which, &port) != KERN_SUCCESS)
		return MACH_PORT_NULL;
	return port;
}

/* the handler for the mask, with what was said about it */
static mach_port_t exception_port(exception_mask_t wanted, exception_behavior_t *behavior,
		thread_state_flavor_t *flavor)
{
	exception_mask_t masks[EXC_TYPES_COUNT];
	mach_port_t ports[EXC_TYPES_COUNT];
	exception_behavior_t behaviors[EXC_TYPES_COUNT];
	thread_state_flavor_t flavors[EXC_TYPES_COUNT];
	mach_msg_type_number_t count = EXC_TYPES_COUNT;

	if (task_get_exception_ports(mach_task_self(), MASK, masks, &count, ports, behaviors, flavors) != KERN_SUCCESS)
		return MACH_PORT_NULL;
	for (mach_msg_type_number_t i = 0; i < count; i++) {
		if ((masks[i] & wanted) == wanted && MACH_PORT_VALID(ports[i])) {
			*behavior = behaviors[i];
			*flavor = flavors[i];
			return ports[i];
		}
	}
	return MACH_PORT_NULL;
}

static int registered(mach_port_t out[TASK_PORT_REGISTER_MAX])
{
	mach_port_array_t array = NULL;
	mach_msg_type_number_t count = 0;

	memset(out, 0, TASK_PORT_REGISTER_MAX * sizeof(out[0]));
	if (mach_ports_lookup(mach_task_self(), &array, &count) != KERN_SUCCESS)
		return -1;
	for (mach_msg_type_number_t i = 0; i < count && i < TASK_PORT_REGISTER_MAX; i++)
		out[i] = array[i];
	vm_deallocate(mach_task_self(), (vm_address_t) array, count * sizeof(array[0]));
	return count;
}

/* bootstrap and access port: tags 0 and 1; exception: 2; registered: 3 and 4; the second registered one is dead */
static int child_all(void)
{
	mach_port_t reg[TASK_PORT_REGISTER_MAX];
	exception_behavior_t behavior = 0;
	thread_state_flavor_t flavor = 0;
	mach_port_t handler;
	int bad = 0;

	bad += reach("bootstrap", special(TASK_BOOTSTRAP_PORT), 0);
	bad += reach("access", special(ACCESS_SLOT), 1);

	handler = exception_port(MASK, &behavior, &flavor);
	bad += reach("exception", handler, 2);
	bad += behavior != EXCEPTION_DEFAULT || flavor != MACHINE_THREAD_STATE;

	bad += registered(reg) != TASK_PORT_REGISTER_MAX;
	bad += reach("registered-0", reg[0], 3);
	printf("SPA child registered-1 name=0x%x\n", reg[1]);
	bad += reg[1] != MACH_PORT_DEAD;
	bad += reach("registered-2", reg[2], 4);
	return bad;
}

/* the image stands at the head of a group, or of a session, of its own */
static int child_leads(const char *what)
{
	pid_t id = strcmp(what, "leads-session") ? getpgrp() : getsid(0);

	printf("SPA child %s id=%d pid=%d\n", what, id, getpid());
	return id == getpid() ? 0 : 1;
}

static int child_dead(void)
{
	mach_port_t port = special(ACCESS_SLOT);

	printf("SPA child dead name=0x%x\n", port);
	return port == MACH_PORT_DEAD ? 0 : 1;
}

/* ---- the side that holds the receive rights ---- */

static mach_port_t box[PORTS + 1];
static unsigned got[PORTS + 1]; /* a bit for each tag that arrived there */

static mach_port_t receive_right(void)
{
	mach_port_t port = MACH_PORT_NULL;

	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS
			|| mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS)
		return MACH_PORT_NULL;
	return port;
}

/* libSystem of a new image may ask its bootstrap port something: the answer is that there is none */
static void drain(void)
{
	for (int i = 0; i <= PORTS; i++) {
		for (;;) {
			union {
				mach_msg_header_t header;
				char room[1024];
			} msg;

			memset(&msg, 0, sizeof(msg));
			if (mach_msg(&msg.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg), box[i], 0,
					MACH_PORT_NULL) != MACH_MSG_SUCCESS)
				break;
			if (msg.header.msgh_id >= TAG_BASE && msg.header.msgh_id < TAG_BASE + 32)
				got[i] |= 1u << (msg.header.msgh_id - TAG_BASE);
			mach_msg_destroy(&msg.header);
		}
	}
}

/* the exit code of the child, -1 for any other end or for one that does not end */
static int finish(pid_t pid)
{
	int status = 0;

	for (int i = 0; i < 2000; i++) {
		pid_t done;

		drain();
		done = waitpid(pid, &status, WNOHANG);
		if (done == pid) {
			drain();
			return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
		}
		if (done < 0 && errno != EINTR)
			return -1;
		usleep(10000);
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	return -1;
}

/* what posix_spawn answered and, when it launched, how the child ended */
static int launch(posix_spawnattr_t *attr, posix_spawn_file_actions_t *actions, const char *mode, int *code)
{
	char *argv[] = { (char *) self, (char *) mode, NULL };
	pid_t pid = -1;
	int ret;

	memset(got, 0, sizeof(got));
	*code = -1;
	ret = posix_spawn(&pid, self, actions, attr, argv, environ);
	if (ret == 0)
		*code = finish(pid);
	return ret;
}

static int no_child(void)
{
	int status;

	return waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD;
}

static void refused(const char *name, posix_spawnattr_t *attr, int wanted)
{
	int code;
	int ret = launch(attr, NULL, "nothing", &code);

	check(name, ret == wanted && (ret == 0 || no_child()), ret);
	posix_spawnattr_destroy(attr);
}

static void add_all(posix_spawnattr_t *attr, mach_port_t dead)
{
	mach_port_t reg[TASK_PORT_REGISTER_MAX] = { box[3], dead, box[4] };

	posix_spawnattr_setspecialport_np(attr, box[0], TASK_BOOTSTRAP_PORT);
	posix_spawnattr_setspecialport_np(attr, box[1], ACCESS_SLOT);
	posix_spawnattr_setexceptionports_np(attr, MASK, box[2], EXCEPTION_DEFAULT, MACHINE_THREAD_STATE);
	posix_spawnattr_set_registered_ports_np(attr, reg, TASK_PORT_REGISTER_MAX);
}

static int all_arrived(void)
{
	for (int i = 0; i < PORTS + 1; i++)
		if (got[i] != 1u << i)
			return 0;
	return 1;
}

/* ---- SETEXEC, from a forked child that has the parent's ports as its registered ones ---- */

struct held {
	mach_port_t bootstrap, access, handler, reg[TASK_PORT_REGISTER_MAX];
	exception_behavior_t behavior;
	thread_state_flavor_t flavor;
};

static void hold(struct held *h)
{
	memset(h, 0, sizeof(*h));
	h->bootstrap = special(TASK_BOOTSTRAP_PORT);
	h->access = special(ACCESS_SLOT);
	h->handler = exception_port(MASK, &h->behavior, &h->flavor);
	registered(h->reg);
}

static int bad_image(void)
{
	static const unsigned char bytes[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	FILE *f = fopen(BAD_IMAGE, "w");
	int ok = f && fwrite(bytes, 1, sizeof(bytes), f) == sizeof(bytes);

	if (f)
		ok &= !fclose(f);
	return ok && !chmod(BAD_IMAGE, 0755);
}

/* mode 0: the image starts with its rights; 1: there is no image, and it was to start suspended; 2: an action is
 * refused; 3: the exec itself refuses the image; 4 and 5: there is no image, and it was to lead a group or a session;
 * 6: the caller leads a group, so it may not have a session; 7: it may not join the group; 8: it would lead the group
 * it asks for, so it may not have a session, and it goes back to its old group. Three registered ports are all that
 * comes over fork, so the first two serve twice. */
static int setexec_child(int mode)
{
	mach_port_t parents[TASK_PORT_REGISTER_MAX];
	mach_port_t watched[1];
	posix_spawnattr_t attr;
	struct held before, after;
	char *argv[] = { (char *) self, (char *) "all", NULL };
	char *next[] = { (char *) self, (char *) "nothing", NULL };
	const int no_image = mode == 1 || mode == 4 || mode == 5;
	const char *image = no_image ? "/nonexistent/spawn-port-actions" : mode == 3 ? BAD_IMAGE : self;
	mach_port_t own, dead;
	pid_t group, session;
	int ret, wanted;

	if (registered(parents) != TASK_PORT_REGISTER_MAX)
		return 90;
	box[0] = parents[0];
	box[1] = parents[1];
	box[2] = parents[2];
	box[3] = parents[0];
	box[4] = parents[1];
	own = receive_right();
	watched[0] = own;
	dead = receive_right(); /* a name of the parent means nothing here */
	mach_port_mod_refs(mach_task_self(), dead, MACH_PORT_RIGHT_RECEIVE, -1);
	if (mode == 3 && !bad_image())
		return 94;
	if (mode == 6 && setpgid(0, 0))
		return 98;

	group = getpgrp();
	session = getsid(0);
	hold(&before);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC | (mode == 1 ? POSIX_SPAWN_START_SUSPENDED : 0)
			| (mode == 4 || mode >= 7 ? POSIX_SPAWN_SETPGROUP : 0)
			| (mode == 5 || mode == 6 || mode == 8 ? POSIX_SPAWN_SETSID : 0));
	if (mode == 7)
		posix_spawnattr_setpgroup(&attr, 1);
	add_all(&attr, dead);
	posix_spawnattr_set_importancewatch_port_np(&attr, 1, watched);
	if (mode == 2)
		posix_spawnattr_setspecialport_np(&attr, own, HOST_SLOT);

	ret = posix_spawn(NULL, image, NULL, &attr, argv, environ);
	wanted = no_image ? ENOENT : mode == 3 ? ENOEXEC : mode >= 6 ? EPERM : EINVAL;
	hold(&after);
	printf("SPA setexec mode=%d ret=%d bootstrap=0x%x->0x%x access=0x%x->0x%x handler=0x%x->0x%x reg0=0x%x->0x%x\n",
			mode, ret, before.bootstrap, after.bootstrap, before.access, after.access, before.handler,
			after.handler, before.reg[0], after.reg[0]);
	fflush(stdout);
	if (mode == 0)
		return 91; /* returning at all is a failure */
	if (ret != wanted)
		return 92;
	if (getpgrp() != group || getsid(0) != session)
		return 96;
	/* an access port cannot be taken back once set, so it stays when only the exec itself refused; a missing
	 * image, a refused action, group or session are answered before it is set */
	if (mode == 3)
		after.access = before.access;
	if (memcmp(&before, &after, sizeof(before)))
		return 93;
	if (mode == 1) {
		/* a request to start suspended left behind would stop this image, and the parent would give up on it */
		execv(self, next);
		return 95;
	}
	return 0;
}

static int setexec(int mode)
{
	pid_t pid;

	memset(got, 0, sizeof(got));
	fflush(stdout);
	pid = fork();
	if (pid == 0)
		_exit(setexec_child(mode));
	return pid < 0 ? -3 : finish(pid);
}

/* an image that is to lead a group or a session, with no port action to go with it: in place of a forked child when
 * SETEXEC is asked for, and as a child of this process when it is not */
static int leads(const char *what, int in_place)
{
	short flag = strcmp(what, "leads-session") ? POSIX_SPAWN_SETPGROUP : POSIX_SPAWN_SETSID;
	char *argv[] = { (char *) self, (char *) what, NULL };
	posix_spawnattr_t attr;
	pid_t pid;
	int code = -1, ret;

	posix_spawnattr_init(&attr);
	posix_spawnattr_setflags(&attr, flag | (in_place ? POSIX_SPAWN_SETEXEC : 0));
	if (!in_place) {
		ret = launch(&attr, NULL, what, &code);
		posix_spawnattr_destroy(&attr);
		return ret ? 1000 + ret : code;
	}
	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		posix_spawn(NULL, self, NULL, &attr, argv, environ);
		_exit(91);
	}
	posix_spawnattr_destroy(&attr);
	return pid < 0 ? -3 : finish(pid);
}

int main(int argc, char **argv)
{
	posix_spawnattr_t attr;
	posix_spawn_file_actions_t actions;
	mach_port_t dead, only_receive, nothing = 0x7fff03;
	mach_port_t watched[2], one[1];
	int code, ret;

	self = argv[0];
	if (argc > 1) {
		if (!strcmp(argv[1], "all"))
			return child_all();
		if (!strcmp(argv[1], "dead"))
			return child_dead();
		if (!strncmp(argv[1], "leads-", 6))
			return child_leads(argv[1]);
		return 0;
	}

	for (int i = 0; i <= PORTS; i++)
		box[i] = receive_right();
	dead = receive_right();
	mach_port_mod_refs(mach_task_self(), dead, MACH_PORT_RIGHT_RECEIVE, -1); /* the send right stays, dead */
	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &only_receive);
	check("ports", MACH_PORT_VALID(box[0]) && MACH_PORT_VALID(box[PORTS]) && MACH_PORT_VALID(dead)
			&& MACH_PORT_VALID(only_receive), only_receive);

	/* every kind that carries a right, at once */
	posix_spawnattr_init(&attr);
	add_all(&attr, dead);
	ret = launch(&attr, NULL, "all", &code);
	check("delivered", ret == 0 && code == 0, ret ? ret : code);
	check("arrived", all_arrived(), got[0] | got[1] << 8 | got[2] << 16 | got[3] << 24);
	posix_spawnattr_destroy(&attr);

	/* the same while the file actions name the numbers at which descriptors of the launch itself may stand */
	posix_spawnattr_init(&attr);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
	add_all(&attr, dead);
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, 1, 1);
	posix_spawn_file_actions_adddup2(&actions, 2, 2);
	for (int fd = 3; fd < 12; fd++)
		posix_spawn_file_actions_adddup2(&actions, 1, fd);
	ret = launch(&attr, &actions, "all", &code);
	check("delivered-past-file-actions", ret == 0 && code == 0 && all_arrived(), ret ? ret : code);
	posix_spawn_file_actions_destroy(&actions);
	posix_spawnattr_destroy(&attr);

	posix_spawnattr_init(&attr);
	posix_spawnattr_setspecialport_np(&attr, dead, ACCESS_SLOT);
	ret = launch(&attr, NULL, "dead", &code);
	check("dead-name", ret == 0 && code == 0, ret ? ret : code);
	posix_spawnattr_destroy(&attr);

	posix_spawnattr_init(&attr);
	posix_spawnattr_setspecialport_np(&attr, only_receive, ACCESS_SLOT);
	refused("receive-right-only", &attr, EINVAL);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setspecialport_np(&attr, nothing, TASK_BOOTSTRAP_PORT);
	refused("no-such-name-special", &attr, EINVAL);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setexceptionports_np(&attr, MASK, nothing, EXCEPTION_DEFAULT, MACHINE_THREAD_STATE);
	refused("no-such-name-exception", &attr, EINVAL);
	one[0] = nothing;
	posix_spawnattr_init(&attr);
	posix_spawnattr_set_registered_ports_np(&attr, one, 1);
	refused("no-such-name-registered", &attr, EINVAL);
	posix_spawnattr_init(&attr);
	posix_spawnattr_set_importancewatch_port_np(&attr, 1, one);
	refused("no-such-name-watchport", &attr, EINVAL);

	posix_spawnattr_init(&attr);
	posix_spawnattr_setspecialport_np(&attr, box[0], HOST_SLOT);
	refused("host-port", &attr, EINVAL);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setspecialport_np(&attr, box[0], KERNEL_SLOT);
	refused("task-port", &attr, EINVAL);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setexceptionports_np(&attr, MASK, box[0], EXCEPTION_DEFAULT, 9999);
	refused("bad-flavor", &attr, EINVAL);

	posix_spawnattr_init(&attr);
	posix_spawnattr_setauditsessionport_np(&attr, box[0]);
	refused("audit-session", &attr, ENOTSUP);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setsuidcredport_np(&attr, box[0]);
	refused("suid-cred", &attr, ENOTSUP);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setspecialport_np(&attr, box[0], DEBUG_CONTROL_SLOT);
	refused("debug-control-port", &attr, ENOTSUP);
	posix_spawnattr_init(&attr);
	posix_spawnattr_set_subsystem_root_path_np(&attr, (char *) "/tmp");
	refused("subsystem-root", &attr, ENOTSUP);

	/* accepted and without effect on this processor, or a hint that is journalled */
	watched[0] = box[0];
	watched[1] = box[1];
	posix_spawnattr_init(&attr);
	posix_spawnattr_set_importancewatch_port_np(&attr, 2, watched);
	posix_spawnattr_set_ptrauth_task_port_np(&attr, box[0]);
	ret = launch(&attr, NULL, "nothing", &code);
	check("watch-and-ptrauth", ret == 0 && code == 0, ret ? ret : code);
	posix_spawnattr_destroy(&attr);

	code = leads("leads-group", 0);
	check("spawn-leads-a-group", code == 0, code);
	code = leads("leads-session", 0);
	check("spawn-leads-a-session", code == 0, code);
	code = leads("leads-group", 1);
	check("setexec-leads-a-group", code == 0, code);
	code = leads("leads-session", 1);
	check("setexec-leads-a-session", code == 0, code);

	{
		mach_port_t saved[TASK_PORT_REGISTER_MAX], none[TASK_PORT_REGISTER_MAX] = { MACH_PORT_NULL };
		mach_port_t mine[TASK_PORT_REGISTER_MAX] = { box[0], box[1], box[2] };
		kern_return_t kr;

		/* the registered ports are what the forked children get; they are set once, before the first fork */
		registered(saved);
		kr = mach_ports_register(mach_task_self(), mine, TASK_PORT_REGISTER_MAX);
		check("setexec-ports-registered", kr == KERN_SUCCESS, kr);

		code = setexec(0);
		check("setexec-delivered", code == 0, code);
		check("setexec-arrived", got[0] == (1u << 0 | 1u << 3) && got[1] == (1u << 1 | 1u << 4) && got[2] == 1u << 2,
				got[0] | got[1] << 8 | got[2] << 16);
		code = setexec(1);
		check("setexec-no-image-keeps-ports", code == 0, code);
		code = setexec(2);
		check("setexec-refused-keeps-ports", code == 0, code);
		code = setexec(3);
		check("setexec-bad-image-gives-ports-back", code == 0, code);
		unlink(BAD_IMAGE);
		code = setexec(4);
		check("setexec-no-image-keeps-group", code == 0, code);
		code = setexec(5);
		check("setexec-no-image-keeps-session", code == 0, code);
		code = setexec(6);
		check("setexec-session-refused-to-a-leader", code == 0, code);
		code = setexec(7);
		check("setexec-group-refused", code == 0, code);
		code = setexec(8);
		check("setexec-session-refused-gives-group-back", code == 0, code);

		/* a caller that has forked still changes its own ports: the empty names first, which need no right */
		kr = mach_ports_register(mach_task_self(), none, TASK_PORT_REGISTER_MAX);
		check("register-after-fork", kr == KERN_SUCCESS, kr);
		kr = mach_ports_register(mach_task_self(), mine, TASK_PORT_REGISTER_MAX);
		check("register-rights-after-fork", kr == KERN_SUCCESS, kr);
		mach_ports_register(mach_task_self(), saved, TASK_PORT_REGISTER_MAX);
	}

	if (failed[0])
		printf("PROBE-FAIL spawn-port-actions:%s\n", failed);
	else
		printf("PROBE-OK spawn-port-actions: %d cases\n", cases);
	return failed[0] != 0;
}
