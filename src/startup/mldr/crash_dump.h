/*
 * crash_dump.h — the guarded stack dump used by mldr's crash handler.
 *
 * Split out of freebsd_syscall_trap.c so the guard can be exercised on its
 * own: build-freebsd/crash-dump-selftest.c includes crash_dump.c directly and
 * provokes the failures the dump has to survive, rather than testing a copy
 * of the logic that could drift from the one that ships.
 */

#ifndef MLDR_CRASH_DUMP_H
#define MLDR_CRASH_DUMP_H

#include <stddef.h>
#include <stdint.h>

/* Words printed per dump. 80 was the count the unguarded walk this replaced
 * used; it comfortably held a Darwin x86_64 frame chain plus the arguments
 * pushed at the faulting call, but it was measured too short for the
 * signal-delivery crashes: with rbp-rsp = 0x450 (measured, CFT-SEGV-CALLER-
 * FRAMES.md) the window [rsp, rsp+632) ends below rbp, so the caller frames
 * ABOVE rbp never appear in the dump. 256 words reaches 0x800 past rsp,
 * which covers rbp plus 0x3b0 of caller frames for that measurement. */
#define MLDR_STACK_DUMP_WORDS 256

/* Words printed by the second crash-handler window, which starts AT rbp and
 * walks UP into the caller frames. The rsp window above has to cross the
 * whole signal-delivery region (host libthr + the handler's own frames)
 * before it reaches the interrupted code; its size is a bet on how deep that
 * region is in THIS crash. This window starts on the far side of it, so the
 * caller chain is covered even when the delivery region is deeper than the
 * rsp window (rbp itself can sit above rsp+0x800 in a wrecked context). */
#define MLDR_CALLER_DUMP_WORDS 128

/*
 * purpose:  Read one 8-byte word, refusing the read if it would fault.
 * input:    addr — the address to read; out — receives the word.
 * output:   1 if the word was read, 0 if the address was refused as
 *           unreadable. Does not fault and does not abort.
 */
int mldr_dump_read_guarded(uintptr_t addr, volatile uint64_t *out);

/*
 * purpose:  Print a stack window, one line per word, never faulting.
 * input:    label — printed as `  <label>=0xADDR:`; start — the address of
 *           the first word; words — how many 8-byte words to print. The
 *           header text is what build-freebsd/decode-crash.py looks for, so
 *           the `=` is load-bearing.
 * output:   The header is flushed before the first probe, so a dump cut
 *           short still leaves the line saying which address was walked.
 */
void mldr_dump_guarded_stack(const char *label, uintptr_t start, unsigned words);

/*
 * Resolver for an address found in a saved context: write a human-readable
 * description (module+offset when known) into out. Supplied by the caller so
 * this file stays free of the guest image registry.
 */
typedef void (*mldr_dump_resolve_fn)(uintptr_t addr, char *out, size_t outsz);

/*
 * purpose:  Walk the alternate signal stack above `from` for FreeBSD
 *           ucontext_t frames left by signal delivery, print each frame's
 *           saved rip/rsp/rbp (rip resolved through `resolve`), and follow
 *           uc_link from every frame found.
 * input:    label — printed in the header line; from — lowest address to
 *           scan (the interrupted rsp); stack_base/stack_size — the native
 *           alternate stack the frames must name in uc_stack; resolve —
 *           address describer, may be NULL.
 * output:   `saved ucontext #N: ...` lines on stderr, or one line saying no
 *           frame was recognised. At most 8 frames, and never more than
 *           128 KiB of the stack is scanned.
 * sideEffects: guarded reads only (mldr_dump_read_guarded); cannot fault.
 */
void mldr_dump_uctx_chain(const char *label, uintptr_t from,
                         uintptr_t stack_base, uintptr_t stack_size,
                         mldr_dump_resolve_fn resolve);

/*
 * purpose:  HOST-BT for the null-rip altstack delivery crash: scan the
 *           altstack for the first saved guest ucontext and dump 16 words
 *           from its rsp plus its saved-rbp frame chain, resolved via
 *           `resolve`. Diagnostics only; guarded reads, cannot fault.
 * input:    from (fatal rsp), stack_base/stack_size (altstack the saved frame
 *           names), resolve (address describer, may be NULL).
 */
void mldr_dump_host_bt(uintptr_t from, uintptr_t stack_base,
                      uintptr_t stack_size, mldr_dump_resolve_fn resolve);

#endif /* MLDR_CRASH_DUMP_H */
