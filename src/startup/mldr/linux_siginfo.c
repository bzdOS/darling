/*
 * linux_siginfo.c — FreeBSD siginfo_t -> Linux-ABI siginfo_t conversion.
 *
 * purpose:    Implementation of mldr_siginfo_freebsd_to_linux(). See
 *             linux_siginfo.h for the full rationale and the two sources
 *             the Linux-side layout was cross-checked against.
 * sideEffects: none (see per-function contract below).
 */

#ifdef DARLING_FREEBSD

#include "linux_siginfo.h"
#include "mldr-const-lookup.h"

#include <string.h>   /* memset */
#include <sys/wait.h> /* CLD_EXITED */
#include <bsdos_linux_xlate.h> /* signal numbers */

/* START_SI_CODE_LOOKUP
 * contract: the SI_* sender codes are read from the const-schema table
 * mldr_xlate_siginfo_si_code (one schema, const-schema.toml), never restated
 * here. A sender pair is a freebsd_to_linux record naming a Linux
 * destination; mldr_si_code_named answers a constant's own numeric value.
 */
static long
mldr_si_code_named(const char *name)
{
	const mldr_const_xlate_entry *e = mldr_xlate_entry_by_name(
	    mldr_xlate_siginfo_si_code,
	    sizeof(mldr_xlate_siginfo_si_code) / sizeof(mldr_xlate_siginfo_si_code[0]),
	    name);

	return e != NULL ? mldr_xlate_src_value(e) : 0;
}

/*
 * purpose:     Map a FreeBSD sender si_code (SI_USER, SI_QUEUE, SI_TIMER,
 *              SI_ASYNCIO, SI_MESGQ, SI_KERNEL, SI_LWP) to the Linux value.
 *              Fault and child subcodes are not sender codes, see
 *              mldr_map_si_code_fault().
 * input:       freebsd_code - native->si_code from the FreeBSD siginfo_t.
 * output:      the matching MLDR_LINUX_SI_* value, or MLDR_LINUX_SI_USER
 *              when the schema has no record for freebsd_code.
 * sideEffects: none.
 */
static int
mldr_map_si_code_sender(int freebsd_code)
{
	const mldr_const_xlate_entry *e;
	size_t i;

	for (i = 0; i < sizeof(mldr_xlate_siginfo_si_code) / sizeof(mldr_xlate_siginfo_si_code[0]); i++) {
		e = &mldr_xlate_siginfo_si_code[i];
		if (e->direction[0] != 'f' || e->dst_const == NULL || e->dst_const[0] == '\0')
			continue;
		if (mldr_xlate_src_value(e) == freebsd_code)
			return (int)mldr_xlate_dst_value(e);
	}
	return (int)mldr_si_code_named("MLDR_LINUX_SI_USER");
}

/*
 * purpose:     Decide whether `code` is one of the sender-identification
 *              codes handled by mldr_map_si_code_sender() rather than a
 *              signal-specific hardware-fault subcode.
 * input:       code — native->si_code.
 * output:      nonzero if `code` matches one of the FreeBSD SI_* sender
 *              records in the schema.
 * sideEffects: none.
 */
static int
mldr_si_code_is_sender(int code)
{
	const mldr_const_xlate_entry *e;
	size_t i;

	for (i = 0; i < sizeof(mldr_xlate_siginfo_si_code) / sizeof(mldr_xlate_siginfo_si_code[0]); i++) {
		e = &mldr_xlate_siginfo_si_code[i];
		if (e->direction[0] != 'f' || e->dst_const == NULL || e->dst_const[0] == '\0')
			continue;
		if (mldr_xlate_src_value(e) == code)
			return 1;
	}
	return 0;
}
/* END_SI_CODE_LOOKUP */

/* START_SI_FAULT_CODE
 * contract: the fault subcodes the two ABIs number differently, or that Linux
 * does not have, come from the per-signal tables of the schema; every other
 * subcode has the same number on both sides. signo is the host signal.
 */
static int
mldr_map_si_code_fault(int signo, int code)
{
	const mldr_const_xlate_entry *table, *e;
	size_t n;

	switch (signo) {
	case SIGFPE:
		table = mldr_xlate_siginfo_fpe_code;
		n = sizeof(mldr_xlate_siginfo_fpe_code) / sizeof(mldr_xlate_siginfo_fpe_code[0]);
		break;
	case SIGBUS:
		table = mldr_xlate_siginfo_bus_code;
		n = sizeof(mldr_xlate_siginfo_bus_code) / sizeof(mldr_xlate_siginfo_bus_code[0]);
		break;
	case SIGSEGV:
		table = mldr_xlate_siginfo_segv_code;
		n = sizeof(mldr_xlate_siginfo_segv_code) / sizeof(mldr_xlate_siginfo_segv_code[0]);
		break;
	default:
		return code;
	}
	e = mldr_xlate_entry_by_src(table, n, code);
	return e != NULL ? (int)mldr_xlate_dst_value(e) : code;
}
/* END_SI_FAULT_CODE */

/* START_SI_CHILD_STATUS
 * contract: si_status is the exit status for CLD_EXITED, cut to 8 bits as Linux
 * reports it, and a signal in the guest's numbering for every other CLD_* code.
 */
static int
mldr_child_status_to_linux(int code, int status)
{
	int sig;

	if (code == CLD_EXITED)
		return status & 0xff;
	sig = bsdos_signo_host_to_guest(status);
	return sig > 0 ? sig : status;
}
/* END_SI_CHILD_STATUS */

void
mldr_siginfo_freebsd_to_linux(const siginfo_t *native, int linux_signo,
    struct linux_siginfo_compat *out)
{
	int code;

	if (out == NULL)
		return;
	memset(out, 0, sizeof(*out));
	if (native == NULL)
		return;

	/* The caller translates the signal number. */
	out->si_signo = linux_signo;
	/* Kernel-raised signals carry no errno. */
	out->si_errno = native->si_errno;
	code = native->si_code;

	/* START_SI_SENDER
	 * contract: a sender code, or no information at all (0), says how the signal
	 * was raised whatever its number is: the payload is the sender's, never a
	 * fault address or a child's status.
	 */
	if (code == 0 || mldr_si_code_is_sender(code)) {
		out->si_code = code == 0 ? 0 : mldr_map_si_code_sender(code);
		if (out->si_code == mldr_si_code_named("MLDR_LINUX_SI_TIMER")) {
			/* mldr has no Linux timer id or overrun count to give. */
			out->_sifields._timer.si_sigval = native->si_value;
		} else {
			/* _kill is the head of _rt; the kernel zeroes a value nobody sent. */
			out->_sifields._rt.si_pid = native->si_pid;
			out->_sifields._rt.si_uid = native->si_uid;
			out->_sifields._rt.si_sigval = native->si_value;
		}
		return;
	}
	/* END_SI_SENDER */

	/* The Linux payload is a union: the host signal number says which member. */
	switch (native->si_signo) {
	case SIGCHLD:
		out->si_code = code; /* CLD_* agree */
		out->_sifields._sigchld.si_pid = native->si_pid;
		out->_sifields._sigchld.si_uid = native->si_uid;
		out->_sifields._sigchld.si_status =
		    mldr_child_status_to_linux(code, native->si_status);
		break;

	case SIGSEGV:
	case SIGBUS:
	case SIGILL:
	case SIGFPE:
	case SIGTRAP:
		out->si_code = mldr_map_si_code_fault(native->si_signo, code);
		out->_sifields._sigfault.si_addr = native->si_addr;
		break;

	default:
		out->si_code = code;
		out->_sifields._kill.si_pid = native->si_pid;
		out->_sifields._kill.si_uid = native->si_uid;
		break;
	}
}

#endif /* DARLING_FREEBSD */
