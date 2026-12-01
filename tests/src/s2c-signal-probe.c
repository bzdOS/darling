/* s2c-signal-probe.c — force the darlingserver S2C interrupt path
 * (Thread::_s2cPerform -> sendSignal(LINUX_SIGRTMIN + 1), i.e. signal 66)
 * with a cross-process mach_vm_protect: the child holds the parent's task
 * port (task_for_pid(mach_task_self(), getppid(), ...)) and protects the
 * parent's victim page read-only while the parent spins in pure user code
 * (no server call pending -> _activeCall == null -> the server must
 * interrupt it with the S2C signal), then restores read-write.
 *
 * The parent catches the SIGSEGV of its next victim write (sigsetjmp/
 * siglongjmp) — each fault proves one read-only protect actually landed
 * through the S2C path.
 *
 * Handshake over two pipes (parent->child "go"/"restore"/"quit").
 * Output (the run log also carries the server-side evidence when the
 * server runs with DARLING_TRAP_LOG=1: "[dserver-sendsignal] ... signal=66"
 * lines, and the mldr counter "[sig65-count] tramp=N" for every delivery
 * of a >=65 signal to the guest):
 *   S2C-PROBE parent pid=<p> victim=0x<addr>
 *   S2C-PROBE child got parent task port=0x<name> (task_for_pid kr=0)
 *   S2C-PROBE rounds=<N> faults=<N> restores=<N>
 *   PROBE-OK s2c-signal-probe rounds=<N> faults=<N> protects=<2N>
 * Failure ends with PROBE-FAIL ... and exit 3.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/wait.h>
#include <errno.h>
#include <sys/mman.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/mach_traps.h>

/* One round only: Darling's guest SIGSEGV delivery treats a second caught
 * fault as fatal (see tests/src/vm-map-write-probe.c), so the probe does a
 * single protect->fault->restore cycle and then exits cleanly. */
#define ROUNDS 1
#define PAGE 4096

static sigjmp_buf jb;
static volatile sig_atomic_t faults;

static void onsegv(int s) {
	(void)s;
	siglongjmp(jb, 1);
}

static void w1(int fd, char c) {
	if (write(fd, &c, 1) != 1) _exit(9);
}
static char r1(int fd) {
	char c = 0;
	if (read(fd, &c, 1) != 1) _exit(9);
	return c;
}

int main(int argc, char** argv) {
	(void)argc; (void)argv;
	int p2c[2], c2p[2];
	if (pipe(p2c) != 0 || pipe(c2p) != 0) {
		printf("PROBE-FAIL s2c-signal-probe pipe errno=%d\n", errno);
		return 3;
	}

	/* victim page in the PARENT's map: plain anonymous read-write */
	void* victim = mmap(NULL, PAGE, PROT_READ | PROT_WRITE,
	                    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (victim == MAP_FAILED) {
		printf("PROBE-FAIL s2c-signal-probe mmap errno=%d\n", errno);
		return 3;
	}
	*(volatile unsigned char*)victim = 0;

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = onsegv;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGSEGV, &sa, NULL) != 0 || sigaction(SIGBUS, &sa, NULL) != 0) {
		printf("PROBE-FAIL s2c-signal-probe sigaction errno=%d\n", errno);
		return 3;
	}

	printf("S2C-PROBE parent pid=%d victim=%p\n", (int)getpid(), victim);
	fflush(stdout);

	pid_t child = fork();
	if (child < 0) {
		printf("PROBE-FAIL s2c-signal-probe fork errno=%d\n", errno);
		return 3;
	}

	if (child == 0) {
		/* ---- child ---- */
		close(p2c[1]); close(c2p[0]);
		mach_port_name_t parent_task = MACH_PORT_NULL;
		kern_return_t kr = task_for_pid(mach_task_self(), (int)getppid(), &parent_task);
		if (kr != KERN_SUCCESS || !MACH_PORT_VALID(parent_task)) {
			printf("S2C-PROBE child task_for_pid failed kr=%d port=0x%x\n",
			       (int)kr, (unsigned)parent_task);
			printf("PROBE-FAIL s2c-signal-probe task_for_pid kr=%d\n", (int)kr);
			return 3;
		}
		printf("S2C-PROBE child got parent task port=0x%x (task_for_pid kr=0)\n",
		       (unsigned)parent_task);
		fflush(stdout);

		int protects = 0, restores = 0;
		for (int i = 0; i < ROUNDS; i++) {
			char cmd = r1(p2c[0]);
			if (cmd == 'q') break;
			/* read-only protect: cross-process, parent is in user code */
			kr = mach_vm_protect(parent_task, (mach_vm_address_t)(uintptr_t)victim,
			                     PAGE, FALSE, VM_PROT_READ);
			if (kr != KERN_SUCCESS) {
				printf("S2C-PROBE child protect kr=%d\n", (int)kr);
				printf("PROBE-FAIL s2c-signal-probe protect kr=%d\n", (int)kr);
				return 3;
			}
			protects++;
			w1(c2p[1], 'p');
			/* wait until the parent faulted, then restore read-write */
			cmd = r1(p2c[0]);
			if (cmd == 'q') break;
			kr = mach_vm_protect(parent_task, (mach_vm_address_t)(uintptr_t)victim,
			                     PAGE, FALSE, VM_PROT_READ | VM_PROT_WRITE);
			if (kr != KERN_SUCCESS) {
				printf("PROBE-FAIL s2c-signal-probe restore kr=%d\n", (int)kr);
				return 3;
			}
			restores++;
			w1(c2p[1], 'r');
		}
		printf("S2C-PROBE child protects=%d restores=%d\n", protects, restores);
		fflush(stdout);
		return 0;
	}

	/* ---- parent ---- */
	close(p2c[0]); close(c2p[1]);
	int restores = 0;
	for (int i = 0; i < ROUNDS; i++) {
		/* arm: victim is read-write now, spin in user code */
		*(volatile unsigned char*)victim = (unsigned char)(i + 1);
		w1(p2c[1], 'g');
		/* spin in pure user code until the read-only protect faults us */
		unsigned char v = 0;
		for (;;) {
			if (sigsetjmp(jb, 1)) { faults++; break; }
			for (volatile int k = 0; k < 1000; k++)
				*(volatile unsigned char*)victim = (unsigned char)(v + k);
			v++;
		}
		if (r1(c2p[0]) != 'p') { printf("PROBE-FAIL s2c-signal-probe sync p\n"); return 3; }
		/* ask for the restore; the page is still read-only, so just wait */
		w1(p2c[1], 'f');
		if (r1(c2p[0]) != 'r') { printf("PROBE-FAIL s2c-signal-probe sync r\n"); return 3; }
		restores++;
		/* page is writable again */
		*(volatile unsigned char*)victim = 0xff;
	}
	w1(p2c[1], 'q');

	int st = 0;
	waitpid(child, &st, 0);
	printf("S2C-PROBE rounds=%d faults=%d restores=%d child_status=0x%x\n",
	       ROUNDS, (int)faults, restores, st);
	fflush(stdout);
	if (faults == ROUNDS && restores == ROUNDS && WIFEXITED(st) && WEXITSTATUS(st) == 0) {
		printf("PROBE-OK s2c-signal-probe rounds=%d faults=%d protects=%d\n",
		       ROUNDS, (int)faults, 2 * ROUNDS);
		return 0;
	}
	printf("PROBE-FAIL s2c-signal-probe faults=%d restores=%d status=0x%x\n",
	       (int)faults, restores, st);
	return 3;
}
