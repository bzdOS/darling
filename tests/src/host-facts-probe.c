/* host-facts-probe.c - the guest is told the memory size and the processor count of the machine it runs on.
 * START_AI_HEADER
 * MODULE: tests/src/host-facts-probe.c
 * PURPOSE: hw.memsize was 0 and hw.ncpu was 200112. A browser divides by the first and sizes its thread pools by the
 *   second. Libraries choose their code by the processor capability word, so it must say what cpuid says, and
 *   hw.optional.* must say what the word says.
 * INTERFACE: sh build-freebsd/guest-probe.sh host-facts-probe 60
 *   PROBE-OK host-facts: <N> cases
 *   PROBE-FAIL host-facts: <case> ... (every case has its own HOSTF line above)
 * CONTRACT: the commpage is filled by the loader and host_info() by the server, each from the host on its own, so the
 *   two agree only if both are right. The commpage counts are one byte, and 255 stands for 255 or more.
 * END_AI_HEADER */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/sysctl.h>
#include <mach/mach.h>

#define COMMPAGE            0x00007fffffe00000ULL
#define COMMPAGE_CAPS64     (*(volatile uint64_t *)(COMMPAGE + 0x010))
#define COMMPAGE_CAPS       (*(volatile uint32_t *)(COMMPAGE + 0x020))
#define COMMPAGE_NCPUS      (*(volatile uint8_t *)(COMMPAGE + 0x022))
#define COMMPAGE_ACTIVE     (*(volatile uint8_t *)(COMMPAGE + 0x034))
#define COMMPAGE_MEMORY     (*(volatile uint64_t *)(COMMPAGE + 0x038))
#define MEMORY_SIZE_CAP     0x80000000ULL
#define MOST_CPUS           4096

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
	if (failed[0] != '\0') {
		printf("PROBE-FAIL host-facts:%s\n", failed);
		return 1;
	}
	printf("PROBE-OK host-facts: %d cases\n", cases);
	return 0;
}
