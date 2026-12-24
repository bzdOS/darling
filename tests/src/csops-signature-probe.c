/* csops-signature-probe: what a program learns about code signatures through csops(2). The probe itself is signed (the
 * line below asks the build for that) and the program it starts is not, so both answers are seen: the signature, its
 * names and its hash come out of the file of the program, and a program without one says EINVAL in the place of zeroes.
 * The hash is compared with SHA-256 of the CodeDirectory taken with CommonCrypto. The order of the errors is that of
 * csops_internal in XNU, bsd/kern/kern_proc.c. What changes the flags is tried in children.
 * PROBE-SIGNED: adhoc
 * Prints "CSOPS <case> ok|FAIL" and then "PROBE-OK csops-signature: N cases" or
 * "PROBE-FAIL csops-signature: F of N cases failed"; exit code 0 / 1. */
#include <errno.h>
#include <mach/mach.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <CommonCrypto/CommonDigest.h>

extern int csops(int pid, unsigned int ops, void *address, size_t size);
extern int csops_audittoken(int pid, unsigned int ops, void *address, size_t size, audit_token_t *token);

enum {
	OPS_STATUS = 0, OPS_MARKINVALID = 1, OPS_MARKHARD = 2, OPS_MARKKILL = 3, OPS_CDHASH = 5, OPS_PIDOFFSET = 6,
	OPS_ENTITLEMENTS = 7, OPS_SET_STATUS = 9, OPS_BLOB = 10, OPS_IDENTITY = 11, OPS_TEAMID = 14,
};
enum { VALID = 0x1, ADHOC = 0x2, HARD = 0x100, KILL = 0x200, SIGNED = 0x20000000 };

static int failed, total;
static uint8_t blob[1 << 20];

static void check(const char *name, int ok)
{
	printf("CSOPS %s %s", name, ok ? "ok" : "FAIL");
	printf(ok ? "\n" : " errno=%d\n", errno);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* a refusal is told by the error, and leaves the buffer alone */
static int refused(int pid, unsigned int ops, size_t size, int error)
{
	uint8_t buffer[64];
	memset(buffer, 0xa5, sizeof(buffer));
	errno = 0;
	if (csops(pid, ops, buffer, size) != -1 || errno != error)
		return 0;
	for (size_t i = 0; i < sizeof(buffer); i++)
		if (buffer[i] != 0xa5)
			return 0;
	return 1;
}

static uint32_t status(int pid)
{
	uint32_t flags = 0xdeadbeef;
	errno = 0;
	return csops(pid, OPS_STATUS, &flags, sizeof(flags)) == 0 ? flags : 0xdeadbeef;
}

/* The flags of the probe, in a child: 0, or the number of the step that went wrong. */
static int changes(void)
{
	uint32_t wanted = HARD;
	if (status(0) & (HARD | KILL))
		return 1;
	if (csops(0, OPS_SET_STATUS, &wanted, 2) != -1 || errno != ERANGE)
		return 2;
	if (csops(0, OPS_SET_STATUS, &wanted, sizeof(wanted)) != 0 || !(status(0) & HARD))
		return 3;
	pid_t pid = fork();
	if (pid == 0)
		_exit(status(0) & HARD ? 0 : 1);
	int code;
	if (waitpid(pid, &code, 0) != pid || code != 0)
		return 4;
	if (csops(0, OPS_MARKINVALID, NULL, 0) != 0 || (status(0) & (VALID | SIGNED)) != SIGNED)
		return 5;
	if (!refused(0, OPS_BLOB, 8, EINVAL) || !refused(0, OPS_IDENTITY, 8, EINVAL))
		return 6;
	if (csops(0, OPS_MARKHARD, NULL, 0) != -1 || errno != EINVAL)
		return 7;
	return 0;
}

static int in_child(int (*body)(void))
{
	int code = -1;
	pid_t pid = fork();
	if (pid == 0)
		_exit(body());
	waitpid(pid, &code, 0);
	return code;
}

/* a program that asked to be killed when it becomes invalid is killed */
static int invalid_with_kill(void)
{
	csops(0, OPS_MARKKILL, NULL, 0);
	csops(0, OPS_MARKINVALID, NULL, 0);
	return 1;
}

static void check_self(void)
{
	uint8_t small[8], name[256], hash[20], digest[CC_SHA256_DIGEST_LENGTH];
	uint32_t flags = status(0);
	int64_t offset = -1;
	int found = 0;

	printf("CSOPS flags=%#x\n", flags);
	check("a-signed-program-is-valid", (flags & (VALID | ADHOC | SIGNED | HARD | KILL)) == (VALID | ADHOC | SIGNED));
	check("own-pid-is-zero", status(getpid()) == flags);
	errno = ENOTTY;
	check("success-keeps-errno", csops(0, OPS_STATUS, &flags, sizeof(flags)) == 0 && errno == ENOTTY);
	check("status-takes-no-address", csops(0, OPS_STATUS, NULL, 0) == 0);

	check("blob", csops(0, OPS_BLOB, blob, sizeof(blob)) == 0 && be32(blob) == 0xfade0cc0);
	errno = 0;
	int short_blob = csops(0, OPS_BLOB, small, sizeof(small)) == -1 && errno == ERANGE;
	check("a-short-buffer-learns-the-size", short_blob && be32(small) == 0 && be32(small + 4) == be32(blob + 4));
	check("a-buffer-without-a-header", refused(0, OPS_BLOB, 7, ERANGE));

	uint32_t count = be32(blob + 8);
	for (uint32_t i = 0; i < count && i < 16; i++) {
		const uint8_t *directory = blob + be32(blob + 12 + i * 8 + 4);
		if (be32(blob + 12 + i * 8) != 0 || be32(directory) != 0xfade0c02)
			continue;
		found = 1;
		CC_SHA256(directory, be32(directory + 4), digest);
		check("cdhash", csops(0, OPS_CDHASH, hash, sizeof(hash)) == 0 && memcmp(hash, digest, sizeof(hash)) == 0);
		const char *identity = (const char *)directory + be32(directory + 20);
		printf("CSOPS identity=%s\n", identity);
		check("identity", csops(0, OPS_IDENTITY, name, sizeof(name)) == 0 &&
		    be32(name + 4) == strlen(identity) + 9 && strcmp((char *)name + 8, identity) == 0);
		errno = 0;
		check("a-short-identity-learns-the-size", csops(0, OPS_IDENTITY, small, sizeof(small)) == -1 &&
		    errno == ERANGE && be32(small + 4) == strlen(identity) + 9);
	}
	check("a-code-directory", found);
	check("cdhash-of-another-size", refused(0, OPS_CDHASH, 32, EINVAL));
	check("no-team", refused(0, OPS_TEAMID, 64, ENOENT));
	memset(small, 0xa5, sizeof(small));
	check("no-entitlements-is-an-empty-header", csops(0, OPS_ENTITLEMENTS, small, sizeof(small)) == 0 &&
	    be32(small) == 0 && be32(small + 4) == 0);
	check("not-a-universal-file", csops(0, OPS_PIDOFFSET, &offset, sizeof(offset)) == 0 && offset == 0);
}

static void check_other(void)
{
	char *arguments[] = {"tee", NULL}, *environment[] = {NULL};
	posix_spawn_file_actions_t actions;
	pid_t pid = 0;
	int code, input[2];

	/* tee waits for its input, which never comes */
	pipe(input);
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, input[0], STDIN_FILENO);
	check("start-an-unsigned-program", posix_spawn(&pid, "/usr/bin/tee", &actions, NULL, arguments, environment) == 0);
	if (pid <= 0)
		return;
	check("an-unsigned-program-is-not-valid", status(pid) == 0);
	check("no-signature-no-blob", refused(pid, OPS_BLOB, 64, EINVAL));
	check("no-signature-no-entitlements", refused(pid, OPS_ENTITLEMENTS, 64, EINVAL));
	check("no-signature-no-identity", refused(pid, OPS_IDENTITY, 64, EINVAL));
	check("no-signature-no-hash", refused(pid, OPS_CDHASH, 20, EINVAL));
	check("no-such-operation-on-another", refused(pid, 0x7fff, 4, EINVAL));
	kill(pid, SIGKILL);
	waitpid(pid, &code, 0);
	check("a-process-that-is-gone", refused(pid, OPS_STATUS, 4, ESRCH));
}

int main(void)
{
	audit_token_t token;
	mach_msg_type_number_t size = TASK_AUDIT_TOKEN_COUNT;
	uint32_t flags;
	int code;

	check_self();
	check_other();
	check("no-such-process", refused(999999, OPS_STATUS, 4, ESRCH));
	check("a-process-group-is-no-process", refused(-1, OPS_STATUS, 4, ESRCH));
	check("no-such-operation", refused(0, 0x7fff, 4, EINVAL));

	check("own-token", task_info(mach_task_self(), TASK_AUDIT_TOKEN, (task_info_t)&token, &size) == 0 &&
	    csops_audittoken(getpid(), OPS_STATUS, &flags, sizeof(flags), &token) == 0);
	token.val[5]++;
	errno = 0;
	check("a-token-of-another", csops_audittoken(getpid(), OPS_STATUS, &flags, sizeof(flags), &token) == -1 &&
	    errno == ESRCH);

	code = in_child(changes);
	printf("CSOPS changes step=%d\n", WIFEXITED(code) ? WEXITSTATUS(code) : -WTERMSIG(code));
	check("flags-change", code == 0);
	check("flags-change-in-the-child-only", (status(0) & (VALID | HARD)) == VALID);
	code = in_child(invalid_with_kill);
	check("invalid-with-kill-is-killed", WIFSIGNALED(code) && WTERMSIG(code) == SIGKILL);

	if (failed)
		printf("PROBE-FAIL csops-signature: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK csops-signature: %d cases\n", total);
	return failed != 0;
}
