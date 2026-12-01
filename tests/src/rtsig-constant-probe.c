// rtsig-constant-probe.c — host-side probe for the "Linux constant reaches
// host FreeBSD" defect class: proves which numeric signal the darlingserver
// sendSignal() path (syscall(SYS_tgkill, pid, tid, sig), SYS_tgkill ->
// SYS_thr_kill2 via src/startup/compat-includes/sys/syscall.h) actually
// delivers to a target thread on this FreeBSD host.
//
// Mirrors the two send sites:
//   - darlingserver/src/thread.cpp:1063      sendSignal(LINUX_SIGRTMIN + 1)  (S2C interrupt)
//   - darlingserver/duct-tape/src/thread.c:1371  ... (LINUX_SIGRTMIN)        (thread_hold / suspend)
// The constant comes from the generated rtsig.h (build scripts hardcode
// 65/126; src/startup/rtsig.c reads the host's SIGRTMIN/SIGRTMAX).
//
// Build (native, host cc):  cc -o /tmp/rtsig-constant-probe tests/src/rtsig-constant-probe.c -lpthread
// Expected output lines:
//   host: SIGRTMIN=65 SIGRTMAX=126 SIGTHR=32 SIGLIBRT=33
//   rtsig.h: LINUX_SIGRTMIN=65 LINUX_SIGRTMAX=126
//   tgkill sent 65 -> handler saw signo 65 in tid <n>
//   tgkill sent 66 -> handler saw signo 66 in tid <n>
// Convergence holds iff the handler sees 65/66 (never 32/33: SIGTHR/SIGLIBRT
// are reserved by the host thread/RT libraries and never reach user handlers).
#include <signal.h>
#include <sys/syscall.h>
#include <sys/thr.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>

// same generated values the darlingserver / duct-tape / emulation builds use
#define LINUX_SIGRTMIN 65
#define LINUX_SIGRTMAX 126

// same mapping as src/startup/compat-includes/sys/syscall.h
#ifndef SYS_tgkill
#define SYS_tgkill SYS_thr_kill2
#endif

static volatile long self_tid = 0;
static volatile int seen[2];

static void handler(int signo, siginfo_t* si, void* uctx) {
	(void)si; (void)uctx;
	const char* which = (signo == 65) ? "suspend (LINUX_SIGRTMIN)"
	                  : (signo == 66) ? "s2c (LINUX_SIGRTMIN+1)" : "UNEXPECTED";
	printf("handler: signo=%d (%s) tid=%ld\n", signo, which, self_tid);
	fflush(stdout);
	if (signo == 65) seen[0] = 1;
	if (signo == 66) seen[1] = 1;
}

static void* worker(void* arg) {
	(void)arg;
	long tid = 0;
	thr_self(&tid);
	__atomic_store_n(&self_tid, tid, __ATOMIC_SEQ_CST);
	for (;;) pause();
	return NULL;
}

int main(void) {
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	if (sigaction(65, &sa, NULL) != 0 || sigaction(66, &sa, NULL) != 0) {
		perror("sigaction");
		return 1;
	}

	printf("host: SIGRTMIN=%d SIGRTMAX=%d SIGTHR=%d SIGLIBRT=%d\n",
	       SIGRTMIN, SIGRTMAX, SIGTHR, SIGLIBRT);
	printf("rtsig.h: LINUX_SIGRTMIN=%d LINUX_SIGRTMAX=%d\n",
	       LINUX_SIGRTMIN, LINUX_SIGRTMAX);
	printf("syscall: SYS_tgkill -> %d (SYS_thr_kill2=%d)\n",
	       (int)SYS_tgkill, (int)SYS_thr_kill2);
	fflush(stdout);

	pthread_t th;
	if (pthread_create(&th, NULL, worker, NULL) != 0) {
		perror("pthread_create");
		return 1;
	}
	while (__atomic_load_n(&self_tid, __ATOMIC_SEQ_CST) == 0)
		usleep(1000);

	long tid = __atomic_load_n(&self_tid, __ATOMIC_SEQ_CST);
	int r65 = (int)syscall(SYS_tgkill, (int)getpid(), (int)tid, 65);
	printf("tgkill(pid=%d tid=%ld sig=65) = %d errno=%d\n",
	       (int)getpid(), tid, r65, r65 < 0 ? errno : 0);
	usleep(200000);
	int r66 = (int)syscall(SYS_tgkill, (int)getpid(), (int)tid, 66);
	printf("tgkill(pid=%d tid=%ld sig=66) = %d errno=%d\n",
	       (int)getpid(), tid, r66, r66 < 0 ? errno : 0);
	usleep(200000);

	printf("PROBE %s: suspend=%d s2c=%d (expected 1 1)\n",
	       (seen[0] && seen[1]) ? "OK" : "FAIL", seen[0], seen[1]);
	return (seen[0] && seen[1]) ? 0 : 1;
}
