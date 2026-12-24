/* START_AI_HEADER
 * MODULE: tests/src/thread-state-in-call-probe.c
 * PURPOSE: a thread suspended while it is blocked in a system call reports the guest's registers, not those of the
 *   code that executes the call, and finishes the call after thread_resume.
 * INTERFACE: sh build-freebsd/guest-probe.sh thread-state-in-call-probe 60
 *   Verdict "PROBE-OK thread-state-in-call ..." or "PROBE-FAIL thread-state-in-call ...".
 * INVARIANTS: one thread blocks in read() on a pipe; rsp must lie on that thread's own stack and rip in
 *   libsystem_kernel, where the instruction that entered the call is.
 * END_AI_HEADER */
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/thread_act.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int fds[2];
static volatile mach_port_t reader_port;
static volatile uintptr_t reader_top, reader_size;
static long reader_result;
static char reader_byte;

static void *reader(void *arg)
{
	reader_top = (uintptr_t)pthread_get_stackaddr_np(pthread_self());
	reader_size = pthread_get_stacksize_np(pthread_self());
	reader_port = pthread_mach_thread_np(pthread_self());
	reader_result = read(fds[0], &reader_byte, 1);
	return NULL;
}

int main(void)
{
	pthread_t t;
	x86_thread_state64_t st;
	mach_msg_type_number_t count = x86_THREAD_STATE64_COUNT;
	Dl_info info;
	const char *image = "?";
	kern_return_t suspended, got = KERN_FAILURE, resumed = KERN_FAILURE;
	int rsp_ok = 0, rip_ok = 0;

	setvbuf(stdout, NULL, _IONBF, 0);
	if (pipe(fds) != 0 || pthread_create(&t, NULL, reader, NULL) != 0) {
		printf("PROBE-FAIL thread-state-in-call setup\n");
		return 1;
	}
	while (reader_port == 0)
		usleep(1000);
	usleep(200000); /* let it block in read() */

	memset(&st, 0, sizeof(st));
	suspended = thread_suspend(reader_port);
	if (suspended == KERN_SUCCESS) {
		got = thread_get_state(reader_port, x86_THREAD_STATE64, (thread_state_t)&st, &count);
		resumed = thread_resume(reader_port);
	}
	if (got == KERN_SUCCESS) {
		rsp_ok = st.__rsp <= reader_top && st.__rsp > reader_top - reader_size;
		if (dladdr((void *)(uintptr_t)st.__rip, &info) != 0 && info.dli_fname != NULL)
			image = info.dli_fname;
		rip_ok = strstr(image, "libsystem_kernel") != NULL;
	}

	if (write(fds[1], "x", 1) != 1 || pthread_join(t, NULL) != 0) {
		printf("PROBE-FAIL thread-state-in-call release\n");
		return 1;
	}
	int ok = got == KERN_SUCCESS && resumed == KERN_SUCCESS && rsp_ok && rip_ok && reader_result == 1 && reader_byte == 'x';
	printf("PROBE-%s thread-state-in-call suspend=%d get=%d resume=%d rip=0x%llx image=%s rsp=0x%llx stack=0x%llx-0x%llx read=%ld\n",
	       ok ? "OK" : "FAIL", suspended, got, resumed, (unsigned long long)st.__rip, image, (unsigned long long)st.__rsp,
	       (unsigned long long)(reader_top - reader_size), (unsigned long long)reader_top, reader_result);
	return ok ? 0 : 1;
}
