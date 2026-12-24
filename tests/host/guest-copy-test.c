/* guest-copy-test.c - host-side check of mldr's guest copy primitive and fault recovery.
 *
 * START_GUEST_COPY_TEST
 * contract: mldr_copyin/mldr_copyout return 0 on success and -EFAULT when a
 * guest address is unreadable, unwritable or crosses into a protected page;
 * mldr_guest_copy_recover recognises only faults at the single copying
 * instruction and returns 0 for any other fault.
 * END_GUEST_COPY_TEST
 */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "guest_copy.h"

extern unsigned char mldr_guest_copy_at[];
extern unsigned char mldr_guest_copy_fault[];

#define NAME "GUEST-COPY-TEST"
#define GUARD 16
#define MAXLEN 4097
#define MAXBUF (GUARD + MAXLEN + GUARD)

static unsigned char *pages;
static long page_size;
static unsigned char *rw_page, *none_page, *ro_page;
static unsigned char src_buf[MAXBUF], dst_buf[MAXBUF];
static int failures;

static void
copy_fault_handler(int signo, siginfo_t *si, void *uctx_void)
{
	(void)signo;
	(void)si;
	if (mldr_guest_copy_recover((ucontext_t *)uctx_void))
		return;
	fprintf(stderr, NAME " unrecovered fault pc=%p at=%p fault=%p\n",
	    (void *)(uintptr_t)((ucontext_t *)uctx_void)->uc_mcontext.mc_rip,
	    (void *)mldr_guest_copy_at, (void *)mldr_guest_copy_fault);
	_exit(99);
}

static void
outside_fault_handler(int signo, siginfo_t *si, void *uctx_void)
{
	(void)signo;
	(void)si;
	_exit(mldr_guest_copy_recover((ucontext_t *)uctx_void) == 0 ? 77 : 78);
}

static int
guards_intact(const unsigned char *b)
{
	for (int i = 0; i < GUARD; i++)
		if (b[i] != 0xa5 || b[GUARD + MAXLEN + i] != 0xa5)
			return 0;
	return 1;
}

static void
buffers_reset(void)
{
	for (size_t i = 0; i < MAXBUF; i++)
		dst_buf[i] = 0xa5;
	for (size_t i = 0; i < GUARD; i++)
		src_buf[i] = 0xa5;
	for (size_t i = 0; i < MAXLEN; i++)
		src_buf[GUARD + i] = (unsigned char)(i * 31u + 7u);
	for (size_t i = 0; i < GUARD; i++)
		src_buf[GUARD + MAXLEN + i] = 0xa5;
}

static int
check_copy(size_t len)
{
	int ok = 1;

	buffers_reset();
	if (mldr_copyin(dst_buf + GUARD, src_buf + GUARD, len) != 0 ||
	    memcmp(dst_buf + GUARD, src_buf + GUARD, len) != 0 ||
	    !guards_intact(dst_buf) || !guards_intact(src_buf))
		ok = 0;
	memset(dst_buf, 0xa5, sizeof(dst_buf));
	if (mldr_copyout(dst_buf + GUARD, src_buf + GUARD, len) != 0 ||
	    memcmp(dst_buf + GUARD, src_buf + GUARD, len) != 0 ||
	    !guards_intact(dst_buf) || !guards_intact(src_buf))
		ok = 0;
	return ok;
}

static int case_len0(void) { return check_copy(0); }
static int case_len1(void) { return check_copy(1); }
static int case_len7(void) { return check_copy(7); }
static int case_len8(void) { return check_copy(8); }
static int case_len4096(void) { return check_copy(4096); }
static int case_len4097(void) { return check_copy(4097); }

static int
case_source_none(void)
{
	buffers_reset();
	return mldr_copyin(dst_buf + GUARD, none_page + 8, 8) == -EFAULT &&
	    guards_intact(dst_buf) && dst_buf[GUARD] == 0xa5;
}

static int
case_dest_none(void)
{
	buffers_reset();
	return mldr_copyout(none_page + 8, src_buf + GUARD, 8) == -EFAULT;
}

static int
case_dest_readonly(void)
{
	buffers_reset();
	return mldr_copyout(ro_page + 8, src_buf + GUARD, 8) == -EFAULT &&
	    ro_page[8] == 0 && ro_page[15] == 0;
}

static int
case_source_crossing(void)
{
	buffers_reset();
	memset(rw_page, 0xa5, (size_t)page_size);
	memcpy(rw_page + page_size - 4, "ABCD", 4);
	memset(dst_buf, 0xa5, sizeof(dst_buf));
	return mldr_copyin(dst_buf + GUARD, rw_page + page_size - 4, 8) == -EFAULT &&
	    memcmp(dst_buf + GUARD, "ABCD", 4) == 0 &&
	    dst_buf[GUARD + 4] == 0xa5 && guards_intact(dst_buf);
}

static int
case_dest_crossing(void)
{
	buffers_reset();
	memset(rw_page, 0xa5, (size_t)page_size);
	memcpy(src_buf + GUARD, "WXYZ", 4);
	return mldr_copyout(rw_page + page_size - 4, src_buf + GUARD, 8) == -EFAULT &&
	    memcmp(rw_page + page_size - 4, "WXYZ", 4) == 0 &&
	    rw_page[page_size - 5] == 0xa5;
}

static int
case_null_zero(void)
{
	return mldr_copyin(dst_buf, NULL, 0) == 0 &&
	    mldr_copyout(NULL, src_buf, 0) == 0 &&
	    mldr_copyin(NULL, NULL, 0) == 0;
}

static int
case_null_nonzero(void)
{
	return mldr_copyin(dst_buf, NULL, 1) == -EFAULT &&
	    mldr_copyout(NULL, src_buf, 1) == -EFAULT &&
	    mldr_copyin(NULL, src_buf, 1) == -EFAULT &&
	    mldr_copyout(dst_buf, NULL, 1) == -EFAULT;
}

static int
case_recover_outside_copy(void)
{
	ucontext_t uc;

	memset(&uc, 0, sizeof(uc));
	if (mldr_guest_copy_recover(NULL) != 0)
		return 0;
#if defined(__x86_64__)
	uc.uc_mcontext.mc_rip = (register_t)&case_recover_outside_copy;
#elif defined(__aarch64__)
	uc.uc_mcontext.mc_gpregs.gp_elr = (register_t)&case_recover_outside_copy;
#else
	return 0;
#endif
	if (mldr_guest_copy_recover(&uc) != 0)
		return 0;
	{
		struct sigaction sa;
		pid_t pid = fork();
		int status = 0;
		volatile int sink;

		if (pid < 0)
			return 0;
		if (pid == 0) {
			memset(&sa, 0, sizeof(sa));
			sa.sa_sigaction = outside_fault_handler;
			sa.sa_flags = SA_SIGINFO;
			sigemptyset(&sa.sa_mask);
			if (sigaction(SIGSEGV, &sa, NULL) != 0)
				_exit(98);
			sink = *(volatile int *)(none_page + 8);
			(void)sink;
			_exit(97);
		}
		if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status))
			return 0;
		return WEXITSTATUS(status) == 77;
	}
}

struct case_entry {
	const char *name;
	int (*fn)(void);
};

static const struct case_entry cases[] = {
	{ "len-0", case_len0 },
	{ "len-1", case_len1 },
	{ "len-7", case_len7 },
	{ "len-8", case_len8 },
	{ "len-4096", case_len4096 },
	{ "len-4097", case_len4097 },
	{ "source-none", case_source_none },
	{ "dest-none", case_dest_none },
	{ "dest-readonly", case_dest_readonly },
	{ "source-crossing", case_source_crossing },
	{ "dest-crossing", case_dest_crossing },
	{ "null-zero", case_null_zero },
	{ "null-nonzero", case_null_nonzero },
	{ "recover-outside-copy", case_recover_outside_copy },
};

int
main(void)
{
	struct sigaction sa;
	size_t i, n = sizeof(cases) / sizeof(cases[0]);

	setbuf(stdout, NULL);
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		page_size = 4096;
	pages = mmap(NULL, (size_t)page_size * 4, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (pages == MAP_FAILED) {
		printf(NAME " fail mmap\n");
		return 1;
	}
	rw_page = pages;
	none_page = pages + page_size;
	ro_page = pages + 2 * page_size;
	if (mprotect(none_page, (size_t)page_size, PROT_NONE) != 0 ||
	    mprotect(ro_page, (size_t)page_size, PROT_READ) != 0) {
		printf(NAME " fail mprotect\n");
		return 1;
	}

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = copy_fault_handler;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGSEGV, &sa, NULL) != 0 || sigaction(SIGBUS, &sa, NULL) != 0) {
		printf(NAME " fail sigaction\n");
		return 1;
	}

	for (i = 0; i < n; i++) {
		pid_t pid = fork();
		int status = 0;

		if (pid < 0) {
			printf(NAME " fail fork case=%s\n", cases[i].name);
			failures++;
			continue;
		}
		if (pid == 0)
			_exit(cases[i].fn() ? 0 : 1);
		if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0) {
			printf(NAME " fail case=%s status=0x%x\n", cases[i].name, status);
			failures++;
		}
	}

	munmap(pages, (size_t)page_size * 4);
	if (failures)
		printf(NAME " fail cases=%zu failed=%d\n", n, failures);
	else
		printf(NAME " pass cases=%zu\n", n);
	return failures != 0;
}
