/* task-policy-probe.c - the policy one process gives to another can be read back, and asking for it is not fatal.
 * START_AI_HEADER
 * MODULE: tests/src/task-policy-probe.c
 * PURPOSE: task_policy_get() ended the server, and with it every process of the guest. A browser asks for the role of
 *   its helper processes with it. task_policy_set() reported success and kept nothing.
 * INTERFACE: sh build-freebsd/guest-probe.sh task-policy-probe 60
 *   PROBE-OK task-policy: <N> cases
 *   PROBE-FAIL task-policy: <case> ... (every case has its own TPOLICY line above)
 * CONTRACT: the checks are the ones of XNU's task_policy_set() and task_policy_get(). A child is born without a role.
 * END_AI_HEADER */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach/task_policy.h>

#define UNKNOWN_FLAVOR 77

static int cases;
static char failed[256];

static void check(const char *name, int ok, long got, long wanted)
{
	cases++;
	if (!ok && strlen(failed) < 200) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("TPOLICY %s %s got=%ld wanted=%ld\n", name, ok ? "ok" : "bad", got, wanted);
	fflush(stdout);
}

static void same(const char *name, long got, long wanted)
{
	check(name, got == wanted, got, wanted);
}

/* START_CALLS */
static kern_return_t set_role(mach_port_t task, int role)
{
	task_category_policy_data_t policy = { .role = role };

	return task_policy_set(task, TASK_CATEGORY_POLICY, (task_policy_t)&policy, TASK_CATEGORY_POLICY_COUNT);
}

/* the role, or 1000 plus the error */
static long get_role(mach_port_t task, boolean_t get_default)
{
	task_category_policy_data_t policy = { .role = 99 };
	mach_msg_type_number_t count = TASK_CATEGORY_POLICY_COUNT;
	kern_return_t kr = task_policy_get(task, TASK_CATEGORY_POLICY, (task_policy_t)&policy, &count, &get_default);

	return kr == KERN_SUCCESS ? (long)policy.role : 1000 + kr;
}

static kern_return_t set_qos(mach_port_t task, int flavor, int latency, int throughput)
{
	struct task_qos_policy policy = { latency, throughput };

	return task_policy_set(task, flavor, (task_policy_t)&policy, TASK_QOS_POLICY_COUNT);
}

static int qos_is(mach_port_t task, int flavor, int latency, int throughput)
{
	struct task_qos_policy policy = { 99, 99 };
	mach_msg_type_number_t count = TASK_QOS_POLICY_COUNT;
	boolean_t get_default = FALSE;

	return task_policy_get(task, flavor, (task_policy_t)&policy, &count, &get_default) == KERN_SUCCESS &&
		policy.task_latency_qos_tier == latency && policy.task_throughput_qos_tier == throughput;
}
/* END_CALLS */

/* START_OWN: a task's policy of its own */
static void own(void)
{
	mach_port_t self = mach_task_self();
	integer_t room[16];
	mach_msg_type_number_t count = 16;
	boolean_t get_default = FALSE;

	same("own-role-at-start", get_role(self, FALSE), TASK_UNSPECIFIED);
	same("own-role-set", set_role(self, TASK_FOREGROUND_APPLICATION), KERN_SUCCESS);
	same("own-role-get", get_role(self, FALSE), TASK_FOREGROUND_APPLICATION);
	same("own-role-default", get_role(self, TRUE), TASK_UNSPECIFIED);
	same("role-out-of-range", set_role(self, 42), KERN_INVALID_ARGUMENT);
	same("role-kept-after-refusal", get_role(self, FALSE), TASK_FOREGROUND_APPLICATION);
	same("unknown-flavor-get", task_policy_get(self, UNKNOWN_FLAVOR, room, &count, &get_default), KERN_INVALID_ARGUMENT);
	same("unknown-flavor-set", task_policy_set(self, UNKNOWN_FLAVOR, room, 1), KERN_INVALID_ARGUMENT);

	same("qos-set", set_qos(self, TASK_BASE_QOS_POLICY, LATENCY_QOS_TIER_3, THROUGHPUT_QOS_TIER_2), KERN_SUCCESS);
	same("qos-get", qos_is(self, TASK_BASE_QOS_POLICY, LATENCY_QOS_TIER_3, THROUGHPUT_QOS_TIER_2), 1);
	same("qos-override-apart", qos_is(self, TASK_OVERRIDE_QOS_POLICY, LATENCY_QOS_TIER_UNSPECIFIED,
		THROUGHPUT_QOS_TIER_UNSPECIFIED), 1);
	same("qos-bad-tier", set_qos(self, TASK_BASE_QOS_POLICY, 3, 3), KERN_INVALID_ARGUMENT);
}
/* END_OWN */

/* START_CHILD: the child sends its task port to a port that it inherits as its bootstrap port */
struct port_message {
	mach_msg_header_t header;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t port;
	mach_msg_trailer_t trailer;
};

static kern_return_t send_own_task(void)
{
	struct port_message message = { { 0 } };
	mach_port_t to = MACH_PORT_NULL;
	kern_return_t kr = task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &to);

	if (kr != KERN_SUCCESS)
		return kr;
	message.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
	message.header.msgh_size = sizeof message - sizeof message.trailer;
	message.header.msgh_remote_port = to;
	message.body.msgh_descriptor_count = 1;
	message.port.name = mach_task_self();
	message.port.disposition = MACH_MSG_TYPE_COPY_SEND;
	message.port.type = MACH_MSG_PORT_DESCRIPTOR;
	return mach_msg(&message.header, MACH_SEND_MSG, message.header.msgh_size, 0, MACH_PORT_NULL,
		MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
}

static void child(void)
{
	mach_port_t self = mach_task_self(), port = MACH_PORT_NULL, before = MACH_PORT_NULL;
	struct port_message message = { { 0 } };
	kern_return_t kr;
	pid_t pid;

	mach_port_allocate(self, MACH_PORT_RIGHT_RECEIVE, &port);
	mach_port_insert_right(self, port, port, MACH_MSG_TYPE_MAKE_SEND);
	task_get_special_port(self, TASK_BOOTSTRAP_PORT, &before);
	task_set_special_port(self, TASK_BOOTSTRAP_PORT, port);
	pid = fork();
	if (pid == 0) {
		kr = send_own_task();
		if (kr != KERN_SUCCESS)
			_exit(1);
		for (;;)
			pause();
	}
	task_set_special_port(self, TASK_BOOTSTRAP_PORT, before);
	kr = mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof message, port, 20000, MACH_PORT_NULL);
	same("child-task-port", kr, KERN_SUCCESS);
	if (kr == KERN_SUCCESS) {
		mach_port_t task = message.port.name;

		same("child-role-at-start", get_role(task, FALSE), TASK_UNSPECIFIED);
		same("child-role-set", set_role(task, TASK_BACKGROUND_APPLICATION), KERN_SUCCESS);
		same("child-role-get", get_role(task, FALSE), TASK_BACKGROUND_APPLICATION);
		same("child-role-control", set_role(task, TASK_CONTROL_APPLICATION), KERN_INVALID_ARGUMENT);
		same("own-role-untouched", get_role(self, FALSE), TASK_FOREGROUND_APPLICATION);
	}
	if (pid > 0) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
	}
}
/* END_CHILD */

int main(void)
{
	own();
	child();
	if (failed[0])
		printf("PROBE-FAIL task-policy:%s\n", failed);
	else
		printf("PROBE-OK task-policy: %d cases\n", cases);
	return failed[0] != 0;
}
