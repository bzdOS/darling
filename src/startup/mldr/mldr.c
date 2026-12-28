/*
This file is part of Darling.

Copyright (C) 2017 Lubos Dolezel

Darling is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Darling is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Darling.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <mach-o/loader.h>
#include <mach-o/fat.h>
#ifdef DARLING_FREEBSD
/* cctools-port loader.h doesn't include mach/machine.h; add CPU_TYPE_* and VM_PROT_* */
#include <mach/machine.h>
#include <mach/vm_prot.h>
#endif
#include <dlfcn.h>
#ifdef DARLING_FREEBSD
#include <sys/endian.h>
#include <sys/sysctl.h>
/* FreeBSD uses bswap32(); provide Linux-compat alias used by SWAP32 macro */
#define __bswap_32 bswap32
#else
#include <endian.h>
#endif
#include "commpage.h"
#include "loader.h"
#include <sys/resource.h>
#ifndef DARLING_FREEBSD
#include <sys/prctl.h>
#endif
#include <sys/socket.h>
#include <sys/un.h>
#include <darlingserver/rpc.h>
#ifndef DARLING_FREEBSD
#include <sys/ptrace.h>
#endif
#include <pthread.h>
#include <sys/utsname.h>
#include "../../include/darling/env_switch.h"
#include "../../include/darling/rpc_socket_dir.h"
#ifdef DARLING_FREEBSD
#include "freebsd_syscall_trap.h"
#include <signal.h>
#include "sigaction_translate.h"
#include "trap_log.h"
#endif

#ifndef PAGE_SIZE
#	define PAGE_SIZE	4096
#endif
#define PAGE_ALIGN(x) (x & ~(PAGE_SIZE-1))

static const char* dyld_path = INSTALL_PREFIX "/libexec/usr/lib/dyld";

struct sockaddr_un __dserver_socket_address_data = {
	.sun_family = AF_UNIX,
	.sun_path = "\0",
};

int __dserver_main_thread_socket_fd = -1;
int __dserver_process_lifetime_pipe_fd = -1;

// The idea of mldr is to load dyld_path into memory and set up the stack
// as described in dyldStartup.S.
// After that, we pass control over to dyld.
//
// Additionally, mldr providers access to native platforms libdl.so APIs (ELF loader).

#if defined(__x86_64__) || defined(__aarch64__)
static void load64(int fd, const char* path, bool expect_dylinker, struct load_results* lr);
#endif
#ifdef __x86_64__
static void reexec32(char** argv);
#endif
static void load32(int fd, const char* path, bool expect_dylinker, struct load_results* lr);
static void load_fat(int fd, const char* path, cpu_type_t cpu, bool expect_dylinker, char** argv, struct load_results* lr);
static void load(const char* path, cpu_type_t cpu, bool expect_dylinker, char** argv, struct load_results* lr);
static int native_prot(int prot);
static void setup_space(struct load_results* lr, bool is_64_bit);
static void process_special_env(struct load_results* lr);
static void start_thread(struct load_results* lr);
static bool is_kernel_at_least(int major, int minor);
static void* compatible_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
#if defined(__x86_64__) || defined(__aarch64__)
static void setup_stack64(const char* filepath, struct load_results* lr);
#endif
static void setup_stack32(const char* filepath, struct load_results* lr);

// this is called when argv[0] specifies an interpreter and we need to "unexpand" it (i.e. convert it from a Linux path to a vchrooted path)
static void vchroot_unexpand_interpreter(struct load_results* lr);

// UUID of the main executable
uint8_t exe_uuid[16];

// globally visible for debugging/core-dumping purposes
// however, this should not be relied on; a pointer to this should passed around to whoever needs the load_results structure
__attribute__((used))
struct load_results mldr_load_results = {0};

static uint32_t stack_size = 0;

// the signals the image before this one ignored, bit n-1 for Linux signal n
static uint32_t inherited_sigign = 0;

void* __mldr_main_stack_top = NULL;

static int kernel_major = -1;
static int kernel_minor = -1;

int main(int argc, char** argv, char** envp)
{
	void** sp;
	int pushCount = 0;
	char *filename, *p = NULL;

	mldr_load_results.kernfd = -1;
	mldr_load_results.argc = argc;
	mldr_load_results.argv = argv;

	while (envp[mldr_load_results.envc] != NULL) {
		++mldr_load_results.envc;
	}
	mldr_load_results.envp = envp;

	// sys_execve() passes the original file path appended to the mldr path in argv[0].
	if (argc > 0)
		p = strchr(argv[0], '!');

	if (argc <= 1)
	{
		if (p == NULL) {
			fprintf(stderr, "mldr is part of Darling. It is not to be executed directly.\n");
			return 1;
		}
		else
		{
			fprintf(stderr, "mldr: warning: Executing with no argv[0]. Continuing anyway, but this is probably a bug.\n");
		}
	}

	if (p != NULL)
	{
		filename = (char*) __builtin_alloca(strlen(argv[0])+1);
		strcpy(filename, p + 1);
	}
	else
	{
		filename = (char*) __builtin_alloca(strlen(argv[1])+1);
		strcpy(filename, argv[1]);
	}

	// allow any process to ptrace us
	// the only process we really care about being able to do this is the server,
	// but we can't just use the server's PID, since it lies outside our PID namespace.
#ifndef DARLING_FREEBSD
	ptrace(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);
#endif

	process_special_env(&mldr_load_results);

#ifdef __i386__
	load(filename, CPU_TYPE_X86, false, argv, &mldr_load_results); // accept i386 only
#else
	load(filename, 0, false, argv, &mldr_load_results);
#endif

	// this was previously necessary when we were loading the binary from the LKM
	// (presumably because the break was detected incorrectly)
	// but this shouldn't be necessary for loading Mach-O's from userspace (the heap space should already be set up properly).
	// see https://github.com/darlinghq/darling/issues/469 for the issue this originally fixed in the LKM
#if 0
	if (prctl(PR_SET_MM, PR_SET_MM_BRK, PAGE_ALIGN(mldr_load_results.vm_addr_max), 0, 0) < 0) {
		fprintf(stderr, "Failed to set BRK value\n");
		return 1;
	}

	if (prctl(PR_SET_MM, PR_SET_MM_START_BRK, PAGE_ALIGN(mldr_load_results.vm_addr_max), 0, 0) < 0) {
		fprintf(stderr, "Failed to set BRK start\n");
		return 1;
	}
#endif

	// adjust argv (remove mldr's argv[0])
#ifdef DARLING_FREEBSD
	/* START_MLDR_GUEST_ARGV */
	// The host kernel keeps a short argument list from exec and reads a longer one from this memory. It stays as exec
	// gave it, mldr with the path of the executable in front of the guest's arguments, so that either tells the path.
	// The guest gets a list of its own.
	mldr_load_results.argc = argc - 1;
	mldr_load_results.argv = malloc(argc * sizeof(*argv));
	if (mldr_load_results.argv == NULL)
	{
		fprintf(stderr, "mldr: no memory for the arguments\n");
		return 1;
	}
	memcpy(mldr_load_results.argv, argv + 1, argc * sizeof(*argv));
	/* END_MLDR_GUEST_ARGV */
#else
	size_t arg_strings_total_size_after = 0;
	char* orig_argv0 = NULL;
	size_t orig_argv0_len = 0;
	const char* orig_argv1 = NULL;

	// NOTE: this code assumes that the current argv array points to contiguous strings.
	//       this is not necessarily true, although AFAIK this is always true on Linux.
	// also note: we do it this way (moving the string contents in addition to the pointers)
	//            so that Linux sees our modified argv array without having to use PR_SET_MM_ARG_START
	//            and PR_SET_MM_ARG_END (since those require CAP_SYS_RESOURCE)

	--mldr_load_results.argc;

	orig_argv0 = mldr_load_results.argv[0];
	orig_argv0_len = strlen(orig_argv0) + 1;
	orig_argv1 = mldr_load_results.argv[1];

	for (size_t i = 0; i < mldr_load_results.argc; ++i) {
		mldr_load_results.argv[i] = orig_argv0 + arg_strings_total_size_after;
		arg_strings_total_size_after += strlen(mldr_load_results.argv[i + 1]) + 1;
	}
	mldr_load_results.argv[mldr_load_results.argc] = NULL;

	// argv[0] is NULL by now if there was nothing after mldr's own
	if (arg_strings_total_size_after > 0)
		memmove(orig_argv0, orig_argv1, arg_strings_total_size_after);
	memset(orig_argv0 + arg_strings_total_size_after, 0, orig_argv0_len);
#endif // DARLING_FREEBSD

	if (p == NULL) {
		vchroot_unexpand_interpreter(&mldr_load_results);
	}

	// adjust envp (remove special mldr variables)
	// NOTE: same as for argv; here we assume the envp strings are contiguous
	for (size_t i = 0; i < mldr_load_results.envc; ++i) {
		if (!mldr_load_results.envp[i]) {
			mldr_load_results.envc = i;
			break;
		}

		size_t len = strlen(mldr_load_results.envp[i]) + 1;

		#define ENV_VAR_MATCHES(_name) \
			(len > sizeof(_name) - 1 && strncmp(mldr_load_results.envp[i], _name, sizeof(_name) - 1) == 0)

		// Don't pass these special env vars down to userland
		if (
			ENV_VAR_MATCHES("__mldr_bprefs=")   ||
			ENV_VAR_MATCHES("__mldr_sockpath=") ||
			ENV_VAR_MATCHES("__mldr_lifetime_pipe=") ||
			ENV_VAR_MATCHES("__mldr_sigign=") ||
			/* START_MLDR_STUB_SWITCH */
			// the stubs only ask whether STUB_VERBOSE is there, so a value that means off must not reach them
			(ENV_VAR_MATCHES("STUB_VERBOSE=") &&
				!darling_env_value_on(mldr_load_results.envp[i] + sizeof("STUB_VERBOSE=") - 1))
			/* END_MLDR_STUB_SWITCH */
		) {
			size_t len_after = 0;
			char* removed = mldr_load_results.envp[i];
			const char* orig_envp_i_plus_one = mldr_load_results.envp[i + 1];

			--mldr_load_results.envc;

			for (size_t j = i; j < mldr_load_results.envc; ++j) {
				mldr_load_results.envp[j] = removed + len_after;
				len_after += strlen(mldr_load_results.envp[j + 1]) + 1;
			}
			mldr_load_results.envp[mldr_load_results.envc] = NULL;

			// envp[i] is NULL by now if this was the last variable
			if (len_after > 0)
				memmove(removed, orig_envp_i_plus_one, len_after);
			memset(removed + len_after, 0, len);

			// we have to check this index again because it now points to a different string
			--i;
			continue;
		}
		// If we were passed __mldr_DYLD_ROOT_PATH, it is a special case of DYLD_ROOT_PATH needing to be set,
		// so we remove the prefix, so dyld reads it as DYLD_ROOT_PATH
		else if (ENV_VAR_MATCHES("__mldr_DYLD_ROOT_PATH=")) {
			const char* env_p = mldr_load_results.envp[i];
			env_p += (sizeof("__mldr_") - 1);
			size_t len_remaining = strlen(env_p) + 1;
			memmove(mldr_load_results.envp[i], env_p, len_remaining);
		}
	}

	// one line for each image that starts: the checks of a run count the processes of the guest by it
	fprintf(stderr, "mldr: guest image pid=%ld\n", (long)getpid());

	if (mldr_load_results._32on64)
		setup_stack32(filename, &mldr_load_results);
	else
#if defined(__x86_64__) || defined(__aarch64__)
		setup_stack64(filename, &mldr_load_results);
#else
		abort();
#endif

	int status = dserver_rpc_set_dyld_info(mldr_load_results.dyld_all_image_location, mldr_load_results.dyld_all_image_size);
	if (status < 0) {
		fprintf(stderr, "Failed to tell darlingserver about our dyld info\n");
		exit(1);
	}

#ifndef DARLING_FREEBSD
	// Not on FreeBSD: the server reads the path out of this process, which takes a stopped one there (PT_IO), so the
	// server has no path to give. The guest takes it from the arguments of this loader instead, for any process
	// (darling_proc_exec_path), so no second record of it is kept here.
	if (dserver_rpc_set_executable_path(filename, strlen(filename)) < 0) {
		fprintf(stderr, "Failed to tell darlingserver about our executable path\n");
		exit(1);
	}
#endif // !DARLING_FREEBSD

	__mldr_main_stack_top = (void*)mldr_load_results.stack_top;

#ifdef DARLING_FREEBSD
	/* Install macOS BSD syscall interception via SIGSYS before handing
	 * control to the Mach-O binary.  Without this, every macOS `syscall`
	 * instruction (eax = 0x2000000 | nr) causes an unhandled SIGSYS
	 * because FreeBSD does not know those syscall numbers. */
	setup_macos_syscall_trap();
	mldr_sigaction_inherit_ignored(inherited_sigign);
#if defined(__x86_64__)
	/* dyld is mapped by loader.c, not by a guest mmap syscall, so the mmap
	 * trap's mldr_note_mapping() never sees it. Register it explicitly so
	 * MLDR_TRAP_AT/MLDR_TRAP_RESUME_AT can arm sites in dyld and stack
	 * addresses inside dyld resolve to "dyld+0x..." in trap reports. */
	if (mldr_load_results.dyld_mh != 0 && mldr_load_results.dyld_fd >= 0) {
		mldr_register_image_mapping((void *)mldr_load_results.dyld_mh,
		                            mldr_load_results.dyld_mapped_size,
		                            mldr_load_results.dyld_fd, true,
		                            "dyld");
	}
#endif
#endif

#ifdef DARLING_FREEBSD
	{
		unsigned long st = mldr_load_results.stack_top;
		/* dyld_mh is printed next to mh for one reason: a fault inside dyld
		 * cannot be located without it. mldr boots the guest THROUGH dyld,
		 * so the boot entry point is dyld's __dyld_start, not the guest's
		 * entry -- a faulting rip in dyld is offset from THAT, and without
		 * dyld's load address the only way to place it is to subtract a
		 * constant observed in one run and hope the next one matches.
		 * build-freebsd/decode-crash.py already reads a "DEBUG dyld mh="
		 * line to build a pseudo-segment for dyld, and on FreeBSD there
		 * was no such line to read. */
		fprintf(stderr,
		    "[darling-mldr] DEBUG dyld mh=0x%lx\n"
		    "[darling-mldr] DEBUG pre-start: mh=0x%lx entry=0x%lx stack_top=0x%lx stack_size=0x%lx\n",
		    (unsigned long)mldr_load_results.dyld_mh,
		    (unsigned long)mldr_load_results.mh,
		    (unsigned long)mldr_load_results.entry_point,
		    st,
		    (unsigned long)mldr_load_results.stack_size_mapped);
		/* START_STACK_DUMP_SWITCH */
		/* With DARLING_TRAP_LOG, dump first 32 slots of the stack to
		 * verify applep pointers. The two lines above stay on: the crash
		 * decoder reads them. */
		if (mldr_trap_log_enabled) {
		    unsigned long *sp = (unsigned long *)st;
		    fprintf(stderr, "[darling-mldr] DEBUG stack slots:\n");
		    for (int _i = 0; _i < 32; _i++) {
		        const char *label = "";
		        if (_i == 0) label = " (mh)";
		        else if (_i == 1) label = " (argc)";
		        fprintf(stderr, "  [%2d] 0x%016lx%s\n", _i, sp[_i], label);
		    }
		}
		/* END_STACK_DUMP_SWITCH */
	}
#endif

	start_thread(&mldr_load_results);

	__builtin_unreachable();
}

void load(const char* path, cpu_type_t forced_arch, bool expect_dylinker, char** argv, struct load_results* lr)
{
	int fd;
	uint32_t magic;

	fd = open(path, O_RDONLY);
	if (fd == -1)
	{
		fprintf(stderr, "Cannot open %s: %s\n", path, strerror(errno));
		exit(1);
	}

	// We need to read argv[1] and detect whether it's a 32 or 64-bit application.
	// Then load the appropriate version of dyld from the fat file.
	// In case the to-be-executed executable contains both, we prefer the 64-bit version,
	// unless a special property has been passed to sys_posix_spawn() to force the 32-bit
	// version. See posix_spawnattr_setbinpref_np().

	if (read(fd, &magic, sizeof(magic)) != sizeof(magic))
	{
		fprintf(stderr, "Cannot read the file header of %s.\n", path);
		exit(1);
	}

	if (magic == MH_MAGIC_64 || magic == MH_CIGAM_64)
	{
#if defined(__x86_64__) || defined(__aarch64__)
		lseek(fd, 0, SEEK_SET);
		load64(fd, path, expect_dylinker, lr);
#else
		abort();
#endif
	}
	else if (magic == MH_MAGIC || magic == MH_CIGAM)
	{
#if !__x86_64__
		lseek(fd, 0, SEEK_SET);
		load32(fd, path, expect_dylinker, lr);
#else
		// Re-run self as mldr32
		reexec32(argv);
#endif
	}
	else if (magic == FAT_MAGIC || magic == FAT_CIGAM)
	{
		lseek(fd, 0, SEEK_SET);
		load_fat(fd, path, forced_arch, expect_dylinker, argv, lr);
	}
	else
	{
		fprintf(stderr, "Unknown file format: %s.\n", path);
		exit(1);
	}

	close(fd);
}

static void load_fat(int fd, const char* path, cpu_type_t forced_arch, bool expect_dylinker, char** argv, struct load_results* lr) {
	struct fat_header fhdr;
	struct fat_arch best_arch = {0};
	int bpref_index = -1;

	best_arch.cputype = CPU_TYPE_ANY;

	if (read(fd, &fhdr, sizeof(fhdr)) != sizeof(fhdr))
	{
		fprintf(stderr, "Cannot read fat file header.\n");
		exit(1);
	}

	const bool swap = fhdr.magic == FAT_CIGAM;

#define SWAP32(x) x = __bswap_32(x)

	if (swap)
		SWAP32(fhdr.nfat_arch);

	uint32_t i;
	for (i = 0; i < fhdr.nfat_arch; i++)
	{
		struct fat_arch arch;

		if (read(fd, &arch, sizeof(arch)) != sizeof(arch))
		{
			fprintf(stderr, "Cannot read fat_arch header.\n");
			exit(1);
		}

		if (swap)
		{
			SWAP32(arch.cputype);
			SWAP32(arch.cpusubtype);
			SWAP32(arch.offset);
			SWAP32(arch.size);
			SWAP32(arch.align);
		}

		if (!forced_arch)
		{
			int j;
			for (j = 0; j < 4; j++)
			{
				if (lr->bprefs[j] && arch.cputype == lr->bprefs[j])
				{
					if (bpref_index == -1 || bpref_index > j)
					{
						best_arch = arch;
						bpref_index = j;
						break;
					}
				}
			}

			if (bpref_index == -1)
			{
#if defined(__x86_64__)
				if (arch.cputype == CPU_TYPE_X86_64)
					best_arch = arch;
				else if (best_arch.cputype == CPU_TYPE_ANY && arch.cputype == CPU_TYPE_X86)
					best_arch = arch;
#elif defined(__i386__)
				if (arch.cputype == CPU_TYPE_X86)
					best_arch = arch;
#elif defined(__aarch64__)
				if (arch.cputype == CPU_TYPE_ARM64)
					best_arch = arch;
				else if (best_arch.cputype == CPU_TYPE_ANY && arch.cputype == CPU_TYPE_ARM)
					best_arch = arch;
#else
	#error Unsupported CPU architecture
#endif
			}
		}
		else
		{
			if (arch.cputype == forced_arch)
				best_arch = arch;
		}
	}

	if (best_arch.cputype == CPU_TYPE_ANY)
	{
		fprintf(stderr, "No supported architecture found in fat binary.\n");
		exit(1);
	}

	if (lseek(fd, best_arch.offset, SEEK_SET) == -1)
	{
		fprintf(stderr, "Cannot seek to selected arch in fat binary.\n");
		exit(1);
	}

	if (best_arch.cputype & CPU_ARCH_ABI64) {
#if defined(__x86_64__) || defined(__aarch64__)
		load64(fd, path, expect_dylinker, lr);
#else
		abort();
#endif
	} else {
#if !__x86_64__
		load32(fd, path, expect_dylinker, lr);
#else
		// Re-run self as mldr32
		reexec32(argv);
#endif
	}
};

#if defined(__x86_64__) || defined(__aarch64__)
#define GEN_64BIT
#include "loader.c"
#include "stack.c"
#undef GEN_64BIT
#endif

#define GEN_32BIT
#include "loader.c"
#include "stack.c"
#undef GEN_32BIT

int native_prot(int prot)
{
	int protOut = 0;

	if (prot & VM_PROT_READ)
		protOut |= PROT_READ;
	if (prot & VM_PROT_WRITE)
		protOut |= PROT_WRITE;
	if (prot & VM_PROT_EXECUTE)
		protOut |= PROT_EXEC;

	return protOut;
}

static void reexec32(char** argv)
{
	char selfpath[1024];
	ssize_t len;

#ifdef DARLING_FREEBSD
	{
		int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
		size_t sz = sizeof(selfpath) - 3;
		if (sysctl(mib, 4, selfpath, &sz, NULL, 0) == -1) {
			perror("Cannot sysctl kern.proc.pathname");
			abort();
		}
		len = (ssize_t)sz - 1; /* sz includes NUL */
	}
#else
	len = readlink("/proc/self/exe", selfpath, sizeof(selfpath)-3);
	if (len == -1)
	{
		perror("Cannot readlink /proc/self/exe");
		abort();
	}
#endif

	selfpath[len] = '\0';
	strcat(selfpath, "32");

	execv(selfpath, argv);

	perror("Cannot re-execute as 32-bit process");
	abort();
}

// Given that there's no proper way of passing special parameters to the binary loader
// via execve(), we must do this via env variables
static void process_special_env(struct load_results* lr) {
	const char* str;
	static char root_path[4096];

	lr->bprefs[0] = lr->bprefs[1] = lr->bprefs[2] = lr->bprefs[3] = 0;
	str = getenv("__mldr_bprefs");

	if (str != NULL) {
		sscanf(str, "%x,%x,%x,%x", &lr->bprefs[0], &lr->bprefs[1], &lr->bprefs[2], &lr->bprefs[3]);
	}

	str = getenv("__mldr_sockpath");

	if (str != NULL) {
		if (strlen(str) > sizeof(__dserver_socket_address_data.sun_path) - 1) {
			fprintf(stderr, "darlingserver socket path is too long\n");
			exit(1);
		}
		strncpy(__dserver_socket_address_data.sun_path, str, sizeof(__dserver_socket_address_data.sun_path) - 1);
		__dserver_socket_address_data.sun_path[sizeof(__dserver_socket_address_data.sun_path) - 1] = '\0';

		lr->socket_path = __dserver_socket_address_data.sun_path;
	}

	lr->lifetime_pipe = -1;
	str = getenv("__mldr_lifetime_pipe");

	if (str != NULL) {
		sscanf(str, "%i", &lr->lifetime_pipe);
	}

	/* START_INHERITED_SIGIGN */
	str = getenv("__mldr_sigign");

	if (str != NULL) {
		inherited_sigign = (uint32_t)strtoul(str, NULL, 16);
	}
	/* END_INHERITED_SIGIGN */

	str = getenv("__mldr_DYLD_ROOT_PATH");

	if (str != NULL && lr->root_path == NULL) {
		strncpy(root_path, str, sizeof(root_path) - 1);
		root_path[sizeof(root_path) - 1] = '\0';
		lr->root_path = root_path;
		lr->root_path_length = strlen(lr->root_path);
	}
};

static void unset_special_env() {
	unsetenv("__mldr_bprefs");
	unsetenv("__mldr_sockpath");
	unsetenv("__mldr_lifetime_pipe");
	unsetenv("__mldr_sigign");
};

typedef struct socket_bitmap {
	pthread_mutex_t mutex;
	/**
	 * This is always next lowest available index.
	 * If this is equal to #bit_length, then the bitmap is full.
	 */
	size_t next_index;
	uint8_t* bits;
	size_t bit_length;
	int highest;
} socket_bitmap_t;

static socket_bitmap_t socket_bitmap = {
	.mutex = PTHREAD_MUTEX_INITIALIZER,
	.next_index = 0,
	.bits = NULL,
	.bit_length = 0,
	.highest = -1,
};

static int socket_bitmap_get(socket_bitmap_t* bitmap) {
	int fd = -1;
	bool updated = false;

	pthread_mutex_lock(&bitmap->mutex);

	if (bitmap->highest == -1) {
		// we need to initialize this bitmap
		struct rlimit limit;

		if (getrlimit(RLIMIT_NOFILE, &limit) < 0) {
			goto out;
		}

		if (limit.rlim_cur == RLIM_INFINITY) {
			// just default to 1024
			limit.rlim_cur = 1024;
		}

		bitmap->highest = limit.rlim_cur - 1;
	}

	if (bitmap->next_index >= bitmap->bit_length) {
		// we need to grow the bitmap

		if ((bitmap->bit_length % 8) == 0) {
			// we need to allocate an additional byte

			void* ptr = realloc(bitmap->bits, (bitmap->bit_length / 8) + 1);
			if (!ptr) {
				goto out;
			}

			bitmap->bits = ptr;

			bitmap->bits[bitmap->bit_length / 8] = 0;
		} else {
			// we just need to increment the bit length
		}

		++bitmap->bit_length;
	}

	fd = bitmap->highest - bitmap->next_index;

	bitmap->bits[bitmap->next_index / 8] |= 1 << (bitmap->next_index % 8);

	// update the next available index
	for (size_t i = bitmap->next_index + 1; i < bitmap->bit_length; ++i) {
		size_t byte = i / 8;
		uint8_t bit = i % 8;

		if (bit == 0) {
			// check the entire byte at once so we can avoid unnecessary iteration
			if (bitmap->bits[byte] == 0xff) {
				// this byte is full, skip it
				i += 7;
				continue;
			}
		}

		if ((bitmap->bits[byte] & (1 << bit)) == 0) {
			// this index is unused
			bitmap->next_index = i;
			updated = true;
			break;
		}
	}

	if (!updated) {
		// all of our entries are currently in-use
		bitmap->next_index = bitmap->bit_length;
	}

out:
	pthread_mutex_unlock(&bitmap->mutex);

	return fd;
};

static void socket_bitmap_put(socket_bitmap_t* bitmap, int socket) {
	size_t index;

	pthread_mutex_lock(&bitmap->mutex);

	index = bitmap->highest - socket;

	bitmap->bits[index / 8] &= ~(1 << (index % 8));

	if (index < bitmap->next_index) {
		bitmap->next_index = index;
	}

	if (index == bitmap->bit_length - 1) {
		// we can shrink the bitmap
		size_t old_byte_size = (bitmap->bit_length + 7) / 8;
		size_t new_byte_size = old_byte_size;

		while (bitmap->bit_length > 0) {
			size_t index = bitmap->bit_length - 1;

			if ((bitmap->bit_length % 8) == 0) {
				// check the entire byte at once to avoid unnecessary iteration
				if (bitmap->bits[(bitmap->bit_length / 8) - 1] == 0) {
					// remove this entire byte
					bitmap->bit_length -= 8;
					continue;
				}
			}

			if ((bitmap->bits[index / 8] & (1 << (index % 8))) == 0) {
				// this bit is in-use, so we can't shrink any further
				break;
			}

			--bitmap->bit_length;
		}

		new_byte_size = (bitmap->bit_length + 7) / 8;

		if (old_byte_size != new_byte_size) {
			// we can free one or more bytes from the bitmap
			void* ptr = realloc(bitmap->bits, new_byte_size);
			if (!ptr) {
				goto out;
			}

			bitmap->bits = ptr;
		}
	}

out:
	pthread_mutex_unlock(&bitmap->mutex);
};

/* START_MLDR_FD_IS_PRIVATE */
/* descriptors mldr holds for itself sit at the top of the table; the guest's descriptor list leaves them out */
bool __mldr_fd_is_private(int fd) {
	bool is_private = false;

	pthread_mutex_lock(&socket_bitmap.mutex);
	if (socket_bitmap.highest >= 0 && fd <= socket_bitmap.highest) {
		size_t index = socket_bitmap.highest - fd;
		is_private = index < socket_bitmap.bit_length && (socket_bitmap.bits[index / 8] & (1 << (index % 8))) != 0;
	}
	pthread_mutex_unlock(&socket_bitmap.mutex);

	return is_private;
}
/* END_MLDR_FD_IS_PRIVATE */

#ifdef DARLING_FREEBSD
/*
 * Which pid bound each RPC socket.
 *
 * The socket's filesystem name embeds the pid of whoever created it, and after
 * a fork the closing process is not that pid — the child inherits the
 * descriptor. Recording it is the only way for __mldr_close_rpc_socket to
 * unlink the name that actually exists.
 *
 * Fixed-size and lock-free on purpose: this is touched from the syscall
 * dispatch path, which runs inside a signal handler. An fd beyond the table
 * simply falls back to the current pid, which is correct for every socket this
 * process created itself.
 */
#define MLDR_MAX_TRACKED_RPC_SOCKETS 128
static pid_t __mldr_rpc_socket_pids[MLDR_MAX_TRACKED_RPC_SOCKETS];
static int __mldr_rpc_socket_fds[MLDR_MAX_TRACKED_RPC_SOCKETS];
static int __mldr_rpc_socket_count;

static void __mldr_rpc_socket_remember(int fd, pid_t pid) {
	for (int i = 0; i < __mldr_rpc_socket_count; ++i) {
		if (__mldr_rpc_socket_fds[i] == fd) {
			__mldr_rpc_socket_pids[i] = pid;
			return;
		}
	}

	if (__mldr_rpc_socket_count < MLDR_MAX_TRACKED_RPC_SOCKETS) {
		__mldr_rpc_socket_fds[__mldr_rpc_socket_count] = fd;
		__mldr_rpc_socket_pids[__mldr_rpc_socket_count] = pid;
		++__mldr_rpc_socket_count;
	}
}

static pid_t __mldr_rpc_socket_pid(int fd) {
	for (int i = 0; i < __mldr_rpc_socket_count; ++i) {
		if (__mldr_rpc_socket_fds[i] == fd) {
			return __mldr_rpc_socket_pids[i];
		}
	}
	return getpid();
}
#endif // DARLING_FREEBSD
#ifdef DARLING_FREEBSD

/*
 * The client socket path cannot be unlinked right after bind: darlingserver
 * remembers each thread's address and addresses replies to it. So instead:
 * unlink our own sockets when the process leaves (mldr_guest_exit, or atexit
 * after an exit(3) on the host side), and at startup sweep sockets left by dead
 * pids (crash, kill, a failed spawn child) that are older than 30 minutes.
 */
#include <dirent.h>
#include <signal.h>
#include <time.h>
#include <sys/mount.h>

/* START_MLDR_RPC_SOCKET_DIR */
/* Contract: the loader names each thread's RPC socket in the tmpfs directory the launcher mounts
 * in memory (DARLING_RPC_SOCKET_DIR), so a busy on-disk /tmp cannot make a thread or process exit
 * wait for an unlink. When that tmpfs is not mounted the legacy /tmp is used. The directory is
 * chosen once per process, in the sweep constructor, before the first socket is created. */
static const char* __mldr_rpc_socket_dir = DARLING_RPC_SOCKET_FALLBACK_DIR;

static void __mldr_rpc_socket_dir_select(void) {
	struct statfs sfs;
	if (statfs(DARLING_RPC_SOCKET_DIR, &sfs) == 0)
		__mldr_rpc_socket_dir = darling_rpc_socket_pick_dir(1, sfs.f_fstypename, sfs.f_mntonname);
	else
		__mldr_rpc_socket_dir = darling_rpc_socket_pick_dir(0, NULL, NULL);
}

/* The filesystem name of an RPC socket is built only here; bind, close and the process-exit unlink
 * all rebuild the same name through rpc_socket_name, so the on-disk format lives in exactly one place. */
static void rpc_socket_name(char* out, size_t size, pid_t pid, int fd) {
	darling_rpc_socket_name_at(out, size, __mldr_rpc_socket_dir, (int)pid, fd);
}
/* END_MLDR_RPC_SOCKET_DIR */

/* START_MLDR_UNLINK_RPC_SOCKETS */
/* Contract: __mldr_unlink_rpc_sockets closes each RPC socket fd of this process before unlinking its name, so a reply
 * dropped with ENOENT never finds a live process still holding that socket open (same order as __mldr_close_rpc_socket). */
void __mldr_unlink_rpc_sockets(void) {
	char path[108];
	sigset_t every_signal;

	// the server answers to these paths. A handler that asks it from here on (a thread_suspend of this thread arrives as
	// a signal) would wait for a reply that has nowhere to go, and the process would never leave
	sigfillset(&every_signal);
	sigprocmask(SIG_BLOCK, &every_signal, NULL);

	for (int i = 0; i < __mldr_rpc_socket_count; ++i) {
		if (__mldr_rpc_socket_pids[i] != getpid()) continue;
		rpc_socket_name(path, sizeof(path), __mldr_rpc_socket_pids[i], __mldr_rpc_socket_fds[i]);
		close(__mldr_rpc_socket_fds[i]);
		unlink(path);
	}
}
/* END_MLDR_UNLINK_RPC_SOCKETS */

/* START_MLDR_RPC_SWEEP */
/* Contract: the sweep reaps the stale socket names of dead pids older than 30 minutes in every
 * directory the loader may have used — the in-memory tmpfs and the legacy on-disk /tmp — so a name
 * left by an older loader or a crashed run is not kept forever in either place. */
static void __mldr_rpc_socket_sweep_dir(const char* dir) {
	DIR* d = opendir(dir);
	if (!d) return;
	struct dirent* e;
	time_t now = time(NULL);
	while ((e = readdir(d))) {
		int pid, fd, n = 0;
		if (sscanf(e->d_name, DARLING_RPC_SOCKET_NAME_PREFIX "%d-%d%n", &pid, &fd, &n) != 2 || e->d_name[n] != '\0') continue;
		if (pid <= 0 || (kill(pid, 0) == 0 || errno != ESRCH)) continue;
		char path[300];
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		struct stat st;
		if (lstat(path, &st) == 0 && S_ISSOCK(st.st_mode) && now - st.st_mtime > 1800) unlink(path);
	}
	closedir(d);
}

__attribute__((constructor)) static void __mldr_rpc_socket_sweep(void) {
	atexit(__mldr_unlink_rpc_sockets);
	/* Choose the directory once, before the first __mldr_create_rpc_socket: tmpfs mounted at the
	 * in-memory path -> that directory, otherwise the legacy /tmp. */
	__mldr_rpc_socket_dir_select();
	__mldr_rpc_socket_sweep_dir(DARLING_RPC_SOCKET_DIR);
	__mldr_rpc_socket_sweep_dir(DARLING_RPC_SOCKET_FALLBACK_DIR);
}
/* END_MLDR_RPC_SWEEP */
#endif

MLDR_GUEST_ENTRY int __mldr_create_rpc_socket(void) {
	int pre_fd = -1;
	int fd = -1;

	pre_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	if (pre_fd < 0) {
		goto err_out;
	}

	fd = socket_bitmap_get(&socket_bitmap);
	if (fd < 0) {
		goto err_out;
	}

	if (dup2(pre_fd, fd) < 0) {
		// we have to put it away ourselves here because `fd` is not yet valid, so we can't close() it in the error handler
		socket_bitmap_put(&socket_bitmap, fd);
		fd = -1;
		goto err_out;
	}

	close(pre_fd);
	pre_fd = -1;

	// `fd` now contains the socket with the desired FD number returned by `socket_bitmap_get`

	int fd_flags = fcntl(fd, F_GETFD);
	if (fd_flags < 0) {
		goto err_out;
	}
	if (fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC) < 0) {
		goto err_out;
	}

#ifdef DARLING_FREEBSD
	// FreeBSD has no abstract UNIX socket namespace; autobind is unsupported.
	// Create a unique filesystem socket path instead.
	//
	// Unique per SOCKET, not per process. Linux reaches this through autobind,
	// which hands every socket its own address, and darlingserver relies on
	// that: it remembers each thread's address from the request it sent and
	// addresses the reply to it. Naming every thread's socket after the pid
	// alone gave them all one address — and the unlink() below then handed
	// that name to whichever thread bound last, so replies were delivered to
	// that thread regardless of who asked. Observed as a thread waiting on
	// psynch_mutexwait (call 73) receiving the reply to another thread's
	// psynch_mutexdrop (call 72), which its RPC layer rejects as a
	// communication error. The fd is unique within the process and known here,
	// and __mldr_close_rpc_socket can rebuild the same name from it, so no
	// bookkeeping is needed to unlink the right path later.
	char __mldr_rpc_sock_path[108];
	rpc_socket_name(__mldr_rpc_sock_path, sizeof(__mldr_rpc_sock_path), getpid(), fd);
	struct sockaddr_un sa_client;
	memset(&sa_client, 0, sizeof(sa_client));
	sa_client.sun_family = AF_UNIX;
	strlcpy(sa_client.sun_path, __mldr_rpc_sock_path, sizeof(sa_client.sun_path));
	sa_client.sun_len = sizeof(sa_client);
	unlink(__mldr_rpc_sock_path); // remove stale socket if any
	if (bind(fd, (const struct sockaddr*)&sa_client, sizeof(sa_client)) < 0) {
		goto err_out;
	}
	__mldr_rpc_socket_remember(fd, getpid());
#else
	sa_family_t family = AF_UNIX;
	if (bind(fd, (const struct sockaddr*)&family, sizeof(family)) < 0) {
		goto err_out;
	}
#endif // !DARLING_FREEBSD

out:
	return fd;

err_out:
	if (fd >= 0) {
		socket_bitmap_put(&socket_bitmap, fd);
		close(fd);
	}

	if (pre_fd >= 0) {
		close(pre_fd);
	}

	return -1;
};

MLDR_GUEST_ENTRY void __mldr_close_rpc_socket(int socket) {
	close(socket);
#ifdef DARLING_FREEBSD
	// Clean up the filesystem socket created in __mldr_create_rpc_socket.
	//
	// The name must be rebuilt from the pid that BOUND it, not the pid closing
	// it. Those differ after a fork: the child inherits the descriptor, and
	// using getpid() here would make it unlink a path under its own pid —
	// removing nothing it owns while leaking the real one, or worse, deleting
	// a name another process had since bound. Hence the recorded pid rather
	// than a fresh getpid().
	//
	// And only the binder may unlink it. A fork child closes the inherited
	// socket (sys_fork replaces it with its own) while the parent still uses
	// it: unlinking the parent's name there made every later reply to the
	// parent fail with ENOENT — first of all the ForkWaitForChild reply, so
	// the parent hung in fork().
	pid_t bound_by = __mldr_rpc_socket_pid(socket);
	if (bound_by == getpid()) {
		char path[108];
		rpc_socket_name(path, sizeof(path), bound_by, socket);
		unlink(path);
	}
#endif
	// Release the fd number only AFTER the name is unlinked: __mldr_create_rpc_socket derives the path from the fd, so once the number
	// is back in the bitmap a new thread can take it, unlink and bind the same name, and a late unlink here would delete the new
	// thread's socket name (its replies would then go nowhere).
	socket_bitmap_put(&socket_bitmap, socket);
};

MLDR_GUEST_ENTRY int __mldr_create_process_lifetime_pipe(int* fds) {
	// These pipes are not required for Linux 5.3 or newer,
	// we already have pidfd_open.
#ifndef DARLING_FREEBSD
	if (is_kernel_at_least(5, 3)) {
		fds[0] = fds[1] = -1;
		return 0;
	}
#endif

	int pre_fds[2];
	if (pipe(pre_fds) == -1) {
		goto err_out;
	}

	for (int i = 0; i < 2; ++i) {
		fds[i] = socket_bitmap_get(&socket_bitmap);
		if (fds[i] < 0) {
			goto err_out;
		}

		if (dup2(pre_fds[i], fds[i]) < 0) {
			socket_bitmap_put(&socket_bitmap, fds[i]);
			fds[i] = -1;
			goto err_out;
		}

		close(pre_fds[i]);
		pre_fds[i] = -1;
	}

	return 0;

err_out:
	for (int i = 0; i < 2; ++i) {
		if (fds[i] >= 0) {
			socket_bitmap_put(&socket_bitmap, fds[i]);
			close(fds[i]);
		}

		if (pre_fds[i] >= 0) {
			close(pre_fds[i]);
		}
	}

	return -1;
}

MLDR_GUEST_ENTRY void __mldr_close_process_lifetime_pipe(int fd) {
	if (fd != -1) {
		close(fd);
		socket_bitmap_put(&socket_bitmap, fd);
	}
}

#ifdef DARLING_FREEBSD
/*
 * Once darlingserver is gone nothing wakes a thread that waits for its reply, and
 * libkqueue can only drop the knotes the server backed. A process cannot go on
 * without the server, so a host thread watches the lifetime pipe, whose read end
 * the server holds, and ends the process.
 */
/* START_SERVER_WATCH */
#include <poll.h>

static bool __mldr_server_is_listening(void) {
	bool listening = true;

	// a dying server closes its descriptors in no particular order, give its socket a second
	for (int attempt = 0; attempt < 10 && listening; ++attempt) {
		usleep(100000);
		int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
		if (fd < 0)
			continue;
		if (connect(fd, (struct sockaddr*)&__dserver_socket_address_data, sizeof(__dserver_socket_address_data)) < 0 &&
		    (errno == ECONNREFUSED || errno == ENOENT))
			listening = false;
		close(fd);
	}
	return listening;
}

static void* __mldr_server_watch(void* argument) {
	struct pollfd lifetime = { .fd = (int)(intptr_t)argument, .events = 0 };
	int rv;

	do {
		rv = poll(&lifetime, 1, -1);
	} while (rv < 0 && errno == EINTR);

	// the pipe also closes when a live server merely forgets this process
	if (rv < 0 || !(lifetime.revents & (POLLHUP | POLLERR)) || __mldr_server_is_listening())
		return NULL;

	char message[96];
	int length = snprintf(message, sizeof(message), "darling: darlingserver is gone, terminating process %d\n", (int)getpid());
	(void)write(STDERR_FILENO, message, length);
	_exit(111);
}

void __mldr_watch_server(int lifetime_fd) {
	pthread_attr_t attributes;
	pthread_t watcher;
	sigset_t every_signal, previous_signals;

	if (lifetime_fd < 0)
		return;

	// the watcher inherits the mask: it must never take a signal meant for the guest
	sigfillset(&every_signal);
	pthread_sigmask(SIG_SETMASK, &every_signal, &previous_signals);

	pthread_attr_init(&attributes);
	pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&attributes, 64 * 1024);
	int error = pthread_create(&watcher, &attributes, __mldr_server_watch, (void*)(intptr_t)lifetime_fd);
	pthread_attr_destroy(&attributes);

	pthread_sigmask(SIG_SETMASK, &previous_signals, NULL);

	if (error != 0)
		fprintf(stderr, "Failed to watch darlingserver: %s\n", strerror(error));
}
/* END_SERVER_WATCH */
#endif // DARLING_FREEBSD

static void setup_space(struct load_results* lr, bool is_64_bit) {
	commpage_setup(is_64_bit);

	// Using the default stack top would cause the stack to be placed just above the commpage
	// and would collide with it eventually.
	// Instead, we manually allocate a new stack below the commpage.
#if __x86_64__ || __aarch64__
	lr->stack_top = commpage_address(true);
#elif __i386__
	lr->stack_top = commpage_address(false);
#else
	#error Unsupported architecture
#endif

	struct rlimit limit;
	getrlimit(RLIMIT_STACK, &limit);

	/*
	 * How big the guest's stack is.
	 *
	 * This used to be 16 pages, always, unless RLIMIT_STACK was SMALLER
	 * than that -- so a 64 KiB stack in every configuration, whatever the
	 * host allowed, while the comment above it promised the opposite
	 * ("otherwise, allocate the limit"). The 64 KiB is not enough: dyld's
	 * loadPhase6 declares a 32 KiB buffer on the stack
	 * (uint8_t firstPages[MAX_MACH_O_HEADER_AND_LOAD_COMMANDS_SIZE],
	 * src/external/dyld/src/ImageLoader.h:102), and on the third run of the
	 * window probe the faulting instruction was that function's first
	 * argument spill, 7,860 bytes below the bottom of a 64 KiB stack. The
	 * cost of getting this wrong is not a degraded run, it is a crash whose
	 * evidence the crash handler used to eat (build-freebsd/
	 * PROBE-RUN-THREE.md).
	 *
	 * The rule is: honour a larger RLIMIT_STACK, never go below 16 pages,
	 * and never take more than the cap.
	 *
	 * The cap is 8 MiB because that is what a Darwin main thread actually
	 * gets, and this is a Darwin compatibility layer: a guest process
	 * written against macOS is entitled to assume 8 MiB, and giving it less
	 * is the bug above. It is also what both hosts ask for by default
	 * (FreeBSD and Linux both default RLIMIT_STACK to 8 MiB), so in the
	 * ordinary case the limit decides and the cap is only the backstop for
	 * RLIM_INFINITY or a hand-raised limit. And 8 MiB bounds the MAP_FIXED
	 * mapping placed just below the commpage, which is the only address this
	 * code can use: the guest images in a real run sit at 0x2C944400000,
	 * more than 4 TB below the commpage, so a cap of this size cannot reach
	 * them and cannot reach the commpage either.
	 */
	const unsigned long min_stack = PAGE_SIZE * 16;
	const unsigned long max_stack = 8UL * 1024 * 1024;
	unsigned long size = min_stack;

	if (limit.rlim_cur != RLIM_INFINITY) {
		if (limit.rlim_cur > size)
			size = (unsigned long) limit.rlim_cur;
		if (limit.rlim_cur < min_stack) {
			/* Not a silent override: a small rlimit here reproduces the
			 * exact crash the size above is meant to prevent, and the value
			 * used has to be findable in the log when that happens. */
			fprintf(stderr,
			        "[darling-mldr] WARNING: RLIMIT_STACK is %llu bytes, below the %lu-byte"
			        " minimum for a guest stack; using %lu\n",
			        (unsigned long long) limit.rlim_cur, min_stack, min_stack);
		}
	}
	if (size > max_stack)
		size = max_stack;
	lr->stack_size_mapped = size;

	/*
	 * The stack has to go at a FIXED address: there is no other one below the
	 * commpage, and MAP_FIXED will unmap whatever it finds there without
	 * asking. At 16 pages the risk was small; at 8 MiB it is not, and a
	 * clobbered host mapping is the kind of failure that shows up much later
	 * and somewhere else entirely. So the range is probed before it is taken.
	 *
	 * mincore answers "is this page resident" without reading or writing it,
	 * which is the only question that matters here: a page that is resident
	 * belongs to somebody, and a page that is not is free to map. Failing
	 * here is the honest outcome -- a guest stack of an arbitrary, smaller
	 * size would be a second way to reproduce the crash this change exists
	 * to remove.
	 *
	 * The two hosts spell "not resident" differently and both are free:
	 * Linux answers 0 with the bit clear, while the BSDs answer -1/ENOMEM
	 * for a range with no vm entry under it at all. Only some other errno
	 * is a real failure of the probe.
	 *
	 * `occupied` is a flag and not `occupied_at != 0`, because the first
	 * page of the range is a perfectly good offset for a hit: keying
	 * "occupied" off the offset made a page 0 hit indistinguishable from a
	 * clean range, and that is precisely the hit this probe exists to catch
	 * -- the range starts at stack_top - size, and the mapping it would
	 * clobber is the one there.
	 */
	{
		long ps = sysconf(_SC_PAGESIZE);
		if (ps <= 0)
			ps = PAGE_SIZE;
		bool occupied = false;
		unsigned long occupied_at = 0;
		int mincore_err = 0;
		for (unsigned long off = 0; off < size; off += (unsigned long) ps) {
			char resident = 0;
			if (mincore((void *) (lr->stack_top - size + off), (size_t) ps, &resident) != 0) {
				mincore_err = errno;
				if (mincore_err != ENOMEM) {
					occupied = true;
					occupied_at = off;
					break;
				}
				/* ENOMEM: not mapped, so not somebody's */
				resident = 0;
			}
			if (resident & 1) {
				occupied = true;
				occupied_at = off;
				break;
			}
		}
		if (!occupied) {
			if (mldr_trap_log_enabled)
				fprintf(stderr,
				    "[darling-mldr] stack region %p..%p (%lu bytes) is free%s\n",
				    (void *) (lr->stack_top - size), (void *) lr->stack_top, size,
				    mincore_err == ENOMEM ? " (no vm entry under it at all)" : "");
		} else {
			fprintf(stderr,
			    "[darling-mldr] FATAL: the %lu-byte guest stack cannot go at %p:"
			    " that address is already occupied %lu bytes into the range"
			    " (page %p, mincore errno %d). Not unmapping it.\n",
			    size, (void *) (lr->stack_top - size), occupied_at,
			    (void *) (lr->stack_top - size + occupied_at), mincore_err);
			exit(1);
		}
	}

	if (compatible_mmap((void*)(lr->stack_top - size), size, PROT_READ | PROT_WRITE,
#ifdef DARLING_FREEBSD
	        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
#else
	        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_GROWSDOWN,
#endif
	        -1, 0) == MAP_FAILED) {
		fprintf(stderr, "Failed to allocate stack of %lu bytes: %d (%s)\n", size, errno, strerror(errno));
		exit(1);
	}

	unset_special_env();

	lr->kernfd = __mldr_create_rpc_socket();
	if (lr->kernfd < 0) {
		fprintf(stderr, "Failed to create socket\n");
		exit(1);
	}

	__dserver_main_thread_socket_fd = lr->kernfd;

	int lifetime_pipe[2];

	// this process is created using exec from another Darling process.
	// darlingserver should already have the read pipe, so we don't need
	// to check that in.
	if (lr->lifetime_pipe != -1) {
		lifetime_pipe[1] = socket_bitmap_get(&socket_bitmap);

		if (lr->lifetime_pipe != lifetime_pipe[1]) {
			// move the existing pipe to a higher fd number, and invalidate
			// the old fd to prevent interfering with fds provided by
			// socket_bitmap_get
			if (dup2(lr->lifetime_pipe, lifetime_pipe[1]) == -1) {
				fprintf(stderr, "Failed to dup process lifetime pipe: %d (%s)\n", errno, strerror(errno));
				exit(1);
			}
			close(lr->lifetime_pipe);
		}

		lifetime_pipe[0] = -1;
	} else {
		if (__mldr_create_process_lifetime_pipe(lifetime_pipe) == -1) {
			fprintf(stderr, "Failed to create process lifetime pipe: %d (%s)\n", errno, strerror(errno));
			exit(1);
		}
	}

	lr->lifetime_pipe = lifetime_pipe[1];

	// store the write end of the pipe; the read end is sent to darlingserver.
	__dserver_process_lifetime_pipe_fd = lifetime_pipe[1];

	int dummy_stack_variable;
	if (dserver_rpc_checkin(false, &dummy_stack_variable, lifetime_pipe[0]) < 0) {
		fprintf(stderr, "Failed to checkin with darlingserver\n");
		exit(1);
	}

	// keep our write end while closing the unused read end.
	__mldr_close_process_lifetime_pipe(lifetime_pipe[0]);

#ifdef DARLING_FREEBSD
	__mldr_watch_server(lifetime_pipe[1]);
#endif

	if (!lr->root_path) {
		static char vchroot_buffer[4096];
		uint64_t vchroot_path_length = 0;

		int code = dserver_rpc_vchroot_path(vchroot_buffer, sizeof(vchroot_buffer), &vchroot_path_length);
		if (code < 0) {
			fprintf(stderr, "Failed to retrieve vchroot path from darlingserver: %d\n", code);
			exit(1);
		}

		if (vchroot_path_length >= sizeof(vchroot_buffer)) {
			fprintf(stderr, "Vchroot path is too large for buffer\n");
			exit(1);
		} else if (vchroot_path_length > 0) {
			lr->root_path = vchroot_buffer;
			lr->root_path_length = vchroot_path_length;
		}
	}
};

static void start_thread(struct load_results* lr) {
#ifdef __x86_64__
	__asm__ volatile(
		"mov %1, %%rsp\n"
		"jmpq *%0"
		::
		"m"(lr->entry_point),
		"r"(lr->stack_top)
		:
	);
#elif defined(__i386__)
	__asm__ volatile(
		"mov %1, %%esp\n"
		"jmp *%0"
		::
		"m"(lr->entry_point),
		"r"(lr->stack_top)
		:
	);
#elif defined(__aarch64__)
	__asm__ volatile(
		"mov sp, %1\n"
		"br %0"
		::
		"r"(lr->entry_point),
		"r"(lr->stack_top)
		:
	);
#elif defined(__arm__)
	__asm__ volatile(
		"mov sp, %1\n"
		"bx %0"
		::
		"r"(lr->entry_point),
		"r"(lr->stack_top)
		:
	);
#else
#       error Unsupported platform!
#endif
};

static bool is_kernel_at_least(int major, int minor) {
#ifdef DARLING_FREEBSD
	(void)major; (void)minor;
	return false;
#endif

	if (kernel_major == -1) {
		struct utsname uname_info;
		if (uname(&uname_info) == -1) {
			return false;
		}
		kernel_major = 0;
		kernel_minor = 0;
		size_t pos = 0;
		while (uname_info.release[pos] != '\0' && uname_info.release[pos] != '.') {
			kernel_major = kernel_major * 10 + uname_info.release[pos] - '0';
			++pos;
		}
		++pos;
		while (uname_info.release[pos] != '\0' && uname_info.release[pos] != '.') {
			kernel_minor = kernel_minor * 10 + uname_info.release[pos] - '0';
			++pos;
		}
	}

	if (major != kernel_major) {
		return kernel_major > major;
	}

	return kernel_minor >= minor;
}

void* compatible_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
#ifdef DARLING_FREEBSD
	// On FreeBSD, MAP_FIXED_NOREPLACE = MAP_FIXED | MAP_EXCL (compat-includes/sys/mman.h).
	// The kernel handles both correctly; the WSL1 hack must NOT run here because
	// (flags & MAP_FIXED_NOREPLACE) is truthy whenever MAP_FIXED is set, and
	// is_kernel_at_least() always returns false on FreeBSD — which would strip
	// MAP_FIXED from every fixed-address mapping and silently break them all.
	return mmap(addr, length, prot, flags, fd, offset);
#else
	// MAP_FIXED_NOREPLACE is not supported on WSL1 (Linux < 4.17).
	bool fixed_noreplace_hack = false;
	if ((flags & MAP_FIXED_NOREPLACE) && !is_kernel_at_least(4, 17)) {
		flags &= ~MAP_FIXED_NOREPLACE;
		fixed_noreplace_hack = true;
	}
	void* result = mmap(addr, length, prot, flags, fd, offset);
	// MAP_GROWSDOWN is not supported on WSL1. See https://github.com/microsoft/WSL/issues/8095.
	if ((result == (void*)MAP_FAILED) && (flags & MAP_GROWSDOWN) && (errno == EOPNOTSUPP)) {
		result = mmap(addr, length, prot, (flags & ~MAP_GROWSDOWN), fd, offset);
	}
	if (fixed_noreplace_hack) {
		if (result != addr && result != (void*)MAP_FAILED) {
			errno = ESRCH;
			munmap(addr, length);
			return MAP_FAILED;
		}
	}
	return result;
#endif // !DARLING_FREEBSD
}

static void vchroot_unexpand_interpreter(struct load_results* lr) {
	static char unexpanded[4096];
	size_t length;

	if (lr->root_path) {
		length = strlen(lr->argv[0]);

		/* a cut path names another file: the image is replaced already, so there is nobody to tell but stderr */
		const size_t inside = mldr_root_prefix(lr, lr->argv[0]);
		const size_t prefix_len = inside > 0 ? 0 : sizeof(SYSTEM_ROOT) - 1;
		if (prefix_len + length - inside >= sizeof(unexpanded)) {
			fprintf(stderr, "Interpreter path was too big\n");
			exit(1);
		}
		memcpy(unexpanded, SYSTEM_ROOT, prefix_len);
		memcpy(unexpanded + prefix_len, lr->argv[0] + inside, length - inside + 1);

		lr->argv[0] = unexpanded;
	}
};
