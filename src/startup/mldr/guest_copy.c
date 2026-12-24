#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <ucontext.h>
#include "guest_copy.h"

/* START_GUEST_COPY
 * contract: one copying instruction at mldr_guest_copy_at, one fault exit at
 * mldr_guest_copy_fault. The crash handler recognises only addresses in that range and
 * resumes at the exit label, so an unrelated fault in the loader is still a crash.
 * The copying routine returns the number of bytes NOT copied (zero on success);
 * on x86-64 the length arrives in rdx and the hardware counter is rcx, on
 * aarch64 the remaining count is x2.
 */
#if defined(__x86_64__)

extern unsigned char mldr_guest_copy_at[];
extern unsigned char mldr_guest_copy_fault[];
extern size_t mldr_guest_copy_bytes(void *dst, const void *src, size_t len);

__asm__(
    ".text\n"
    ".globl mldr_guest_copy_bytes\n"
    ".type mldr_guest_copy_bytes,@function\n"
    "mldr_guest_copy_bytes:\n"
    "\tmov %rdx,%rcx\n"
    "\tjmp mldr_guest_copy_at\n"
    ".globl mldr_guest_copy_at\n"
    ".type mldr_guest_copy_at,@function\n"
    "mldr_guest_copy_at:\n"
    "\trep movsb\n"
    ".globl mldr_guest_copy_fault\n"
    ".type mldr_guest_copy_fault,@function\n"
    "mldr_guest_copy_fault:\n"
    "\tmov %rcx,%rax\n"
    "\tret\n"
);

#elif defined(__aarch64__)

extern unsigned char mldr_guest_copy_at[];
extern unsigned char mldr_guest_copy_fault[];
extern size_t mldr_guest_copy_bytes(void *dst, const void *src, size_t len);

__asm__(
    ".text\n"
    ".globl mldr_guest_copy_bytes\n"
    "mldr_guest_copy_bytes:\n"
    "\tcbz x2, mldr_guest_copy_fault\n"
    ".globl mldr_guest_copy_at\n"
    "mldr_guest_copy_at:\n"
    "\tldrb w3, [x1], #1\n"
    "\tstrb w3, [x0], #1\n"
    "\tsubs x2, x2, #1\n"
    "\tb.ne mldr_guest_copy_at\n"
    ".globl mldr_guest_copy_fault\n"
    "mldr_guest_copy_fault:\n"
    "\tmov x0,x2\n"
    "\tret\n"
);

#endif
/* END_GUEST_COPY */

int
mldr_copyin(void *dst, const void *guest, size_t len)
{
    if (len == 0)
        return 0;
    if (dst == NULL || guest == NULL)
        return -EFAULT;
    return mldr_guest_copy_bytes(dst, guest, len) == 0 ? 0 : -EFAULT;
}

int
mldr_copyout(void *guest, const void *src, size_t len)
{
    if (len == 0)
        return 0;
    if (guest == NULL || src == NULL)
        return -EFAULT;
    return mldr_guest_copy_bytes(guest, src, len) == 0 ? 0 : -EFAULT;
}

/* START_GUEST_COPY_RECOVER */
/* contract: called first in crash_debug_handler for SIGSEGV/SIGBUS; returns 1 and moves
 * the instruction pointer to the fault exit when the fault came from the copying
 * instruction, otherwise returns 0 and leaves the crash report untouched.
 */
int
mldr_guest_copy_recover(ucontext_t *uc)
{
    uintptr_t pc, start, end;

    if (uc == NULL)
        return 0;
#if defined(__x86_64__)
    pc = (uintptr_t)uc->uc_mcontext.mc_rip;
#elif defined(__aarch64__)
    pc = (uintptr_t)uc->uc_mcontext.mc_gpregs.gp_elr;
#else
    return 0;
#endif
    start = (uintptr_t)mldr_guest_copy_at;
    end = (uintptr_t)mldr_guest_copy_fault;
    if (pc < start || pc >= end)
        return 0;
#if defined(__x86_64__)
    uc->uc_mcontext.mc_rip = (register_t)end;
#elif defined(__aarch64__)
    uc->uc_mcontext.mc_gpregs.gp_elr = (register_t)end;
#endif
    return 1;
}
/* END_GUEST_COPY_RECOVER */
