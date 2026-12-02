# Syscall flag-class probe — mldr trap (no fix)

Probe of the four "unclear" constant classes, step 1 only: what arrives at the
mldr trap (`src/startup/mldr/freebsd_syscall_trap.c`) and what the host answers.
Static sampling of the guest-facing dispatch with quotes. No translation code
added; no fix. Live run deferred — the VM is not up (no bhyve/qemu process,
`virsh` unavailable on this host), so there is no measured host response yet.
Expected host line per class is given below; each confirmed probe becomes a
separate order for the fix.

Line numbers cite `src/startup/mldr/freebsd_syscall_trap.c` at the probe base
commit (local trunk `pr-arm64`).

## (a) MSG_* flags — send / recv / sendmsg

macOS BSD syscalls `send`/`recv`/`sendto` (MACOS_SYS_send=101, MACOS_SYS_recv=102,
MACOS_SYS_sendto=133, lines 199-201) have no case in `dispatch_macos_bsd_syscall`;
they fall to `default` and return ENOSYS (lines 1094-1098). macOS MSG_* bits never
reach a translated trap.

Linux ABI (#198): `sendto`=44/`recvfrom`=45 are dispatched (lines 3237-3265) but
the flags argument is passed through untranslated:

```
/* The flags are passed through (S2C replies use 0). */
```
(line 3245); only the sockaddr is re-packed. `sendmsg`=46/`recvmsg`=47 are dispatched;
`recvmsg` translates `msg_flags` EOR 0x8->0x80, TRUNC 0x10->0x20, CTRUNC 0x20->0x08
(lines 2665-2669), `sendmsg` does cmsg + sockaddr fixup but no `msg_flags`
translation (lines 2469-2547).

Observation: MSG_* bits partially translated (recvmsg EOR/TRUNC/CTRUNC only);
sendto/recvfrom flags passthrough, macOS send/recv/sendto not dispatched at all.

## (b) wait4 status — Linux-vs-BSD decoding

macOS `wait4`=7 (line 191) and Linux `wait4`=61 (line 286) both pass the status
pointer straight through to `freebsd_raw_syscall(SYS_wait4, a1, a2, ...)`:

```c
    case MACOS_SYS_wait4:
        return freebsd_raw_syscall(SYS_wait4, a1, a2, a3, a4, 0, 0);
```
(line 985-986)

```c
    case LINUX_SYS_wait4:
        return freebsd_raw_syscall(SYS_wait4, a1, a2, a3, a4, 0, 0);
```
(line 3559-3560)

No status-encoding translation. Linux encodes exit status in the low byte with
0x80 = coredump and signal in bits 8-15; BSD uses `union wait` with w_Termsig/
w_Stop sig/w_Retcode in separate bytes and a different coredump bit. A Linux guest
reading host-written status decodes it wrong.

## (c) POLLRDHUP (Linux 0x0010 vs FreeBSD 0x4000)

`epoll_ctl` translates only `EPOLLIN`=0x001 and `EPOLLOUT`=0x004 (lines 2764,
2780-2783). `epoll_wait`'s result enum is `EPOLLIN`=0x001, `EPOLLOUT`=0x004,
`EPOLLERR`=0x008, `EPOLLHUP`=0x010 (lines 2825-2830); `EV_EOF` maps only to
`EPOLLHUP` (line 2903). Neither `epoll_ctl` nor `epoll_wait` mentions POLLRDHUP
or EPOLLRDHUP. The tree's Linux epoll header defines `EPOLLRDHUP`=0x2000
(`external/xnu/darling/src/libsystem_kernel/emulation/include/linux_premigration/ext/sys/epoll.h:28`);
that value never reaches the guest.

Observation: POLLRDHUP never translated; a guest registering EPOLLRDHUP gets it
silently dropped; host `EV_EOF` is reported as `EPOLLHUP` (0x0010), not POLLRDHUP.

## (d) clockid 4..7 (CLOCK_* beyond REALTIME/MONOTONIC)

`LINUX_CLOCK_REALTIME`=0, `MONOTONIC`=1, `PROCESS_CPUTIME_ID`=2,
`THREAD_CPUTIME_ID`=3 are defined (lines 333-336). `clock_gettime` translates
1->CLOCK_MONOTONIC, 2->CLOCK_PROCESS_CPUTIME_ID ("Linux 2 = FreeBSD 15"),
3->CLOCK_THREAD_CPUTIME_ID ("Linux 3 = FreeBSD 14"); 0 (REALTIME) passes through;
clockids 4-7 are not handled — the raw Linux value 4-7 reaches host
`clock_gettime` (lines 2361-2374).

Measured on this FreeBSD 15.1 host (`/usr/include/sys/_clock_id.h`):
`CLOCK_MONOTONIC`=4, `CLOCK_UPTIME`=5, `CLOCK_UPTIME_PRECISE`=7, id 6 undefined
(-> EINVAL), `CLOCK_THREAD_CPUTIME_ID`=14.

So Linux clockid 4 (MONOTONIC_RAW) lands on host CLOCK_MONOTONIC(4), 5
(REALTIME_COARSE) on host CLOCK_UPTIME(5), 7 (BOOTTIME) on host
CLOCK_UPTIME_PRECISE(7): silent wrong clock in three cases; Linux 6
(MONOTONIC_COARSE) hits undefined host id 6 -> EINVAL.

## Expected host line per class (live run deferred; VM not up)

- (a) MSG_*: `unhandled macOS BSD syscall 101/102/133 — ENOSYS` for macOS
  send/recv/sendto; Linux sendto/recvfrom flags passthrough with no translation
  line; recvmsg `msg_flags` remap logged only when `DARLING_TRAP_LOG=1`.
- (b) wait4: no translation line at all; host `wait4` returns the host-encoded
  status word that the Linux guest misdecodes.
- (c) POLLRDHUP: `epoll_wait` reports `EPOLLHUP` (0x0010) from `EV_EOF`, never
  `EPOLLRDHUP`; registration of EPOLLRDHUP is silently dropped in `epoll_ctl`.
- (d) clockid 4..7: raw Linux clockid reaches host `clock_gettime`; host answers
  wrong-clock readings for 4/5/7 and `EINVAL` for 6; no translation line.

## Table — class -> observation -> translation needed?

| class | observation | translation needed? |
|---|---|---|
| (a) MSG_* send/recv/sendmsg | macOS send/recv/sendto not dispatched (ENOSYS); Linux sendto/recvfrom flags passthrough; recvmsg EOR/TRUNC/CTRUNC translated only | yes |
| (b) wait4 status | status pointer passed straight to host `wait4` on both sides; no encoding translation | yes |
| (c) POLLRDHUP | absent from `epoll_ctl`/`epoll_wait` enums; `EV_EOF` -> `EPOLLHUP` only; EPOLLRDHUP dropped | yes |
| (d) clockid 4..7 | raw 4-7 to host `clock_gettime`; wrong clock for 4/5/7, EINVAL for 6 | yes |
