#ifndef MLDR_GUEST_COPY_H
#define MLDR_GUEST_COPY_H

#include <stddef.h>
#include <ucontext.h>

/* START_GUEST_COPY_API
 * contract: copy between host memory and an untrusted guest address. Returns 0 on success,
 * -EFAULT for a NULL pointer with nonzero length or for a faulting guest access. A fault
 * inside the copy instruction is turned into -EFAULT by mldr_guest_copy_recover in the
 * crash handler, so no page probes or per-site guards are needed.
 */
int mldr_copyin(void *dst, const void *guest, size_t len);
int mldr_copyout(void *guest, const void *src, size_t len);
int mldr_guest_copy_recover(ucontext_t *uc);
/* END_GUEST_COPY_API */

#endif
