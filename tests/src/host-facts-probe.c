/* host-facts-probe.c - the guest is told the memory size and the processor count of the machine it runs on.
 * START_AI_HEADER
 * MODULE: tests/src/host-facts-probe.c
 * PURPOSE: hw.memsize was 0 and hw.ncpu was 200112. A browser divides by the first and sizes its thread pools by the
 *   second.
 * INTERFACE: sh build-freebsd/guest-probe.sh host-facts-probe 60
 *   PROBE-OK host-facts: <N> cases
 *   PROBE-FAIL host-facts: <case> ... (every case has its own HOSTF line above)
 * CONTRACT: the commpage is filled by the loader and host_info() by the server, each from the host on its own, so the
 *   two agree only if both are right. The commpage counts are one byte, and 255 stands for 255 or more.
 * END_AI_HEADER */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/sysctl.h>
#include <mach/mach.h>

#define COMMPAGE            0x00007fffffe00000ULL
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
	if (failed[0] != '\0') {
		printf("PROBE-FAIL host-facts:%s\n", failed);
		return 1;
	}
	printf("PROBE-OK host-facts: %d cases\n", cases);
	return 0;
}
