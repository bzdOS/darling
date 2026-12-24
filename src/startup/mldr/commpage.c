#include "commpage.h"
#include <sys/mman.h>
#include <stdio.h>
#include <errno.h>
#include <tgmath.h>
#include <string.h>
#include <stdlib.h>
#if defined(__i386__) || defined(__x86_64__)
#include <cpuid.h>
#endif
#include <unistd.h>
#ifdef DARLING_FREEBSD
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/elf_common.h>
#include "freebsd_syscall_trap.h"
#else
#include <sys/sysinfo.h>
#if defined(__aarch64__)
#include <sys/auxv.h>
#include <asm/hwcap.h>
#endif
#endif

// Include commpage definitions
#define PRIVATE
#if defined(__aarch64__)
#include <arm/cpu_capabilities.h>
#else
#include <i386/cpu_capabilities.h>
#endif

static const char* SIGNATURE32 = "commpage 32-bit";
static const char* SIGNATURE64 = "commpage 64-bit";

static uint64_t get_cpu_caps(void);

#define CGET(p) (commpage + ((p)-_COMM_PAGE_START_ADDRESS))

/* START_CPU_COUNT */
/* The commpage keeps processor counts in one byte: at least 1, and 255 stands for 255 or more. */
static uint8_t commpage_cpu_count(int name)
{
	long count = sysconf(name);

	return count < 1 ? 1 : count > UINT8_MAX ? UINT8_MAX : (uint8_t)count;
}
/* END_CPU_COUNT */

void commpage_setup(bool _64bit)
{
	uint8_t* commpage;
	uint64_t* cpu_caps64;
	uint32_t* cpu_caps;
	uint16_t* version;
	char* signature;
	uint64_t my_caps;
	uint8_t *ncpus, *nactivecpus;
	uint8_t *physcpus, *logcpus;
	uint8_t *user_page_shift, *kernel_page_shift;
#ifndef DARLING_FREEBSD
	struct sysinfo si;
#endif

#if defined(DARLING_FREEBSD) && defined(__aarch64__)
	/* 32-bit commpage address 0xFFFF4000 is in kernel VA space on FreeBSD ARM64 — force 64-bit only */
	_64bit = true;
#endif

	{
		void *addr = (void*)(_64bit ? _COMM_PAGE64_BASE_ADDRESS : _COMM_PAGE32_BASE_ADDRESS);
		size_t len = (size_t)(_64bit ? _COMM_PAGE64_AREA_LENGTH : _COMM_PAGE32_AREA_LENGTH);
#ifdef DARLING_FREEBSD
		/* On FreeBSD the commpage must land at the exact macOS-ABI address so
		 * dyld can access it via its hard-coded constant.  Use MAP_FIXED to
		 * guarantee placement; MAP_EXCL avoids clobbering existing mappings. */
		commpage = (uint8_t*) mmap(addr, len, PROT_READ|PROT_WRITE,
		    MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED, -1, 0);
#else
		commpage = (uint8_t*) mmap(addr, len, PROT_READ|PROT_WRITE,
		    MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
#endif
		if (commpage == MAP_FAILED)
		{
			fprintf(stderr, "Cannot mmap commpage at %p: %s\n", addr, strerror(errno));
			exit(1);
		}
#ifdef DARLING_FREEBSD
		if ((uintptr_t)commpage != (uintptr_t)addr)
		{
			fprintf(stderr, "Commpage mapped at wrong address: expected %p, got %p\n",
			    addr, (void*)commpage);
			exit(1);
		}
#endif
	}

	signature = (char*)CGET(_COMM_PAGE_SIGNATURE);
	version = (uint16_t*)CGET(_COMM_PAGE_VERSION);
	cpu_caps64 = (uint64_t*)CGET(_COMM_PAGE_CPU_CAPABILITIES64);
   	cpu_caps = (uint32_t*)CGET(_COMM_PAGE_CPU_CAPABILITIES);

	strcpy(signature, _64bit ? SIGNATURE64 : SIGNATURE32);
	*version = _COMM_PAGE_THIS_VERSION;

	ncpus = (uint8_t*)CGET(_COMM_PAGE_NCPUS);
	*ncpus = commpage_cpu_count(_SC_NPROCESSORS_CONF);

	nactivecpus = (uint8_t*)CGET(_COMM_PAGE_ACTIVE_CPUS);
	*nactivecpus = commpage_cpu_count(_SC_NPROCESSORS_ONLN);

	// Better imprecise information than no information
	physcpus = (uint8_t*)CGET(_COMM_PAGE_PHYSICAL_CPUS);
	logcpus = (uint8_t*)CGET(_COMM_PAGE_LOGICAL_CPUS);
	*physcpus = *logcpus = *ncpus;

	// I'm not sure if Linux has separate page sizes for kernel and user space.
	// Apple's code uses left shift logical (1 << user_page_shift) to get the page size value.
	// Since it's very unlikely that the page size won't be a power of 2, we can use __builtin_ctzl()
	// as a substitute for log2().
	user_page_shift = (uint8_t*)CGET(_64bit ? _COMM_PAGE_USER_PAGE_SHIFT_64 : _COMM_PAGE_USER_PAGE_SHIFT_32);
	kernel_page_shift = (uint8_t*)CGET(_COMM_PAGE_KERNEL_PAGE_SHIFT);
	*kernel_page_shift = *user_page_shift = (uint8_t)__builtin_ctzl(sysconf(_SC_PAGESIZE));

	/* _COMM_PAGE_NCPUS is the third byte of _COMM_PAGE_CPU_CAPABILITIES: the count is part of the word (kNumCPUs), and
	 * a word without it sets the byte back to 0. */
	my_caps = get_cpu_caps() | ((uint64_t)*ncpus << kNumCPUsShift);
	if (*ncpus == 1)
		my_caps |= kUP;

	*cpu_caps = (uint32_t) my_caps;
	*cpu_caps64 = my_caps;

#ifdef DARLING_FREEBSD
	{
		uint64_t physmem = 0;
		size_t physmem_size = sizeof(physmem);
		if (sysctlbyname("hw.physmem", &physmem, &physmem_size, NULL, 0) == 0) {
			uint64_t* memsize = (uint64_t*)CGET(_COMM_PAGE_MEMORY_SIZE);
			*memsize = physmem;
		}
	}
	/* START_COMMPAGE_BOOTTIME */
	/* mach_boottime_usec(): the guest's CLOCK_MONOTONIC is the wall clock less this. With nothing here its
	 * libc asks sysctl kern.boottime twice around every reading, system calls each time. */
	{
		struct timeval boottime;
		size_t boottime_size = sizeof(boottime);
		if (sysctlbyname("kern.boottime", &boottime, &boottime_size, NULL, 0) == 0) {
			uint64_t* usec = (uint64_t*)CGET(_COMM_PAGE_BOOTTIME_USEC);
			*usec = (uint64_t)boottime.tv_sec * 1000000 + boottime.tv_usec;
			mldr_boottime_usec_slot = usec;
		}
	}
	/* END_COMMPAGE_BOOTTIME */
#else
	if (sysinfo(&si) == 0)
	{
		uint64_t* memsize = (uint64_t*)CGET(_COMM_PAGE_MEMORY_SIZE);
		*memsize = si.totalram * si.mem_unit;
	}
#endif
}

uint64_t get_cpu_caps(void)
{
	uint64_t caps = 0;

#if defined(__aarch64__)
#ifdef DARLING_FREEBSD
	unsigned long hwcap = 0;
	elf_aux_info(AT_HWCAP, &hwcap, sizeof(hwcap));
#else
	unsigned long hwcap = getauxval(AT_HWCAP);
#endif

	// NEON/Advanced SIMD is always present on ARM64
	caps |= kHasNeon;
	caps |= kHasVfp;
	caps |= kHasFMA;

#ifndef DARLING_FREEBSD
	if (hwcap & HWCAP_FP)
		caps |= kHasVfp;
	if (hwcap & HWCAP_FPHP)
		caps |= kHasNeonFP16;
	if (hwcap & HWCAP_ASIMDHP)
		caps |= kHasNeonHPFP;
	if (hwcap & HWCAP_ATOMICS)
		caps |= kHasARMv81Atomics;
	if (hwcap & HWCAP_CRC32)
		caps |= kHasARMv8Crc32;
	if (hwcap & HWCAP_AES)
		caps |= kHasARMv8Crypto;
	if (hwcap & HWCAP_SHA2)
		caps |= kHasARMv8Crypto;
#ifdef HWCAP_SHA512
	if (hwcap & HWCAP_SHA512)
		caps |= kHasARMv82SHA512;
#endif
#ifdef HWCAP_SHA3
	if (hwcap & HWCAP_SHA3)
		caps |= kHasARMv82SHA3;
#endif
	if (hwcap & HWCAP_EVTSTRM)
		caps |= kHasEvent;
#endif /* DARLING_FREEBSD */

#else /* x86 */
	/* START_X86_CPU_CAPABILITIES */
	/* The bits XNU puts in the word (osfmk/i386/commpage/commpage.c); guest libraries pick their code by them. */
	{
		union cpu_flags2 leaf1_edx;
		union cpu_flags3 leaf1_ecx;
		union cpu_flags4 leaf7_ebx;
		union cpu_flags5 leaf7_ecx;
		unsigned int eax, ebx = 0, leaf7_edx = 0;
		uint64_t xcr0 = 0;
		bool avx, avx512;

		leaf1_edx.reg = leaf1_ecx.reg = leaf7_ebx.reg = leaf7_ecx.reg = 0;
		__get_cpuid(1, &eax, &ebx, &leaf1_ecx.reg, &leaf1_edx.reg);
		/* leaf 7 is indexed by ECX: ask for subleaf 0, and only if the processor has the leaf */
		__get_cpuid_count(7, 0, &eax, &leaf7_ebx.reg, &leaf7_ecx.reg, &leaf7_edx);

		/* The wide registers are usable only while the host kernel saves them; XCR0 says which it does. */
		if (leaf1_ecx.osxsave)
		{
			uint32_t low, high;

			__asm__ volatile ("xgetbv" : "=a" (low), "=d" (high) : "c" (0));
			xcr0 = (uint64_t) high << 32 | low;
		}
		avx = leaf1_ecx.avx && (xcr0 & 0x06) == 0x06;	/* XMM and YMM state */
		avx512 = avx && (xcr0 & 0xe0) == 0xe0;		/* opmask and ZMM state */

		if (leaf1_edx.mmx)
			caps |= kHasMMX;
		if (leaf1_edx.sse)
			caps |= kHasSSE;
		if (leaf1_edx.sse2)
			caps |= kHasSSE2;
		if (leaf1_ecx.sse3)
			caps |= kHasSSE3;
		if (leaf1_ecx.ssse3)
			caps |= kHasSupplementalSSE3;
		if (leaf1_ecx.sse41)
			caps |= kHasSSE4_1;
		if (leaf1_ecx.sse42)
			caps |= kHasSSE4_2;
		if (leaf1_ecx.aes)
			caps |= kHasAES;
		if (leaf1_ecx.rdrnd)
			caps |= kHasRDRAND;
		if (avx)
		{
			caps |= kHasAVX1_0;
			if (leaf1_ecx.fma)
				caps |= kHasFMA;
			if (leaf1_ecx.f16c)
				caps |= kHasF16C;
			if (leaf7_ebx.avx2)
				caps |= kHasAVX2_0;
		}

		if (leaf7_ebx.erms)
			caps |= kHasENFSTRG;
		if (leaf7_ebx.bmi1)
			caps |= kHasBMI1;
		if (leaf7_ebx.bmi2)
			caps |= kHasBMI2;
		if (leaf7_ebx.rdseed)
			caps |= kHasRDSEED;
		if (leaf7_ebx.adx)
			caps |= kHasADX;
		/* XNU does not offer TSX where TSX_FORCE_ABORT (leaf 7 EDX bit 13) is in force, nor MPX or SGX at all */
		if (!(leaf7_edx & (1u << 13)))
		{
			if (leaf7_ebx.rtm)
				caps |= kHasRTM;
			if (leaf7_ebx.hle)
				caps |= kHasHLE;
		}
		if (avx512)
		{
			if (leaf7_ebx.avx512f)
				caps |= kHasAVX512F;
			if (leaf7_ebx.avx512cd)
				caps |= kHasAVX512CD;
			if (leaf7_ebx.avx512dq)
				caps |= kHasAVX512DQ;
			if (leaf7_ebx.avx512bw)
				caps |= kHasAVX512BW;
			if (leaf7_ebx.avx512vl)
				caps |= kHasAVX512VL;
			if (leaf7_ebx.avx512ifma)
				caps |= kHasAVX512IFMA;
			if (leaf7_ecx.avx512vbmi)
				caps |= kHasAVX512VBMI;
			if (leaf7_ecx.vaes)
				caps |= kHasVAES;
			if (leaf7_ecx.vpclmulqdq)
				caps |= kHasVPCLMULQDQ;
			if (leaf7_ecx.avx512vnni)
				caps |= kHasAVX512VNNI;
			if (leaf7_ecx.avx512bitalg)
				caps |= kHasAVX512BITALG;
			if (leaf7_ecx.avx512vpopcntdq)
				caps |= kHasAVX512VPOPCNTDQ;
		}

		switch (((ebx >> 8) & 0xff) * 8)	/* the CLFLUSH line */
		{
			case 128:
				caps |= kCache128;
				break;
			case 64:
				caps |= kCache64;
				break;
			case 32:
				caps |= kCache32;
				break;
		}
		caps |= kFastThreadLocalStorage;	/* the guest reaches its TSD through %gs */

#if defined(__x86_64__)
		caps |= k64Bit;
#else
		{
			unsigned int ext_eax, ext_ebx, ext_ecx, ext_edx;

			if (__get_cpuid(0x80000001, &ext_eax, &ext_ebx, &ext_ecx, &ext_edx) && (ext_edx & (1u << 29)))
				caps |= k64Bit;
		}
#endif
	}
	/* END_X86_CPU_CAPABILITIES */
#endif /* __aarch64__ */

	return caps;
}

unsigned long commpage_address(bool _64bit)
{
	return _64bit ? _COMM_PAGE64_BASE_ADDRESS : _COMM_PAGE32_BASE_ADDRESS;
}

