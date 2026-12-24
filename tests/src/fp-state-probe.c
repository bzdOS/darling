/* fp-state-probe.c - the x87, SSE and AVX registers of a thread of the guest, seen from outside and from its handler.
 * A thread loads known patterns into xmm0..xmm15 (ymm0..ymm15 where the processor has AVX), spins in an asm loop that
 * touches none of them and stores them when it is let go. Cases:
 *   read      thread_suspend(), thread_get_state(): the patterns, the control words
 *   handler   an SA_SIGINFO handler finds the patterns in uc_mcontext->__fs and changes one register there; the
 *             thread resumes with the change
 *   set       thread_set_state() of the AVX (or float) state: read back, then seen by the thread itself
 *   narrow    thread_set_state(x86_FLOAT_STATE64) on an AVX processor: the upper halves of ymm are cleared
 *   blocked   a thread waiting in mach_msg() with its own MXCSR and x87 control word: thread_get_state() reports
 *             them, thread_set_state() changes them, the thread finds the change
 *   errors    a wrong count is KERN_INVALID_ARGUMENT, a state the processor does not have is KERN_FAILURE
 * Output: FPS lines, then one line PROBE-OK/PROBE-FAIL fp-state: ... A watchdog ends a hung case. */
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ucontext.h>
#include <mach/mach.h>
#include <mach/thread_act.h>

#define REGS 16
#define MXCSR_DEFAULT 0x1f80u
#define MXCSR_CONTROL 0xffc0u
#define MXCSR_TOWARD_ZERO 0x7f80u
#define MXCSR_DOWN 0x3f80u
#define FCW_TOWARD_ZERO 0x0f7fu
#define FCW_DOWN 0x077fu

/* 32 bytes a register: the low half is xmm, the high half the rest of ymm */
typedef struct { uint8_t r[REGS][32]; } regs_t;

__asm__(".text\n"
	".p2align 4\n"
	".globl _probe_fp_spin\n"
	"_probe_fp_spin:\n"
	"	testl %r8d, %r8d\n"
	"	jz 1f\n"
	".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
	"	vmovdqu \\n*32(%rdi), %ymm\\n\n"
	".endr\n"
	"	jmp 2f\n"
	"1:\n"
	".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
	"	movdqu \\n*32(%rdi), %xmm\\n\n"
	".endr\n"
	"2:	movl $1, (%rdx)\n"
	"3:	pause\n"
	"	cmpl $0, (%rcx)\n"
	"	je 3b\n"
	"	testl %r8d, %r8d\n"
	"	jz 4f\n"
	".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
	"	vmovdqu %ymm\\n, \\n*32(%rsi)\n"
	".endr\n"
	"	vzeroupper\n"
	"	ret\n"
	"4:\n"
	".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n"
	"	movdqu %xmm\\n, \\n*32(%rsi)\n"
	".endr\n"
	"	ret\n");
extern void probe_fp_spin(const regs_t *in, regs_t *out, volatile int *ready, volatile int *stop, int avx);

static const char *volatile current_case = "start";
static int failures;
static char first_failure[128];
static int has_avx, has_avx512;

static void fail(const char *what, long detail)
{
	printf("FPS-BAD case=%s %s (%ld / 0x%lx)\n", current_case, what, detail, (unsigned long)detail);
	if (!failures)
		snprintf(first_failure, sizeof(first_failure), "%s: %s (%ld)", current_case, what, detail);
	failures++;
}

static void expect_kr(const char *what, kern_return_t got, kern_return_t want)
{
	if (got != want) {
		printf("FPS %s kr=%d, expected %d\n", what, got, want);
		fail(what, got);
	}
}

static void detect_features(void)
{
	uint32_t a, b, c, d, lo = 0, hi;
	__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
	if ((c & (1u << 27)) && (c & (1u << 28)))
		__asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
	has_avx = (lo & 6) == 6;
	__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7), "c"(0));
	has_avx512 = has_avx && (lo & 0xe0) == 0xe0 && (b & (1u << 16));
}

static void pattern(regs_t *regs, unsigned seed)
{
	for (int i = 0; i < REGS; i++)
		for (int j = 0; j < 32; j++)
			regs->r[i][j] = (uint8_t)(seed + i * 37 + j * 3 + 1);
}

/* registers that differ, as a bit mask; the upper halves only where there are any */
static unsigned differing(const regs_t *a, const regs_t *b)
{
	unsigned mask = 0;
	for (int i = 0; i < REGS; i++)
		if (memcmp(a->r[i], b->r[i], has_avx ? 32 : 16))
			mask |= 1u << i;
	return mask;
}

static void regs_of_state(regs_t *regs, const x86_avx_state64_t *state)
{
	const uint8_t *xmm = (const uint8_t *)&state->__fpu_xmm0;
	const uint8_t *ymmh = (const uint8_t *)&state->__fpu_ymmh0;
	memset(regs, 0, sizeof(*regs));
	for (int i = 0; i < REGS; i++) {
		memcpy(regs->r[i], xmm + i * 16, 16);
		if (has_avx)
			memcpy(regs->r[i] + 16, ymmh + i * 16, 16);
	}
}

static void regs_into_state(x86_avx_state64_t *state, const regs_t *regs)
{
	uint8_t *xmm = (uint8_t *)&state->__fpu_xmm0;
	uint8_t *ymmh = (uint8_t *)&state->__fpu_ymmh0;
	for (int i = 0; i < REGS; i++) {
		memcpy(xmm + i * 16, regs->r[i], 16);
		if (has_avx)
			memcpy(ymmh + i * 16, regs->r[i] + 16, 16);
	}
}

/* the AVX state where the processor has it, else the float state, which is the start of the same structure */
static kern_return_t get_fp(thread_act_t thread, x86_avx_state64_t *state)
{
	mach_msg_type_number_t count = has_avx ? x86_AVX_STATE64_COUNT : x86_FLOAT_STATE64_COUNT;
	memset(state, 0, sizeof(*state));
	return thread_get_state(thread, has_avx ? x86_AVX_STATE64 : x86_FLOAT_STATE64, (thread_state_t)state, &count);
}

static kern_return_t set_fp(thread_act_t thread, x86_avx_state64_t *state)
{
	return thread_set_state(thread, has_avx ? x86_AVX_STATE64 : x86_FLOAT_STATE64, (thread_state_t)state,
		has_avx ? x86_AVX_STATE64_COUNT : x86_FLOAT_STATE64_COUNT);
}

struct spinner {
	pthread_t thread;
	thread_act_t port;
	regs_t in, out;
	volatile int ready, stop;
};

static void *spin(void *arg)
{
	struct spinner *s = arg;
	probe_fp_spin(&s->in, &s->out, &s->ready, &s->stop, has_avx);
	return NULL;
}

static void start_spinner(struct spinner *s, unsigned seed)
{
	s->ready = s->stop = 0;
	memset(&s->out, 0, sizeof(s->out));
	pattern(&s->in, seed);
	pthread_create(&s->thread, NULL, spin, s);
	s->port = pthread_mach_thread_np(s->thread);
	while (!s->ready)
		usleep(200);
}

static void finish_spinner(struct spinner *s)
{
	s->stop = 1;
	pthread_join(s->thread, NULL);
}

static void case_read(void)
{
	static struct spinner s;
	x86_avx_state64_t state;
	regs_t seen;
	current_case = "read";
	start_spinner(&s, 0x11);
	expect_kr("thread_suspend", thread_suspend(s.port), KERN_SUCCESS);
	for (int round = 0; round < 2; round++) {
		expect_kr("thread_get_state", get_fp(s.port, &state), KERN_SUCCESS);
		regs_of_state(&seen, &state);
		printf("FPS read round=%d differing=0x%x mxcsr=0x%x fcw=0x%x\n", round, differing(&seen, &s.in),
			state.__fpu_mxcsr, *(uint16_t *)&state.__fpu_fcw);
		if (differing(&seen, &s.in))
			fail("registers of a stopped thread", differing(&seen, &s.in));
		if ((state.__fpu_mxcsr & MXCSR_CONTROL) != MXCSR_DEFAULT || !*(uint16_t *)&state.__fpu_fcw)
			fail("control words of a stopped thread", state.__fpu_mxcsr);
	}
	expect_kr("thread_resume", thread_resume(s.port), KERN_SUCCESS);
	finish_spinner(&s);
	if (differing(&s.out, &s.in))
		fail("the reads changed the registers", differing(&s.out, &s.in));
}

static volatile int handler_ran, handler_bad, handler_mcsize;
static regs_t handler_expected;

static void on_usr1(int signo, siginfo_t *info, void *context)
{
	ucontext_t *uc = context;
	_STRUCT_MCONTEXT_AVX64 *mc = (void *)uc->uc_mcontext;
	const int wide = has_avx && uc->uc_mcsize >= sizeof(*mc);
	uint8_t *xmm = (uint8_t *)&mc->__fs.__fpu_xmm0;
	uint8_t *ymmh = (uint8_t *)&mc->__fs.__fpu_ymmh0;

	handler_mcsize = (int)uc->uc_mcsize;
	for (int i = 0; i < REGS; i++)
		if (memcmp(xmm + i * 16, handler_expected.r[i], 16)
				|| (wide && memcmp(ymmh + i * 16, handler_expected.r[i] + 16, 16)))
			handler_bad |= 1u << i;
	/* register 5, both halves, is inverted for the interrupted code */
	for (int j = 0; j < 16; j++) {
		xmm[5 * 16 + j] ^= 0xff;
		if (wide)
			ymmh[5 * 16 + j] ^= 0xff;
	}
	handler_ran = 1;
}

static void case_handler(void)
{
	static struct spinner s;
	struct sigaction action;
	current_case = "handler";
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = on_usr1;
	action.sa_flags = SA_SIGINFO;
	sigaction(SIGUSR1, &action, NULL);
	start_spinner(&s, 0x22);
	handler_expected = s.in;
	pthread_kill(s.thread, SIGUSR1);
	for (int i = 0; i < 20000 && !handler_ran; i++)
		usleep(500);
	finish_spinner(&s);
	printf("FPS handler ran=%d mcsize=%d differing=0x%x\n", handler_ran, handler_mcsize, handler_bad);
	if (!handler_ran) {
		fail("the handler did not run", 0);
		return;
	}
	if (has_avx && handler_mcsize < (int)sizeof(_STRUCT_MCONTEXT_AVX64))
		fail("no upper halves in the context", handler_mcsize);
	if (handler_bad)
		fail("registers in the context of the handler", handler_bad);
	for (int j = 0; j < (has_avx ? 32 : 16); j++)
		s.in.r[5][j] ^= 0xff;
	if (differing(&s.out, &s.in))
		fail("the change made by the handler", differing(&s.out, &s.in));
}

static void case_set(void)
{
	static struct spinner s;
	x86_avx_state64_t state;
	regs_t wanted, seen;
	current_case = "set";
	start_spinner(&s, 0x33);
	expect_kr("thread_suspend", thread_suspend(s.port), KERN_SUCCESS);
	expect_kr("thread_get_state", get_fp(s.port, &state), KERN_SUCCESS);
	pattern(&wanted, 0x99);
	regs_into_state(&state, &wanted);
	expect_kr("thread_set_state", set_fp(s.port, &state), KERN_SUCCESS);
	expect_kr("thread_get_state after set", get_fp(s.port, &state), KERN_SUCCESS);
	regs_of_state(&seen, &state);
	if (differing(&seen, &wanted))
		fail("state read back", differing(&seen, &wanted));
	expect_kr("thread_resume", thread_resume(s.port), KERN_SUCCESS);
	finish_spinner(&s);
	printf("FPS set differing=0x%x\n", differing(&s.out, &wanted));
	if (differing(&s.out, &wanted))
		fail("registers of the resumed thread", differing(&s.out, &wanted));
}

static void case_narrow(void)
{
	static struct spinner s;
	x86_avx_state64_t state;
	mach_msg_type_number_t count = x86_FLOAT_STATE64_COUNT;
	regs_t wanted;
	current_case = "narrow";
	if (!has_avx)
		return;
	start_spinner(&s, 0x44);
	expect_kr("thread_suspend", thread_suspend(s.port), KERN_SUCCESS);
	memset(&state, 0, sizeof(state));
	expect_kr("thread_get_state", thread_get_state(s.port, x86_FLOAT_STATE64, (thread_state_t)&state, &count),
		KERN_SUCCESS);
	expect_kr("thread_set_state", thread_set_state(s.port, x86_FLOAT_STATE64, (thread_state_t)&state,
		x86_FLOAT_STATE64_COUNT), KERN_SUCCESS);
	expect_kr("thread_resume", thread_resume(s.port), KERN_SUCCESS);
	finish_spinner(&s);
	wanted = s.in;
	for (int i = 0; i < REGS; i++)
		memset(wanted.r[i] + 16, 0, 16);
	printf("FPS narrow differing=0x%x\n", differing(&s.out, &wanted));
	if (differing(&s.out, &wanted))
		fail("xmm kept, the upper halves cleared", differing(&s.out, &wanted));
}

static mach_port_t wake_port;
static volatile int waiter_ready, waiter_mxcsr, waiter_fcw, waiter_result;

static void *waiter(void *arg)
{
	struct { mach_msg_header_t header; uint8_t trailer[64]; } message;
	uint32_t mxcsr = MXCSR_TOWARD_ZERO;
	uint16_t fcw = FCW_TOWARD_ZERO;

	__asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
	__asm__ volatile("fldcw %0" : : "m"(fcw));
	waiter_ready = 1;
	memset(&message, 0, sizeof(message));
	waiter_result = mach_msg(&message.header, MACH_RCV_MSG, 0, sizeof(message), wake_port, MACH_MSG_TIMEOUT_NONE,
		MACH_PORT_NULL);
	__asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
	__asm__ volatile("fnstcw %0" : "=m"(fcw));
	waiter_mxcsr = (int)mxcsr;
	waiter_fcw = fcw;
	return NULL;
}

static void case_blocked(void)
{
	pthread_t thread;
	x86_float_state64_t state;
	mach_msg_header_t message;
	mach_msg_type_number_t count = x86_FLOAT_STATE64_COUNT;
	current_case = "blocked";
	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &wake_port);
	mach_port_insert_right(mach_task_self(), wake_port, wake_port, MACH_MSG_TYPE_MAKE_SEND);
	pthread_create(&thread, NULL, waiter, NULL);
	thread_act_t port = pthread_mach_thread_np(thread);
	while (!waiter_ready)
		usleep(200);
	usleep(100000);

	memset(&state, 0, sizeof(state));
	expect_kr("thread_suspend", thread_suspend(port), KERN_SUCCESS);
	expect_kr("thread_get_state", thread_get_state(port, x86_FLOAT_STATE64, (thread_state_t)&state, &count),
		KERN_SUCCESS);
	printf("FPS blocked mxcsr=0x%x fcw=0x%x\n", state.__fpu_mxcsr, *(uint16_t *)&state.__fpu_fcw);
	if ((state.__fpu_mxcsr & MXCSR_CONTROL) != MXCSR_TOWARD_ZERO || *(uint16_t *)&state.__fpu_fcw != FCW_TOWARD_ZERO)
		fail("control words of a waiting thread", state.__fpu_mxcsr);
	state.__fpu_mxcsr = MXCSR_DOWN;
	*(uint16_t *)&state.__fpu_fcw = FCW_DOWN;
	expect_kr("thread_set_state", thread_set_state(port, x86_FLOAT_STATE64, (thread_state_t)&state,
		x86_FLOAT_STATE64_COUNT), KERN_SUCCESS);
	expect_kr("thread_resume", thread_resume(port), KERN_SUCCESS);

	memset(&message, 0, sizeof(message));
	message.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	message.msgh_size = sizeof(message);
	message.msgh_remote_port = wake_port;
	expect_kr("wake", mach_msg(&message, MACH_SEND_MSG, sizeof(message), 0, MACH_PORT_NULL,
		MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL), KERN_SUCCESS);
	pthread_join(thread, NULL);
	printf("FPS blocked result=0x%x mxcsr=0x%x fcw=0x%x\n", waiter_result, waiter_mxcsr, waiter_fcw);
	if (waiter_result != MACH_MSG_SUCCESS)
		fail("mach_msg result", waiter_result);
	if ((waiter_mxcsr & MXCSR_CONTROL) != MXCSR_DOWN || waiter_fcw != FCW_DOWN)
		fail("control words after thread_set_state", waiter_mxcsr);
}

static void case_errors(void)
{
	static struct spinner s;
	static x86_avx512_state64_t big;
	x86_avx_state64_t state;
	mach_msg_type_number_t count;
	current_case = "errors";
	start_spinner(&s, 0x55);
	expect_kr("thread_suspend", thread_suspend(s.port), KERN_SUCCESS);

	count = x86_FLOAT_STATE64_COUNT - 1;
	expect_kr("short float state", thread_get_state(s.port, x86_FLOAT_STATE64, (thread_state_t)&state, &count),
		KERN_INVALID_ARGUMENT);
	count = x86_AVX_STATE64_COUNT - 1;
	expect_kr("short AVX state", thread_get_state(s.port, x86_AVX_STATE64, (thread_state_t)&state, &count),
		KERN_INVALID_ARGUMENT);
	count = x86_AVX_STATE64_COUNT;
	expect_kr("AVX state", thread_get_state(s.port, x86_AVX_STATE64, (thread_state_t)&state, &count),
		has_avx ? KERN_SUCCESS : KERN_FAILURE);
	expect_kr("set of a short AVX state", thread_set_state(s.port, x86_AVX_STATE64, (thread_state_t)&state,
		x86_AVX_STATE64_COUNT - 1), KERN_INVALID_ARGUMENT);
	count = x86_FLOAT_STATE32_COUNT;
	expect_kr("32-bit float state of a 64-bit thread",
		thread_get_state(s.port, x86_FLOAT_STATE32, (thread_state_t)&state, &count), KERN_INVALID_ARGUMENT);
	if (!has_avx512) {
		count = x86_AVX512_STATE64_COUNT;
		expect_kr("AVX-512 state", thread_get_state(s.port, x86_AVX512_STATE64, (thread_state_t)&big, &count),
			KERN_FAILURE);
	}

	expect_kr("thread_resume", thread_resume(s.port), KERN_SUCCESS);
	finish_spinner(&s);
	if (differing(&s.out, &s.in))
		fail("a refused call changed the registers", differing(&s.out, &s.in));
}

static void *watchdog(void *arg)
{
	for (int i = 0; i < 400; i++)
		usleep(100000);
	printf("PROBE-FAIL timeout fp-state: hung in case %s\n", current_case);
	fflush(stdout);
	_exit(1);
	return NULL;
}

int main(void)
{
	pthread_t dog;
	setvbuf(stdout, NULL, _IONBF, 0);
	detect_features();
	pthread_create(&dog, NULL, watchdog, NULL);

	case_read();
	case_handler();
	case_set();
	case_narrow();
	case_blocked();
	case_errors();

	if (failures)
		printf("PROBE-FAIL fp-state: avx=%d failures=%d first: %s\n", has_avx, failures, first_failure);
	else
		printf("PROBE-OK fp-state: avx=%d avx512=%d all cases\n", has_avx, has_avx512);
	return failures != 0;
}
