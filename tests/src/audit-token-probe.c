/* audit-token-probe: identity and pid version in the task audit token and in
 * the mach message audit trailer. task_info(TASK_AUDIT_TOKEN) must carry the
 * process's own uid/gid and pid; a fork child and a post-exec replacement must
 * report a pid version different from the inherited one; the audit trailer of
 * a received message must carry the same token as task_info.
 * Prints "AUDIT-TOKEN <case> ok|FAIL" and a final PROBE-OK/PROBE-FAIL line. */
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int failed, total;

static void check(const char *name, int ok)
{
	printf("AUDIT-TOKEN %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static int own_token(audit_token_t *token)
{
	mach_msg_type_number_t count = TASK_AUDIT_TOKEN_COUNT;
	kern_return_t kr = task_info(mach_task_self(), TASK_AUDIT_TOKEN,
	                             (task_info_t)token, &count);
	return kr == KERN_SUCCESS;
}

/* Send a header-only message to our own port, receive it with the audit
 * trailer requested, and compare the trailer token with task_info.
 * Red half: the server fills msgh_audit from a stale or inherited token, or
 * does not fill the audit trailer at all, so the words differ. */
static int trailer_matches(const audit_token_t *want)
{
	mach_port_t port = MACH_PORT_NULL;
	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS)
		return 0;
	if (mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS)
		return 0;

	mach_msg_header_t out;
	memset(&out, 0, sizeof(out));
	out.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	out.msgh_size = sizeof(out);
	out.msgh_remote_port = port;
	out.msgh_local_port = MACH_PORT_NULL;
	out.msgh_id = 1;
	if (mach_msg(&out, MACH_SEND_MSG, sizeof(out), 0, MACH_PORT_NULL,
	             MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL) != MACH_MSG_SUCCESS)
		return 0;

	char rbuf[2048];
	memset(rbuf, 0, sizeof(rbuf));
	mach_msg_header_t *in = (mach_msg_header_t *)rbuf;
	kern_return_t kr = mach_msg(in,
	                            MACH_RCV_MSG | MACH_RCV_TRAILER_ELEMENTS(MACH_RCV_TRAILER_AUDIT),
	                            0, sizeof(rbuf), port,
	                            MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	if (kr != MACH_MSG_SUCCESS)
		return 0;

	mach_msg_audit_trailer_t *trailer =
	    (mach_msg_audit_trailer_t *)(rbuf + round_msg(in->msgh_size));
	for (int i = 0; i < 8; i++) {
		if (trailer->msgh_audit.val[i] != want->val[i])
			return 0;
	}
	return 1;
}

int main(int argc, char **argv)
{
	/* Post-exec helper: the replacement image compares its new pid version
	 * with the one passed before exec. Exits 0 when the version changed. */
	if (argc >= 3 && strcmp(argv[1], "exec") == 0) {
		audit_token_t token;
		uint32_t before = (uint32_t)strtoul(argv[2], NULL, 10);
		if (!own_token(&token))
			_exit(2);
		_exit(token.val[7] != before ? 0 : 1);
	}

	audit_token_t token;
	if (!own_token(&token)) {
		printf("AUDIT-TOKEN task-info FAIL\n");
		return 1;
	}

	/* Red half: the server leaves inherited or kernel identity words instead
	 * of the process's own uid/gid, or updates only the effective words and
	 * sec_token stays stale. */
	check("effective-ids",
	      token.val[1] == (uint32_t)geteuid() && token.val[2] == (uint32_t)getegid());
	check("real-ids",
	      token.val[3] == (uint32_t)getuid() && token.val[4] == (uint32_t)getgid());
	check("process-pid", token.val[5] == (uint32_t)getpid());

	check("mach-trailer-audit", trailer_matches(&token));

	uint32_t parent_version = token.val[7];

	/* Fork: the child task is created from the parent but must draw a fresh
	 * pid version. Red half: val[7] is inherited unchanged from the parent. */
	int fds[2];
	if (pipe(fds) != 0)
		return 1;
	pid_t fork_pid = fork();
	if (fork_pid == 0) {
		close(fds[0]);
		audit_token_t child_token;
		uint32_t child_version = own_token(&child_token) ? child_token.val[7] : 0;
		write(fds[1], &child_version, sizeof(child_version));
		close(fds[1]);
		_exit(0);
	}
	close(fds[1]);
	uint32_t child_version = 0;
	read(fds[0], &child_version, sizeof(child_version));
	close(fds[0]);
	waitpid(fork_pid, NULL, 0);
	check("fork-pidversion", child_version != parent_version);

	/* Exec self: the forked child execs the same image; the post-exec checkin
	 * replaces its task and the pid version must change. The pre-exec version
	 * is read in the child and passed to the replacement image as an argument.
	 * Red half: the exec replacement keeps the old pid version. */
	pid_t exec_pid = fork();
	if (exec_pid == 0) {
		audit_token_t pre_token;
		uint32_t pre_version = own_token(&pre_token) ? pre_token.val[7] : 0;
		char number[32];
		snprintf(number, sizeof(number), "%u", pre_version);
		char *args[] = { argv[0], "exec", number, NULL };
		execv(argv[0], args);
		_exit(127);
	}
	int exec_status = 0;
	waitpid(exec_pid, &exec_status, 0);
	check("exec-pidversion", WIFEXITED(exec_status) && WEXITSTATUS(exec_status) == 0);

	if (failed) {
		printf("PROBE-FAIL audit-token: %d of %d cases\n", failed, total);
		return 1;
	}
	printf("PROBE-OK audit-token: %d cases\n", total);
	return 0;
}
