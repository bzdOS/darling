/* host-facts-probe.c - the guest is told the memory size and the processor count of the machine it runs on.
 * START_AI_HEADER
 * MODULE: tests/src/host-facts-probe.c
 * PURPOSE: hw.memsize was 0 and hw.ncpu was 200112. A browser divides by the first and sizes its thread pools by the
 *   second. Libraries choose their code by the processor capability word, so it must say what cpuid says, and
 *   hw.optional.* must say what the word says. The other questions about the machine and the task are held to the same
 *   rule: a true answer or an error, never a made-up success, and never the end of the server. The CPU times of the
 *   task and of its threads and the load of the processors were all zero. How much of a mapping is in memory was
 *   refused or zero, peak resident sizes came in the host's units, and limits and processor words asked by name were
 *   made up or missing.
 * INTERFACE: sh build-freebsd/guest-probe.sh host-facts-probe 60
 *   PROBE-OK host-facts: <N> cases
 *   PROBE-FAIL host-facts: <case> ... (every case has its own HOSTF line above)
 * CONTRACT: the commpage is filled by the loader and host_info() by the server, each from the host on its own, so the
 *   two agree only if both are right. The commpage counts are one byte, and 255 stands for 255 or more.
 * END_AI_HEADER */
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <limits.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

#define COMMPAGE            0x00007fffffe00000ULL
#define COMMPAGE_CAPS64     (*(volatile uint64_t *)(COMMPAGE + 0x010))
#define COMMPAGE_CAPS       (*(volatile uint32_t *)(COMMPAGE + 0x020))
#define COMMPAGE_NCPUS      (*(volatile uint8_t *)(COMMPAGE + 0x022))
#define COMMPAGE_ACTIVE     (*(volatile uint8_t *)(COMMPAGE + 0x034))
#define COMMPAGE_MEMORY     (*(volatile uint64_t *)(COMMPAGE + 0x038))
#define MEMORY_SIZE_CAP     0x80000000ULL
#define MOST_CPUS           4096
#define TOUCHED             (32ULL << 20)
// twice what gets touched: a mapped size passed off as the resident one must not fit
#define MAPPED              (2 * TOUCHED)

static int in_commpage(int count)
{
	return count > 255 ? 255 : count;
}

static int cases;
static char failed[256];

static void check(const char *name, int ok, uint64_t got, uint64_t wanted)
{
	cases++;
	if (!ok && strlen(failed) < 200) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("HOSTF %s %s got=%llu wanted=%llu\n", name, ok ? "ok" : "bad", (unsigned long long)got,
		(unsigned long long)wanted);
	fflush(stdout);
}

/* START_MEMORY */
static void memory(const host_basic_info_data_t *info)
{
	uint64_t want = COMMPAGE_MEMORY, by_name = 0, by_mib = 0;
	int mib[2] = { CTL_HW, HW_MEMSIZE };
	size_t len = sizeof by_name;

	check("commpage-memory", want != 0, want, 1);
	check("host-info-max-mem", info->max_mem == want, info->max_mem, want);
	check("host-info-memory-size", info->memory_size == (want > MEMORY_SIZE_CAP ? MEMORY_SIZE_CAP : want),
		info->memory_size, MEMORY_SIZE_CAP);
	check("memsize-by-name", sysctlbyname("hw.memsize", &by_name, &len, NULL, 0) == 0 && by_name == want, by_name, want);
	len = sizeof by_mib;
	check("memsize-by-mib", sysctl(mib, 2, &by_mib, &len, NULL, 0) == 0 && by_mib == want, by_mib, want);
}
/* END_MEMORY */

/* START_PROCESSORS */
static void processors(const host_basic_info_data_t *info)
{
	static const char *const names[] = { "hw.ncpu", "hw.physicalcpu", "hw.logicalcpu", "hw.physicalcpu_max",
		"hw.logicalcpu_max" };
	int online = COMMPAGE_ACTIVE, all = COMMPAGE_NCPUS, value;
	unsigned i;
	size_t len;

	check("host-info-avail-cpus", info->avail_cpus > 0 && info->avail_cpus <= MOST_CPUS &&
		in_commpage(info->avail_cpus) == online, info->avail_cpus, online);
	check("host-info-max-cpus", info->max_cpus >= info->avail_cpus && info->max_cpus <= MOST_CPUS &&
		in_commpage(info->max_cpus) == all, info->max_cpus, all);
	for (i = 0; i < sizeof names / sizeof names[0]; i++) {
		int want = i < 3 ? info->avail_cpus : info->max_cpus;

		value = 0;
		len = sizeof value;
		check(names[i], sysctlbyname(names[i], &value, &len, NULL, 0) == 0 && value == want && value > 0 &&
			value <= MOST_CPUS, value, want);
	}
	value = (int)sysconf(_SC_NPROCESSORS_ONLN);
	check("sysconf-online", value > 0 && in_commpage(value) == online, value, online);
}
/* END_PROCESSORS */

/* START_CPU_CAPABILITIES */
enum { LEAF1_EDX, LEAF1_ECX, LEAF7_EBX, LEAF7_ECX, NOWHERE };
enum { AS_IS, NEEDS_YMM, NEEDS_ZMM, NEEDS_WHOLE_TSX };

/* The bits of the word (i386/cpu_capabilities.h) and where cpuid says whether the feature is there. */
static const struct capability {
	const char *name;       /* hw.optional.<name>; a leading "-" marks a bit XNU has no name for */
	uint64_t bit;
	int word, shift, needs;
} capabilities[] = {
	{ "mmx", 0x1ULL, LEAF1_EDX, 23, AS_IS },
	{ "sse", 0x2ULL, LEAF1_EDX, 25, AS_IS },
	{ "sse2", 0x4ULL, LEAF1_EDX, 26, AS_IS },
	{ "sse3", 0x8ULL, LEAF1_ECX, 0, AS_IS },
	{ "supplementalsse3", 0x100ULL, LEAF1_ECX, 9, AS_IS },
	{ "sse4_1", 0x400ULL, LEAF1_ECX, 19, AS_IS },
	{ "sse4_2", 0x800ULL, LEAF1_ECX, 20, AS_IS },
	{ "aes", 0x1000ULL, LEAF1_ECX, 25, AS_IS },
	{ "avx1_0", 0x01000000ULL, LEAF1_ECX, 28, NEEDS_YMM },
	{ "rdrand", 0x02000000ULL, LEAF1_ECX, 30, AS_IS },
	{ "f16c", 0x04000000ULL, LEAF1_ECX, 29, NEEDS_YMM },
	{ "enfstrg", 0x08000000ULL, LEAF7_EBX, 9, AS_IS },
	{ "fma", 0x10000000ULL, LEAF1_ECX, 12, NEEDS_YMM },
	{ "avx2_0", 0x20000000ULL, LEAF7_EBX, 5, NEEDS_YMM },
	{ "bmi1", 0x40000000ULL, LEAF7_EBX, 3, AS_IS },
	{ "bmi2", 0x80000000ULL, LEAF7_EBX, 8, AS_IS },
	{ "rtm", 1ULL << 32, LEAF7_EBX, 11, NEEDS_WHOLE_TSX },
	{ "hle", 1ULL << 33, LEAF7_EBX, 4, NEEDS_WHOLE_TSX },
	{ "adx", 1ULL << 34, LEAF7_EBX, 19, AS_IS },
	{ "-rdseed", 1ULL << 35, LEAF7_EBX, 18, AS_IS },
	{ "mpx", 1ULL << 36, NOWHERE, 0, AS_IS },
	{ "sgx", 1ULL << 37, NOWHERE, 0, AS_IS },
	{ "avx512f", 1ULL << 38, LEAF7_EBX, 16, NEEDS_ZMM },
	{ "avx512cd", 1ULL << 39, LEAF7_EBX, 28, NEEDS_ZMM },
	{ "avx512dq", 1ULL << 40, LEAF7_EBX, 17, NEEDS_ZMM },
	{ "avx512bw", 1ULL << 41, LEAF7_EBX, 30, NEEDS_ZMM },
	{ "avx512ifma", 1ULL << 42, LEAF7_EBX, 21, NEEDS_ZMM },
	{ "avx512vbmi", 1ULL << 43, LEAF7_ECX, 1, NEEDS_ZMM },
	{ "avx512vl", 1ULL << 44, LEAF7_EBX, 31, NEEDS_ZMM },
	{ "-vaes", 1ULL << 45, LEAF7_ECX, 9, NEEDS_ZMM },
	{ "-vpclmulqdq", 1ULL << 46, LEAF7_ECX, 10, NEEDS_ZMM },
	{ "-avx512vnni", 1ULL << 47, LEAF7_ECX, 11, NEEDS_ZMM },
	{ "-avx512bitalg", 1ULL << 48, LEAF7_ECX, 12, NEEDS_ZMM },
	{ "-avx512vpopcntdq", 1ULL << 49, LEAF7_ECX, 14, NEEDS_ZMM },
};

static void cpuid(uint32_t leaf, uint32_t regs[4])
{
	__asm__ volatile("cpuid" : "=a" (regs[0]), "=b" (regs[1]), "=c" (regs[2]), "=d" (regs[3]) : "a" (leaf), "c" (0));
}

static int optional(const char *leaf)
{
	char name[64];
	int value = -1;
	size_t len = sizeof value;

	snprintf(name, sizeof name, "hw.optional.%s", leaf);
	return sysctlbyname(name, &value, &len, NULL, 0) == 0 && len == sizeof value ? value : -1;
}

static volatile sig_atomic_t interrupted;

static void clobber_ymm(int signo)
{
	(void)signo;
	__asm__ volatile("vpxor %%ymm7, %%ymm7, %%ymm7" ::: "xmm7");
	interrupted = 1;
}

/* Offering AVX promises that the upper halves live through a signal that arrives in the middle of their use. */
static int ymm_survives_signal(void)
{
	static const uint64_t pattern[4] = { 0x1111111111111111ULL, 0x2222222222222222ULL, 0x3333333333333333ULL,
		0x4444444444444444ULL };
	uint64_t after[4] = { 0 };
	uint64_t spins = 1ULL << 26;
	struct itimerval once = { { 0, 0 }, { 0, 20000 } };

	signal(SIGALRM, clobber_ymm);
	setitimer(ITIMER_REAL, &once, NULL);
	__asm__ volatile(
		"vmovdqu (%[from]), %%ymm7\n\t"
		"1:\n\t"
		"pause\n\t"
		"cmpl $0, %[flag]\n\t"
		"jne 2f\n\t"
		"decq %[spins]\n\t"
		"jnz 1b\n\t"
		"2:\n\t"
		"vmovdqu %%ymm7, (%[to])\n\t"
		"vzeroupper"
		: [spins] "+r" (spins)
		: [from] "r" (pattern), [to] "r" (after), [flag] "m" (interrupted)
		: "xmm7", "memory", "cc");
	return interrupted && memcmp(after, pattern, sizeof after) == 0;
}

static void capability_word(void)
{
	uint64_t word = COMMPAGE_CAPS64, xcr0 = 0;
	uint32_t regs[4], leaf[5] = { 0 }, line, tsx_cut = 0;
	int ymm, zmm;
	unsigned i;

	cpuid(0, regs);
	if (regs[0] >= 7) {
		cpuid(7, regs);
		leaf[LEAF7_EBX] = regs[1];
		leaf[LEAF7_ECX] = regs[2];
		tsx_cut = regs[3] >> 13 & 1;
	}
	cpuid(1, regs);
	leaf[LEAF1_ECX] = regs[2];
	leaf[LEAF1_EDX] = regs[3];
	line = (regs[1] >> 8 & 0xff) * 8;
	if (leaf[LEAF1_ECX] >> 27 & 1) {
		uint32_t low, high;

		__asm__ volatile("xgetbv" : "=a" (low), "=d" (high) : "c" (0));
		xcr0 = (uint64_t)high << 32 | low;
	}
	ymm = (leaf[LEAF1_ECX] >> 28 & 1) && (xcr0 & 0x06) == 0x06;
	zmm = ymm && (xcr0 & 0xe0) == 0xe0;

	check("capability-words-agree", COMMPAGE_CAPS == (uint32_t)word, COMMPAGE_CAPS, (uint32_t)word);
	check("capability-64bit", (word & 0x200) != 0, word & 0x200, 0x200);
	check("capability-fast-tls", (word & 0x80) != 0, word & 0x80, 0x80);
	check("capability-cache-line", (word & 0x70) == (line == 32 ? 0x10 : line == 64 ? 0x20 : line == 128 ? 0x40 : 0),
		word & 0x70, line);
	check("capability-uniprocessor", ((word & 0x8000) != 0) == (COMMPAGE_NCPUS == 1), word & 0x8000, COMMPAGE_NCPUS);

	for (i = 0; i < sizeof capabilities / sizeof capabilities[0]; i++) {
		const struct capability *c = &capabilities[i];
		const char *name = c->name[0] == '-' ? c->name + 1 : c->name;
		int has = (word & c->bit) != 0, want = c->word == NOWHERE ? 0 : leaf[c->word] >> c->shift & 1;
		char label[48];

		if ((c->needs == NEEDS_YMM && !ymm) || (c->needs == NEEDS_ZMM && !zmm) ||
			(c->needs == NEEDS_WHOLE_TSX && tsx_cut))
			want = 0;
		snprintf(label, sizeof label, "cpu-%s", name);
		check(label, has == want, has, want);
		if (c->name[0] != '-') {
			snprintf(label, sizeof label, "optional-%s", name);
			check(label, optional(name) == has, optional(name), has);
		}
	}
	check("optional-floatingpoint", optional("floatingpoint") == 1, optional("floatingpoint"), 1);
	check("optional-x86_64", optional("x86_64") == 1, optional("x86_64"), 1);
	errno = 0;
	int unknown = optional("nosuchfeature"), why = errno;
	check("optional-unknown", unknown == -1 && why == ENOENT, why, ENOENT);
	if (word & 0x01000000ULL) {
		int held = ymm_survives_signal();

		check("ymm-survives-signal", held, interrupted, 1);
	}
}
/* END_CPU_CAPABILITIES */

/* START_TASK_MEMORY */
static kern_return_t task_sizes(struct mach_task_basic_info *info)
{
	mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;

	memset(info, 0, sizeof *info);
	return task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)info, &count);
}

static void task_memory(void)
{
	struct mach_task_basic_info before, after;
	kern_return_t kr;
	char *block;

	kr = task_sizes(&before);
	check("task-info", kr == KERN_SUCCESS, kr, 0);
	block = mmap(NULL, MAPPED, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (block == MAP_FAILED) {
		check("task-memory-map", 0, errno, 0);
		return;
	}
	memset(block, 1, TOUCHED);
	kr = task_sizes(&after);
	check("resident-plausible", kr == KERN_SUCCESS && after.resident_size > 0 && after.resident_size < COMMPAGE_MEMORY &&
		after.virtual_size >= after.resident_size, after.resident_size, COMMPAGE_MEMORY);
	check("resident-follows-use", after.resident_size >= before.resident_size + TOUCHED / 2 &&
		after.resident_size < before.resident_size + TOUCHED + TOUCHED / 2, after.resident_size,
		before.resident_size + TOUCHED);
	munmap(block, MAPPED);
}
/* END_TASK_MEMORY */

/* START_REGIONS */
static char written_page[1] = { 1 };

static void regions(void)
{
	vm_region_submap_info_data_64_t full;
	vm_region_submap_short_info_data_64_t brief;
	vm_region_extended_info_data_t extended;
	mach_msg_type_number_t count;
	mach_vm_address_t address;
	mach_vm_size_t size = 0;
	mach_port_t object = MACH_PORT_NULL;
	natural_t depth = 0;
	int state = 0;
	kern_return_t kr;

	*(volatile char *)written_page = 2; // a private page of this process, not the file's any more
	address = (mach_vm_address_t)(uintptr_t)written_page;
	count = VM_REGION_SUBMAP_INFO_COUNT_64;
	memset(&full, 0xaa, sizeof full);
	kr = mach_vm_region_recurse(mach_task_self(), &address, &size, &depth, (vm_region_recurse_info_t)&full, &count);
	check("region-recurse-full", kr == KERN_SUCCESS && (full.protection & VM_PROT_WRITE) &&
		!(full.protection & ~VM_PROT_ALL) && full.is_submap == 0, full.protection, VM_PROT_READ | VM_PROT_WRITE);

	address = (mach_vm_address_t)(uintptr_t)written_page;
	count = VM_REGION_SUBMAP_SHORT_INFO_COUNT_64;
	memset(&brief, 0xaa, sizeof brief);
	depth = 0;
	kr = mach_vm_region_recurse(mach_task_self(), &address, &size, &depth, (vm_region_recurse_info_t)&brief, &count);
	check("region-recurse-short", kr == KERN_SUCCESS && (brief.protection & VM_PROT_WRITE) &&
		(brief.share_mode == SM_PRIVATE || brief.share_mode == SM_SHARED), brief.share_mode, SM_PRIVATE);

	address = (mach_vm_address_t)(uintptr_t)written_page;
	count = VM_REGION_EXTENDED_INFO_COUNT;
	kr = mach_vm_region(mach_task_self(), &address, &size, VM_REGION_EXTENDED_INFO, (vm_region_info_t)&extended, &count,
		&object);
	check("region-other-flavor", kr != KERN_SUCCESS, kr, KERN_INVALID_ARGUMENT);
	kr = mach_vm_purgable_control(mach_task_self(), (mach_vm_address_t)(uintptr_t)written_page, VM_PURGABLE_GET_STATE,
		&state);
	check("purgable-not-supported", kr != KERN_SUCCESS, kr, KERN_INVALID_ARGUMENT);
}
/* END_REGIONS */

/* START_UNSUPPORTED: each of these used to end the server */
static void refused(void)
{
	thread_identifier_info_data_t identity;
	thread_t self = mach_thread_self();
	mach_msg_type_number_t count;
	boolean_t get_default = FALSE;
	integer_t data[64];
	kern_return_t kr;

	count = 32;
	kr = thread_info(self, 1000, data, &count);
	check("thread-info-unknown", kr != KERN_SUCCESS, kr, KERN_INVALID_ARGUMENT);
	count = THREAD_PRECEDENCE_POLICY_COUNT;
	kr = thread_policy_get(self, THREAD_PRECEDENCE_POLICY, data, &count, &get_default);
	check("thread-policy-get", kr != KERN_SUCCESS, kr, KERN_NOT_SUPPORTED);
	count = HOST_LOAD_INFO_COUNT;
	kr = host_statistics(mach_host_self(), HOST_LOAD_INFO, data, &count);
	check("host-load-info", kr != KERN_SUCCESS, kr, KERN_INVALID_ARGUMENT);
	count = THREAD_IDENTIFIER_INFO_COUNT;
	kr = thread_info(self, THREAD_IDENTIFIER_INFO, (thread_info_t)&identity, &count);
	check("server-still-answers", kr == KERN_SUCCESS && identity.thread_id != 0, kr, 0);
}
/* END_UNSUPPORTED */

/* START_VM_COUNTERS */
static void vm_counters(void)
{
	vm_statistics64_data_t stat;
	mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
	uint64_t bytes;
	kern_return_t kr;

	memset(&stat, 0, sizeof stat);
	kr = host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&stat, &count);
	bytes = ((uint64_t)stat.free_count + stat.active_count + stat.inactive_count + stat.wire_count) * getpagesize();
	check("vm-statistics", kr == KERN_SUCCESS, kr, 0);
	check("vm-free-pages", stat.free_count > 0, stat.free_count, 1);
	check("vm-active-pages", stat.active_count > 0, stat.active_count, 1);
	check("vm-pages-fit-memory", bytes <= COMMPAGE_MEMORY, bytes, COMMPAGE_MEMORY);
}
/* END_VM_COUNTERS */

/* START_HOST_ERRNO: these calls go to the host, whose errno numbers are the guest's already */
static void host_errno(void)
{
	unsigned long long hertz = 0;
	size_t len = 0;
	char name[32];
	sem_t *sem;
	int r;

	snprintf(name, sizeof name, "/hostf-%d", getpid());
	sem = sem_open(name, O_CREAT | O_EXCL, 0600, 0);
	check("sem-open", sem != SEM_FAILED, errno, 0);
	if (sem != SEM_FAILED) {
		errno = 0;
		r = sem_trywait(sem);
		check("sem-trywait-eagain", r == -1 && errno == EAGAIN, errno, EAGAIN);
		sem_close(sem);
		sem_unlink(name);
	}
	r = sysctlbyname("hw.cpufrequency", NULL, &len, NULL, 0);
	check("cpufrequency-size", r == 0 && len == sizeof hertz, len, sizeof hertz);
	len = sizeof hertz;
	r = sysctlbyname("hw.cpufrequency", &hertz, &len, NULL, 0);
	check("cpufrequency-hz", r == 0 && hertz >= 100000000ULL && hertz <= 10000000000ULL, hertz, 100000000ULL);
}
/* END_HOST_ERRNO */

/* START_CPU_TIMES: the times of the task and of a thread are the host's, and grow with the work done. All in us. */
#define BUSY_US    200000ULL
#define GIVE_UP_US 20000000ULL
/* the two sides read their clocks at different moments, and a running thread is accounted for by time slices */
#define LAG_US     100000ULL

static uint64_t clock_us(clockid_t clock)
{
	return clock_gettime_nsec_np(clock) / 1000;
}

static uint64_t micros(time_value_t user, time_value_t system)
{
	return ((uint64_t)user.seconds + system.seconds) * 1000000 + user.microseconds + system.microseconds;
}

/* compute for `busy` of this thread's time; the wall clock bounds a thread clock that does not move */
static void burn_for(uint64_t busy)
{
	uint64_t start = clock_us(CLOCK_THREAD_CPUTIME_ID), wall = clock_us(CLOCK_UPTIME_RAW);
	volatile unsigned int sink = 0;

	while (clock_us(CLOCK_THREAD_CPUTIME_ID) - start < busy && clock_us(CLOCK_UPTIME_RAW) - wall < GIVE_UP_US) {
		for (unsigned int i = 0; i < 100000; i++)
			sink += i;
	}
}

static void burn(void)
{
	burn_for(BUSY_US);
}

static kern_return_t thread_times(pthread_t thread, thread_basic_info_data_t *info)
{
	mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;

	memset(info, 0, sizeof *info);
	return thread_info(pthread_mach_thread_np(thread), THREAD_BASIC_INFO, (thread_info_t)info, &count);
}

/* what TASK_THREAD_TIMES_INFO says of the live threads, and MACH_TASK_BASIC_INFO of those that have exited */
static int task_times(uint64_t *live, uint64_t *exited)
{
	struct task_thread_times_info threads;
	struct mach_task_basic_info basic;
	mach_msg_type_number_t count = TASK_THREAD_TIMES_INFO_COUNT;

	memset(&threads, 0, sizeof threads);
	if (task_info(mach_task_self(), TASK_THREAD_TIMES_INFO, (task_info_t)&threads, &count) != KERN_SUCCESS ||
		task_sizes(&basic) != KERN_SUCCESS)
		return 0;
	*live = micros(threads.user_time, threads.system_time);
	*exited = micros(basic.user_time, basic.system_time);
	return 1;
}

static uint64_t process_us(void)
{
	struct rusage usage;

	memset(&usage, 0, sizeof usage);
	getrusage(RUSAGE_SELF, &usage);
	return ((uint64_t)usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * 1000000 + usage.ru_utime.tv_usec +
		usage.ru_stime.tv_usec;
}

static int worked[2], leave[2];

static void *worker(void *unused)
{
	char byte = 0;

	burn();
	write(worked[1], &byte, 1);
	read(leave[0], &byte, 1);
	return unused;
}

/* The host divides a thread's time into user and system time by the ticks of its clock and keeps each part from going
 * back. A thread asked about before its first tick has all its time down as system time for good, and a sum of the two
 * parts says that time twice. So: ask about new threads, let them work, then hold what is said of each against its own
 * clock, and what is said of the task against what was said before while the threads leave one by one. */
#define SPLIT_THREADS 16
#define SPLIT_US      40000ULL
/* one runtime cut to a microsecond twice, and the host may correct its tick rate in between */
#define ROUND_US      2ULL

struct split {
	int done[2], go[2];
	uint64_t before, after;
};

static void *split_worker(void *argument)
{
	struct split *split = argument;
	char byte = 0;

	write(split->done[1], &byte, 1);
	read(split->go[0], &byte, 1);
	burn_for(SPLIT_US);
	split->before = clock_us(CLOCK_THREAD_CPUTIME_ID);
	write(split->done[1], &byte, 1);
	read(split->go[0], &byte, 1);
	split->after = clock_us(CLOCK_THREAD_CPUTIME_ID);
	return NULL;
}

/* the time of the live and the exited threads in one answer; 0 if there is none */
static uint64_t task_total(void)
{
	struct task_absolutetime_info times;
	mach_msg_type_number_t count = TASK_ABSOLUTETIME_INFO_COUNT;

	memset(&times, 0, sizeof times);
	if (task_info(mach_task_self(), TASK_ABSOLUTETIME_INFO, (task_info_t)&times, &count) != KERN_SUCCESS)
		return 0;
	return (times.total_user + times.total_system) / 1000;
}

static void cpu_split(void)
{
	static struct split workers[SPLIT_THREADS];
	pthread_t thread[SPLIT_THREADS];
	thread_basic_info_data_t info;
	uint64_t told[SPLIT_THREADS], total, next, over = 0, under = 0, lost = 0;
	char byte = 0;
	int i, answered = 1;

	for (i = 0; i < SPLIT_THREADS; i++) {
		if (pipe(workers[i].done) != 0 || pipe(workers[i].go) != 0 ||
			pthread_create(&thread[i], NULL, split_worker, &workers[i]) != 0) {
			check("split-create", 0, errno, 0);
			return;
		}
		read(workers[i].done[0], &byte, 1);
		usleep(2000);
		answered &= thread_times(thread[i], &info) == KERN_SUCCESS;
		write(workers[i].go[1], &byte, 1);
	}
	for (i = 0; i < SPLIT_THREADS; i++)
		read(workers[i].done[0], &byte, 1);
	/* every one of them is asleep, so what the host says of it is exact */
	usleep(100000);
	for (i = 0; i < SPLIT_THREADS; i++) {
		answered &= thread_times(thread[i], &info) == KERN_SUCCESS;
		told[i] = micros(info.user_time, info.system_time);
	}
	total = task_total();
	answered &= total != 0;
	for (i = 0; i < SPLIT_THREADS; i++) {
		write(workers[i].go[1], &byte, 1);
		pthread_join(thread[i], NULL);
		if (told[i] > workers[i].after && told[i] - workers[i].after > over)
			over = told[i] - workers[i].after;
		if (workers[i].before > told[i] && workers[i].before - told[i] > under)
			under = workers[i].before - told[i];
		next = task_total();
		if (total > next && total - next > lost)
			lost = total - next;
		total = next;
		close(workers[i].done[0]);
		close(workers[i].done[1]);
		close(workers[i].go[0]);
		close(workers[i].go[1]);
	}
	check("split-answered", answered, answered, 1);
	check("thread-time-within-clock", over <= ROUND_US, over, ROUND_US);
	check("thread-time-whole", under <= ROUND_US, under, ROUND_US);
	check("task-time-never-less", lost == 0, lost, 0);
}

/* What is told of user time and of system time never goes back, each by itself, whichever call tells it, while the
 * host's ticks catch this thread now in its own code and now in the kernel. */
#define PARTS_ROUNDS 300
#define PARTS_US     1000ULL

struct parts {
	uint64_t user, system;
};

/* how much less `now` says of a part than the most said so far, which then includes `now` */
static uint64_t went_back(struct parts *most, struct parts now)
{
	uint64_t back = 0;

	if (most->user > now.user)
		back = most->user - now.user;
	else
		most->user = now.user;
	if (most->system > now.system) {
		if (most->system - now.system > back)
			back = most->system - now.system;
	} else {
		most->system = now.system;
	}
	return back;
}

static void cpu_parts(void)
{
	struct parts process = { 0, 0 }, self = { 0, 0 }, now;
	struct task_absolutetime_info absolute;
	struct proc_taskinfo proc;
	thread_basic_info_data_t info;
	struct rusage usage;
	uint64_t back, process_back = 0, thread_back = 0;
	static char page[65536];
	mach_msg_type_number_t count;
	int round, i, zero = open("/dev/zero", O_RDONLY), answered = zero >= 0;

	for (round = 0; round < PARTS_ROUNDS && answered; round++) {
		burn_for(PARTS_US);
		for (i = 0; i < 64; i++)
			answered &= read(zero, page, sizeof page) == sizeof page;

		answered &= getrusage(RUSAGE_SELF, &usage) == 0;
		now.user = (uint64_t)usage.ru_utime.tv_sec * 1000000 + usage.ru_utime.tv_usec;
		now.system = (uint64_t)usage.ru_stime.tv_sec * 1000000 + usage.ru_stime.tv_usec;
		back = went_back(&process, now);
		process_back = back > process_back ? back : process_back;

		count = TASK_ABSOLUTETIME_INFO_COUNT;
		answered &= task_info(mach_task_self(), TASK_ABSOLUTETIME_INFO, (task_info_t)&absolute, &count) ==
			KERN_SUCCESS;
		now.user = absolute.total_user / 1000;
		now.system = absolute.total_system / 1000;
		back = went_back(&process, now);
		process_back = back > process_back ? back : process_back;

		answered &= proc_pidinfo(getpid(), PROC_PIDTASKINFO, 0, &proc, sizeof proc) == sizeof proc;
		now.user = proc.pti_total_user / 1000;
		now.system = proc.pti_total_system / 1000;
		back = went_back(&process, now);
		process_back = back > process_back ? back : process_back;

		answered &= thread_times(pthread_self(), &info) == KERN_SUCCESS;
		now.user = micros(info.user_time, (time_value_t){ 0, 0 });
		now.system = micros(info.system_time, (time_value_t){ 0, 0 });
		back = went_back(&self, now);
		thread_back = back > thread_back ? back : thread_back;
	}
	if (zero >= 0)
		close(zero);
	check("parts-answered", answered, answered, 1);
	check("process-part-never-less", process_back <= ROUND_US, process_back, ROUND_US);
	check("thread-part-never-less", thread_back <= ROUND_US, thread_back, ROUND_US);
}

static void cpu_times(void)
{
	thread_basic_info_data_t before, after, other;
	struct task_absolutetime_info absolute;
	mach_msg_type_number_t count;
	uint64_t mine, used, live = 0, exited = 0, live_after = 0, exited_after = 0, total, started, ended, wall;
	pthread_t thread;
	char byte = 0;
	kern_return_t kr;

	kr = thread_times(pthread_self(), &before);
	burn();
	mine = clock_us(CLOCK_THREAD_CPUTIME_ID);
	if (kr == KERN_SUCCESS)
		kr = thread_times(pthread_self(), &after);
	used = micros(after.user_time, after.system_time);
	check("thread-info-basic", kr == KERN_SUCCESS, kr, 0);
	check("thread-time-grows", used >= micros(before.user_time, before.system_time) + BUSY_US / 2, used,
		micros(before.user_time, before.system_time) + BUSY_US);
	check("thread-time-agrees", used + LAG_US >= mine && used <= clock_us(CLOCK_THREAD_CPUTIME_ID) + LAG_US / 5, used,
		mine);
	check("thread-state-self", after.run_state == TH_STATE_RUNNING, after.run_state, TH_STATE_RUNNING);
	check("thread-cpu-usage", after.cpu_usage >= 0 && after.cpu_usage <= TH_USAGE_SCALE, after.cpu_usage,
		TH_USAGE_SCALE);

	if (pipe(worked) != 0 || pipe(leave) != 0 || pthread_create(&thread, NULL, worker, NULL) != 0) {
		check("thread-create", 0, errno, 0);
		return;
	}
	read(worked[0], &byte, 1);
	usleep(100000);
	kr = thread_times(thread, &other);
	used = micros(other.user_time, other.system_time);
	check("other-thread-time", kr == KERN_SUCCESS && used >= BUSY_US / 2, used, BUSY_US);
	check("other-thread-waits", other.run_state == TH_STATE_WAITING, other.run_state, TH_STATE_WAITING);

	check("task-thread-times", task_times(&live, &exited) && live >= BUSY_US, live, 2 * BUSY_US);
	write(leave[1], &byte, 1);
	pthread_join(thread, NULL);
	/* the join returns a moment before the host thread is gone */
	wall = clock_us(CLOCK_UPTIME_RAW);
	do {
		usleep(10000);
		if (!task_times(&live_after, &exited_after))
			break;
	} while (exited_after < exited + BUSY_US / 2 && clock_us(CLOCK_UPTIME_RAW) - wall < GIVE_UP_US / 10);
	check("exited-thread-time", exited_after >= exited + BUSY_US / 2, exited_after, exited + BUSY_US);
	check("task-time-kept", live_after + exited_after >= live + exited, live_after + exited_after, live + exited);

	memset(&absolute, 0, sizeof absolute);
	count = TASK_ABSOLUTETIME_INFO_COUNT;
	started = process_us();
	kr = task_info(mach_task_self(), TASK_ABSOLUTETIME_INFO, (task_info_t)&absolute, &count);
	ended = process_us();
	total = (absolute.total_user + absolute.total_system) / 1000;
	check("task-absolute-time", kr == KERN_SUCCESS && total + LAG_US >= started && total <= ended + LAG_US / 5, total,
		started);
	check("task-absolute-threads", kr == KERN_SUCCESS && absolute.threads_user + absolute.threads_system > 0 &&
		(absolute.threads_user + absolute.threads_system) / 1000 + BUSY_US / 2 <= total,
		(absolute.threads_user + absolute.threads_system) / 1000, total - BUSY_US);

	cpu_split();
	cpu_parts();
}
/* END_CPU_TIMES */

/* START_TASK_SIZES_KNOWN: what is not known is not claimed */
static void sizes_known(void)
{
	struct mach_task_basic_info basic;
	task_vm_info_data_t vm;
	mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
	kern_return_t kr;

	kr = task_sizes(&basic);
	check("resident-max", kr == KERN_SUCCESS && basic.resident_size_max >= basic.resident_size &&
		basic.resident_size_max < COMMPAGE_MEMORY, basic.resident_size_max, basic.resident_size);
	kr = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &count);
	check("vm-info-revision", kr == KERN_SUCCESS && count == TASK_VM_INFO_REV0_COUNT, count, TASK_VM_INFO_REV0_COUNT);
}
/* END_TASK_SIZES_KNOWN */

/* START_PROCESSOR_LOAD */
static int processor_ticks(natural_t cpus, uint64_t ticks[CPU_STATE_MAX], uint64_t *each, unsigned int room)
{
	processor_cpu_load_info_t load;
	processor_info_array_t array;
	mach_msg_type_number_t words;
	natural_t seen;

	if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &seen, &array, &words) != KERN_SUCCESS)
		return 0;
	load = (processor_cpu_load_info_t)array;
	memset(ticks, 0, CPU_STATE_MAX * sizeof *ticks);
	for (natural_t cpu = 0; cpu < seen && cpu < room; cpu++) {
		each[cpu] = 0;
		for (int state = 0; state < CPU_STATE_MAX; state++) {
			ticks[state] += load[cpu].cpu_ticks[state];
			each[cpu] += load[cpu].cpu_ticks[state];
		}
	}
	vm_deallocate(mach_task_self(), (vm_address_t)array, words * sizeof(integer_t));
	return seen == cpus && words == seen * CPU_STATE_MAX;
}

static int host_ticks(uint64_t ticks[CPU_STATE_MAX])
{
	host_cpu_load_info_data_t load;
	mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;

	if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, (host_info_t)&load, &count) != KERN_SUCCESS)
		return 0;
	for (int state = 0; state < CPU_STATE_MAX; state++)
		ticks[state] = load.cpu_ticks[state];
	return 1;
}

static void processor_load(const host_basic_info_data_t *info)
{
	static uint64_t each[MOST_CPUS], later[MOST_CPUS];
	uint64_t first[CPU_STATE_MAX] = { 0 }, second[CPU_STATE_MAX] = { 0 }, whole[CPU_STATE_MAX] = { 0 },
		whole_later[CPU_STATE_MAX] = { 0 };
	processor_set_name_t set = MACH_PORT_NULL;
	processor_set_load_info_data_t pset;
	mach_msg_type_number_t count = PROCESSOR_SET_LOAD_INFO_COUNT;
	natural_t cpus = (natural_t)info->logical_cpu;
	uint64_t grown = 0, host_grown = 0;
	int ok, silent = 0, back = 0, host_back = 0;
	kern_return_t kr;

	ok = processor_ticks(cpus, first, each, MOST_CPUS) && host_ticks(whole);
	check("processor-ticks", ok, ok, 1);
	for (natural_t cpu = 0; cpu < cpus && cpu < MOST_CPUS; cpu++)
		silent += each[cpu] == 0;
	check("processor-ticks-nonzero", ok && silent == 0, silent, 0);
	burn();
	ok = processor_ticks(cpus, second, later, MOST_CPUS) && host_ticks(whole_later);
	for (int state = 0; state < CPU_STATE_MAX; state++) {
		grown += second[state] - first[state];
		host_grown += whole_later[state] - whole[state];
		back += second[state] < first[state];
		host_back += whole_later[state] < whole[state];
	}
	/* 100 ticks a second on each processor; the burning one alone has had 20 */
	check("processor-ticks-grow", ok && back == 0 && grown >= 10 && grown < (1ULL << 31), grown, 20 * cpus);
	check("host-ticks-grow", ok && host_back == 0 && host_grown >= 10 && host_grown < (1ULL << 31), host_grown,
		20 * cpus);

	kr = processor_set_default(mach_host_self(), &set);
	memset(&pset, 0, sizeof pset);
	if (kr == KERN_SUCCESS)
		kr = processor_set_statistics(set, PROCESSOR_SET_LOAD_INFO, (processor_set_info_t)&pset, &count);
	check("processor-set-load", kr == KERN_SUCCESS && pset.mach_factor > 0 && pset.task_count > 0 &&
		pset.thread_count >= pset.task_count, pset.mach_factor, 1);
}
/* END_PROCESSOR_LOAD */

/* START_RESIDENCY: the kernel counts the pages of a mapping that are in memory, private ones apart from shared */
static int top_info(const void *at, vm_region_top_info_data_t *top, mach_vm_size_t *size)
{
	mach_vm_address_t address = (mach_vm_address_t)(uintptr_t)at;
	mach_msg_type_number_t count = VM_REGION_TOP_INFO_COUNT;
	mach_port_t object = MACH_PORT_NULL;
	kern_return_t kr;

	memset(top, 0, sizeof *top);
	*size = 0;
	kr = mach_vm_region(mach_task_self(), &address, size, VM_REGION_TOP_INFO, (vm_region_info_t)top, &count, &object);
	return kr == KERN_SUCCESS && count == VM_REGION_TOP_INFO_COUNT && address <= (mach_vm_address_t)(uintptr_t)at;
}

static void residency(void)
{
	vm_region_top_info_data_t top;
	vm_region_submap_info_data_64_t full;
	mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
	mach_vm_address_t address;
	mach_vm_size_t size = 0;
	natural_t depth = 0;
	uint64_t pages = TOUCHED / getpagesize(), got;
	struct rusage usage;
	char *own, *both, byte = 0;
	int go[2], status = 0, ok;
	kern_return_t kr;
	pid_t child;

	own = mmap(NULL, MAPPED, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	both = mmap(NULL, MAPPED, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
	ok = own != MAP_FAILED && both != MAP_FAILED && pipe(go) == 0;
	check("residency-setup", ok, errno, 0);
	if (!ok)
		return;
	memset(own, 1, TOUCHED);
	memset(both, 1, TOUCHED);
	burn(); // the host samples the resident set on its clock ticks

	ok = top_info(own, &top, &size);
	check("region-top-info", ok, ok, 1);
	// the untouched half is in nobody's resident count, whatever neighbours the host has joined to the region
	got = top.private_pages_resident;
	check("region-top-private", ok && top.share_mode == SM_PRIVATE && got >= pages &&
		got <= size / getpagesize() - pages && top.shared_pages_resident == 0, got, pages);
	address = (mach_vm_address_t)(uintptr_t)own;
	memset(&full, 0, sizeof full);
	kr = mach_vm_region_recurse(mach_task_self(), &address, &size, &depth, (vm_region_recurse_info_t)&full, &count);
	check("region-recurse-resident", kr == KERN_SUCCESS && full.pages_resident >= pages &&
		full.pages_resident <= size / getpagesize() - pages && full.ref_count >= 1, full.pages_resident, pages);

	memset(&usage, 0, sizeof usage);
	ok = getrusage(RUSAGE_SELF, &usage) == 0;
	check("maxrss-bytes", ok && (uint64_t)usage.ru_maxrss >= TOUCHED && (uint64_t)usage.ru_maxrss < COMMPAGE_MEMORY,
		usage.ru_maxrss, TOUCHED);

	child = fork();
	if (child == 0) {
		close(go[1]);
		// fork need not map everything into the child: it is its own touching that the peak has to show
		for (size_t at = 0; at < TOUCHED; at += getpagesize())
			(void)*(volatile char *)(both + at);
		burn();
		read(go[0], &byte, 1);
		_exit(0);
	}
	ok = child > 0 && top_info(both, &top, &size);
	got = top.shared_pages_resident;
	check("region-top-shared", ok && top.share_mode == SM_SHARED && top.ref_count >= 2 && got >= pages &&
		got <= size / getpagesize() - pages && top.private_pages_resident == 0, got, pages);
	close(go[1]);
	close(go[0]);
	memset(&usage, 0, sizeof usage);
	ok = child > 0 && wait4(child, &status, 0, &usage) == child && WIFEXITED(status);
	check("wait-maxrss-bytes", ok && (uint64_t)usage.ru_maxrss >= TOUCHED &&
		(uint64_t)usage.ru_maxrss < COMMPAGE_MEMORY, usage.ru_maxrss, TOUCHED);
	munmap(own, MAPPED);
	munmap(both, MAPPED);
}
/* END_RESIDENCY */

/* START_NAMED_WORDS: asked by name, a count, a limit or a processor word is the true one or an error */
static int cpu_word(const char *leaf, void *value, size_t size)
{
	char name[64];
	size_t len = size;

	snprintf(name, sizeof name, "machdep.cpu.%s", leaf);
	return sysctlbyname(name, value, &len, NULL, 0) == 0 && len == size;
}

static void named_words(void)
{
	uint32_t regs[4], signature = 0;
	uint64_t word, want;
	unsigned int pages = 0;
	struct rlimit limit = { 0, 0 };
	int most = 0, known, r;
	size_t len = sizeof pages;

	// a host which does not count its anonymous pages has no such name; any other error, or zero, is no answer
	errno = 0;
	r = sysctlbyname("vm.page_pageable_internal_count", &pages, &len, NULL, 0);
	check("vm-internal-pages", r == 0 ? pages != 0 : errno == ENOENT, r ? errno : pages, r ? ENOENT : 1);
	len = sizeof pages;
	r = sysctlbyname("vm.page_purgeable_count", &pages, &len, NULL, 0);
	check("vm-purgeable-pages", r == 0 && len == sizeof pages, len, sizeof pages);
	len = 2; // no room for the count: that, and not a name nobody knows, is what has to be refused
	errno = 0;
	r = sysctlbyname("vm.page_purgeable_count", &pages, &len, NULL, 0);
	check("vm-purgeable-short", r != 0 && (errno == EINVAL || errno == ENOMEM), r ? errno : 0, EINVAL);

	known = getrlimit(RLIMIT_NPROC, &limit) == 0 && limit.rlim_max <= INT_MAX;
	len = sizeof most;
	r = sysctlbyname("kern.maxproc", &most, &len, NULL, 0);
	check("maxproc", known ? r == 0 && (rlim_t)most == limit.rlim_max : r != 0, most, limit.rlim_max);

	cpuid(1, regs);
	want = (uint64_t)regs[2] << 32 | regs[3];
	check("cpu-signature", cpu_word("signature", &signature, sizeof signature) && signature == regs[0], signature,
		regs[0]);
	word = 0;
	check("cpu-feature-bits", cpu_word("feature_bits", &word, sizeof word) && word == want, word, want);
	cpuid(0x80000001u, regs);
	want = (uint64_t)regs[2] << 32 | regs[3];
	word = 0;
	check("cpu-extfeature-bits", cpu_word("extfeature_bits", &word, sizeof word) && word == want, word, want);
	cpuid(7, regs);
	want = (uint64_t)regs[2] << 32 | regs[1];
	word = 0;
	check("cpu-leaf7-bits", cpu_word("leaf7_feature_bits", &word, sizeof word) && word == want, word, want);
}
/* END_NAMED_WORDS */

/* START_CPU_IDENTITY: the fields XNU takes apart or spells out from cpuid (osfmk/i386/cpuid.c) */
// XNU's feature_map in its own order, by bit of the leaf 1 word with ecx above edx
static const struct { unsigned char bit; char name[10]; } feature_names[] = {
	{ 0, "FPU" }, { 1, "VME" }, { 2, "DE" }, { 3, "PSE" }, { 4, "TSC" }, { 5, "MSR" }, { 6, "PAE" },
	{ 7, "MCE" }, { 8, "CX8" }, { 9, "APIC" }, { 11, "SEP" }, { 12, "MTRR" }, { 13, "PGE" }, { 14, "MCA" },
	{ 15, "CMOV" }, { 16, "PAT" }, { 17, "PSE36" }, { 18, "PSN" }, { 19, "CLFSH" }, { 21, "DS" },
	{ 22, "ACPI" }, { 23, "MMX" }, { 24, "FXSR" }, { 25, "SSE" }, { 26, "SSE2" }, { 27, "SS" }, { 28, "HTT" },
	{ 29, "TM" }, { 31, "PBE" }, { 32, "SSE3" }, { 33, "PCLMULQDQ" }, { 34, "DTES64" }, { 35, "MON" },
	{ 36, "DSCPL" }, { 37, "VMX" }, { 38, "SMX" }, { 39, "EST" }, { 40, "TM2" }, { 41, "SSSE3" },
	{ 42, "CID" }, { 44, "FMA" }, { 45, "CX16" }, { 46, "TPR" }, { 47, "PDCM" }, { 51, "SSE4.1" },
	{ 52, "SSE4.2" }, { 53, "x2APIC" }, { 54, "MOVBE" }, { 55, "POPCNT" }, { 57, "AES" }, { 63, "VMM" },
	{ 49, "PCID" }, { 58, "XSAVE" }, { 59, "OSXSAVE" }, { 43, "SEGLIM64" }, { 56, "TSCTMR" },
	{ 60, "AVX1.0" }, { 62, "RDRAND" }, { 61, "F16C" },
};

static void cpu_number(const char *leaf, unsigned int wanted)
{
	char label[32];
	int value = -1;
	int read = cpu_word(leaf, &value, sizeof value);

	snprintf(label, sizeof label, "cpu-%s", leaf);
	check(label, read && value == (int)wanted, value, wanted);
}

static void cpu_text(const char *leaf, const char *wanted)
{
	char name[64], value[512] = "";
	size_t len = sizeof value;
	int same;

	snprintf(name, sizeof name, "machdep.cpu.%s", leaf);
	// the length XNU reports counts the terminating NUL
	same = sysctlbyname(name, value, &len, NULL, 0) == 0 && len == strlen(wanted) + 1 && strcmp(value, wanted) == 0;
	snprintf(name, sizeof name, "cpu-%s", leaf);
	check(name, same, len, strlen(wanted) + 1);
	if (!same)
		printf("HOSTF %s text=\"%.500s\" wanted=\"%s\"\n", name, value, wanted);
}

static void cpu_identity(void)
{
	uint32_t regs[4], brand[13] = { 0 };
	char vendor[13] = "", features[512] = "";
	const char *start = (const char *)brand;
	unsigned int family, model, i;
	uint64_t bits;
	int cores = 0, value = 0, known;
	size_t len = sizeof cores;

	cpuid(0, regs);
	memcpy(vendor, &regs[1], 4);
	memcpy(vendor + 4, &regs[3], 4);
	memcpy(vendor + 8, &regs[2], 4);
	cpu_text("vendor", vendor);

	cpuid(1, regs);
	family = regs[0] >> 8 & 0xf;
	model = regs[0] >> 4 & 0xf;
	if (family == 0xf)
		family += regs[0] >> 20 & 0xff;
	// XNU looks at the composed family here
	if (family == 0x6 || family == 0xf)
		model += (regs[0] >> 16 & 0xf) << 4;
	cpu_number("family", family);
	cpu_number("model", model);
	cpu_number("stepping", regs[0] & 0xf);

	bits = (uint64_t)regs[2] << 32 | regs[3];
	for (i = 0; i < sizeof feature_names / sizeof feature_names[0]; i++) {
		if (!(bits >> feature_names[i].bit & 1))
			continue;
		if (features[0] != '\0')
			strcat(features, " ");
		strcat(features, feature_names[i].name);
	}
	cpu_text("features", features);

	for (i = 0; i < 3; i++)
		cpuid(0x80000002u + i, brand + 4 * i);
	while (*start == ' ')
		start++;
	cpu_text("brand_string", start);

	// one package: the cores of a package are all of them
	known = sysctlbyname("hw.physicalcpu", &cores, &len, NULL, 0) == 0 && cores > 0;
	check("cpu-core-count", known && cpu_word("core_count", &value, sizeof value) && value == cores, value, cores);
}
/* END_CPU_IDENTITY */

int main(void)
{
	host_basic_info_data_t info;
	mach_msg_type_number_t count = HOST_BASIC_INFO_COUNT;
	kern_return_t kr;

	memset(&info, 0, sizeof info);
	kr = host_info(mach_host_self(), HOST_BASIC_INFO, (host_info_t)&info, &count);
	check("host-info", kr == KERN_SUCCESS && count == HOST_BASIC_INFO_COUNT, kr, 0);
	memory(&info);
	processors(&info);
	capability_word();
	task_memory();
	regions();
	refused();
	vm_counters();
	host_errno();
	cpu_times();
	sizes_known();
	processor_load(&info);
	named_words();
	cpu_identity();
	residency();
	if (failed[0] != '\0') {
		printf("PROBE-FAIL host-facts:%s\n", failed);
		return 1;
	}
	printf("PROBE-OK host-facts: %d cases\n", cases);
	return 0;
}
