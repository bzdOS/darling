# Early guest death triage: r4g71 / r4g81 / r4g9

Scope: early guest deaths (GUEST-EXIT t~8s, no window/OCCL-STATE/ORDERFRONT) observed in
redo runs r4g71 and r4g81. Compared against r4g61 (survived to WRAPPER 120s RC=124, window
created) and a fresh canon run r4g9.

All commands run on the build host in `$DARLING_ROOT/src`. No VM needed.

## Provenance (from logs)

| run | git_head | mldr_installed | mldr_build | GUEST-EXIT | WRAPPER_RC | window |
|---|---|---|---|---|---|---|
| r4g61 | f062b83b44da0a9ba5c2a067218ceabfb0cd53f2 | fd53db37abe39ca518b1afe66d5f8295 | ed063eeab481b7d9a18fdfe2399bebe2 | none (WRAPPER 120s) | 124 | yes (OCCL/ORDERFRONT in log) |
| r4g71 | 74f06c39ce3c880a237f27f9fe2e8da8d61af262 | ed063eeab481b7d9a18fdfe2399bebe2 | ed063eeab481b7d9a18fdfe2399bebe2 | pid=65427 status=0xb t=8s | 124 | no |
| r4g81 | 74f06c39ce3c880a237f27f9fe2e8da8d61af262 | ed063eeab481b7d9a18fdfe2399bebe2 | ed063eeab481b7d9a18fdfe2399bebe2 | pid=90377 status=0xa t=8s | 124 | no |
| r4g91 (r4g9 batch 1) | 74f06c39ce3c880a237f27f9fe2e8da8d61af262 | ed063eeab481b7d9a18fdfe2399bebe2 | ed063eeab481b7d9a18fdfe2399bebe2 | pid=8117 status=0xa t=7s | 124 | no |

Notes: r4g71/r4g81/r4g91 have identical mldr/darlingserver/overlay md5s per PROVENANCE.
r4g61 used a different git_head and mldr_installed (mldr_build same as installed in r4g61: ed063eeab).

## r4g71 — first fatal (mldr, signal 11)

Log: `$DARLING_BUILD_DIR/chrome-sr-r4g71.log`

```
[migprobe] recv-fail mr=0x10004003 addr=0x205c86805e10
[migprobe] recv-fail mr=0x10004003 addr=0x205a42c097e0
[dserver-sendsignal] pid=65427 tid=499079 signal=65 ret=0x2f5d4f
[dserver-sendsignal] ret offset=0xf5d4f sym=?
[migprobe] deliver id=306 addr=0x205ca6dfed70 size=48 bits=0x80001200
[migprobe] recv-fail mr=0x10004005 addr=0x20594f88b274
[migprobe] deliver id=3518 addr=0x205ca6dfed70 size=48 bits=0x80001200
[darling-mldr] CRASH-HANDLER-ENTER signal=011
[darling-mldr] FATAL signal 11 (code=1) at addr=0x28
  si_pid=0 si_uid=0 si_value=0x0 sival_ptr=0x0
  rip=0x000000000022c65e  rax=0x000000000000000c  rbx=0x000020594f884f01
  rcx=0x0000000000000000  rdx=0x0000000000000000  rsi=0x000020594f885d40
  rdi=0x000000000009e159  rbp=0x000020594f884bd0  rsp=0x000020594f883970
  r8 =0x0000000000000001  r9 =0x0000000000000000  r10=0x0000000000000000
  r11=0x000020594f8203c0  r12=0x000020595059d3e3  r13=0x0000000000000000
  r14=0x000000000009e159  r15=0x000020595059d3e3
[darling-mldr] fatal stack: signal=11 rip=0x22c65e addr=0x28
[darling-mldr]   at mldr+0x2065e rip=0x22c65e
[darling-mldr] vmmap: 0x22c65e covers 0x20c000: 20c000-233000 r-xp $DARLING_BUILD_DIR/dserver/mldr-real/mldr off=0xb000
[darling-mldr] vmmap: 0x28 not found in 1249 entries
...
[launch] GUEST-EXIT pid=65427 status=0xb t=8s
WRAPPER_RC=124
```

A second dserver-delivered signal 11 (code=65543, addr=0x0, same rip) follows at line 25366;
guest exits t=8s.

### Symbolization (mldr+0x2065e)

Binary: `$DARLING_BUILD_DIR/dserver/mldr-build-temp/mldr`
`file`: ELF 64-bit LSB x86-64 FreeBSD, with debug_info, not stripped.
`md5`: `0261c6135e5186c111da057c50caaf66` (matches task note).

`llvm-symbolizer --obj=... -f -e ... 0x22c65e`:
```
mldr_linux_fcntl
$DARLING_SRC_DIR/src/startup/mldr/freebsd_syscall_trap.c:3864:38
```

`objdump -d --start-address=0x22c640 --stop-address=0x22c680` (around faulting rip):
```
  22c640:  lea    -0x40(%rbp),%edx          ; &hf (stack local struct flock)
  22c643:  mov    $0x5c,%eax                 ; SYS_fcntl
  22c648:  xor    %r10d,%r10d
  22c64b:  xor    %r8d,%r8d
  22c64e:  xor    %r9d,%r9d
  22c651:  syscall                           ; freebsd_raw_syscall(SYS_fcntl,...)
  22c653:  jae    22c658
  22c655:  neg    %rax
  22c658:  or     %rax,%rbx                  ; rbx was (cmd==L_GETLK)?0:1 before
  22c65b:  jne    22c69a                     ; skip writeback on error or non-GETLK
  22c65d:  movzwl -0x2c(%rbp),%eax           ; <-- faulting rip (GETLK writeback)
  22c661:  xor    %ecx,%ecx
  ...
  22c674:  mov    %cx,(%r14)                 ; write l_type back to Linux flock
```

Source context (`src/startup/mldr/freebsd_syscall_trap.c:3845-3885`):
```c
case L_GETLK:
case L_SETLK:
case L_SETLKW: {
    unsigned char *lf = (unsigned char *)arg;
    struct flock hf;
    long r;
    int hcmd = (cmd == L_GETLK) ? F_GETLK : (cmd == L_SETLK) ? F_SETLK : F_SETLKW;
    short lt;

    if (lf == NULL)
        return -EFAULT;
    memset(&hf, 0, sizeof(hf));
    lt = *(short *)(lf + 0);
    hf.l_type = (lt == 0) ? F_RDLCK : (lt == 1) ? F_WRLCK : F_UNLCK;
    hf.l_whence = *(short *)(lf + 2);
    hf.l_start = *(long *)(lf + 8);
    hf.l_len = *(long *)(lf + 16);
    r = freebsd_raw_syscall(SYS_fcntl, fd, hcmd, (long)&hf, 0, 0, 0);
    if (r == 0 && cmd == L_GETLK) {
        *(short *)(lf + 0) = (hf.l_type == F_RDLCK) ? 0 : (hf.l_type == F_WRLCK) ? 1 : 2;
        *(short *)(lf + 2) = hf.l_whence;
        *(long *)(lf + 8) = hf.l_start;
        *(long *)(lf + 16) = hf.l_len;
        *(int *)(lf + 24) = hf.l_pid;          // ~3864 area
    }
    return r;
}
```

Observation: the faulting instruction is a stack read (`-0x2c(%rbp)`, hf.l_type writeback path)
but the reported fault address is `0x28` with `SEGV_MAPERR code=1`. The register dump shows a
plausible rbp/rsp. This is inconsistent with a plain stack read fault; it may indicate stack
corruption, a misreported rip/faulting address interaction, or another thread/signal state.
I did not disassemble further or reproduce under debugger in this turn (no new mldr build).

## r4g81 — first fatal (CFT, SIGBUS code=3, "…8c38c")

Log: `$DARLING_BUILD_DIR/chrome-sr-r4g81.log`

```
[darling-mldr] CHECK-SITE-INT3-RESUME: n=1 rip_from=0x107f9218c378 rip_to=0x107f9218c382 module_off=0x1e3a378
[migprobe] recv-fail mr=0x10004003 addr=0x107fc1539be0
[dserver-sendsignal] pid=90377 tid=623348 signal=65 ret=0x2f5d4f
[dserver-sendsignal] ret offset=0xf5d4f sym=?
[darling-mldr] CHECK-SITE-VTABLE-RESUME-ABORT: n=1 rip_from=0x107f9218c38c module_off=0x1e3a38c r14_old=0x0 r14_next_unreadable
[darling-mldr] CRASH-HANDLER-ENTER signal=010
[darling-mldr] FATAL signal 10 (code=3) at addr=0x107f9218c38c
  si_pid=0 si_uid=0 si_value=0x0 sival_ptr=0x0
  rip=0x0000107f9218c38c  rax=0x0004376900053768  rbx=0x000001100005cb40
  rcx=0x0000000000000018  rdx=0x0000000000000107  rsi=0x0000000847a07c02
  rdi=0x00007fffffdfc580  rbp=0x00007fffffdfc5f0  rsp=0x00007fffffdfc550
  r8 =0x0000107f94d31960  r9 =0x0000107fa01f8668  r10=0x00007fffffdfc508
  r11=0x00007f849cd3df40  r12=0x0000000000000107  r13=0x0000011400e34308
  r14=0x0000000000000000  r15=0x0000107f8f7ef920
[darling-mldr] SIGBUS-OBJ-DUMP: rip=0x107f9218c38c at 0x107f9218c38c <unknown>
...
[darling-mldr] SIGBUS-OBJ-HOSTMAP: rsi=0x847a07c02 host=847a00000-848cd7000 r-- .../Resources/resources.pak off=0x0
[darling-mldr] fatal stack: signal=10 rip=0x107f9218c38c addr=0x107f9218c38c
...
[launch] GUEST-EXIT pid=90377 status=0xa t=8s
WRAPPER_RC=124
```

## r4g61 reference — same "…8c38c" signature (survived)

Log: `$DARLING_BUILD_DIR/chrome-sr-r4g61.log`

```
[darling-mldr] SIGAUDIT-DELIVER: sig=5 rip=0xb91a8b8c378 <unknown> si_code=1 si_addr=0xb91a8b8c378 si_pid=0
...
[darling-mldr] CHECK-SITE-INT3-RESUME: n=1 rip_from=0xb91a8b8c378 rip_to=0xb91a8b8c382 module_off=0x1e3a378
...
[darling-mldr] CHECK-SITE-VTABLE-RESUME-ABORT: n=1 rip_from=0xb91a8b8c38c module_off=0x1e3a38c r14_old=0x0 r14_next_unreadable
[darling-mldr] CRASH-HANDLER-ENTER signal=010
[darling-mldr] FATAL signal 10 (code=3) at addr=0xb91a8b8c38c
...
  rip=0x00000b91a8b8c38c  ...
  r14=0x0000000000000000  r15=0x00000b91a61ef920
...
[darling-mldr] fatal stack: signal=10 rip=0xb91a8b8c38c addr=0xb91a8b8c38c
```

r4g61 later created a window and reached WRAPPER_RC=124 at 120s timeout (no GUEST-EXIT before
wrapper timeout). The same vtable-resume-abort signature appears at line 26173 but was
non-fatal for the overall run outcome.

## r4g9 (fresh canon run) — reproduced "…8c38c" early death

Command:
```
cd $DARLING_ROOT/src && env DARLING_SRC_DIR=$DARLING_ROOT/src DARLING_BUILD_DIR=$DARLING_ROOT/build DARLING_OVERLAY=$DARLING_OVERLAY CHROME_APP='$CHROME_APP' sh build-freebsd/chrome-sr-batch.sh r4g9 1 120
```

Result: `BATCH-DONE r4g9 valid=1`, log `chrome-sr-r4g91.log`.

```
PROVENANCE git_head=74f06c39ce3c880a237f27f9fe2e8da8d61af262 overlay_appkitextras=ad4575190daa9cfafc09fbde340b5f37
PROVENANCE mldr_installed=ed063eeab481b7d9a18fdfe2399bebe2 darlingserver_installed=c9efd75e7771487140f0625416a61ea2
PROVENANCE mldr_build=ed063eeab481b7d9a18fdfe2399bebe2 darlingserver_build=c9efd75e7771487140f0625416a61ea2
...
[darling-mldr] CHECK-SITE-INT3-RESUME: n=1 rip_from=0x769c4f8c378 rip_to=0x769c4f8c382 module_off=0x1e3a378
[darling-mldr] CHECK-SITE-VTABLE-RESUME-ABORT: n=1 rip_from=0x769c4f8c38c module_off=0x1e3a38c r14_old=0x0 r14_next_unreadable
[darling-mldr] CRASH-HANDLER-ENTER signal=010
[darling-mldr] FATAL signal 10 (code=3) at addr=0x769c4f8c38c
  rip=0x00000769c4f8c38c  ...
  r14=0x0000000000000000  r15=0x00000769c25ef920
...
[darling-mldr] fatal stack: signal=10 rip=0x769c4f8c38c addr=0x769c4f8c38c
...
[launch] GUEST-EXIT pid=8117 status=0xa t=7s
WRAPPER_RC=124
```

## Comparison / verdict

| run | first fatal class | signature | module_off | outcome |
|---|---|---|---|---|
| r4g71 | signal 11 SEGV_MAPERR in mldr | mldr+0x2065e / 0x22c65e, addr=0x28, `mldr_linux_fcntl` | n/a (mldr) | early GUEST-EXIT t=8s |
| r4g81 | SIGBUS code=3 in CFT | rip `…8c38c`, CHECK-SITE-VTABLE-RESUME-ABORT r14_old=0x0 r14_next_unreadable | 0x1e3a38c | early GUEST-EXIT t=8s |
| r4g61 | SIGBUS code=3 in CFT | same as r4g81/r4g91 | 0x1e3a38c | survived to WRAPPER 120s RC=124, window created |
| r4g91 | SIGBUS code=3 in CFT | same as r4g81/r4g61 | 0x1e3a38c | early GUEST-EXIT t=7s |

**Verdict:** two distinct early-death signatures were observed in r4g71/r4g81 (as reported):
1. `mldr_linux_fcntl` GETLK writeback path (`src/startup/mldr/freebsd_syscall_trap.c:3864` area,
   mldr+0x2065e) — SEGV_MAPERR addr=0x28, seen in r4g71 only in this set. The faulting
   instruction is a stack-local read; the addr=0x28 fault address is not explained by the
   instruction alone (not symbolized further here).
2. CFT check-site vtable-resume abort at module_off `0x1e3a38c` (`…8c38c`), SIGBUS code=3,
   `r14_old=0x0 r14_next_unreadable` — seen in r4g81, r4g91, and also in r4g61 (where it was
   non-fatal to the overall run). Same function/condition signature across r4g61/r4g81/r4g91
   by module offset, resume-abort reason, and registers shape (r14==0, same obj-dump pattern,
   same resources.pak rsi hostmap). r4g9 confirms this signature is reproducible on current
   trunk but with variable outcome (early death here; r4g61 survived past it).

**Determinism:** not deterministic as a single outcome. r4g71 shows a different mldr crash;
the 0x1e3a38c SIGBUS is reproducible as a signature but its lethality varies (fatal early in
r4g81/r4g91, non-fatal in r4g61).

## Not checked

- No debugger/rr replay of r4g71 mldr fault; addr=0x28 vs stack-read rip not resolved.
- No CFT symbolization for module_off 0x1e3a38c (CFT binary not symbolized here; would need
  unstripped CFT or dSYM mapping).
- No second r4g9 iteration; only r4g91 was run.
- Canon greps/sema-check recorded in commit/test log, not duplicated here.
