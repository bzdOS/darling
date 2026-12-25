#ifndef _ELFCALLS_H_
#define _ELFCALLS_H_

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

struct darling_thread_create_callbacks {
	unsigned int (*thread_self_trap)(void);
	void (*thread_set_tsd_base)(void*, int);
	void (*rpc_guard)(int);
	void (*rpc_unguard)(int);
};

typedef const struct darling_thread_create_callbacks* darling_thread_create_callbacks_t;

struct elf_calls
{
	// ELF dynamic loader access
	void* (*dlopen)(const char* name);
	int (*dlclose)(void* lib);
	void* (*dlsym)(void* lib, const char* name);
	char* (*dlerror)(void);

	// pthread wrapping
	void* (*darling_thread_create)(unsigned long stack_size, unsigned long pthobj_size,
                void* entry_point, uintptr_t arg3,
                uintptr_t arg4, uintptr_t arg5, uintptr_t arg6,
                darling_thread_create_callbacks_t callbacks, void* dthread);
	int (*darling_thread_terminate)(void* stackaddr,
				unsigned long freesize, unsigned long pthobj_size);

	// this returns the address of the main thread's stack
	void* (*darling_thread_get_stack)(void);

	// The same as above, except they abort() in case of failure
	void* (*dlopen_fatal)(const char* name);
	int (*dlclose_fatal)(void* lib);
	void* (*dlsym_fatal)(void* lib, const char* name);

	// POSIX semaphore APIs
	int (*get_errno)(void);
	int* (*sem_open)(const char* name, int oflag, unsigned short mode, unsigned int value);
	int (*sem_wait)(int* sem);
	int (*sem_trywait)(int* sem);
	int (*sem_post)(int* sem);
	int (*sem_close)(int* sem);
	int (*sem_unlink)(const char* name);

	// POSIX SHM APIs
	int (*shm_open)(const char* name, int oflag, unsigned short mode);
	int (*shm_unlink)(const char* name);

	void (*exit)(int ec);

	// Memory allocation
	void* (*malloc)(size_t size);
	void (*free)(void *ptr);
	void* (*realloc)(void *ptr, size_t size);

	// POSIX sysconf
	long (*sysconf)(int name);

	// darlingserver RPC info
	const void* (*dserver_socket_address)(void);
	int (*dserver_per_thread_socket)(void);
	void (*dserver_per_thread_socket_refresh)(void);
	void (*dserver_close_socket)(int socket);

	// darlingserver process lifetime pipe info
	int (*dserver_get_process_lifetime_pipe)(void);
	int (*dserver_process_lifetime_pipe_refresh)(void);
	void (*dserver_close_process_lifetime_pipe)(int fd);

	// signals delivered to the calling thread: (server requests << 32) | guest signals.
	// appended last: a libsystem_kernel that calls it needs a loader that sets it
	uint64_t (*signal_counts)(void);

	// clock_gettime(2) of the host made in the calling thread, with no trap: Linux clock id,
	// 0 or -(Linux errno). NULL where the guest's own system call is as cheap.
	// appended last, under the same rule
	int (*host_clock_gettime)(int linux_clockid, void* timespec);

	// what a server call takes from the host, by a direct call: the two ids of its header and the hold of the
	// standard signals. hold returns those it blocked anew (bit n-1: signal n), release unblocks exactly those.
	// NULL where the guest's own system calls are as cheap. appended last, under the same rule
	int (*host_getpid)(void);
	int (*host_gettid)(void);
	uint32_t (*host_hold_signals)(void);
	void (*host_release_signals)(uint32_t held);
};

/* A call began at signal_counts() == start, was last entered at last and ended early at now.
 * True if the server stopping the thread is all that happened: no signal of the guest. */
static inline int elfcalls_cut_short_by_server(uint64_t start, uint64_t last, uint64_t now)
{
	return (uint32_t)now == (uint32_t)start && (uint32_t)(now >> 32) != (uint32_t)(last >> 32);
}

#endif

