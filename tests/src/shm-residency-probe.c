/* shm-residency-probe - what an allocator and a shared memory client ask about their pages, and what they are told.
 * START_AI_HEADER
 * MODULE: tests/src/shm-residency-probe
 * PURPOSE: a Mach named memory entry mapped with vm_map() reports the pages that are in memory, to
 *   mach_vm_region(TOP_INFO) and to mincore(); madvise() takes the Darwin advice values that release memory and refuses
 *   the ones it cannot honour; mincore() takes any address and a range with a hole; vm_allocate() at a fixed address
 *   without VM_FLAGS_OVERWRITE takes it only while it is free, in this task and in another one; a shared vm_remap() to a
 *   fixed address arrives at that address or is refused.
 * INTERFACE: sh build-freebsd/guest-probe.sh shm-residency-probe 60
 *   PROBE-OK shm-residency: <N> cases
 *   PROBE-FAIL shm-residency: <case> ... (every case has its own SHMR line above)
 *   Not seen from inside the guest: that the host is asked to take pages back. MADV_FREE of the host keeps them until
 *   memory runs short.
 * END_AI_HEADER */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

#ifndef MADV_PAGEOUT
#define MADV_PAGEOUT 10
#endif

#define PAGES 64
#define UNKNOWN_ADVICE 99

static int cases;
static char failed[512];

static void check(const char *name, int ok, long long got, long long wanted)
{
	cases++;
	if (!ok && strlen(failed) + strlen(name) + 2 < sizeof failed) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("SHMR %s %s got=%lld wanted=%lld\n", name, ok ? "ok" : "bad", got, wanted);
	fflush(stdout);
}

/* START_NAMED_ENTRY: shared memory as Chromium makes it, the pages counted as its memory dump counts them */
static long in_core(const char *at, size_t pages)
{
	char vec[PAGES];
	long n = 0;

	if (mincore(at, pages * getpagesize(), vec) != 0)
		return -errno;
	for (size_t i = 0; i < pages; i++)
		n += (vec[i] & MINCORE_INCORE) != 0;
	return n;
}

static void named_entry(void)
{
	const size_t page = getpagesize();
	memory_object_size_t size = PAGES * page;
	mach_port_t entry = MACH_PORT_NULL, object = MACH_PORT_NULL;
	mach_msg_type_number_t count = VM_REGION_TOP_INFO_COUNT;
	mach_vm_address_t at = 0, found;
	mach_vm_size_t length = 0;
	vm_region_top_info_data_t top;
	long long resident;
	long n;
	kern_return_t kr;
	int r;

	kr = mach_make_memory_entry_64(mach_task_self(), &size, 0, MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
		&entry, MACH_PORT_NULL);
	check("entry-create", kr == KERN_SUCCESS, kr, KERN_SUCCESS);
	if (kr != KERN_SUCCESS)
		return;
	kr = mach_vm_map(mach_task_self(), &at, size, 0, VM_FLAGS_ANYWHERE, entry, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE,
		VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
	check("entry-map", kr == KERN_SUCCESS, kr, KERN_SUCCESS);
	if (kr != KERN_SUCCESS)
		return;
	// half of it only: the answer must be the pages in memory, not the size of the mapping. A first touch of anonymous
	// memory brings in that page alone, so the count is exact
	memset((void *)(uintptr_t)at, 1, size / 2);

	found = at;
	memset(&top, 0, sizeof top);
	kr = mach_vm_region(mach_task_self(), &found, &length, VM_REGION_TOP_INFO, (vm_region_info_t)&top, &count, &object);
	check("entry-region-top", kr == KERN_SUCCESS && found <= at, kr, KERN_SUCCESS);
	resident = (long long)top.private_pages_resident + top.shared_pages_resident;
	check("entry-region-resident", kr == KERN_SUCCESS && resident == PAGES / 2, resident, PAGES / 2);
	n = in_core((const char *)(uintptr_t)at, PAGES / 2);
	check("entry-mincore", n == PAGES / 2, n, PAGES / 2);
	n = in_core((const char *)(uintptr_t)at + size / 2, PAGES / 2);
	check("entry-mincore-untouched", n == 0, n, 0);

	r = madvise((void *)(uintptr_t)at, size, MADV_FREE_REUSABLE);
	check("entry-reusable", r == 0, r == 0 ? 0 : errno, 0);
}
/* END_NAMED_ENTRY */

/* START_ADVICE: Darwin numbers from 5 up are its own, an allocator counts on the answer being true */
static void advice(void)
{
	static const struct { const char *name; int value; int wanted; } asked[] = {
		{ "free", MADV_FREE, 0 },
		{ "free-reusable", MADV_FREE_REUSABLE, 0 },
		{ "free-reuse", MADV_FREE_REUSE, 0 },
		{ "dontneed", MADV_DONTNEED, 0 },
		{ "pageout-refused", MADV_PAGEOUT, ENOTSUP },
		{ "unknown-refused", UNKNOWN_ADVICE, EINVAL },
	};
	const size_t len = PAGES * getpagesize();
	char *own = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	char name[48];
	int got;

	check("advice-setup", own != MAP_FAILED, own == MAP_FAILED ? errno : 0, 0);
	if (own == MAP_FAILED)
		return;
	for (size_t i = 0; i < sizeof asked / sizeof asked[0]; i++) {
		memset(own, 1, len);
		errno = 0;
		got = madvise(own, len, asked[i].value) == 0 ? 0 : errno;
		snprintf(name, sizeof name, "advice-%s", asked[i].name);
		check(name, got == asked[i].wanted, got, asked[i].wanted);
		// whatever was taken back, the range stays the process's own
		memset(own, 2, len);
		snprintf(name, sizeof name, "advice-%s-writable", asked[i].name);
		check(name, own[0] == 2 && own[len - 1] == 2, own[0], 2);
	}
	munmap(own, len);
}
/* END_ADVICE */

/* START_MINCORE_RANGE: any address, and a page with nothing mapped is not resident */
static void mincore_range(void)
{
	const size_t page = getpagesize();
	char vec[3] = { 9, 9, 9 };
	char *three = mmap(NULL, 3 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	int r;

	check("mincore-setup", three != MAP_FAILED, three == MAP_FAILED ? errno : 0, 0);
	if (three == MAP_FAILED)
		return;
	memset(three, 1, 3 * page);
	r = mincore(three + 1, 1, vec);
	check("mincore-unaligned", r == 0 && (vec[0] & MINCORE_INCORE), r == 0 ? vec[0] : errno, MINCORE_INCORE);

	munmap(three + page, page);
	memset(vec, 9, sizeof vec);
	r = mincore(three, 3 * page, vec);
	check("mincore-hole", r == 0 && (vec[0] & MINCORE_INCORE) && vec[1] == 0 && (vec[2] & MINCORE_INCORE),
		r == 0 ? vec[1] : errno, 0);
	munmap(three, page);
	munmap(three + 2 * page, page);
}
/* END_MINCORE_RANGE */

/* START_FIXED_ALLOCATE: an address asked for is given while it is free, what is mapped there stays */
static void fixed_in_self(void)
{
	const mach_vm_size_t page = getpagesize();
	mach_vm_address_t used = 0, at;
	kern_return_t kr;

	kr = mach_vm_allocate(mach_task_self(), &used, page, VM_FLAGS_ANYWHERE);
	check("fixed-setup", kr == KERN_SUCCESS, kr, KERN_SUCCESS);
	if (kr != KERN_SUCCESS)
		return;
	*(volatile char *)(uintptr_t)used = 7;

	at = used;
	kr = mach_vm_allocate(mach_task_self(), &at, page, VM_FLAGS_FIXED);
	check("fixed-used-refused", kr == KERN_NO_SPACE, kr, KERN_NO_SPACE);
	check("fixed-used-kept", *(volatile char *)(uintptr_t)used == 7, *(volatile char *)(uintptr_t)used, 7);

	at = used;
	kr = mach_vm_allocate(mach_task_self(), &at, page, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
	check("fixed-overwrite", kr == KERN_SUCCESS && at == used && *(volatile char *)(uintptr_t)used == 0, kr,
		KERN_SUCCESS);

	mach_vm_deallocate(mach_task_self(), used, page);
	at = used;
	kr = mach_vm_allocate(mach_task_self(), &at, page, VM_FLAGS_FIXED);
	check("fixed-free-taken", kr == KERN_SUCCESS && at == used, kr == KERN_SUCCESS ? at != used : kr, 0);
	if (kr == KERN_SUCCESS)
		mach_vm_deallocate(mach_task_self(), at, page);
}

// the server does this for another task
static void fixed_in_child(void)
{
	const mach_vm_size_t page = getpagesize();
	mach_vm_address_t used = 0, gap = 0, at;
	mach_port_t task = MACH_PORT_NULL;
	int hold[2], status = 0, ok;
	char byte = 0;
	kern_return_t kr;
	pid_t child;

	ok = mach_vm_allocate(mach_task_self(), &used, page, VM_FLAGS_ANYWHERE) == KERN_SUCCESS &&
		mach_vm_allocate(mach_task_self(), &gap, 16 * page, VM_FLAGS_ANYWHERE) == KERN_SUCCESS && pipe(hold) == 0;
	check("other-setup", ok, errno, 0);
	if (!ok)
		return;
	*(volatile char *)(uintptr_t)used = 7;
	mach_vm_deallocate(mach_task_self(), gap, 16 * page);
	gap += 8 * page;

	child = fork();
	if (child == 0) {
		close(hold[1]);
		while (read(hold[0], &byte, 1) < 0 && errno == EINTR)
			;
		_exit(*(volatile char *)(uintptr_t)used == 7 ? 0 : 1);
	}
	close(hold[0]);
	kr = child > 0 ? task_for_pid(mach_task_self(), child, &task) : KERN_FAILURE;
	check("other-task", kr == KERN_SUCCESS, kr, KERN_SUCCESS);
	if (kr == KERN_SUCCESS) {
		at = used;
		kr = mach_vm_allocate(task, &at, page, VM_FLAGS_FIXED);
		check("other-used-refused", kr == KERN_NO_SPACE, kr, KERN_NO_SPACE);
		at = gap;
		kr = mach_vm_allocate(task, &at, page, VM_FLAGS_FIXED);
		check("other-free-taken", kr == KERN_SUCCESS && at == gap, kr == KERN_SUCCESS ? at != gap : kr, 0);
		mach_port_deallocate(mach_task_self(), task);
	}
	close(hold[1]);
	ok = child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
	check("other-used-kept", ok, status, 0);
	mach_vm_deallocate(mach_task_self(), used, page);
}
/* END_FIXED_ALLOCATE */

/* START_FIXED_REMAP: pages remapped to share them arrive at the fixed address asked for, or not at all */
static void fixed_remap(void)
{
	const mach_vm_size_t page = getpagesize();
	mach_vm_address_t source = 0, target = 0, at;
	vm_prot_t current = 0, maximum = 0;
	kern_return_t kr;
	int ok;

	ok = mach_vm_allocate(mach_task_self(), &source, page, VM_FLAGS_ANYWHERE) == KERN_SUCCESS &&
		mach_vm_allocate(mach_task_self(), &target, page, VM_FLAGS_ANYWHERE) == KERN_SUCCESS;
	check("remap-setup", ok, ok, 1);
	if (!ok)
		return;
	*(volatile char *)(uintptr_t)source = 7;
	*(volatile char *)(uintptr_t)target = 5;

	at = target;
	kr = mach_vm_remap(mach_task_self(), &at, page, 0, VM_FLAGS_FIXED, mach_task_self(), source, FALSE, &current,
		&maximum, VM_INHERIT_SHARE);
	check("remap-used-refused", kr == KERN_NO_SPACE, kr, KERN_NO_SPACE);
	check("remap-used-kept", *(volatile char *)(uintptr_t)target == 5, *(volatile char *)(uintptr_t)target, 5);

	at = target;
	kr = mach_vm_remap(mach_task_self(), &at, page, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), source,
		FALSE, &current, &maximum, VM_INHERIT_SHARE);
	check("remap-overwrite", kr == KERN_SUCCESS && at == target, kr == KERN_SUCCESS ? at != target : kr, 0);
	*(volatile char *)(uintptr_t)source = 9;
	check("remap-shared", *(volatile char *)(uintptr_t)target == 9, *(volatile char *)(uintptr_t)target, 9);
	mach_vm_deallocate(mach_task_self(), source, page);
	mach_vm_deallocate(mach_task_self(), target, page);
}
/* END_FIXED_REMAP */

int main(void)
{
	alarm(40);
	named_entry();
	advice();
	mincore_range();
	fixed_in_self();
	fixed_in_child();
	fixed_remap();
	if (failed[0] != '\0') {
		printf("PROBE-FAIL shm-residency:%s\n", failed);
		return 1;
	}
	printf("PROBE-OK shm-residency: %d cases\n", cases);
	return 0;
}
