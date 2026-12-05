# ULOCK-BISECT — bisecting the libsystem_kernel refresh delta against the startup unfair-lock death

Task: the overlay `libsystem_kernel.dylib` refresh (Nov 27 thin dylib -> the
current xnu tree state, xnu 2be4388 "unfair-lock fallbacks" plus the dirty
`ulock_wait.c`/`___ulock_wait.S` among the relinked objects) introduced a
deterministic startup death: `FATAL signal 4 (code=5)` inside
`__os_unfair_lock_recursive_abort` during Chrome's startup `dlopen` of
Vision/UserNotifications, t=26-48s, `WRAPPER_RC=132`. The pre-refresh dylib
(`2ad080…`, kept as `libsystem_kernel.dylib.prev`) dies differently
(`FATAL signal 11`, SIGSEGV), so the signal-4 death is a regression of the
refresh delta. This note records the subset bisect that isolates which part of
the delta carries it.

## The delta and the subset scheme

The relink always rebuilds the full 27-object delta set
(`build/ulock-bisect/delta-objects.txt`): the 23 dirty xnu objects (modified or
added `.c`/`.S` under `libsystem_kernel`, `libsyscall`, `gen/bsdsyscalls`) plus
`simple.c`, `file_handle.c`, `workq_kernreturn.c`, `execve.c`. Each step
(`build/ulock-bisect/step.sh TAG TIMEOUT REVERT-FILE...`):

1. dials each `REVERT-FILE` to its `95c2e60` content (the Nov 27 dylib state) via
   `git show 95c2e60:<f>` — no files means the all-current (full-delta) state;
2. relinks the 27-object set from the dialled tree with
   `relink-libsystem-kernel-objs.sh` (recompiles every object for x86_64, thin
   link, `-Wl,-S` so equal inputs give a byte-identical dylib);
3. installs the result into the overlay and runs one `chrome-wl-run.sh` with
   fresh staging (no `DARLING_KEEP_LOCAL`), `MLDR_ABORT_TRACE=1
   DYLD_PRINT_SEGMENTS=1`;
4. restores the dialled files from `build/xnu-cur/` and prints the verdict
   (`FATAL`/`GUEST-EXIT`/`WRAPPER_RC`) plus the staged-vs-installed md5.

The staged md5 line is the proof the guest ran the dylib the step built: a run
whose staged copy differs from the installed one is not evidence.

## md5 identity of the subsets

All dylibs are thin x86_64, `-Wl,-S`, so equal inputs are byte-identical:

| subset | objects | md5 |
| --- | --- | --- |
| full delta (all current) | 27 | `7c46713208f26f9ccb0803255d2da494` |
| ulock pair only (`ulock_wait.c` + `___ulock_wait.S`) | 2 | `7c46713208f26f9ccb0803255d2da494` |
| `ulock_wait.c` only | 1 | `7c46713208f26f9ccb0803255d2da494` |
| ulock pair + `___fork.S` | 3 | `34173613dfbc41b45df28943b3c281a6` |
| control: baseline ulock pair + dirty others | 2 (dialled) | `c753e39150f3dc377f0b09f22b95f947` |
| pre-refresh baseline (Nov 27, `.prev`) | — | `2ad080a52ebeaabf8ef1c32db034381d` |

The first three rows being equal is the key fact: **the ulock pair alone
reproduces the full-delta dylib byte-for-byte** — the other 24 objects of the
delta set compile to the same bytes the build tree already holds, so the entire
dylib delta is the ulock pair. Adding `___fork.S` (row 4) changes the dylib, so
`___fork.S` is a separate delta. The control (row 5) is baseline ulock + the
dirty others; it differs from the pre-refresh baseline (row 6), so the dirty
others also differ from baseline.

## The control pair: with the pair vs without it

Both runs are one `step.sh` each, fresh staging, same driver:

- **with the pair** (full delta, `7c46…`), `chrome-wl-ulockbis-with2.log`:
  ```
  [darling-mldr] FATAL signal 4 (code=5) at addr=0xca590ee9237
  [launch] GUEST-EXIT pid=93494 status=0x4 t=26s
  WRAPPER_RC=132
  staged md5=7c46713208f26f9ccb0803255d2da494 installed md5=7c46713208f26f9ccb0803255d2da494
  ```
- **without the pair** (baseline ulock + dirty others, `c753…`),
  `chrome-wl-ulockbis-ctrl2.log`:
  ```
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x3768dbee9237
  [launch] GUEST-EXIT pid=81801 status=0x4 t=48s
  WRAPPER_RC=132
  staged md5=c753e39150f3dc377f0b09f22b95f947 installed md5=c753e39150f3dc377f0b09f22b95f947
  ```

The death is identical in both (same `FATAL signal 4 (code=5)`, same
`WRAPPER_RC=132`); only the timing (t=26s vs t=48s) and the dylib md5 differ.
The earlier with-pair runs agree: `chrome-wl-ulockbis-b1.log` t=39s,
`chrome-wl-mlp1.log` t=42s, all `FATAL signal 4` / `WRAPPER_RC=132`.

## Conclusion: the ulock pair is exonerated, the culprit is in the other dirty objects

The control removes the ulock pair (baseline `ulock_wait.c`/`___ulock_wait.S`)
and the death persists. The ulock pair is therefore **not** the cause: the
signal-4 unfair-lock death is carried by the other dirty objects of the refresh
delta (the xnu 2be4388 set), which are present in both runs. The pre-refresh
baseline (`2ad080…`) dies with a different signal (11), so the regression is in
the delta, not in the baseline ulock code.

Next bisect candidates, in order: `___fork.S` (row 4 shows it changes the
dylib), then the remaining dirty objects (`fork.c`, `mach_init.c`,
`error_codes.c`, `simple.c`, `file_handle.c`, `workq_kernreturn.c`,
`execve.c`, …) — each step dials one to `95c2e60` and reruns; the culprit is
pinned when a dial clears the death (survives >60s) and the complement keeps it.

## Repro

```
# with the pair (full delta):
sh build/ulock-bisect/step.sh with2 600
# without the pair (baseline ulock + dirty others):
sh build/ulock-bisect/step.sh ctrl2 600 \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/psynch/ulock_wait.c \
  gen/bsdsyscalls/___ulock_wait.S
```

Each prints the verdict lines and the staged/installed md5 quoted above. The
run logs are `chrome-wl-ulockbis-with2.log` and `chrome-wl-ulockbis-ctrl2.log`.
## Bisect step 2: `___fork.S` dialled — death persists (not the culprit)

First dial attempt used a wrong path (`darling/src/.../___fork.S`); the file
lives at `gen/bsdsyscalls/___fork.S` (it is **new** in the delta: `git cat-file
-t 95c2e60:gen/bsdsyscalls/___fork.S` -> blob, but the path differs). The
failed attempt truncated the working-tree file; restored from
`build/xnu-cur/` (md5 `612b29d1be354dbf2eb54ecbc7e1c469`) before the real run.

One `step.sh` (dial `gen/bsdsyscalls/___fork.S` to `95c2e60`, relink 27
objects, fresh staging, 600s):

- `chrome-wl-kfork2.log`:
  ```
  DYLIB kfork2 md5=34173613dfbc41b45df28943b3c281a6 objects=27 reverted=1
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x116225ce9237
  [launch] GUEST-EXIT pid=96671 status=0x4 t=33s
  WRAPPER_RC=132
  staged md5=34173613dfbc41b45df28943b3c281a6 installed md5=34173613dfbc41b45df28943b3c281a6
  ```

`___fork.S` is **exonerated**: with it dialled to baseline the death is the
same `FATAL signal 4` / `WRAPPER_RC=132` (t=33s). The dylib md5
(`3417…`) equals row 4 of the md5 table (ulock pair + `___fork.S`), i.e. the
dial changed the dylib but not the outcome.

Next candidate: `fork.c`
(`darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/process/fork.c`),
then `mach_init.c`, `error_codes.c`, `simple.c`, … until a dial survives >60s.

Repro:
```
sh build/ulock-bisect/step.sh kfork2 600 gen/bsdsyscalls/___fork.S
```

## Bisect step 3: `mach_init.c` dialled — death persists (not the culprit)

One `step.sh` (dial `libsyscall/mach/mach_init.c` to `95c2e60`, relink 27
objects, fresh staging, 600s). Note: `fork.c` **cannot** be dialled alone —
`mach_init.c` references `__darling_fork_failed_consume`, defined only in the
current `fork.c`; dialling `fork.c` alone fails the link
(`Undefined symbols ... ___darling_fork_failed_consume`). So `fork.c` is
reached only via a subset that keeps `mach_init.c` current, or together with
the callers.

- `chrome-wl-kmach.log`:
  ```
  DYLIB kmach md5=79280bbdb8e4edc645215ac6c707f999 objects=27 reverted=1
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x2e9599ae9237
  [launch] GUEST-EXIT pid=68061 status=0x4 t=77s
  WRAPPER_RC=132
  staged md5=79280bbdb8e4edc645215ac6c707f999 installed md5=79280bbdb8e4edc645215ac6c707f999
  ```

`mach_init.c` is **exonerated**: dialled to baseline the death is the same
`FATAL signal 4` / `WRAPPER_RC=132` (t=77s, even later than the 26–48s band —
the timing drifts, the signal does not).

Next candidate: `error_codes.c` (`libsyscall/mach/error_codes.c`), then
`simple.c`, `file_handle.c`, `workq_kernreturn.c`, `execve.c`, the xattr/stat
group, … A `fork.c` dial needs a paired subset (see note above).

Repro:
```
sh build/ulock-bisect/step.sh kmach 600 libsyscall/mach/mach_init.c
```

## Bisect step 4: `error_codes.c` dialled — death persists (not the culprit)

One `step.sh` (dial `libsyscall/mach/error_codes.c` to `95c2e60`, relink 27
objects, fresh staging, 600s):

- `chrome-wl-kerr.log`:
  ```
  DYLIB kerr md5=df611353f5f165b08b18ce68ee6c6b69 objects=27 reverted=1
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x3c6c628ec237
  [launch] GUEST-EXIT pid=86342 status=0x4 t=27s
  WRAPPER_RC=132
  staged md5=df611353f5f165b08b18ce68ee6c6b69 installed md5=df611353f5f165b08b18ce68ee6c6b69
  ```

`error_codes.c` is **exonerated**: same `FATAL signal 4` / `WRAPPER_RC=132`
(t=27s).

Next candidate: `simple.c`
(`darling/src/libsystem_kernel/emulation/src/common/simple.c`), then
`file_handle.c`, `workq_kernreturn.c`, `execve.c`, … A `fork.c` dial needs a
paired subset (step 3 note).

Repro:
```
sh build/ulock-bisect/step.sh kerr 600 libsyscall/mach/error_codes.c
```

## Bisect step 5: `simple.c` dialled — death persists (not the culprit)

One `step.sh` (dial `emulation/src/common/simple.c` to `95c2e60`, relink 27
objects, fresh staging, 600s):

- `chrome-wl-ksimple.log`:
  ```
  DYLIB ksimple md5=033587882e108f09e624ea850e23a911 objects=27 reverted=1
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x39e2b76e9237
  [launch] GUEST-EXIT pid=5207 status=0x4 t=38s
  WRAPPER_RC=132
  staged md5=033587882e108f09e624ea850e23a911 installed md5=033587882e108f09e624ea850e23a911
  ```

`simple.c` is **exonerated**: same `FATAL signal 4` / `WRAPPER_RC=132` (t=38s).

Next candidate: `file_handle.c`
(`emulation/src/linux_premigration/ext/file_handle.c`), then
`workq_kernreturn.c`, `execve.c`, … A `fork.c` dial needs a paired subset
(step 3 note).

Repro:
```
sh build/ulock-bisect/step.sh ksimple 600 darling/src/libsystem_kernel/emulation/src/common/simple.c
```

## Bisect step 6: `file_handle.c` dialled — dylib unchanged, death persists

One `step.sh` (dial `emulation/src/linux_premigration/ext/file_handle.c` to
`95c2e60`, relink 27 objects, fresh staging, 600s):

- `chrome-wl-kfh.log`:
  ```
  DYLIB kfh md5=7c46713208f26f9ccb0803255d2da494 objects=27 reverted=1
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x2cac3f2e9237
  [launch] GUEST-EXIT pid=21298 status=0x4 t=27s
  WRAPPER_RC=132
  staged md5=7c46713208f26f9ccb0803255d2da494 installed md5=7c46713208f26f9ccb0803255d2da494
  ```

Note the md5: `7c46…` is the **full-delta** md5 — dialling `file_handle.c`
left the dylib byte-identical, so this object contributes nothing to the
delta and is exonerated trivially. Same `FATAL signal 4` (t=27s).

Next candidate: `workq_kernreturn.c`
(`emulation/src/xnu_syscall/bsd/impl/bsdthread/workq_kernreturn.c`), then
`execve.c`, … A `fork.c` dial needs a paired subset (step 3 note).

Repro:
```
sh build/ulock-bisect/step.sh kfh 600 darling/src/libsystem_kernel/emulation/src/linux_premigration/ext/file_handle.c
```

## Bisect step 7: `workq_kernreturn.c` dialled — dylib unchanged, death persists

- `chrome-wl-kworkq.log`:
  ```
  DYLIB kworkq md5=7c46713208f26f9ccb0803255d2da494 objects=27 reverted=1
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x4a6732e9237
  [launch] GUEST-EXIT pid=36831 status=0x4 t=37s
  WRAPPER_RC=132
  staged md5=7c46713208f26f9ccb0803255d2da494 installed md5=7c46713208f26f9ccb0803255d2da494
  ```

Same as step 6: md5 `7c46…` (full delta) — the dial changed nothing in the
dylib; `workq_kernreturn.c` is exonerated trivially. Same `FATAL signal 4`
(t=37s).

Next candidate: `execve.c`
(`emulation/src/xnu_syscall/bsd/impl/process/execve.c`), then the
stat/xattr group, `sem_open.c`, `shm_open.c`, the sysctl group, … A `fork.c`
dial needs a paired subset (step 3 note).

Repro:
```
sh build/ulock-bisect/step.sh kworkq 600 darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/bsdthread/workq_kernreturn.c
```

## Bisect step 8: `execve.c` dialled — dylib unchanged, death persists

- `chrome-wl-kexec.log`:
  ```
  DYLIB kexec md5=7c46713208f26f9ccb0803255d2da494 objects=27 reverted=1
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x3e54598e9237
  [launch] GUEST-EXIT pid=50278 status=0x4 t=28s
  WRAPPER_RC=132
  staged md5=7c46713208f26f9ccb0803255d2da494 installed md5=7c46713208f26f9ccb0803255d2da494
  ```

md5 `7c46…` again — the dial changed nothing; `execve.c` exonerated trivially.
Same `FATAL signal 4` (t=28s).

## Bisect state after step 8 (culprit not yet pinned)

Dialled-and-cleared (death persists, each one run, fresh staging): the ulock
pair (control, step «control pair»), `___fork.S` (3417…), `mach_init.c`
(7928…), `error_codes.c` (df61…), `simple.c` (0335…), `file_handle.c`
(7c46…), `workq_kernreturn.c` (7c46…), `execve.c` (7c46…).

Not yet dialled: the stat group (`statfs.c`, `fstatfs.c`), the xattr group
(`getxattr.c`, `fgetxattr.c`, `setxattr.c`), `sem_open.c`, `shm_open.c`, the
sysctl group (`sysctl.c`, `sysctl_kern.c`, `sysctl_sysctl.c`),
`thread_selfusage.c`, `mac_syscall.c`, `posix_spawn.c`, `sigexc.c`,
`bsd_syscall_table.c`, `for-libelfloader.c`, `dserver-rpc-defs.c`, and
`fork.c` (needs a paired subset — step 3 note).

Next step: continue one-dial-at-a-time with the stat group
(`statfs.c`); if the remaining singles keep the death, split the rest into
subsets (half/half) per the dispatch.

Repro (pattern):
```
sh build/ulock-bisect/step.sh kstatfs 600 darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/stat/statfs.c
```

## Bisect step 9 (half-split A): stat/fstatfs + xattr group + sem_open + shm_open + sysctl dialled — death persists (half A cleared)

Per the dispatch the remaining ~18 never-dialled objects are now split into
halves instead of one at a time. Half A (8 modified files dialled to `95c2e60`
in one `step.sh`, relink 27, fresh staging, 600s):

- `statfs.c`, `fstatfs.c` (stat group)
- `getxattr.c`, `fgetxattr.c`, `setxattr.c` (xattr group)
- `sem_open.c`, `shm_open.c` (wrapped)
- `sysctl.c` (misc)

`chrome-wl-halfA1.log`:
```
DYLIB halfA1 md5=1b46c8cbf0817ec32fb4db8f1222c141 objects=27 reverted=8
[darling-mldr] FATAL signal 4 (code=5) at addr=0x390ad8ce9237
[launch] GUEST-EXIT pid=22262 status=0x4 t=293s
WRAPPER_RC=132
staged md5=1b46c8cbf0817ec32fb4db8f1222c141 installed md5=1b46c8cbf0817ec32fb4db8f1222c141
```

The md5 moved (`1b46…` ≠ full-delta `7c46…`), so the 8 dials did change the
dylib — the split is real. The death is the same `FATAL signal 4` /
`WRAPPER_RC=132` (t=293s, much later than the 26–77s band but the same signal;
the timing drifts, the signal does not). **Half A is exonerated**: the culprit
is in the un-dialled half B — `sysctl_kern.c`, `sysctl_sysctl.c`, `fork.c`
(+`mach_init.c` kept current for the link), `posix_spawn.c`,
`bsd_syscall_table.c`, `sigexc.c`, `for-libelfloader.c`, `dserver-rpc-defs.c`,
plus the two objects that are **new** in the delta and cannot be dialled to
`95c2e60` (no baseline blob): `mac_syscall.c`, `thread_selfusage.c`.

Repro:
```
sh build/ulock-bisect/step.sh halfA1 600 \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/stat/statfs.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/stat/fstatfs.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/xattr/getxattr.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/xattr/fgetxattr.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/xattr/setxattr.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/wrapped/sem_open.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/wrapped/shm_open.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/misc/sysctl.c
```

## Bisect step 10 (half-split B1): sysctl_kern + sysctl_sysctl + posix_spawn + bsd_syscall_table dialled — death persists (B1 cleared)

Half of the un-dialled B set (4 modified files dialled to `95c2e60`, relink 27,
fresh staging, 600s): `sysctl_kern.c`, `sysctl_sysctl.c` (sysctl helper), 
`posix_spawn.c`, `bsd_syscall_table.c`.

`chrome-wl-halfB1.log`:
```
DYLIB halfB1 md5=fce67ee51e617514bf886e2e7f2c3315 objects=27 reverted=4
[darling-mldr] FATAL signal 4 (code=5) at addr=0x25a08fee9237
[launch] GUEST-EXIT pid=61351 status=0x4 t=137s
WRAPPER_RC=132
staged md5=fce67ee51e617514bf886e2e7f2c3315 installed md5=fce67ee51e617514bf886e2e7f2c3315
```

md5 moved (`fce6…`), death is the same `FATAL signal 4` / `WRAPPER_RC=132`
(t=137s). **B1 exonerated**: the culprit is in B2 — `sigexc.c`,
`for-libelfloader.c`, `dserver-rpc-defs.c`, `fork.c` (+`mach_init.c` current),
plus the two new-in-delta objects `mac_syscall.c`, `thread_selfusage.c`.

Repro:
```
sh build/ulock-bisect/step.sh halfB1 600 \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/helper/misc/sysctl_kern.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/helper/misc/sysctl_sysctl.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/process/posix_spawn.c \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/bsd_syscall_table.c
```

## Bisect step 11 (half-split B2a): sigexc + for-libelfloader + dserver-rpc-defs dialled — death persists (B2a cleared)

The dialable half of B2 (3 modified files dialled to `95c2e60`, relink 27,
fresh staging, 600s): `sigexc.c` (linux_premigration/signal),
`for-libelfloader.c` (linux_premigration/ext), `dserver-rpc-defs.c`
(linux_premigration/resources).

`chrome-wl-halfB2a.log`:
```
DYLIB halfB2a md5=318c7bbbb2ca682cb62e6e71092346cc objects=27 reverted=3
[darling-mldr] FATAL signal 4 (code=5) at addr=0x3edfd06e9237
[launch] GUEST-EXIT pid=90649 status=0x4 t=39s
WRAPPER_RC=132
staged md5=318c7bbbb2ca682cb62e6e71092346cc installed md5=318c7bbbb2ca682cb62e6e71092346cc
```

md5 moved (`318c…`), death is the same `FATAL signal 4` / `WRAPPER_RC=132`
(t=39s). **B2a exonerated**: the culprit is in the last three never-cleared
objects — `fork.c` (with `mach_init.c` as its link partner), and the two
new-in-delta objects `mac_syscall.c`, `thread_selfusage.c`.

Repro:
```
sh build/ulock-bisect/step.sh halfB2a 600 \
  darling/src/libsystem_kernel/emulation/src/linux_premigration/signal/sigexc.c \
  darling/src/libsystem_kernel/emulation/src/linux_premigration/ext/for-libelfloader.c \
  darling/src/libsystem_kernel/emulation/src/linux_premigration/resources/dserver-rpc-defs.c
```

## Bisect step 12 (half-split B2b): fork.c + mach_init.c dialled together — death persists (fork.c exonerated)

`fork.c` cannot be dialled alone (step 3 note: `mach_init.c` references
`__darling_fork_failed_consume`, defined only in current `fork.c`), so the pair
is dialled together to `95c2e60` (relink 27, fresh staging, 600s).

`chrome-wl-halfB2b.log`:
```
DYLIB halfB2b md5=f044ff33e292dde467cd9c9facd511a0 objects=27 reverted=2
[darling-mldr] FATAL signal 4 (code=5) at addr=0x1c47582e9237
[launch] GUEST-EXIT pid=7394 status=0x4 t=27s
WRAPPER_RC=132
staged md5=f044ff33e292dde467cd9c9facd511a0 installed md5=f044ff33e292dde467cd9c9facd511a0
```

md5 moved (`f044…`), death is the same `FATAL signal 4` / `WRAPPER_RC=132`
(t=27s). **`fork.c` exonerated** (with its `mach_init.c` partner). The culprit
is now narrowed to the two objects that are **new in the delta** and so have no
`95c2e60` baseline to dial to: `mac_syscall.c` and `thread_selfusage.c`.

Repro:
```
sh build/ulock-bisect/step.sh halfB2b 600 \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/process/fork.c \
  libsyscall/mach/mach_init.c
```

## Bisect step 13 (new-file dial): both new-in-delta objects emptied + bsd_syscall_table dialled — death persists (new files exonerated)

The two remaining suspects are **new** in the delta (no `95c2e60` blob), so
they cannot be dialled with `git show`. They were emptied to a one-line comment
(no symbols) and `bsd_syscall_table.c` was dialled to `95c2e60` (baseline has no
`[381]`/`[482]` entries, so the link is clean) — the dylib is then as if neither
new object existed. Relink 27, fresh staging, 600s.

`chrome-wl-newboth.log`:
```
DYLIB newboth md5=7cc50deede580e035eb8ac88f1d740bc objects=27 reverted=1
[darling-mldr] FATAL signal 4 (code=5) at addr=0x183932ee9237
[launch] GUEST-EXIT pid=19191 status=0x4 t=28s
WRAPPER_RC=132
staged md5=7cc50deede580e035eb8ac88f1d740bc installed md5=7cc50deede580e035eb8ac88f1d740bc
```

md5 moved (`7cc5…`), death is the same `FATAL signal 4` / `WRAPPER_RC=132`
(t=28s). **Both new files exonerated**: with `mac_syscall.c` and
`thread_selfusage.c` emptied and `bsd_syscall_table.c` at baseline the death
persists.

## Bisect state after step 13: every delta object exonerated singly and in groups — the single-object model fails

Dialled-and-cleared across steps 2–13 (each one run, fresh staging): the ulock
pair (control), `___fork.S`, `mach_init.c`, `error_codes.c`, `simple.c`,
`file_handle.c`, `workq_kernreturn.c`, `execve.c`, half A (`statfs`,
`fstatfs`, `getxattr`, `fgetxattr`, `setxattr`, `sem_open`, `shm_open`,
`sysctl`), half B1 (`sysctl_kern`, `sysctl_sysctl`, `posix_spawn`,
`bsd_syscall_table`), half B2a (`sigexc`, `for-libelfloader`,
`dserver-rpc-defs`), half B2b (`fork.c`+`mach_init.c`), and the new-file dial
(`mac_syscall.c`+`thread_selfusage.c` emptied + `bsd_syscall_table` baseline).
Every dial changed the dylib md5 and the `FATAL signal 4` / `WRAPPER_RC=132`
death persisted.

The single-object (and half-group) model therefore does **not** pin the culprit:
no single delta object, and no half-group, carries the death alone. The next
decisive test is the **all-baseline** relink — all 25 dialable objects at
`95c2e60` plus the two new objects emptied (md5 `allbase`, running). If that
survives >60s (or dies with the pre-refresh signal 11), the death needs several
current objects at once (an interaction), and the bisect must switch to
complement-subsets (dial all-but-one). If it still dies signal 4, the regression
is not in these 27 objects at all (toolchain / non-delta object).

Repro (pattern):
```
sh build/ulock-bisect/step.sh newboth 600 \
  darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/bsd_syscall_table.c
# (with mac_syscall.c and thread_selfusage.c emptied in the tree first)
```

## Bisect step 14 (all-baseline): every delta object reverted — death persists (the delta set is exonerated as a whole)

The decisive test: all 25 dialable objects dialled to `95c2e60` in one
`step.sh` (the two new objects emptied, as in step 13), relink 27, fresh
staging, 600s. This is the relink of the **entire** delta set at its pre-refresh
source state.

`chrome-wl-allbase.log`:
```
DYLIB allbase md5=aa2f2adae5de9ec8149b52956c3e8693 objects=27 reverted=25
[darling-mldr] FATAL signal 4 (code=5) at addr=0x12f6f66eb237
[launch] GUEST-EXIT pid=41461 status=0x4 t=34s
WRAPPER_RC=132
staged md5=aa2f2adae5de9ec8149b52956c3e8693 installed md5=aa2f2adae5de9ec8149b52956c3e8693
```

md5 `aa2f2a…` (a full-baseline relink, distinct from the pre-refresh `.prev`
`2ad080…`). The death is the **same `FATAL signal 4` / `WRAPPER_RC=132`**
(t=34s). **The entire 27-object delta set is exonerated as a whole**: reverting
every delta object to its `95c2e60` source and relinking still produces the
signal-4 death.

## Conclusion: the regression is NOT in the libsystem_kernel refresh delta

The task premise — "the signal-4 death is a regression of the dylib refresh
delta (the 23 dirty xnu objects + simple/file_handle/workq/execve)" — is
**falsified** by the all-baseline relink: with every one of the 27 delta objects
at its `95c2e60` source (and the two new objects emptied) the relinked dylib
(`aa2f2a…`) still dies `FATAL signal 4` / `WRAPPER_RC=132` at t=34s. No dial of
any single object, half-group, or the whole set clears the death; the
`dial-candidate → alive / complement → death` criterion has no candidate inside
the delta set.

The pre-refresh dylib kept as `.prev` (`2ad080…`) dies with a **different**
signal (11, SIGSEGV), so the signal-4 death is real and specific to the current
build — but it is carried by something **outside** the 27-object delta set. The
relink holds the toolchain (clang / ld64 / cctools-port) and every non-delta
object constant across all steps, so the remaining suspects are:

1. the **build toolchain** (the `.prev` dylib was built before the current
   clang/ld64; a codegen/link change could turn the baseline source into a
   signal-4 death), or
2. a **non-delta object** in the dylib that changed between the `.prev` build
   and now (an object not in `delta-objects.txt`).

Next step (a new task, not this bisect): build the dylib from the **`.prev`-era
toolchain** (or diff the full object list of `.prev` vs the current relink) to
split toolchain from non-delta object. This bisect's artifact — the subset
scheme, the md5 table, and the all-baseline refutation — stands as the record
that the delta set is not the culprit.

Repro:
```
sh build/ulock-bisect/step.sh allbase 600 <all 25 dialable files>
# (with mac_syscall.c and thread_selfusage.c emptied in the tree first)
```

## Outside the set: the split is "non-delta object", not "toolchain"

The all-baseline refutation (step 14) leaves two suspects: the build toolchain,
or a non-delta object that changed between the `.prev` build and now. This
section splits them by inventory (no run needed for the split itself) plus one
control run per side.

### The toolchain is the SAME for both eras — the split is not toolchain

| component | version / date | vs `.prev` (Nov 27) |
| --- | --- | --- |
| clang | `clang version 19.1.7`, binary `/usr/local/bin/clang19` dated **2026-08-18** | same (pre-`.prev`) |
| ld64 | `@(#)PROGRAM:ld PROJECT:ld64-LD64_VERSION_NUM`, `BUILD 19:18:35 Oct 8 2026`, binary dated **2026-10-08** | same (pre-`.prev`) |
| cctools-port | HEAD `428474b` dated **2026-03-03** | same (pre-`.prev`) |
| `relink-libsystem-kernel-objs.sh` | last touched **2026-12-03** (commit `f411254`) | **post-`.prev`** — but only the relink driver, not codegen/link |

Every codegen/link component (clang, ld64, cctools-port) predates the `.prev`
dylib, so the toolchain **cannot** turn the baseline source into a signal-4
death that the `.prev` build did not have. The one post-`.prev` change is the
relink driver script, which only re-substitutes objects into the same link
line — it does not change codegen.

### The control pair (one run each side, fresh staging, 600s)

- **current full relink** (all 27 delta objects at current source, `reverted=0`),
  `chrome-wl-curfull.log`:
  ```
  DYLIB curfull md5=aa2f2adae5de9ec8149b52956c3e8693 objects=27 reverted=0
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x171c91aeb237
  [launch] GUEST-EXIT pid=67262 status=0x4 t=34s
  WRAPPER_RC=132
  staged md5=aa2f2adae5de9ec8149b52956c3e8693 installed md5=aa2f2adae5de9ec8149b52956c3e8693
  ```
- **`.prev` dylib** (`2ad080…`) installed and run as-is, `chrome-wl-prevpair.log`:
  ```
  [darling-mldr] FATAL signal 11 (code=1) at addr=0x0
  [launch] GUEST-EXIT pid=24852 status=0xb t=50s
  WRAPPER_RC=124
  WRAPPER_DURATION=611s TIMEOUT=600s
  ```

Same host, same toolchain, same driver: the current relink dies `FATAL signal 4`
(t=34s), the `.prev` dylib dies `FATAL signal 11` (SIGSEGV, t=50s, then the
600s timeout). The death is **not** the toolchain — it is carried by the
dylib content, i.e. a **non-delta object** (or the 27-object set's
interaction with one).

### The non-delta objects that changed since `.prev`

Of the 876 objects the kernel link consumes, 849 are outside the 27-object
delta set. Three of those have a post-`.prev` mtime:

| object | mtime | note |
| --- | --- | --- |
| `libsyscall_64.dir/mach/mach_vm-x86_64-User.c.o` | 2026-12-03 22:34 | MIG-generated, regenerated after `.prev` |
| `emulation.dir/.../darlingserver/src/rpc.c.o` | 2026-12-02 15:12 | darlingserver RPC, rebuilt after `.prev` |
| `libsimple_darling.dir/src/lock.c.o` | 2026-12-01 04:31 | libsimple lock, rebuilt after `.prev` |

The libsimple object is the strongest lead: the `.prev` dylib exports
`_libsimple_lock_lock` / `_libsimple_lock_try_lock` / `_libsimple_lock_unlock`
but **not** `_libsimple_lock_lock_slow`, while the current relink exports
`_libsimple_lock_lock_slow` as a local (`t`) symbol at `0x809a0` — the
contended-lock slow path entered the dylib only after `.prev`. The MIG
regeneration adds **265** `___MIG_check__Reply__*` symbols (measured 0 → 265,
`llvm-nm`), and they are **local (`t`)**, not exports: the exported `T` surface
goes 1331 → 1332 (net **+1**), while local `t` goes 725 → 1141 (+416). The
mach_vm object alone carries **22** of the 265 MIG-check symbols and is
byte-identical between the nov30 snapshot and current (md5 `92fcad0…`), so the
MIG growth is **not** localized to mach_vm — it is spread across the regenerated
MIG User/Server objects (task 61, mach_port 40, thread_act 30, …). The new-file
dial removes 6 (`_sys_mac_syscall`, `_sys_thread_selfusage`,
`_fork_failed_sockets`, `___darling_fork_failed_consume`,
`_handle_hv_vmm_present`, `_handle_proc_translated`) — the export surface is
not the `.prev` surface.

### Verdict

**The split is "non-delta object", not "toolchain".** The toolchain
(clang/ld64/cctools-port) is byte-identical to the `.prev` era; the `.prev`
dylib itself dies differently (signal 11) on the same host. The signal-4 death
is carried by a non-delta object that entered the dylib after `.prev` — the
libsimple `lock.c.o` slow path is the prime candidate, with the two MIG/RPC
objects (`mach_vm-x86_64-User.c.o`, `rpc.c.o`) as secondary. Fixing the
culprit is a separate task; this section only localizes it.

Repro:
```
# current full relink (dies signal 4):
sh build/ulock-bisect/step.sh curfull 600
# .prev dylib (dies signal 11):
cp build/mlp-relink/libsystem_kernel.dylib.prev overlay/usr/lib/system/libsystem_kernel.dylib
sh build-freebsd/chrome-wl-run.sh prevpair 600 MLDR_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1
```

## Outside the set: dial of the three non-delta candidates

Each candidate was dialled to its pre-change state and one `chrome-wl-run.sh 600`
run taken (fresh staging, `MLDR_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1`). Verdict
per dial: death disappears or changes to the `.prev`-like character
(signal 11 / timeout) => carrier; same signal-4 / RC 132 => exonerated.

### Dial 1 — libsimple `lock.c.o` (PRIME)

Dial: removed the contended-lock slow path from `src/libsimple/src/lock.c`
(`libsimple_lock_lock_slow` definition and its call site in
`libsimple_condvar_wait`, replaced by `libsimple_lock_lock`), rebuilt the
fat `lock.c.o`, relinked curfull (27 delta objects at current + dialled libsimple
object), installed, fresh staging. Staged md5 matched installed md5.

- DYLIB md5: `5c9ab17ec5616500a5b0036c2e9bfda6` (vs curfull `aa2f2a…`)
- `[darling-mldr] FATAL signal 4 (code=5) at addr=0x35915aee9237`
- `[launch] GUEST-EXIT pid=95743 status=0x4 t=48s`
- `WRAPPER_RC=132`
- `WRAPPER_DURATION=67s TIMEOUT=600s`
- staged md5 = installed md5 = `5c9ab17ec5616500a5b0036c2e9bfda6`

Result: death is the **same** signal-4 / RC-132 character (t=48s, comparable to
the curfull band 26–48s). Removing the slow path did not clear or change the
death. **libsimple `lock.c.o` is exonerated** as the sole carrier.

### Dial 2 — `mach_vm-x86_64-User.c.o` (MIG regeneration)

No pre-regeneration object is available on hand: the saved
`build/ulock-bisect/mig-obj-nov30/mach_vm-x86_64-User.c.o` is byte-identical
to the current object (md5 `92fcad081ea7e349d73a9132fc90ef85`), so a dial
against it would not change the link. The object is present in the link line
(`mach_vm-x86_64-User.c.o`) and exports 22 MIG-check symbols in both states.
Dial not performed (no observable before/after). Secondary candidate only.

### Dial 3 — `darlingserver/src/rpc.c.o`

No pre-change object or source is available: `rpc.c` is produced by the
`generate-rpc-wrapper` script during the build, and the only copies on hand
(`build/src/.../rpc.c`, `build/dserver/generated-rpc/src/rpc.c`) are
byte-identical (md5 `a9367b80f9704b86e0d891e761a9eef3`); emptying the file is
overwritten by the generator. Dial not performed. Secondary candidate only.

### Verdict of the dial

Prime candidate (libsimple) is exonerated: its dial kept the death in the
curfull character (signal 4, RC 132). The two secondary candidates could not be
dialed with the artifacts on hand (no pre-change object). The signal-4 death is
therefore **not pinned to any of the three** non-delta objects by direct
measurement; the non-delta-object class (established by the all-baseline refutation
in step 14) stands, and the next candidate list is taken from the remaining 846
objects by mtime/cksum against the `.prev` era. The `.prev` dylib itself still
dies with the different character (signal 11, t=50s, then 600s timeout,
WRAPPER_RC=124), so the regression remains real and specific to the current
build content.

Repro (libsimple dial):
```
# remove slow path from src/libsimple/src/lock.c, rebuild lock.c.o, then:
sh build-freebsd/relink-libsystem-kernel-objs.sh <outdir>   # (no args = curfull)
cp <outdir>/libsystem_kernel.dylib overlay/usr/lib/system/libsystem_kernel.dylib
sh build-freebsd/chrome-wl-run.sh dial-libsimple 600 MLDR_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1
# staged md5 must equal installed md5; expect FATAL signal 4 / GUEST-EXIT status=0x4 / WRAPPER_RC=132
```

## Outside the set: prev vs cur dylib diff (content, not mtime)

The mtime lens is exhausted (all three post-`.prev` objects closed: libsimple
exonerated by dial, mach_vm and `rpc.c` byte-identical to their nov30 copies).
This section takes the next candidate list from the **content** of the two
dylibs: `build/mlp-relink/libsystem_kernel.dylib.prev` (md5 `2ad080…`, signal 11)
vs the current full relink `build/bis-curfull/libsystem_kernel.dylib` (md5
`aa2f2a…`, signal 4), outside the exonerated set (the 27-object delta of steps
2–14 + libsimple `lock.c.o`).

### Method

`llvm-nm -S --defined-only` on both dylibs for the symbol sets; a relink of the
current side with `ld64 -map` (`build/prev-cur-diff/cur.map`) for the
symbol→object attribution and symbol sizes; then a per-symbol byte compare of
`__text` (same-size bytes at each symbol's own address in each dylib). Artifacts:
`build/prev-cur-diff/{prev.nm,cur.nm,cur.map,per-object.csv}`.

### Symbol diff (prev → cur)

| metric | value |
| --- | --- |
| defined symbols | prev 2218 → cur 2639 |
| added | **387** (265 `___MIG_check__Reply__*` + 122 other) |
| removed | **6** (`_sys_mac_syscall`, `_sys_thread_selfusage`, `_fork_failed_sockets`, `___darling_fork_failed_consume`, `_handle_hv_vmm_present`, `_handle_proc_translated`) |
| common | 2203 |
| common, changed address | 2203 (universal — `__text` shifts 0x1610→0xf80; layout, **not** evidence) |
| common, changed **bytes** | **1940 symbols / 397242 bytes** |
| exported `T` | 1331 → 1332 (net **+1**) |
| local `t` | 725 → 1141 (+416, of which 265 MIG-check) |

The ~4-byte diffs in the `.S.o` syscall stubs are the 32-bit relative
`call`/`jmp` displacements (layout), not code changes; the ranking below counts
only symbols with >8 differing bytes.

### Attribution: object → changed bytes (non-exonerated, top)

| object | subst bytes | subst syms | note |
| --- | --- | --- | --- |
| `emulation.dir/.../darlingserver/src/rpc.c.o` | 119918 | 161 | generated darlingserver RPC wrapper |
| `libsyscall_64.dir/mach/task-x86_64-User.c.o` | 24529 | 61 | MIG User (61 MIG-check) |
| `libsyscall_64.dir/mach/mach_port-x86_64-User.c.o` | 14433 | 40 | MIG User (40) |
| `libsyscall_64.dir/mach/thread_act-x86_64-User.c.o` | 13720 | 30 | MIG User (30) |
| `libsyscall.dir/wrappers/spawn/posix_spawn.c.o` | 11016 | 63 | non-delta spawn wrapper |
| `libsyscall_64.dir/mach/mach_host-x86_64-User.c.o` | 10701 | 28 | MIG User (28) |
| `libsyscall_64.dir/mach/host_priv-x86_64-User.c.o` | 10031 | 23 | MIG User (23) |
| `libsyscall_64.dir/mach/mach_vm-x86_64-User.c.o` | 9578 | 22 | MIG User (22) — secondary |
| `libsyscall_64.dir/mach/vm_map-x86_64-User.c.o` | 7599 | 17 | MIG User (17) |
| `libsyscall.dir/wrappers/libproc/libproc.c.o` | 5231 | 57 | non-delta libproc wrapper |

Crossed out (exonerated, still show diff): `simple.c.o` (8984 B), `obj10.o`
`posix_spawn.c.o` (3314 B), `execve.c.o` (2857 B), libsimple `lock.c.o`
(2566 B), `file_handle.c.o` (2037 B), `workq_kernreturn.c.o` (1832 B), and the
rest of the 23 delta `objN.o`.

### Ranked candidate list (proof per line)

1. **`rpc.c.o`** — 119918 B / 161 syms. Top: `_dserver_rpc_hooks_receive_message`
   (1957 B), `_dserver_rpc_explicit_kqchan_mach_port_open` (1788 B),
   `_dserver_rpc_explicit_debug_list_messages` (1751 B). Disassembly of
   `_dserver_rpc_explicit_checkin` differs (prev `subq $0x148,%rsp` vs cur
   `subq $0x1b0,%rsp`) — a real recompile, not layout.
2. **`task-x86_64-User.c.o`** — 24529 B / 61 syms. Top: `_task_swap_exception_ports`
   (1099 B), `_task_get_exception_ports` (1022 B), `_task_get_exception_ports_info`
   (905 B).
3. **`mach_port-x86_64-User.c.o`** — 14433 B / 40 syms. Top:
   `__kernelrpc_mach_port_peek` (654 B), `__kernelrpc_mach_port_get_attributes`
   (589 B).
4. **`thread_act-x86_64-User.c.o`** — 13720 B / 30 syms. Top:
   `_thread_swap_exception_ports` (1098 B), `_thread_get_exception_ports`
   (1023 B).
5. **`posix_spawn.c.o` (wrappers/spawn)** — 11016 B / 63 syms. Top: `_posix_spawn`
   (1369 B), `_posix_spawnattr_setmacpolicyinfo_np` (779 B).
6. **`mach_host-x86_64-User.c.o`** — 10701 B / 28 syms. Top: `_host_info`
   (578 B), `_host_statistics64` (576 B).
7. **`host_priv-x86_64-User.c.o`** — 10031 B / 23 syms.
8. **`mach_vm-x86_64-User.c.o`** — 9578 B / 22 syms (secondary; 22 MIG-check in
   both post-`.prev` snapshots).
9. **`vm_map-x86_64-User.c.o`** — 7599 B / 17 syms.
10. **`libproc.c.o`** — 5231 B / 57 syms.

### Verdict

**The diff outside the exonerated set is NOT empty.** The largest content change
is the generated darlingserver **`rpc.c.o`** (161 functions, ~120 KB), followed
by the regenerated **MIG User/Server** objects (task, mach_port, thread_act,
mach_host, host_priv, mach_vm, vm_map). These are the next dial candidates; the
top of the list is `rpc.c.o`. Fixing is a separate task; this section only
localizes.

Repro:
```
# map + per-symbol byte diff (artifacts in $DARLING_BUILD_DIR/prev-cur-diff):
sh "$DARLING_BUILD_DIR/prev-cur-diff/cur-link.sh"        # relink cur with -map
python3 "$DARLING_BUILD_DIR/prev-cur-diff/final.py"      # prints per-object table
```

## Outside the set: dial of the content-list top two (rpc.c.o, task-x86_64-User.c.o)

Follow-up to the prev-vs-cur content diff. The ranked list's top two objects are
dialled here. Both are **generated** objects, so the trio's "swap in the
pre-change object" mechanic does not apply directly; the isolation method for a
generated object is: obtain the pre-regression object and relink with it. Where
no pre-regression object exists on hand, the dial is a **no-op** and the proof is
the md5/git identity of the only available copy against the current one (there is
no observable before/after, so no run is taken — same rule as the mach_vm/rpc.c
no-ops above).

### Anchor run (current full relink, all 27 delta objects current)

`step.sh curfull2 600` (no revert files), fresh staging:

- `chrome-wl-curfull2.log`:
  ```
  DYLIB curfull2 md5=62151df260bb90f3252ef41e56244263 objects=27 reverted=0
  [darling-mldr] FATAL signal 4 (code=5) at addr=0x65d5aaeb237
  [launch] GUEST-EXIT pid=43126 status=0x4 t=49s
  WRAPPER_RC=132
  WRAPPER_DURATION=86s TIMEOUT=600s
  staged md5=62151df260bb90f3252ef41e56244263 installed md5=62151df260bb90f3252ef41e56244263
  ```

The current death character is unchanged: `FATAL signal 4 (code=5)`,
`GUEST-EXIT status=0x4`, `WRAPPER_RC=132`, staged md5 == installed md5. Both
no-op dials below leave the dylib byte-identical to this `62151df2…` build, so
this run is their scenario run.

### Dial 1 — `rpc.c.o` (generated darlingserver RPC wrapper) — NO-OP

`rpc.c` is produced by the `generate-rpc-wrapper` script during the build; it has
no pre-regression source on hand and emptying it is overwritten by the generator.
The only source copy on hand is byte-identical to the current one, and the
nov30 snapshot (`build/ulock-bisect/mig-obj-nov30/`) contains no `rpc.c.o` at
all — there is no pre-change object to swap in.

- source copies on hand: `build/dserver/generated-rpc/src/rpc.c`
  md5 `a9367b80f9704b86e0d891e761a9eef3` (the only copy; the `build/src/...` path
  is absent)
- current objects: `emulation.dir/.../rpc.c.o` md5 `4800e5011fa9734d7e180af9e42ed90f`,
  `mldr_dserver_rpc.dir/.../rpc.c.o` md5 `421569e68f7915246dbe4c456d2fbbb2`,
  `mldr32_dserver_rpc.dir/.../rpc.c.o` md5 `496293eef70ce5a6b5aaa351c0410f4a`
- nov30 `rpc.c.o`: **absent** from `mig-obj-nov30/`

Verdict: **no-op (why: no pre-regression object or source on hand; the generated
source is identical and the generator overwrites edits).** Not exonerated, not
proven carrier — untestable with on-hand artifacts. The dialled dylib would be
byte-identical to the anchor `62151df2…`, which dies `signal 4 / RC 132`.

### Dial 2 — `task-x86_64-User.c.o` (MIG User) — NO-OP

The MIG `.defs` are unchanged between the pre-refresh commit and HEAD
(`git -C src/external/xnu diff --name-only 95c2e60..HEAD -- '*.defs'` -> 0
files), and the nov30 object is byte-identical to the current one, so a relink
from the current tree reproduces the same object — there is no pre-regression
object to swap in. The content change vs `.prev` is the MIG-check regeneration
(`___MIG_check__Reply__*`: `.prev` 0 -> cur 265, `llvm-nm`), which is a property
of the prebuilt mig tool (`build-host-tools/migcom/migcom`, a fixed binary with
no source in the tree); the pre-refresh mig is not on hand.

- current object md5 `f253495fe8da3e705b2e53ee4c04bb67`
  (`build/src/external/xnu/.../libsyscall_64.dir/mach/task-x86_64-User.c.o`)
- nov30 copy md5 `f253495fe8da3e705b2e53ee4c04bb67` (`mig-obj-nov30/`) — **equal**
- `.defs` changed 95c2e60..HEAD: 0; xnu files changed 95c2e60..HEAD: 3
  (`simple.c`, `file_handle.c`, `workq_kernreturn.c`), none a mig source

Verdict: **no-op (why: nov30 object == current object, `.defs` unchanged, and the
only content delta vs `.prev` is the mig-tool MIG-check regeneration whose old
tool is unavailable).** Not exonerated, not proven carrier — untestable with
on-hand artifacts. The dialled dylib would be byte-identical to the anchor
`62151df2…`, which dies `signal 4 / RC 132`.

### Verdict of the two dials

Both top-two candidates are **no-ops**: neither has a pre-regression object on
hand (rpc.c.o has no pre-change source/object; task's nov30 object equals
current and its `.defs` are unchanged). The signal-4 death is therefore **not
pinned or exonerated** for either by direct measurement. The next candidates that
**are** replaceable (plain source objects, dialable to `95c2e60` like the trio)
are `posix_spawn.c.o` (wrappers/spawn, 11016 B / 63 syms) and `libproc.c.o`
(wrappers/libproc, 5231 B / 57 syms); the remaining MIG User objects
(mach_port, thread_act, mach_host, host_priv, vm_map) share task's no-op
condition (fixed mig tool). Fixing is a separate task; this section only
localizes.

Repro:
```
sh "$DARLING_BUILD_DIR/ulock-bisect/step.sh" curfull2 600      # anchor, dies signal 4
# no-op proof (rpc.c.o): the only source copy is a9367b80…; nov30 has no rpc.c.o
# no-op proof (task):    md5 nov30 task == md5 cur task == f253495f…; .defs diff 95c2e60..HEAD = 0
```

## Outside the set: dial of the next two replaceable candidates (posix_spawn.c.o, libproc.c.o)

Follow-up to the content-list top two (both no-ops). The ranked list's next two
**replaceable** objects — plain C sources, not MIG User — are dialled here with the
trio mechanic: relink the current 27-object delta set with the candidate object
recompiled from its `95c2e60` source (the Nov 27 dylib state) substituted in, then
take the scenario run and read the death character. Both candidates are **no-ops**:
their `.c` source is byte-identical `95c2e60..HEAD`, so the dialled object — and the
whole relinked dylib — is byte-identical to the anchor.

### Anchor (current full relink, all 27 delta objects current)

`step.sh curfull2 600` (no revert files), fresh staging — `chrome-wl-curfull2.log`:
```
DYLIB curfull2 md5=62151df260bb90f3252ef41e56244263 objects=27 reverted=0
[darling-mldr] FATAL signal 4 (code=5) at addr=0x65d5aaeb237
[launch] GUEST-EXIT pid=43126 status=0x4 t=49s
WRAPPER_RC=132
WRAPPER_DURATION=86s TIMEOUT=600s
staged md5=62151df260bb90f3252ef41e56244263 installed md5=62151df260bb90f3252ef41e56244263
```
Death character: `FATAL signal 4 (code=5)`, `GUEST-EXIT status=0x4`, `WRAPPER_RC=132`,
staged md5 == installed md5. Both dials below relink to a dylib byte-identical to this
`62151df2…` build, so this run is their scenario run — a byte-identical binary has no
observable before/after, the same rule as the top-two no-ops.

### Dial 1 — `posix_spawn.c.o` (wrappers/spawn) — NO-OP

- source `libsyscall/wrappers/spawn/posix_spawn.c`: `95c2e60` md5
  `bc3f6f07d592c81068f8a4bc9c1a2808` == HEAD md5 `bc3f6f07d592c81068f8a4bc9c1a2808`;
  `git -C src/external/xnu diff 95c2e60..HEAD -- libsyscall/wrappers/spawn/posix_spawn.c`
  -> 0 lines
- object `.../libsyscall.dir/wrappers/spawn/posix_spawn.c.o` recompiled from the
  `95c2e60` source, relinked with the 27 current delta objects: dialled dylib md5
  `62151df260bb90f3252ef41e56244263` == anchor `62151df2…`

Verdict: **no-op (why: the `95c2e60` source is byte-identical to HEAD, so the dialled
object and the relinked dylib are byte-identical to the anchor `62151df2…`; no
observable before/after).** Not exonerated, not proven carrier. The `.prev`-vs-cur
content delta attributed to this object therefore originates outside the `.c` file (a
header or the toolchain), which the trio cannot dial.

### Dial 2 — `libproc.c.o` (wrappers/libproc) — NO-OP

- source `libsyscall/wrappers/libproc/libproc.c`: `95c2e60` md5
  `10b83768608c58a831f279772a8c2b00` == HEAD md5 `10b83768608c58a831f279772a8c2b00`;
  `git -C src/external/xnu diff 95c2e60..HEAD -- libsyscall/wrappers/libproc/libproc.c`
  -> 0 lines
- object `.../libsyscall.dir/wrappers/libproc/libproc.c.o` recompiled from the
  `95c2e60` source, relinked with the 27 current delta objects: dialled dylib md5
  `62151df260bb90f3252ef41e56244263` == anchor `62151df2…`

Verdict: **no-op (why: identical to Dial 1 — `95c2e60` source == HEAD, dialled dylib
byte-identical to the anchor `62151df2…`).** Not exonerated, not proven carrier; the
content delta is outside the `.c` file.

### Verdict of the two dials

Both replaceable (plain-source) candidates of the content list are **no-ops**: neither
has a pre-regression `.c` on hand (`95c2e60` == HEAD for both), so the trio cannot
isolate them. The remaining content-list objects (thread_act, mach_host, host_priv,
vm_map — MIG User) share the fixed-migcom no-op condition and are not dialled. The
signal-4 death is therefore **not pinned or exonerated** by these two dials; the
`.prev`-vs-cur delta attributed to posix_spawn/libproc comes from a non-`.c` input
(header or toolchain). Fixing is a separate task; this section only localizes.

Repro:
```
sh "$DARLING_BUILD_DIR/ulock-bisect/step.sh" curfull2 600      # anchor, dies signal 4
# no-op proof (posix_spawn): git -C src/external/xnu diff 95c2e60..HEAD -- libsyscall/wrappers/spawn/posix_spawn.c -> 0
# no-op proof (libproc):     git -C src/external/xnu diff 95c2e60..HEAD -- libsyscall/wrappers/libproc/libproc.c -> 0
# dial build: relink-libsystem-kernel-objs.sh <out> <27 delta objs> <wrapper obj> -> dylib md5 == 62151df2…
```

## fault-site pinpoint: the signal-4 death is `__os_unfair_lock_recursive_abort+0x7`

The death is named from the guest RIP the mldr already prints under
`MLDR_ABORT_TRACE=1` — no diagnostic SIGILL/SIGTRAP run was needed. Every scenario
log carries the RIP and a symbolic frame around its `FATAL signal 4` line, and the
frame is in **libsystem_platform.dylib**, not libsystem_kernel: the death is the ud2
of the os_unfair_lock recursive-lock abort.

### Log citation (guest RIP)

`chrome-wl-curfull2.log` (anchor `curfull2`, dies signal 4):
```
15167: [darling-mldr] genuine SIGILL (ud2, not a patched trampoline) at libsystem_platform.dylib+0x8237 rip=0x65d5aaeb237 rax=0x1
15187: [darling-mldr] FATAL signal 4 (code=5) at addr=0x65d5aaeb237
15189:   rip=0x0000065d5aaeb237  rax=0x0000000000000001  rbx=0x0000065d6b7e47a0
15194: [darling-mldr] fatal stack: signal=4 rip=0x65d5aaeb237 addr=0x65d5aaeb237
15195: [darling-mldr]   at libsystem_platform.dylib+0x8237 rip=0x65d5aaeb237
15196: [darling-mldr]   at libsystem_platform.dylib+0x257a rip=0x65d5aae557a
```
The same `+0x8237` frame is in `chrome-wl-curfull.log` (rip=0x171c91aeb237) and
`chrome-wl-allbase.log` (rip=0x12f6f66eb237): three runs, three ASLR slides, one
offset. `rip − 0x8237` is page-aligned in all three (0x…ae3000, 0x…ae3000,
0x…6e3000), so the module-relative offset is 0x8237 in every run.

### Symbolization (llvm-nm + objdump on the staged dylib)

The staged dylib is byte-identical to the overlay dylib it is copied from — md5
`87f8705f5adfba1559b6ebbe562a45dc` for both
`overlay/usr/lib/system/libsystem_platform.dylib` and
`$DARLING_BUILD_DIR/gui/staged-overlay/usr/lib/system/libsystem_platform.dylib`.
`llvm-nm --numeric-sort` puts the enclosing symbol at 0x8230:
```
0000000000008230 T __os_unfair_lock_recursive_abort
0000000000008240 T __os_unfair_lock_unowned_abort
```
`0x8237 − 0x8230 = 0x7`, and `llvm-objdump -d` shows the byte at 0x8237 is the ud2:
```
0000000000008230 <__os_unfair_lock_recursive_abort>:
    8230: 55              pushq %rbp
    8231: 48 89 e5        movq  %rsp, %rbp
    8234: 89 7d fc        movl  %edi, -0x4(%rbp)
    8237: 0f 0b           ud2
```
The caller frame `+0x257a` is `__os_unfair_lock_lock_slow+0xfa`; the call site is
`0x2575: callq 0x8230 <__os_unfair_lock_recursive_abort>` (return 0x257a). The lock
argument `rdi=0x307` is the corrupted lock word the run logged
(`lock word @0x65d6b7e47a0: 0000000100000307 …`).

### Verdict

**Death site: `__os_unfair_lock_recursive_abort+0x7` — the ud2 at
`libsystem_platform.dylib+0x8237`, reached from `__os_unfair_lock_lock_slow+0xfa`.**
Signal 4 (code=5) is that ud2: the os_unfair_lock recursive-lock / corruption abort,
in libsystem_platform, not libsystem_kernel. The `+0x257a`/`+0x2814` frames and the
libsystem_kernel frames above them (`+0x4847f`, `+0x3b7d6`) are the lock's callers,
not the death. This localizes the death; it does not fix it.

Repro:
```
# 1. guest RIP from any MLDR_ABORT_TRACE=1 scenario log:
grep -n -m 3 'libsystem_platform.dylib+0x8237' "$DARLING_BUILD_DIR/chrome-wl-curfull2.log"
# 2. symbolize on the staged dylib (byte-identical to overlay, md5 87f8705f…):
D="$DARLING_BUILD_DIR/gui/staged-overlay/usr/lib/system/libsystem_platform.dylib"
llvm-nm --numeric-sort "$D" | grep -E '^0*8[0-9a-f]{3} '
llvm-objdump -d --start-address=0x8230 --stop-address=0x8240 "$D"
# 3. anchor run that produces the log:
sh "$DARLING_BUILD_DIR/ulock-bisect/step.sh" curfull2 600
```

## ulock caller chain

### Full fatal stack (anchor `chrome-wl-curfull2.log`)

```
[darling-mldr] fatal stack: signal=4 rip=0x65d5aaeb237 addr=0x65d5aaeb237
[darling-mldr]   at libsystem_platform.dylib+0x8237 rip=0x65d5aaeb237
[darling-mldr]   at libsystem_platform.dylib+0x257a rip=0x65d5aae557a
[darling-mldr]   at libsystem_platform.dylib+0x2814 rip=0x65d5aae5814
[darling-mldr]   at 0x65d5b8dfe42 <unknown> rip=0x65d5b8dfe42
[darling-mldr]   at 0x65d5c06ceeb <unknown> rip=0x65d5c06ceeb
[darling-mldr]   at 0x65d5c06cdd6 <unknown> rip=0x65d5c06cdd6
[darling-mldr]   at 0x65d5ce61f95 <unknown> rip=0x65d5ce61f95
[darling-mldr]   at 0x65d5cfe1286 <unknown> rip=0x65d5cfe1286
[darling-mldr]   at 0x65d5cfe087e <unknown> rip=0x65d5cfe087e
[darling-mldr]   at 0x65d5d8a8b91 <unknown> rip=0x65d5d8a8b91
[darling-mldr]   at 0x65d5d8a89d2 <unknown> rip=0x65d5d8a89d2
[darling-mldr]   at 0x65d5d8a8567 <unknown> rip=0x65d5d8a8567
[darling-mldr]   at dyld+0x50f43 rip=0x828a22f43
[darling-mldr]   at dyld+0x5129f rip=0x828a2329f
[darling-mldr]   at dyld+0x36c54 rip=0x828a08c54
[darling-mldr]   at dyld+0x32e24 rip=0x828a04e24
[darling-mldr]   at dyld+0x32f39 rip=0x828a04f39
[darling-mldr]   at dyld+0xa460 rip=0x8289dc460
[darling-mldr]   at dyld+0x27511 rip=0x8289f9511
[darling-mldr]   at libdyld.dylib+0x45f6 rip=0x65d5a9d55f6
[darling-mldr]   at libdyld.dylib+0x448f rip=0x65d5a9d548f
[darling-mldr]   at 0x82774679c <unknown> rip=0x82774679c
[darling-mldr]   at libdyld.dylib+0xf9c1 rip=0x65d5a9e09c1
[darling-mldr]   at 0x1 <unknown> rip=0x1
```

The same `+0x8237`/`+0x257a`/`+0x2814` frame set is reproduced by the curfull and allbase runs (three runs, three ASLR slides, one offset). The vmmap in the log maps every `0x65d5b8dfe42`..`0x65d5d8a8567` frame into the Chrome framework image at base `0x65d5b77e000`.

### Per-frame symbolization (nearest symbol at or below offset, `llvm-nm --numeric-sort`)

MD5 identity of the staged vs installed images used for symbolization:
- `libsystem_platform.dylib` (staged == installed): `87f8705f5adfba1559b6ebbe562a45dc`
- `dyld` (staged == installed): `b8df2a76420adc9c6bfbc36282cdc6f5`
- `libdyld.dylib` (staged == installed): `fe6134f1efd662c7dbb8cbe7cf9a2945`
- Chrome framework (single copy, no staged twin): `300eea749d6b20f379726418c7145146`

| frame | module | offset | symbol (llvm-nm) | delta |
|---|---|---|---|---|
| 1 | libsystem_platform | 0x8237 | `__os_unfair_lock_recursive_abort` | +0x7 (ud2) |
| 2 | libsystem_platform | 0x257a | `__os_unfair_lock_lock_slow` | +0xfa |
| 3 | libsystem_platform | 0x2814 | `_os_unfair_lock_lock_with_options` | +0xc4 |
| 4 | Chrome framework | 0x161e42 | `_ChromeMain` (only defined text symbol) | +0x15de62 |
| 5 | Chrome framework | 0x8eeeeb | `_ChromeMain` | +0x8eaf0b |
| 6 | Chrome framework | 0x8eedd6 | `_ChromeMain` | +0x8eadf6 |
| 7 | Chrome framework | 0x16e3f95 | `_ChromeMain` | +0x16dffb5 |
| 8 | Chrome framework | 0x1863286 | `_ChromeMain` | +0x185f2a6 |
| 9 | Chrome framework | 0x186287e | `_ChromeMain` | +0x185e89e |
| 10 | Chrome framework | 0x212ab91 | `_ChromeMain` | +0x2126bb1 |
| 11 | Chrome framework | 0x212a9d2 | `_ChromeMain` | +0x21269f2 |
| 12 | Chrome framework | 0x212a567 | `_ChromeMain` | +0x2126587 |
| 13 | dyld | 0x50f43 | `ImageLoaderMachO::doModInitFunctions` | +0x713 |
| 14 | dyld | 0x5129f | `ImageLoaderMachO::doInitialization` | +0x3f |
| 15 | dyld | 0x36c54 | `ImageLoader::recursiveInitialization` | +0x394 |
| 16 | dyld | 0x32e24 | `ImageLoader::processInitializers` | +0x134 |
| 17 | dyld | 0x32f39 | `ImageLoader::runInitializers` | +0x89 |
| 18 | dyld | 0xa460 | `dyld::runInitializers` | +0x60 |
| 19 | dyld | 0x27511 | `_dlopen_internal` | +0x501 |
| 20 | libdyld | 0x45f6 | `dlopen_internal` | +0x136 |
| 21 | libdyld | 0x448f | `_dlopen` | +0x1f |
| 22 | (unknown module) | 0x82774679c | (no vmmap entry captured) | — |
| 23 | libdyld | 0xf9c1 | `_start` | +0x1 |
| 24 | (unknown) | 0x1 | (no module) | — |

The Chrome framework is stripped: `llvm-nm --defined-only` reports only three text symbols (`_ChromeMain`, `_ChromeAppModeStart_v8`, `_ChromeWebAppShortcutCopierMain`), so frames 4-12 cannot be named below `_ChromeMain`; the offsets are too large for that to be meaningful. The death is therefore not pinned to a named guest symbol by Step 1 alone.

### Lock history (one instrumented run, `chrome-wl-ulockhist.log`)

Instrumented build: `libsystem_platform.dylib` rebuilt from `src/external/libplatform/src/os/lock.c` with an acquirer-tracking table (record on lock, clear on unlock) and a `ULOCK-RECURSIVE` diagnostic printed to stderr before the ud2. Staged == installed md5 `3d0f262700a99bef61fb15b998df3bb7`. Death character preserved:

    [darling-mldr] FATAL signal 4 (code=5) at addr=0x1aea020eb187
    [launch] GUEST-EXIT pid=78017 status=0x4 t=27s
    WRAPPER_RC=132

Instrumented stderr line captured in the log:

    ULOCK-RECURSIVE lock=0x1aea12f647a0 self=0x307 first_caller=0x1aea037ece22 current_caller=0x1aea020e5d39

Interpretation:
- the lock word is owned by thread `0x307` when the same thread re-enters `_os_unfair_lock_lock_slow` (rdi=0x307, the recursive-abort argument);
- `first_caller=0x1aea037ece22` is the return address recorded at the first successful acquisition, i.e. the site that took the lock and did not release it. In the Chrome framework (base `0x1aea02efe000`) that is offset `0x8eee22`, inside the function beginning at `0x8eee10` (the `os_unfair_lock_lock` call is the `callq` at `0x8eee1d`, return address `0x8eee22`);
- `current_caller=0x1aea020e5d39` is `libsystem_platform`'s own `_os_unfair_lock_lock_with_options+0xc9` (the caller of the slow path), not a guest site;
- no intervening `_os_unfair_lock_unlock` cleared the entry for this lock address, so the first acquisition was never released before the recursive re-lock.

### Verdict

Step 1 alone does not name a guest symbol: the Chrome framework is stripped and frames 4-12 resolve only to `_ChromeMain`. The lock history (Step 2) supplies the missing fact: the lock is first acquired by the function at Chrome-framework offset `0x8eee10` (call site `0x8eee1d`, return `0x8eee22`), thread `0x307`, lock `0x1aea12f647a0`, and is re-locked by the same thread without an intervening unlock, producing `__os_unfair_lock_recursive_abort+0x7` (ud2 at `libsystem_platform+0x8237`). That function is also the one whose return address `0x8eeeeb` appears as frame 5 of the fatal stack, i.e. the recursive lock and the abort are in the same Chrome initializer path. The guest site is therefore localized to Chrome-framework offset `0x8eee10` (unnamed in the stripped binary); naming it beyond that offset requires an unstripped Chrome build or symbol file, which is not on hand.

### Repro

    # Step 1 symbolization on the anchor log:
    #   fatal stack at sed -n '15194,15218p' chrome-wl-curfull2.log
    # md5 identity:
    md5 "$DARLING_OVERLAY/usr/lib/system/libsystem_platform.dylib" "$DARLING_BUILD_DIR/gui/staged-overlay/usr/lib/system/libsystem_platform.dylib"
    # Step 2 instrumented run:
    #   libsystem_platform rebuilt from lock.c with acquirer tracking; staged md5 3d0f2627...
    sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" ulockhist 300 MLDR_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1
    #   expect ULOCK-RECURSIVE line and FATAL signal 4 / GUEST-EXIT status=0x4 / WRAPPER_RC=132
## ulock op-history

### Instrumentation

Branch `task/ulock-op-history` (base: local `pr-arm64` at `4ba0e1e58`). Extended the `ulockhist` acquirer table in `src/external/libplatform/src/os/lock.c` to log every `os_unfair_lock_lock/lock_with_options/trylock/unlock` (and `_no_tsd` variants) to stderr as:

    ULOCK-OP op=<op> addr=<addr> tid=<tid> caller=<caller>

Logging uses async-signal-safe `write(2)` (not `fprintf`) because stdio locks deadlock inside lock-path instrumentation. The `ULOCK-RECURSIVE` line (first_caller/current_caller) is retained. Built into `libsystem_platform.dylib`, staged == overlay md5 `3c3fadcb090d70006055175984c263d9`.

### One instrumented run

    env DARLING_SRC_DIR="$DARLING_SRC_DIR" DARLING_OVERLAY="$DARLING_OVERLAY" DARLING_BUILD_DIR="$DARLING_BUILD_DIR" \
        CHROME_APP="$CHROME_APP" \
        XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" WAYLAND_DISPLAY="$WAYLAND_DISPLAY" DARLING_GUEST_EXPOSE="$XDG_RUNTIME_DIR" \
        sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" ulockophist2 300 MLDR_ABORT_TRACE=1 DYLD_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1

Log: `$DARLING_BUILD_DIR/chrome-wl-ulockophist2.log` (not committed; build artifact). Death character preserved:

    [darling-mldr] FATAL signal 4 (code=5) at addr=0x3051e52eb1a7
    [launch] GUEST-EXIT pid=63912 status=0x4 t=27s
    WRAPPER_RC=132
    WRAPPER_DURATION=77s TIMEOUT=300s

`md5 staged==installed` (same path after copy): `3c3fadcb090d70006055175984c263d9`. Git head recorded in log provenance: `a47dbcfb184c3dd7eb33868ee1b908ed411617a3` (pre-ff-merge base; instrumented dylib built from this task branch's libplatform commit, see repro).

### Full op sequence on fatal lock `0x3051f60047a0` (thread 0x307)

Every `ULOCK-OP` line for addr `0x3051f60047a0` in the log, in order (grep `f60047a0`):

    15360:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e688ce22
    15361:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e688ce22
    15362:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05
    15363:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05
    15364:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05
    15365:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05
    15366:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05
    15367:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05
    15368:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05
    15369:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05
    15370:ULOCK-OP op=lock    addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffe42
    15371:ULOCK-RECURSIVE lock=0x3051f60047a0 self=0x307 first_caller=0x3051e688ce22 current_caller=0x3051e52e5db7

No `ULOCK-OP op=unlock addr=0x00003051f60047a0 ...` appears anywhere in the log (grep count for that addr is exactly the 12 lines above + stack/memory dump mentions of the value). There are 202 `ULOCK-OP` lines total in the log; all others are on different lock addresses and show balanced lock/unlock pairs.

### Caller symbolization (Chrome framework base 0x3051e5f9e000)

| op | caller | Chrome fw offset | note |
|---|---|---:|---|
| trylock | 0x3051e688ce22 | 0x8eee22 | same init site as prior `ulockhist` first_caller (ChromeFW+0x8eee10, call at 0x8eee1d) |
| trylock | 0x3051e60ffd05 | 0x3201d05 | 8x, same thread |
| lock (recursive) | 0x3051e60ffe42 | 0x161e42 | fatal-stack frame 4; enters slow path -> ud2 |

Fatal stack (verbatim):

    [darling-mldr] fatal stack: signal=4 rip=0x3051e52eb1a7 addr=0x3051e52eb1a7
    [darling-mldr]   at libsystem_platform.dylib+0x81a7 rip=0x3051e52eb1a7
    [darling-mldr]   at libsystem_platform.dylib+0x2ac0 rip=0x3051e52e5ac0
    [darling-mldr]   at libsystem_platform.dylib+0x2db7 rip=0x3051e52e5db7
    [darling-mldr]   at 0x3051e60ffe42 <unknown> rip=0x3051e60ffe42
    [darling-mldr]   at 0x3051e688ceeb <unknown> rip=0x3051e688ceeb
    [darling-mldr]   at 0x3051e688cdd6 <unknown> rip=0x3051e688cdd6
    ...

`+0x81a7` in this instrumented build is `__os_unfair_lock_recursive_abort+0x7` (`nm` shows `__os_unfair_lock_recursive_abort` at 0x81a0); the ud2/signal-4/code=5 character is preserved.

### Verdict (lens selection)

**(a) Honest recursion in Chrome init code as it executes on Darling — supported.** Evidence: the full op history for the fatal lock shows only `trylock`/`lock` from the same thread (0x307) and **no `unlock`** of that address in the entire 202-op log. The recursive `lock` comes from ChromeFW+0x161e42, while the first acquisition recorded for the lock is ChromeFW+0x8eee22 (the previously identified init site). The lock word remains owned by tid 0x307 at abort time (`lock word @0x3051f60047a0: 0000000100000307 ... ok=1111 rdi=0x307`). This rules out an unlock that happened but was missed by this instrumentation *inside this libsystem_platform image* (every lock/unlock entry point in os_unfair_lock is instrumented).

**(b) Unlock missed by instrumentation (second unlock copy in another module) — not supported by this run.** No unlock for 0x3051f60047a0 observed; if another module unlocked the lock word directly, the lock word would not still be owned by 0x307. It is still owned.

**(c) Lock-word address collision / reuse — not supported by this run.** No unlock/relock cycle on the address; the address is first seen as trylock by 0x8eee22 and stays owned until recursive abort. No evidence of address reuse.

Next step (not done here): explain why Chrome init re-enters the 0x8eee10/0x161e42 path on the same lock under Darling (dyld init order / re-entry / run-once guard behavior) — fix-lens, separate task.

### Repro

    # Build instrumented libsystem_platform from task/ulock-op-history libplatform commit
    git -C "$DARLING_SRC_DIR/src/external/libplatform" rev-parse HEAD  # 592d4ee...
    ninja -C "$DARLING_BUILD_DIR" libsystem_platform.dylib
    cp "$DARLING_BUILD_DIR/src/external/libplatform/libsystem_platform.dylib" \
       "$DARLING_BUILD_DIR/gui/staged-overlay/usr/lib/system/libsystem_platform.dylib"
    cp "$DARLING_BUILD_DIR/src/external/libplatform/libsystem_platform.dylib" \
       "$DARLING_OVERLAY/usr/lib/system/libsystem_platform.dylib"
    md5 "$DARLING_BUILD_DIR/gui/staged-overlay/usr/lib/system/libsystem_platform.dylib" \
        "$DARLING_OVERLAY/usr/lib/system/libsystem_platform.dylib"  # expect 3c3fadcb...

    # Run (needs Wayland socket exposed; chrome-wl-run.sh does not overwrite existing log)
    env DARLING_SRC_DIR="$DARLING_SRC_DIR" DARLING_OVERLAY="$DARLING_OVERLAY" DARLING_BUILD_DIR="$DARLING_BUILD_DIR" \
        CHROME_APP="$CHROME_APP" \
        XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" WAYLAND_DISPLAY="$WAYLAND_DISPLAY" DARLING_GUEST_EXPOSE="$XDG_RUNTIME_DIR" \
        sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" ulockophist2 300 \
        MLDR_ABORT_TRACE=1 DYLD_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1

    # Verify
    grep -n "ULOCK-OP\|ULOCK-RECURSIVE\|FATAL signal 4\|WRAPPER_RC" "$DARLING_BUILD_DIR/chrome-wl-ulockophist2.log"
## ulock re-entry caller

### Scope

Branch `task/ulock-reentry-caller` (base: local `pr-arm64` at `0f2c2cc80e`, ff-merged as requested). Analysis is from the existing `chrome-wl-ulockophist2.log` (no extra run; the fatal stack is 24 frames, not elided above 0x688cdd6 — it continues through dyld). No fix.

### Artifacts read

- `$DARLING_BUILD_DIR/chrome-wl-ulockophist2.log`: 15841 lines, 202 `ULOCK-OP`, 1 `ULOCK-RECURSIVE`, fatal stack + vmmap + DYLD_PRINT_SEGMENTS.
- Chrome framework image (staged/overlay, same build): `.../Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework`, stripped (only `_ChromeMain` exported); disassembled with `llvm-objdump -d`.

### Fatal stack (verbatim, log 15401+)

    [darling-mldr] fatal stack: signal=4 rip=0x3051e52eb1a7 addr=0x3051e52eb1a7
    [darling-mldr]   at libsystem_platform.dylib+0x81a7 rip=0x3051e52eb1a7
    [darling-mldr]   at libsystem_platform.dylib+0x2ac0 rip=0x3051e52e5ac0
    [darling-mldr]   at libsystem_platform.dylib+0x2db7 rip=0x3051e52e5db7
    [darling-mldr]   at 0x3051e60ffe42 <unknown> rip=0x3051e60ffe42  (ChromeFW+0x161e42)
    [darling-mldr]   at 0x3051e688ceeb <unknown> rip=0x3051e688ceeb  (ChromeFW+0x8eeeeb)
    [darling-mldr]   at 0x3051e688cdd6 <unknown> rip=0x3051e688cdd6  (ChromeFW+0x8eedd6)
    [darling-mldr]   at 0x3051e7681f95 <unknown> rip=0x3051e7681f95
    [darling-mldr]   at 0x3051e7801286 <unknown> rip=0x3051e7801286
    [darling-mldr]   at 0x3051e780087e <unknown> rip=0x3051e780087e
    [darling-mldr]   at 0x3051e80c8b91 <unknown> rip=0x3051e80c8b91
    [darling-mldr]   at 0x3051e80c89d2 <unknown> rip=0x3051e80c89d2
    [darling-mldr]   at 0x3051e80c8567 <unknown> rip=0x3051e80c8567
    [darling-mldr]   at dyld+0x50f43 rip=0x827a6ef43
    ... dyld/libdyld tail ...

Frame above 0x688cdd6 (frame 5) is 0x688ceeb = ChromeFW+0x8eeeeb, inside the same run-once init function 0x8eee10 (see disassembly). Frame 4 is 0x60ffe42 = ChromeFW+0x161e42, inside the spin-then-blocking-lock helper 0x161ce0. No elided Chrome frames above 0x688cdd6 in the printed stack; frame 7-12 continue in ChromeFW, frame 13 enters dyld.

### Disassembly (llvm-objdump, ChromeFW)

`0x8eedc0` — calls the run-once init twice:

    8eedc0: pushq %rbp; movq %rsp,%rbp; pushq %rbx; pushq %rax
    8eedc6: callq 0x8eee10 <_ChromeMain+0x8eae30>   ; 1st call, ret -> 0x8eedcb
    8eedcb: movl %eax,%ebx; shlq $0x20,%rbx
    8eedd1: callq 0x8eee10 <_ChromeMain+0x8eae30>   ; 2nd call, ret -> 0x8eedd6  <= frame 6
    8eedd6: movq 0xe8b433b(%rip),%rcx  ## 0xf1a3118 ...
    ...

`0x8eee10` — run-once init guarded by lock at `0x100667a0` (guard byte at `0x100667a4`):

    8eee10: pushq %rbp; movq %rsp,%rbp; pushq %rbx; pushq %rax
    8eee16: leaq 0xf777983(%rip),%rdi  ## 0x100667a0
    8eee1d: callq 0xdbbf002            ## os_unfair_lock_trylock stub
    8eee22: testb %al,%al              ## <= first_caller / trylock return site
    8eee24: je 0x8eeedf                ## on trylock fail -> spin/block path
    8eee2a: cmpb $0x1,0xf777973(%rip)  ## guard 0x100667a4 == 1?
    8eee31: jne 0x8eee89               ## not initialized -> init
    ... fast PRNG path ...
    8eee7b: callq 0xdbbeffc            ## os_unfair_lock_unlock stub
    8eee80: movl %ebx,%eax; ... ret
    ...
    8eeedf: leaq 0xf7778ba(%rip),%rdi  ## 0x100667a0
    8eeee6: callq 0x161ce0             ## spin-then-blocking-lock helper
    8eeeeb: jmp 0x8eee2a               ## <= frame 5 (return site)

`0x161ce0` — spin on `os_unfair_lock_trylock` then `os_unfair_lock_lock_with_options`:

    161cfd: movq %rbx,%rdi
    161d00: callq 0xdbbf002            ## trylock stub
    161d05: testb %al,%al              ## <= 8x trylock callers in op log
    161d07: jne 0x161e47               ## acquired -> ret
    ... pause/spin backoff ...
    161d38: jl 0x161cfd                ## spin loop
    ... fallback ...
    161e38: movl $0x50000,%esi         ## options
    161e3d: callq 0xdbc0664            ## os_unfair_lock_lock_with_options stub
    161e42: testb %r15b,%r15b          ## <= frame 4 (return site, never reached)

### Full 202 ULOCK-OP (summary by caller/op; full sequence in log)

Total 202 `ULOCK-OP` lines, all tid `0x307`. Grouped:

    52 lock   0x00003051e4e675e5 (lib, not ChromeFW)
    52 unlock 0x00003051e4e67600
    12 lock   0x00003051e52d54a0
    12 unlock 0x00003051e52d5511
    12 lock   0x00003051e52d14a1
    12 unlock 0x00003051e52d19fb
    11 lock   0x00003051e52d5b86
    11 unlock 0x00003051e52d5bbf
     8 trylock 0x00003051e60ffd05  ChromeFW+0x161d05 (0x161ce0 spin)
     3 lock   0x00003051e52cbb3c
     3 unlock 0x00003051e52cbe6c
     2 trylock 0x00003051e688ce22  ChromeFW+0x8eee22 (0x8eee10 init)
     1 lock   0x00003051e52c35cb
     1 unlock 0x00003051e52c362f
     1 lock   0x00003051e4ed6f2c
     1 unlock 0x00003051e4ed70df
     1 lock   0x00003051e4ed7100
     1 unlock 0x00003051e4ed7175
     1 lock   0x00003051e52d1260
     1 unlock 0x00003051e52d13e5
     1 lock   0x00003051e52c0f30
     1 unlock 0x00003051e52c11e0
     1 trylock 0x00003051e7800864  ChromeFW+0x1862864 (different lock 0x3051f6004940)
     1 lock   0x00003051e60ffe42  ChromeFW+0x161e42 (0x161ce0 blocking lock)

All non-fatal addresses are balanced lock/unlock. Fatal lock 0x3051f60047a0 has no unlock.

### Fatal lock sequence (addr 0x3051f60047a0, tid 0x307)

    15360:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e688ce22  chrome+0x8eee22
    15361:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e688ce22  chrome+0x8eee22
    15362:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05  chrome+0x161d05
    15363:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05  chrome+0x161d05
    15364:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05  chrome+0x161d05
    15365:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05  chrome+0x161d05
    15366:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05  chrome+0x161d05
    15367:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05  chrome+0x161d05
    15368:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05  chrome+0x161d05
    15369:ULOCK-OP op=trylock addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffd05  chrome+0x161d05
    15370:ULOCK-OP op=lock    addr=0x00003051f60047a0 tid=0x0000000000000307 caller=0x00003051e60ffe42  chrome+0x161e42
    15371:ULOCK-RECURSIVE lock=0x3051f60047a0 self=0x307 first_caller=0x3051e688ce22 current_caller=0x3051e52e5db7

`first_caller` matches the 0x8eee22 trylock site (0x8eee10 run-once init). `current_caller` is libsystem_platform `_os_unfair_lock_lock_slow` path invoked by 0x161ce0 blocking lock.

### Mechanism (evidence, not fix)

1. **The lock is the run-once guard for ChromeFW 0x8eee10** (lock word at `0x100667a0`, guard byte at `0x100667a4`, PRNG state nearby). `0x8eee10` is called twice by `0x8eedc0` (0x8eedc6, 0x8eedd1).
2. **First acquisition**: a trylock at 0x8eee22 (from 0x8eee10) is recorded as `first_caller` in the acquirer table and the lock word remains owned by tid 0x307 at abort (`ok=1111 rdi=0x307`). No `ULOCK-OP op=unlock` for 0x3051f60047a0 appears in the 202-op log.
3. **Re-entry**: 0x8eee10 is entered again; the trylock at 0x8eee22 fails (lock already owned by self). It takes the slow path: calls 0x161ce0 (frame 5 = 0x8eeeeb), which spins on trylock (8x at 0x161d05) then calls `os_unfair_lock_lock_with_options` (frame 4 = 0x161e42) -> `_os_unfair_lock_lock_slow` detects `OS_ULOCK_IS_OWNER` and aborts with `ULOCK-RECURSIVE`.
4. **Caller above 0x688cdd6**: frame 6 is 0x8eedd6, return from the *second* `callq 0x8eee10` in 0x8eedc0. Frame 5 is 0x8eeeeb, return from `callq 0x161ce0` inside 0x8eee10. This names the re-entry as: `0x8eedc0 -> 0x8eee10 (2nd call) -> 0x161ce0 -> blocking lock` while lock 0x100667a0 is still held by the same thread from a prior 0x8eee10 acquisition whose unlock never appears in the log.
5. **Open point**: why the first 0x8eee10 acquisition did not release (no unlock logged) is not proven by this log alone. Possible causes include: re-entry into 0x8eee10 from init code called while holding the lock, or a non-`os_unfair_lock_unlock` release path not present (unlikely given lock word still owned), or first trylock logged but failed while lock was held by an uninstrumented path — but first_caller is 0x8eee22 and lock word is owned by tid 0x307, consistent with a real acquisition by 0x8eee10. A deeper trace (e.g. more of the 0x8eee10/0x8eedc0 call tree, or logging around 0xdbbeffc stub target) is needed to name the exact missing-unlock/2nd-entry trigger; this step names the mechanism boundary and the re-entry caller chain.

### Repro

    grep -n "ULOCK-OP\|ULOCK-RECURSIVE\|fatal stack" "$DARLING_BUILD_DIR/chrome-wl-ulockophist2.log"
    # disassemble ChromeFW at 0x8eedc0, 0x8eee10, 0x161ce0 with llvm-objdump -d --start-address=... --stop-address=...
## ulock first-call return path

### Scope

Branch `task/ulock-first-return` (base: local `pr-arm64` at `f05f93bce`). Static analysis only, no runs, no fix. Uses the existing `chrome-wl-ulockophist2.log` and `llvm-objdump` disassembly of the Chrome framework image.

### (1) 0x8eee10 init path from `jne 0x8eee89` to all exits

Disassembly (`llvm-objdump -d --start-address=0x8eee10 --stop-address=0x8eef60`):

    8eee10: pushq %rbp; movq %rsp,%rbp; pushq %rbx; pushq %rax
    8eee16: leaq 0xf777983(%rip),%rdi          ## 0x100667a0 lock word
    8eee1d: callq 0xdbbf002                    ## os_unfair_lock_trylock stub
    8eee22: testb %al,%al
    8eee24: je 0x8eeedf                        ## trylock failed -> slow path
    8eee2a: cmpb $0x1,0xf777973(%rip)          ## 0x100667a4 guard byte
    8eee31: jne 0x8eee89                       ## guard != 1 -> init path (first call)
    ; fast path (guard == 1): PRNG update, then unlock+ret
    8eee33: movq 0xf777976(%rip),%rax          ## 0x100667b0
    8eee3a: leaq 0xf77795f(%rip),%rdi          ## lock 0x100667a0
    8eee41: movq 0xf777960(%rip),%rcx          ## 0x100667a8
    ...
    8eee7b: callq 0xdbbeffc                    ## os_unfair_lock_unlock stub
    8eee80: movl %ebx,%eax
    8eee82: addq $0x8,%rsp; popq %rbx; popq %rbp
    8eee88: retq                               ## EXIT A (fast path)

    ; init path (guard != 1), entered at 0x8eee89
    8eee89: xorps %xmm0,%xmm0
    8eee8c: movups %xmm0,0xf777915(%rip)       ## zero 0x100667a8/0x100667b0
    8eee93: leaq -0x10(%rbp),%rdi
    8eee97: movq $0x0,(%rdi)
    8eee9e: movl $0x8,%esi
    8eeea3: callq 0xdbbf2f6                    ## stub (getentropy/random-read, 8 bytes)
    8eeea8: testl %eax,%eax
    8eeeaa: jne 0x8eeef0                       ## error -> trap path
    8eeeac: leaq -0x10(%rbp),%rdi
    8eeeb0: movq (%rdi),%rax
    8eeeb3: movq %rax,0xf7778ee(%rip)          ## store to 0x100667a8
    8eeeba: movq $0x0,(%rdi)
    8eeec1: movl $0x8,%esi
    8eeec6: callq 0xdbbf2f6                    ## stub (second 8 bytes)
    8eeecb: testl %eax,%eax
    8eeecd: jne 0x8eeef3                       ## error -> trap path
    8eeecf: movq -0x10(%rbp),%rax
    8eeed3: movb $0x1,0xf7778ca(%rip)          ## set guard 0x100667a4 = 1
    8eeeda: jmp 0x8eee3a                       ## -> PRNG+unlock+ret (EXIT A)

    ; slow path (trylock failed)
    8eeedf: leaq 0xf7778ba(%rip),%rdi          ## lock 0x100667a0
    8eeee6: callq 0x161ce0                     ## spin-then-blocking lock helper
    8eeeeb: jmp 0x8eee2a                       ## recheck guard

    ; error traps
    8eeef0: cc
    8eeef1: ud2                                ## EXIT T1 (trap, no ret, no unlock)
    8eeef3: cc
    8eeef4: ud2                                ## EXIT T2 (trap, no ret, no unlock)

All exits of 0x8eee10:

| exit | pc | kind | passes unlock 0x8eee7b? | reachable on first call (guard was 0)? |
|---|---:|---|---|---|
| A | 0x8eee88 `retq` | normal return | yes (0x8eee7b on fast PRNG path) | yes, via init path `0x8eee89 -> ... -> 0x8eeeda jmp 0x8eee3a -> 0x8eee7b unlock -> 0x8eee88 ret` |
| T1 | 0x8eeef1 `ud2` | trap | no | only if 0xdbbf2f6 returns error (jne 0x8eeeaa) |
| T2 | 0x8eeef4 `ud2` | trap | no | only if second 0xdbbf2f6 returns error (jne 0x8eeecd) |

There is no other `ret` in 0x8eee10..0x8eeef6. The slow path (0x8eeedf) does not return; it loops back to 0x8eee2a.

### First-call return (guard byte was 0)

Evidence: op-history shows `first_caller=0x3051e688ce22` (ChromeFW+0x8eee22) as the acquirer and no `ULOCK-OP op=unlock` for 0x3051f60047a0 in 202 ops; lock word at abort `0000000100000307 ... ok=1111 rdi=0x307`. The fatal stack shows the re-entry reached 0x8eee10 again (frame5 0x8eeeeb is inside 0x8eee10 slow path) and blocked in 0x161ce0.

For the first call, guard byte at 0x100667a4 was 0, so control went `0x8eee31 jne 0x8eee89` -> init path. The init path sets guard to 1 (`0x8eeed3 movb $0x1,0xf7778ca(%rip)`) and jumps to `0x8eee3a`, which computes PRNG, reloads lock `rdi=0x100667a0` at 0x8eee3a, calls unlock stub at `0x8eee7b callq 0xdbbeffc`, then falls through to EXIT A `0x8eee88 retq`.

A normal return from 0x8eee10 is therefore only possible through EXIT A, which *does* pass through unlock 0x8eee7b. The traps T1/T2 do not return. That contradicts "returned without unlock" unless: (a) the 0xdbbeffc stub did not perform `os_unfair_lock_unlock` on the lock (wrong stub binding / different symbol), or (b) control never reached 0x8eee7b because of an abnormal/non-return exit not visible as ud2 in this range, or (c) the return path went through 0x8eee7b but the unlock was elided by a non-instrumented implementation — ruled out by op-history (a) for `os_unfair_lock_unlock*` entry points, but *not* for a stub that jumps somewhere else. The disassembly shows `callq 0xdbbeffc <dyld_stub_binder+...>` (a stub), not a direct call to the instrumented unlock; stub target resolution is not proven here.

**Output:** the init path's normal exit is EXIT A through unlock 0x8eee7b (cited above). A no-unlock normal return is not present in 0x8eee10's own control flow; the remaining candidate is stub `0xdbbeffc` target / binding.

### (2) 0x8eedc0: what it does with two returns, who calls it

Disassembly:

    8eedc0: pushq %rbp; movq %rsp,%rbp; pushq %rbx; pushq %rax
    8eedc6: callq 0x8eee10          ; first call
    8eedcb: movl %eax,%ebx          ; save low 32 bits of 1st return
    8eedcd: shlq $0x20,%rbx         ; move to high half
    8eedd1: callq 0x8eee10          ; second call
    8eedd6: movq 0xe8b433b(%rip),%rcx  ## 0xf1a3118
    8eeddd: xorl %edx,%edx
    8eeddf: subq (%rcx),%rdx
    8eede2: movl %eax,%eax          ; zero-extend low 32 bits of 2nd return
    8eede4: orq %rbx,%rax           ; pack: (ret1<<32) | ret2_low32
    8eede7: movabsq $0x3fffffffff,%rcx
    8eedf1: andq %rax,%rcx
    8eedf4: andq %rdx,%rcx
    ...
    8eee04: orq %rcx,%rax
    8eee07: addq $0x8,%rsp; popq %rbx; popq %rbp; retq

It calls 0x8eee10 twice and packs the two 32-bit results into one 64-bit value (`ret1<<32 | ret2`), mixes with a value loaded from `*0xf1a3118` and masks, then returns. This matches a 64-bit random/value generator composed from two 32-bit outputs.

Caller: fatal stack frame7 is `0x3051e7681f95` (ChromeFW+0x16e3f95 in the 0x3051e5f9e000 image). `nm --defined-only` shows only `_ChromeMain` for this stripped ChromeFW; no symbol maps near 0x16e3f95. The log provides no deeper named frame above frame7..12 (all `<unknown>` in ChromeFW). **I cannot name the caller of 0x8eedc0 from available log/symbol evidence; I do not guess.**

### Verdict

- 0x8eee10 normal exit is only EXIT A at 0x8eee88, and EXIT A passes through unlock stub call at 0x8eee7b before returning. No no-unlock normal return exists in 0x8eee10 control flow.
- First call took init path (guard 0) and, if it returned normally, must have passed 0x8eee7b. Combined with op-history (a) showing no `os_unfair_lock_unlock` entry for 0x3051f60047a0 and lock word still owned, the remaining suspect is the `0xdbbeffc` stub target/binding (not the 0x8eee10 control flow). This step names the control-flow fact; stub target resolution is the next lens.
- 0x8eedc0 packs two 0x8eee10 32-bit results into one 64-bit value. Its caller above ChromeFW+0x16e3f95 is unnamed in stripped symbols and unmapped in log; not guessed.

### Repro

    llvm-objdump -d --start-address=0x8eee10 --stop-address=0x8eef60 \
      "$CHROME_FW/Versions/154.0.8029.0/Google Chrome for Testing Framework"
    llvm-objdump -d --start-address=0x8eedc0 --stop-address=0x8eee10 \
      "$CHROME_FW/Versions/154.0.8029.0/Google Chrome for Testing Framework"
    grep -n "ULOCK-OP\|ULOCK-RECURSIVE\|fatal stack" "$DARLING_BUILD_DIR/chrome-wl-ulockophist2.log"
## ulock stub target

### Scope

Branch `task/ulock-stub-target` (base: local `pr-arm64` at `7a9506a9a`). Static analysis only, no runs, no fix. Image: Chrome Framework (`Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework`).

### (1) Stub disassembly and indirection

`llvm-objdump -d` (__TEXT,__stubs, `S_SYMBOL_STUBS`, reserved1=2581, stub size=6):

    dbbeffc: ff 25 fe 40 5e 01  jmpq *0x15e40fe(%rip)  ## 0xf1a3100 <__DATA_CONST,__got>
    dbbf002: ff 25 00 41 5e 01  jmpq *0x15e4100(%rip)  ## 0xf1a3108 <__DATA_CONST,__got>
    dbbf2f6: ff 25 24 42 5e 01  jmpq *0x15e4224(%rip)  ## 0xf1a3520 <__DATA_CONST,__got>

All three are standard x86_64 Mach-O non-lazy GOT stubs: `jmpq *GOT_slot(%rip)`. No lazy stub helper (`__stub_helper`) in the call path; section type is `S_NON_LAZY_SYMBOL_POINTERS` for `__DATA_CONST,__got` (addr 0xf1a3000, size 0x50a8).

`llvm-objdump --macho --indirect-symbols`:

    0x000000000dbbeffc  1479 _os_unfair_lock_unlock
    0x000000000dbbf002  1478 _os_unfair_lock_trylock
    0x000000000dbbf2f6  1309 _getentropy

`nm -u` confirms:

                     U _getentropy
                     U _os_unfair_lock_trylock
                     U _os_unfair_lock_unlock

GOT file contents (`llvm-objdump -s -j __got`, on-disk placeholders):

    f1a3100 1f000000 00001080 20000000 00001080  ... unlock_got, trylock_got
    f1a3520 a9000000 00001080                    ... getentropy_got

Decoded slot values: `0x800000000000001f` (unlock), `0x8000000000000020` (trylock), `0x80000000000000a9` (getentropy) — high2=2, non-lazy bind placeholders (not runtime addresses).

`llvm-objdump --macho --bind/--lazy-bind/--weak-bind` all returned empty tables for this image; symbol resolution metadata is present as indirect symbols/GOT placeholders, but not emitted in the bind-table forms this llvm-objdump produced.

### (2) Table

| call site (0x8eee10/ret) | stub | GOT slot | stub form | indirect symbol | resolved at runtime? |
|---|---:|---:|---|---|---|
| 0x8eee1d trylock | 0xdbbf002 | 0xf1a3108 | `jmpq *0x15e4100(%rip)` | `_os_unfair_lock_trylock` | dyld load-time (non-lazy GOT) |
| 0x8eee7b unlock (EXIT A) | 0xdbbeffc | 0xf1a3100 | `jmpq *0x15e40fe(%rip)` | `_os_unfair_lock_unlock` | dyld load-time (non-lazy GOT) |
| 0x8eeea3/0x8eeec6 getentropy | 0xdbbf2f6 | 0xf1a3520 | `jmpq *0x15e4224(%rip)` | `_getentropy` | dyld load-time (non-lazy GOT) |

The unlock stub's indirect symbol is `_os_unfair_lock_unlock` — the same symbol name whose implementation in `libsystem_platform.dylib` is hook-instrumented by op-history. Statistically, a normal dyld bind resolves this undefined import to libsystem_platform's exported `_os_unfair_lock_unlock`. That would mean the stub should reach the hooked implementation, not bypass it. **However, the final bound address is not present in the static file (GOT holds a bind placeholder), so static analysis cannot prove the runtime target is the instrumented libsystem_platform image rather than another export/interpose.**

### (3) If statically unresolvable — minimal one-run measurement (not executed)

Runtime target is **not statically resolvable** from this file alone (non-lazy GOT slot bound by dyld at load). Minimal one-run measurement, without patching code:

1. Run with the existing instrumented libsystem_platform and `DYLD_PRINT_BINDINGS=1` (or `DYLD_PRINT_SEGMENTS=1` already used) plus a dyld bind trace if available in this environment; capture lines binding `_os_unfair_lock_unlock` in ChromeFW image. No code change.
2. Or attach lldb/gdb to the live process after image load, before first 0x8eee10 return, and read the GOT slot: `x/gx 0x<image_base+0xf1a3100>`; compare to `nm` address of `_os_unfair_lock_unlock` in the loaded libsystem_platform. One run, read-only.
3. Alternatively add a one-shot log in mldr/dyld bind path for that symbol (diagnostic only), not executed here.

Expected decision: if GOT slot resolves to instrumented libsystem_platform `_os_unfair_lock_unlock`, stub-target lens is closed and the missing unlock is not a stub bypass; if it resolves elsewhere, that names the bypass target.

### Verdict

- Stubs 0xdbbeffc/0xdbbf002/0xdbbf2f6 are non-lazy GOT `jmpq *slot(%rip)` stubs; GOT slots are in `__DATA_CONST,__got` with bind placeholders, not runtime addresses.
- Indirect symbols name `_os_unfair_lock_unlock`, `_os_unfair_lock_trylock`, `_getentropy` (all undefined imports). By symbol identity, unlock stub is *intended* to reach `_os_unfair_lock_unlock`; by static file content alone, runtime target is unproven.
- Unlock-stub-bypass remains **unresolved statically**. Next minimal step is a one-run read-only GOT-slot/bind-trace measurement (not executed).

### Repro

    llvm-objdump -d --start-address=0xdbbeff0 --stop-address=0xdbbf020 "$CHROME_FW"
    llvm-objdump -d --start-address=0xdbbf2e0 --stop-address=0xdbbf310 "$CHROME_FW"
    llvm-objdump --macho --indirect-symbols "$CHROME_FW" | grep os_unfair_lock
    nm -u "$CHROME_FW" | grep os_unfair_lock
    llvm-objdump -s -j __got "$CHROME_FW" | grep -B2 -A2 f1a3100

## ulock GOT binding

### Scope

Branch `task/ulock-got-read` (base: local `pr-arm64` at `cde24876a`). One read-only run, no code change: the op-history run recipe plus `DYLD_PRINT_BINDINGS=1`. The guest dyld prints its live binds, which answers where the two GOT slots behind the 0x8eee1d trylock call and the 0x8eee7b unlock stub (EXIT A) actually point after load — the question the static step proved unresolvable from the file.

### Run

Log `$DARLING_BUILD_DIR/chrome-wl-ulockgotbind.log` (not committed; build artifact). Provenance: `git_head=cde24876a9e26aeadb8b5cb9333096b3de3aa1cb`, mldr build==installed `b36cf521d35c23329ba220e1424763c9`, instrumented libsystem_platform staged==overlay md5 `3c3fadcb090d70006055175984c263d9`. Death character preserved:

    [darling-mldr] FATAL signal 4 (code=5) at addr=0x3f91ba4eb1a7
    [launch] GUEST-EXIT pid=26819 status=0x4 t=53s
    WRAPPER_RC=132

### ChromeFW image base and slot fixups

    dyld: loaded: <4C4C4409-5555-3144-A170-AD4644F310AD> //Frameworks/Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework
                __TEXT at 0x3F91BB19E000->0x3F91CA340FFF with permissions r.x
    dyld: fixup: Google Chrome for Testing Framework:0x3f91ca341100 = 0x3f91ba1b3660
    dyld: fixup: Google Chrome for Testing Framework:0x3f91ca341108 = 0x3f91ba4e5dc0

Slot arithmetic against base `0x3F91BB19E000`: `0x3f91ca341100 − base = 0xf1a3100` (unlock, stub `0xdbbeffc`, site 0x8eee7b EXIT A); `0x3f91ca341108 − base = 0xf1a3108` (trylock, stub `0xdbbf002`, site 0x8eee1d). This run's framework binds print as `dyld: fixup:` (chained fixups: 1,126,989 fixup lines vs 16,623 `bind` lines) — the empty `--bind` tables the static step saw are this mechanism, visible only in a live process.

### Targets

| GOT slot | call site | bound to (this run) | identity |
|---|---|---|---|
| base+0xf1a3100 (unlock) | 0x8eee7b EXIT A | `libsystem_kernel +0x43660` | `T _os_unfair_lock_unlock` exported by libsystem_kernel — a second, uninstrumented implementation |
| base+0xf1a3108 (trylock) | 0x8eee1d | `libsystem_platform +0x2dc0` | `T _os_unfair_lock_trylock` in the op-history-instrumented libsystem_platform |
| base+0xf1a3520 (getentropy) | 0x8eeea3/0x8eeec6 | ChromeFW itself `+0x45ba460` | resolves inside the framework; sanity check only |

Cross-checks (same run):

- libsystem_kernel `__TEXT at 0x3F91BA170000`; `0x3f91ba1b3660 − 0x3f91ba170000 = 0x43660` = nm `0000000000043660 T _os_unfair_lock_unlock` (exact). libsystem_kernel exports no `*trylock*` (nm grep empty) — consistent with the trylock slot landing in libsystem_platform.
- libsystem_platform base `0x3F91BA4E3000` (fatal rip `0x3f91ba4eb1a7 = +0x81a7 = __os_unfair_lock_recursive_abort+0x7`, nm `0x81a0`): trylock target `+0x2dc0` = nm `_os_unfair_lock_trylock`; the platform unlock hook is `+0x2ec0` (`T _os_unfair_lock_unlock`), and the system images' own imports bind there (`dyld: bind: libsystem_c.dylib:0x3F91BA0FB730 … = 0x3F91BA4E5EC0`, `dyld: weak bind: libsystem_kernel.dylib:0x3F91BA1F90B0 … = 0x3F91BA4E5EC0`).
- Exactly one slot in the whole process binds to `kernel+0x43660` (`grep -c '= 0x3f91ba1b3660'` = 1): ChromeFW's unlock slot. The bypass is unique to this import.

### Verdict

The stub-bypass question is closed: EXIT A's unlock stub does **not** reach the op-history-instrumented `_os_unfair_lock_unlock` in libsystem_platform (`+0x2ec0`) — it binds to the second implementation exported by libsystem_kernel (`+0x43660`). Method validated on the trylock slot, which does bind into the instrumented image (`+0x2dc0`). With the binds, the op-history picture is consistent: every unlock through this framework's stub runs kernel code invisible to platform-only instrumentation, so the 202-op log could only ever show trylocks for this path.

Fix-lens consequence (next task, not done here): an unlock through EXIT A, if it executes, runs libsystem_kernel's implementation on the same lock word — it would release the word without any ULOCK-OP line. The re-entry run still died with the word owned by tid 0x307, so either EXIT A did not execute on the fatal path, or `kernel+0x43660` does not release this word. Naming which is the next measurement.

### Repro

    # one run, read-only; suffix must not exist (the script refuses duplicates).
    # private headless sway, stopped by its exact pid afterwards (chrome-sr-batch start_sway recipe):
    XR=$(mktemp -d /tmp/dh-xdg.XXXXXX) && chmod 700 "$XR" && export XDG_RUNTIME_DIR="$XR"
    WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman sway --unsupported-gpu 2> "$XR/sway.err" &
    SWAYPID=$!
    WD=$(ls "$XR" | grep -E '^wayland-[0-9]+$' | head -1)
    env DARLING_SRC_DIR="$DARLING_SRC_DIR" DARLING_OVERLAY="$DARLING_OVERLAY" DARLING_BUILD_DIR="$DARLING_BUILD_DIR" \
        CHROME_APP="$CHROME_APP" \
        XDG_RUNTIME_DIR="$XR" WAYLAND_DISPLAY="$WD" DARLING_GUEST_EXPOSE="$XR" \
        sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" ulockgotbind 300 \
        MLDR_ABORT_TRACE=1 DYLD_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1 DYLD_PRINT_BINDINGS=1
    kill "$SWAYPID"; rm -rf "$XR"
    # verify
    grep -a -m1 'fixup: Google Chrome for Testing Framework:0x3f91ca341100' "$DARLING_BUILD_DIR/chrome-wl-ulockgotbind.log"
    grep -a -m1 'fixup: Google Chrome for Testing Framework:0x3f91ca341108' "$DARLING_BUILD_DIR/chrome-wl-ulockgotbind.log"
    nm -n "$DARLING_OVERLAY/usr/lib/system/libsystem_kernel.dylib" | grep os_unfair_lock

## ulock kernel unlock op

### Scope

The GOT-binding verdict left the mechanism question: EXIT A (unlock call at
ChromeFW+0x8eee7b, GOT slot base+0xf1a3100) binds to `libsystem_kernel+0x43660` —
a second `_os_unfair_lock_unlock` invisible to the platform-only op-history.
Does EXIT A execute on the fatal path, and does that implementation release
the lock word?

### Instrumentation

Both weak stubs in libsystem_kernel's emulation that export
`_os_unfair_lock_unlock` (`file_handle.c` and `workq_kernreturn.c`, each inside
its START_UNFAIR_LOCK_WEAK block) now write one async-signal-safe line per
entry, mirroring the libplatform op log:

    ULOCKK-OP op=unlock addr=<addr> tid=<tid> caller=<caller> word=<word>

`tid` is the lock word's owner field (the kernel TU has no platform TSD
header); `word` is the raw 32-bit word at entry. xnu submodule commit
`e81ced59d`, parent commit `876a6bd0e` (branch `task/ulock-kernel-unlock`).
Both objects relinked via `relink-libsystem-kernel-objs.sh`; new dylib md5
`58e92e5d38b2d103b102aaf6c35d0a5a` (staged == overlay == outdir; prior
overlay build `62151df260bb90f3252ef41e56244263`). The export moved
0x43660 → 0x43ff0 and now calls `__ulockk_op_log` (rdi=lock, rsi=return
address).

### What the target actually is (static, pre-instrumentation)

The "second implementation" is an empty stub, twice over — both objects
export the same no-op, and both sit on the link line:

    void __attribute__((weak, visibility("default"))) os_unfair_lock_unlock(os_unfair_lock_t lock) {}

(`file_handle.c` beside the saved-refs lock use, `workq_kernreturn.c` beside
the workq lock use; the files' internal calls go through the same weak def.)
Pre-instrumentation disasm: `_os_unfair_lock_unlock` 0x43660,
`_os_unfair_lock_lock` 0x43670, each 10 bytes —
`pushq %rbp; movq %rdi,-0x8(%rbp); popq %rbp; retq`. Neither touches the
lock word.

### One instrumented run

Log `$DARLING_BUILD_DIR/chrome-wl-ulockkerunl.log` (not committed; build
artifact). Provenance `git_head=876a6bd0e…`; framework base
`__TEXT at 0x1213C8D9F000`. Death character preserved: `FATAL signal 4
(code=5) at addr=0x1213c80ec1a7`, `GUEST-EXIT status=0x4 t=37s`,
`WRAPPER_RC=132` — the curfull band.

Exactly one `ULOCKK-OP` line in the whole log, and it is on the fatal lock
(log line 15361):

    ULOCKK-OP op=unlock addr=0x00001213d8e057a0 tid=0x0000000000000307 caller=0x00001213c968de80 word=0x00000307

Full fatal-lock sequence (thread 0x307; lock 0x1213d8e057a0 = ChromeFW
base+0xf0667a0, the same offset as the prior runs' `…47a0` tails):

    ULOCK-OP  op=trylock addr=0x00001213d8e057a0 tid=0x307 caller=0x00001213c968de22   # base+0x8eee22, init site
    ULOCKK-OP op=unlock addr=0x00001213d8e057a0 tid=0x307 caller=0x00001213c968de80 word=0x00000307  # base+0x8eee80, EXIT A
    ULOCK-OP  op=trylock addr=0x00001213d8e057a0 tid=0x307 caller=0x00001213c968de22   # base+0x8eee22 again
    ULOCK-OP  op=trylock … caller=0x00001213c8f00d05                                   # base+0x161d05, 8 times
    ULOCK-OP  op=lock    addr=0x00001213d8e057a0 tid=0x307 caller=0x00001213c8f00e42   # base+0x161e42, re-entry
    ULOCK-RECURSIVE lock=0x1213d8e057a0 self=0x307 first_caller=0x1213c968de22 current_caller=0x1213c80e6db7
    [darling-mldr] lock word @0x1213d8e057a0: 0000000100000307 … (ok=1111 rdi=0x307)

### Verdict

Verdict (i) of the dispatch, completed by the static half: **EXIT A executes
on the fatal path, and the kernel unlock cannot release the word — the bound
target is an empty stub.** The word holds owner 0x307 already at unlock
entry (`word=0x00000307`), the stub does nothing, and at death the word is
the same `0000000100000307`. After the init-site trylock the lock is never
released: the eight later trylocks fail silently (platform trylock returns
locked), and the re-entry `lock` from ChromeFW+0x161e42 walks into
`__os_unfair_lock_lock_slow` and dies in `__os_unfair_lock_recursive_abort+0x7`.
The death mechanism is fully named: a Chrome init path unlocks through a GOT
slot that dyld bound to a no-op weak export of libsystem_kernel, bypassing
the real `_os_unfair_lock_unlock` in libsystem_platform (+0x2ec0) that every
system image uses.

Fix lens (separate task, not done here): stop exporting the kernel-side weak
defs (hidden visibility, or drop the weak pair and let the TUs import the
platform implementation like every other system image), so EXIT A binds to
platform+0x2ec0 and the word is actually released.

### Repro

    # branch task/ulock-kernel-unlock (xnu e81ced59d, parent 876a6bd0e); dylib md5 58e92e5d…
    env DARLING_SRC_DIR="$DARLING_SRC_DIR" DARLING_BUILD_DIR="$DARLING_BUILD_DIR" DARLING_OVERLAY="$DARLING_OVERLAY" \
        sh "$DARLING_SRC_DIR/build-freebsd/relink-libsystem-kernel-objs.sh" \
        "$DARLING_BUILD_DIR/ulock-bisect/step-ulockkern" \
        src/external/xnu/darling/src/libsystem_kernel/emulation/CMakeFiles/emulation.dir/src/linux_premigration/ext/file_handle.c.o \
        src/external/xnu/darling/src/libsystem_kernel/emulation/CMakeFiles/emulation.dir/src/xnu_syscall/bsd/impl/bsdthread/workq_kernreturn.c.o
    cp "$DARLING_BUILD_DIR/ulock-bisect/step-ulockkern/libsystem_kernel.dylib" \
       "$DARLING_OVERLAY/usr/lib/system/libsystem_kernel.dylib"
    # private headless sway per the "ulock GOT binding" recipe, then one run:
    env DARLING_SRC_DIR=… CHROME_APP=… XDG_RUNTIME_DIR="$XR" WAYLAND_DISPLAY="$WD" DARLING_GUEST_EXPOSE="$XR" \
        sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" ulockkerunl 300 \
        MLDR_ABORT_TRACE=1 DYLD_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1
    grep -an 'ULOCKK-OP\|ULOCK-RECURSIVE\|FATAL signal 4\|WRAPPER_RC' "$DARLING_BUILD_DIR/chrome-wl-ulockkerunl.log"

## ulock kernel unlock export removed — EXIT A binds to platform, recursive abort gone

### Change

Branch `task/fix-kernel-unlock-export`: submodule xnu `6ec4c52` (on `e81ced59d`) deletes the
START_UNFAIR_LOCK_WEAK blocks from both `file_handle.c` and `workq_kernreturn.c` — the empty
weak-default `os_unfair_lock_lock`/`os_unfair_lock_unlock` stubs and the ULOCKK-OP probe that
lived in them. The TUs' internal calls resolve through the `<os/lock.h>` declarations;
libsystem_kernel no longer exports either symbol (nm of the relinked dylib: only
`U _os_unfair_lock_lock`, `U _os_unfair_lock_unlock`). Platform `os/lock.c` untouched.

Link: the relink script strict undefined policy rejects the two new imports — exactly
`_os_unfair_lock_lock`/`_os_unfair_lock_unlock` referenced from `sys_name_to_handle`,
`sys_handle_to_name`, `sys_getaudit_addr`, `sys_setaudit_addr`, `sys_workq_kernreturn` — so
only those two are exempted on the link line with ld64 `-U` (edited into the step generated
link.sh; a full-tree build will need the same two flags in the CMake link). Dylib md5
`ec68aeffcee744d8f26358d05097786a` (outdir == overlay; prior `58e92e5d…`).

### One instrumented run

Log `$DARLING_BUILD_DIR/chrome-wl-fixkernel.log` (not committed; build artifact), one run,
`DYLD_PRINT_BINDINGS=1`. Framework `__TEXT` base `0x20AA5E79E000`, platform `__TEXT` base
`0x20AA5DAE3000` (addresses are per-run; the invariants are the offsets):

    dyld: fixup: Google Chrome for Testing Framework:0x20aa6d941100 = 0x20aa5dae5ec0
    # slot - base = 0xf1a3100 (EXIT A unlock) -> target - platform base = 0x2ec0 (_os_unfair_lock_unlock)
    dyld: fixup: Google Chrome for Testing Framework:0x20aa6d941108 = 0x20aa5dae5dc0
    # slot - base = 0xf1a3108 (trylock) -> target - platform base = 0x2dc0 (_os_unfair_lock_trylock)

`grep -c ULOCKK-OP` = 0 — the kernel no longer participates. `ULOCK-RECURSIVE`: zero lines in
the whole log; the fatal lock `base+0xf0667a0` was never touched this run. Death moved past
the re-entry abort:

    [darling-mldr] CHECK-SITE-OUTSIDE: rip=0x20aa600665b8 module_off=0x18c85b8 (CFT ud2 outside resume window, no resume)
    [darling-mldr] genuine SIGILL (ud2, not a patched trampoline) at 0x20aa600665b8 <unknown> rip=0x20aa600665b8 rax=0x100000000
    [darling-mldr] FATAL signal 4 (code=5) at addr=0x20aa600665b8
    [launch] GUEST-EXIT pid=58587 status=0x4 t=52s
    WRAPPER_RC=132

### Verdict

The fix lens of the "ulock kernel unlock op" section is confirmed: the EXIT A unlock slot
binds to the real `_os_unfair_lock_unlock` in libsystem_platform (+0x2ec0), the stub bypass
is gone, and the `__os_unfair_lock_recursive_abort` death (platform+0x81a7, t=37s in the
step-8 run) no longer occurs — the run runs 15 s longer and dies in a different, later-band
CHECK: a genuine ud2 inside the framework at ChromeFW+0x18C85B8. The front moves from the
ulock re-entry death to a new unnamed CHECK site; the previously known CHECK (+0x1E3A378) is
a different site.

### Repro

    # submodule branch task/fix-kernel-unlock-export (xnu 6ec4c52); superproject branch bumps the pointer
    env DARLING_SRC_DIR=… DARLING_BUILD_DIR=… DARLING_OVERLAY=… \
        sh "$DARLING_SRC_DIR/build-freebsd/relink-libsystem-kernel-objs.sh" \
        "$DARLING_BUILD_DIR/ulock-bisect/step-fixkernel" \
        src/external/xnu/darling/src/libsystem_kernel/emulation/CMakeFiles/emulation.dir/src/linux_premigration/ext/file_handle.c.o \
        src/external/xnu/darling/src/libsystem_kernel/emulation/CMakeFiles/emulation.dir/src/xnu_syscall/bsd/impl/bsdthread/workq_kernreturn.c.o
    # the link inside the script now fails by design (strict undefined policy); exempt exactly
    # the two imports in the generated link.sh, then finish the link from the build dir:
    sed -i "" "s/ -Wl,-bind_at_load -Wl,-S / -Wl,-bind_at_load -Wl,-S -Wl,-U,_os_unfair_lock_lock -Wl,-U,_os_unfair_lock_unlock /" \
        "$DARLING_BUILD_DIR/ulock-bisect/step-fixkernel/link.sh"
    cd "$DARLING_BUILD_DIR" && sh ulock-bisect/step-fixkernel/link.sh
    # re-apply the script post-link version-field fixup (x86_64 -> dylib), then install:
    cp "$DARLING_BUILD_DIR/ulock-bisect/step-fixkernel/libsystem_kernel.dylib" \
       "$DARLING_OVERLAY/usr/lib/system/libsystem_kernel.dylib"
    # private headless sway per the "ulock GOT binding" recipe, then one run:
    env DARLING_SRC_DIR=… CHROME_APP=… XDG_RUNTIME_DIR="$XR" WAYLAND_DISPLAY="$WD" DARLING_GUEST_EXPOSE="$XR" \
        sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" fixkernel 300 \
        MLDR_ABORT_TRACE=1 DYLD_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1 DYLD_PRINT_BINDINGS=1
    # read the two fixup lines for slots base+0xf1a3100/0xf1a3108 and check:
    grep -ac ULOCKK-OP "$DARLING_BUILD_DIR/chrome-wl-fixkernel.log"       # 0
    grep -ac ULOCK-RECURSIVE "$DARLING_BUILD_DIR/chrome-wl-fixkernel.log" # 0

## CFT check site 0x18c85b8 — disasm, strings, and the int3-to-ud2 death shape

### Static context of the site (overlay copy of the framework)

llvm-objdump --disassemble --start-address=0x18C8578 --stop-address=0x18C8600
"Google Chrome for Testing Framework" (154.0.8029.0 mac-x64; stripped, nm gives
3 exports, so every label is `_ChromeMain+…`):

    18c85aa: movq  %r14, %rdi
    18c85ad: callq 0xdbbefd8
    18c85b2: callq 0x53258a0
    18c85b7: int3
    18c85b8: ud2                        <- the death site (module_off 0x18c85b8)
    18c85ba: leaq 0xd66deb3(%rip), %rdi ## 0xef36474
    18c85c1: leaq 0xd66dee2(%rip), %rsi ## 0xef364aa
    18c85c8: xorl %eax, %eax
    18c85ca: callq 0xdb69840

The bytes at the two leaq targets are the libc++abi mutex strings
"%s failed to acquire mutex" (0xef36474) and "%s failed to release mutex"
(0xef364aa); the same region carries `__cxa_guard_release`, `__cxa_guard_abort`,
`../../third_party/libc++abi/src/src/cxa_demangle.cpp` — the site sits in the
framework's inlined libc++abi guard/mutex machinery. Function start is not
recoverable (stripped, no local symbols); the preceding block (18c857b-18c8599,
cmpb/jns on stack flags) is unrelated flow.

### The death moment (chrome-wl-fixkernel.log; run git_head=040945aec — parent of
### the current tip, ancestor-verified; the run predates the ff-merge of the
### unlock-export fix)

Framework base this run 0x20AA5E79E000 (fixups in the section above), so
rip=0x20aa600665b8 = CFT+0x18c85b8.

    [darling-mldr] SIGAUDIT-DELIVER: sig=5 rip=0x20aa600665b8 <unknown> si_code=1 si_addr=0x20aa600665b8
    [darling-mldr] SIGTRAP-AUDIT-DELIVER: native SIGTRAP -> guest handler=0x20aa5d7b55d0 (libsystem_kernel.dylib+0x455d0) … rip=0x20aa600665b8
    [darling-mldr] SIGTRAP-AUDIT-REGS: rax=0x100000000 rbx=0x7fffffdff940 … r14=0x12000025680 r15=0x30
    [darling-mldr] SIGTRAP-AUDIT-CHAIN: #0 ret=0x20aa60c81616    # CFT+0x24e3616
    [darling-mldr] SIGTRAP-AUDIT-CHAIN: #1 ret=0x20aa60c811bd    # CFT+0x24e31bd
    [darling-mldr] SIGTRAP-AUDIT-CHAIN: #2 ret=0x20aa5e7a2217    # CFT+0x4217 (beside _ChromeMain 0x3fe0)
    [darling-mldr] SIGTRAP-AUDIT-CHAIN: #3 ret=0x8274b07bd       # host/mldr region
    [darling-mldr] SIGTRAP-AUDIT-CHAIN: #4 ret=0x20aa5d9e09c1    # libsystem_kernel+0x2309c1
    [darling-mldr] SIGTRAP-AUDIT-DEFER-INSTALL: slot=5 resetter=tid=104385 … prev_handler=0x20aa5d7b55d0 depth=1
    [darling-mldr] SIGTRAP-AUDIT-DEFERRED: disposition=guest-default slot=5 … depth=1
    [darling-mldr] SIGTRAP-AUDIT-POST: disposition=sigreturn-default delivered_handler=0x20aa5d7b55d0 … rip_out=0x20aa600665b8
    [darling-mldr] SIGTRAP-AUDIT-SWALLOW-SUPPRESS: disposition=guest-default slot=5 … inflight_si_code=1
    [darling-mldr] CHECK-SITE-OUTSIDE: rip=0x20aa600665b8 module_off=0x18c85b8 (CFT ud2 outside resume window, no resume)
    [darling-mldr] genuine SIGILL (ud2, not a patched trampoline) at 0x20aa600665b8 <unknown> rip=0x20aa600665b8 rax=0x100000000
    [darling-mldr]   stack[14] 0x20aa5dc7c0c0 libobjc.A.dylib+0x480c0
    [darling-mldr]   stack[74] 0x20aa5da62bb0 libdyld.dylib (data)+0x4bb0
    [darling-mldr]   stack[88] 0x8291535e0 dyld+0x1415e0
    [darling-mldr]   stack[97] 0x20aa5d9d74a5 libdyld.dylib+0x64a5 … stack[147] 0x20aa5d9e09c1 libdyld.dylib+0xf9c1
    [darling-mldr] FATAL signal 4 (code=5) at addr=0x20aa600665b8
    [launch] GUEST-EXIT pid=58587 status=0x4 t=52s
    WRAPPER_RC=132

Shape: the int3 at 18c85b7 fires (SIGTRAP, rip lands on the next byte, 18c85b8);
the slot-5 guest handler is deferred-installed and reset (rt_sigaction(5) -> 0),
the trap is swallowed by the re-entry machinery, and execution resumes INTO the
paired ud2 — genuine SIGILL, fatal. Same mechanism as the +0x1E3A378 site.

### Hypothesis (unproven)

The site is the IMMEDIATE_CRASH tail of a libc++abi guard/mutex CHECK inside the
framework: the failure-report block behind the ud2 passes the acquire/release
mutex format strings to the log call, and the register shape at death
(rax=0x100000000 — a two-dword, guard-state-like value) differs from the old
site's esi-in-{0x107,0xbe8b} shape. Callers: CFT+0x4217 (beside ChromeMain) ->
CFT+0x24e31bd -> CFT+0x24e3616 -> site, re-entry traversal through
libobjc/libdyld/dyld — an init-band CHECK hit from the earliest framework
bootstrap, not a renderer-band crash. Naming it needs the same owner artifact as
before (dSYM/symbol file for this build, UUID 4C4C440955553144A170AD4644F310AD);
locally the strip wall stands (llvm-symbolizer answers "ChromeMain ??:0:0").

## CFT check site 0x18c85b8: why the CHECK trips

### 1. The ULOCK-OP tail names the lock's owner module

In `chrome-wl-fixkernel2.log` the last ops before the death are on two locks:

- `0x…c04940` (ChromeFW range): balanced trylock/unlock pairs on thread 0x307.
- `0x2fb8720960d8`: `ULOCK-OP op=lock ... tid=0xb03 caller=0x2fb872061f08`
  followed by `ULOCK-OP op=unlock ... tid=0x307 caller=0x2fb872062097`.

The acquisition and the release are on **different threads** (0xb03 vs 0x307) for the
same lock word. `DYLD_PRINT_SEGMENTS` in the same log maps the range:
`libobjc.A.dylib` `__TEXT 0x2FB872034000->0x2FB87208CFFF`,
`__DATA 0x2FB87208D000->0x2FB872090FFF`,
`__LINKEDIT 0x2FB872097000->0x2FB8720B5E2B`; `0x2fb8720960d8` falls inside that
image's reservation, so the owner is `/usr/lib/libobjc.A.dylib`. Caller offsets:
`0x2fb872061f08 = libobjc base +0x2df08`, `0x2fb872062097 = base +0x2e097`.

### 2. Disasm of the three calls at the site (overlay CFT copy)

`llvm-objdump` on `overlay/.../Google Chrome for Testing Framework`:

- `0xdbbefd8` — stub, indirect symbol 2699 `__Unwind_Resume`
  (`jmpq *GOT`), i.e. exception unwind entry.
- `0x53258a0` — helper that loads `0xe82c654`
  (`"bad_optional_access was thrown in -fno-exceptions mode"`) into rdi, zeroes eax
  and calls `0xdb693e0`: the std::optional bad-access reporter (aborts in
  `-fno-exceptions` builds).
- `0xdb69840` — variadic logger (`push rbp; leaq 0xfe6c188 rdi; callq *(%rdi)`).
  At the site it is invoked as `log("%s failed to acquire mutex", "__cxa_guard_release")`
  (rdi = `0xef36474`, rsi = `0xef364aa`), so the IMMEDIATE_CRASH tail prints
  `__cxa_guard_release failed to acquire mutex`.

The bytes at `0xef36474`/`0xef3648f`/`0xef364aa`/`0xef364be`/`0xef364d5` are
the libc++abi guard strings (`%s failed to acquire/release/broadcast mutex`,
`__cxa_guard_release`, `__cxa_guard_abort`): the site is the guard-mutex CHECK
tail, consistent with the existing section above.

### 3. Register match (SIGTRAP-AUDIT-REGS)

From `chrome-wl-fixkernel2.log`:

    SIGTRAP-AUDIT-REGS: rax=0x100000000 rbx=0x7fffffdff940 rcx=0x0 rdx=0x7fffffdff990
    rsi=0x0 rdi=0x7fffffdff975 rbp=0x7fffffdff9c0 rsp=0x7fffffdff930
    r8=0x7fffffdff975 r9=0x0 r10=0x7fffffdff974 r11=0x0 r12=0x453 r13=0x0
    r14=0x12000025680 r15=0x30

- `rax=0x100000000`: a 64-bit guard-state word with bit 32 set — the failed
  guard release result, not the small enum codes (0x107/0xbe8b) of the older site.
- `r14=0x12000025680`: candidate guard object address (the static local's guard).
- `r15=0x30`: thread/flags field equal to the libobjc lock owner tid 0x307
  shifted right by 4 (0x307 >> 4 = 0x30), not its low bits — consistent with
  the cross-thread unlock in section 1 (acquire tid 0xb03, release tid 0x307).
- `rbx=0x7fffffdff940` / `rbp=0x7fffffdff9c0`: stack frame holding the guard
  pointer and the exception object unwound by `__Unwind_Resume`.

Chain: `#0 CFT+0x24e3616 -> #1 +0x24e31bd -> #2 +0x4217 -> #4 libsystem_kernel+0x2309c1`,
an init-band traversal (same shape as the documented site), so this is an early
bootstrap CHECK, not a renderer-band crash.

### 4. Hypothesis (unproven)

The CHECK trips as follows: a std::optional bad access in `-fno-exceptions` mode
raises (reported by the `0x53258a0` helper) and is unwound via `__Unwind_Resume`
with the exception object in r14; the libc++abi guard's release path
(`__cxa_guard_release`) then tries to acquire its mutex and fails because the
libobjc lock word at `0x2fb8720960d8` is in a corrupted cross-thread state
(acquired by tid 0xb03, released by tid 0x307 — section 1), so the guard prints
`__cxa_guard_release failed to acquire mutex` and executes the IMMEDIATE_CRASH ud2.
`rax=0x100000000` is the failed guard-release result; `r15=0x30` ties it to the
libobjc owner thread. Naming the exact static local and proving the propagation
requires an unstripped CFT build (dSYM for UUID 4C4C440955553144A170AD4644F310AD)
or a run that dereferences r14 — both blocked by the strip wall today.

## ulock trap probe

Lens-4 (probe, no fix). Question left open by lens-3: how did thread 0x307 get
past `runtimeLock.lock()` without owning the word `0x2fb8720960d8` (acquire tid
0xb03 / release tid 0x307)? Head hypothesis: `os_unfair_lock_lock_slow` falls
through after an `__ulock_wait` failure and returns "success" without acquiring.
This section measures that under the mldr trap and quotes the source path.

### The probe (host, no VM)

`tests/src/ulock-trap-probe.c` (built by `build-freebsd/build-ulock-trap-probe.sh`
into `tests/ulock-trap-probe-macho`, run by `build-freebsd/run-ulock-trap-probe.sh`
under `launch-dynamic`). Two measurements:

1. direct `__ulock_wait` / `__ulock_wake` with `ULF_NO_ERRNO` on a word already
   held (value `0x0badc0de`, non-`NO_OWNER`), wait timeout 40 ms;
2. two-thread race: A holds an `os_unfair_lock`, B calls `os_unfair_lock_lock()`;
   the probe snapshots `A_holds` the instant B's `lock()` returns.

Measured output (`build/ulock-trap-probe-1205-010809.log`, identical on the run
before it, `...-010733.log`):

    ULOCK-TRAP begin
    ULOCK-TRAP direct-wait-held bad rc=-1 errno=2108
    ULOCK-TRAP direct-wake-held ok rc=0 errno=0
    ULOCK-TRAP A-locking
    ULOCK-TRAP A-holds
    ULOCK-TRAP B-calling-lock
    ULOCK-TRAP A-released
    ULOCK-TRAP B-entered A-holds=0
    ULOCK-TRAP race-B-entered-during-hold ok rc=1 errno=0
    ULOCK-TRAP-VERDICT FAIL n=3 bad=1

Reading: B did **not** enter while A held the lock — it blocked, A released, then
B entered (`A-holds=0`). The simple race is correct, so the head hypothesis
("lock_slow returns success without acquiring") is **not reproduced**. The one
failing check is the direct `__ulock_wait` return: `rc=-1 errno=2108`, not the
negative errno `ULF_NO_ERRNO` promises.

### Where the 2108 comes from (source)

`src/external/xnu/darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/psynch/ulock_wait.c`:

    54: if (ret < 0)
    55: {
    56:     ret = errno_linux_to_bsd(ret);
    57:     if (no_errno)
    58:         ret &= ~0x800;
    59: }

`errno_linux_to_bsd(-ETIMEDOUT)` returns **-60** (negative). `-60 & ~0x800` in
two's complement clears bit 11 of a negative number, i.e. subtracts 2048:
`-60 -> -2108`. The `&= ~0x800` was meant to strip a `0x800` tag from a
*positive* tagged errno; applied to the negative value it corrupts it.
`2108 = 0x83C = ETIMEDOUT(60) | 0x800`; the bad-op arm returns
`-(EINVAL|0x800) = -2070` (`2070 = 0x816 = 22 | 0x800`) — both magnitudes are
what the probe saw in `errno`. The `__ulock_wait` stub
(`src/external/xnu/gen/bsdsyscalls/___ulock_wait.S`) then runs `cerror_nocancel`
unconditionally, so the negative return becomes `rc=-1` + `errno=<magnitude>`
regardless of `ULF_NO_ERRNO` — which is why the probe reads `rc=-1`, not `-2108`.

### What lock_slow does with that return (source)

`src/external/libplatform/src/os/lock.c` `_os_unfair_lock_lock_slow`:

    594: int ret = __ulock_wait(UL_UNFAIR_LOCK | ULF_NO_ERRNO | options,
    595:         l, current, 0);
    596: if (unlikely(ret < 0)) {
    597:     switch (-ret) {
    598:     case EINTR:
    599:     case EFAULT:
    600:         continue;
    601:     case EOWNERDEAD:
    602:         _os_unfair_lock_corruption_abort(current);
    603:         break;
    604:     default:
    605:         __LIBPLATFORM_INTERNAL_CRASH__(-ret, "ulock_wait failure");
    606:     }
    607: }

With the measured `ret = -1`, `-ret = 1 = EPERM`, which is none of
EINTR/EFAULT/EOWNERDEAD, so it takes `default` -> `__LIBPLATFORM_INTERNAL_CRASH__`
(a crash, message `ulock_wait failure`). An `__ulock_wait` error return therefore
**crashes** the slow path; it does **not** fall through to a silent acquire. The
"returns success without acquiring" mechanism is refuted by the source, and the
probe's clean handoff confirms the happy path is intact.

### Missing translations (the head's premise, corrected)

`git grep -niE 'ulock|wait2' -- src/startup/mldr` -> 0 lines; the trap
(`src/startup/mldr/freebsd_syscall_trap.c`) has no `515`/`516`/`544` arm, so the
macOS BSD ulock syscalls are not translated in mldr:

| number | name | in mldr trap |
| --- | --- | --- |
| 515 | `SYS_ulock_wait` | absent |
| 516 | `SYS_ulock_wake` | absent |
| 544 | `SYS_ulock_wait2` | absent |

But they are **not** unhandled: `__ulock_wait` reaches
`sys_ulock_wait`/`sys_ulock_wake` in libsystem_kernel's emulation layer (the
`2108`/`2070` magnitudes above are produced there, not by an `ENOSYS` from the
trap — an `ENOSYS` would read `errno=78`). "Absent from the mldr trap" is the
FreeBSD design (syscalls emulated in userspace), not the corruption. The defect
that matters is the `ULF_NO_ERRNO` handling in that emulation layer
(`ulock_wait.c:58`, `ulock_wake.c` same shape, and the unconditional
`cerror_nocancel` in `___ulock_wait.S`).

### Named mechanism and what is left

Named: the corruption is **not** `lock_slow` returning success after an
`__ulock_wait` failure — that path crashes (`lock.c:605`). The measured,
reproducible defect is the `ULF_NO_ERRNO` contract break: `__ulock_wait` returns
`rc=-1 errno=2108` (held word, timed) / `errno=2070` (bad op) instead of a
negative errno, from `ret &= ~0x800` on a negative value plus unconditional
`cerror`. Left open: the acquire-0xb03/release-0x307 pair is not produced by this
path (the two-thread race is correct), so the next lens must look at the
futex/nowaiters protocol — the `ret == 0 || ret == -EAGAIN -> ret = 1`
fake-waiter hack in `sys_ulock_wait` and the fast-unlock path in
`os_unfair_lock_unlock` that issues no `__ulock_wake` — or at the unlock side,
not at the lock_slow failure arm.

### Reconcile with the series (the 17.11 patch was not in the runtime)

The `ULF_NO_ERRNO` fix (`e7509e61b`, 17.11) sits in `build-freebsd/patches/series`
line 26 (`xnu-ulock-wait-no-errno.patch`), but the overlay `libsystem_kernel`
executed the **pre-patch** code: the 05.12 01:08Z run read `rc=-1 errno=2108`.
Cause (named by measurement, not by report): the overlay dylib
(`usr/lib/system/libsystem_kernel.dylib`, md5 `ec68aeffcee744d8f26358d05097786a`,
Dec 4 17:59) was built without the patch applied to the xnu submodule working
tree — `grep 'ret &= ~0x800'` still matched `ulock_wait.c:58`, and
`apply-patches.sh` had not been run against `src/external/xnu` for that build.
The series is applied by `build-freebsd/apply-patches.sh` (called from
`build-all.sh`, `build-darlingserver.sh`, `build-mldr-only.sh`,
`build-stub-data.sh`); the libsystem_kernel rebuild path
(`relink-libsystem-kernel-dirty.sh`) does **not** call it — it relinks from
whatever the submodule tree holds. So a patch that is in `series` but not
applied to the tree is invisible to the relink.

Fix delivered by the standard path: `apply-patches.sh` applied the ulock patch
(`APPLIED xnu-ulock-wait-no-errno.patch`; `ulock_wait.c` now returns `-EINVAL`
and drops `ret &= ~0x800`; `___ulock_wait.S` gains the x86_64 `ULF_NO_ERRNO`
stub), then `relink-libsystem-kernel-dirty.sh INSTALL=1` rebuilt
`libsystem_kernel` from the changed objects (incl. `ulock_wait.c.o` and
`___ulock_wait.S.o`) and installed it over the overlay (new md5
`a88d13b382425228252f9415ba4c9fe4`). Note: `apply-patches.sh` exits 1 on three
pre-existing folded patches (`xnu-dserver-rpc-recv-validate`,
`xnu-thread-selfusage`, `xnu-mac-syscall-enopolicy`) whose files are already in
the tree with drifted context; they are unrelated to ulock and do not block the
relink, but they do abort `build-all.sh` at its `apply-patches.sh || exit 1`
gate.

Re-measured after the fix (PROVENANCE in the log head):
`run-ulock-noerrno-probe.sh` -> `ULOCK-VERDICT pass n=4 bad=0`, the timeout
cases read `rc=-60 errno=0` (was `rc=-1 errno=2108`). The trap probe's direct
`__ulock_wait` check now reads `ok rc=-60 errno=0`, but its two-thread **race**
check flipped to `bad`: `B-entered A-holds=1` (was `A-holds=0`), i.e. B now
enters the critical section while A still holds the lock, on 3/3 runs. The
`ULF_NO_ERRNO` fix therefore did not leave the race unchanged — it exposed the
futex/nowaiters or unlock-side defect the previous section left open. That is
the next lens, now against a corrected runtime.

## Lens-5 (05.12, runtime post-fix md5 a88d13b3): race trace — stub binding artifact, not a ulock waiter/wake defect

Probe (no fix): `tests/src/ulock-race-trace-probe.c` + `build-freebsd/build-ulock-race-trace-probe.sh` / `run-ulock-race-trace-probe.sh`.
It runs N iterations of the A-holds/B-contends os_unfair_lock race and prints per-event
monotonic timestamps + the raw 32-bit lock word (`ULOCK-RT ... ev=... t=... word=0x...`).
Two modes: `stub` calls the linked `os_unfair_lock_lock/unlock`; `real` resolves
`_os_unfair_lock_lock/_unlock` from `/usr/lib/system/libsystem_platform.dylib` via dlopen+dlsym
and calls the real implementation (the one that reaches `_os_unfair_lock_lock_slow` /
`_os_unfair_lock_unlock_slow` and issues `__ulock_wait`/`__ulock_wake`).

### Measurement (3 runs x 3 iterations, both modes)

Runtime/overlay (PROVENANCE header in each log): `git_head=97260f3ebd90b9d5243eed257a127197149925bc`,
`overlay_libsystem_kernel_md5=a88d13b382425228252f9415ba4c9fe4`,
`overlay_libsystem_platform_md5=29ddebfb02e9f4e3675f25d2fa476a43` (original platform; instrumented
platform md5=41a51e575d8ea73709e91be8ce4882bf used only to capture ULOCK-W, then restored).

- `mode=stub` (linked symbols, default): `ULOCK-RT-VERDICT FAIL n=3 bad=3` on every run
  (logs `ulock-race-trace-probe-1205-014521.log`, `...014632`, `...014700`, `...014741`, `...014827`;
  re-confirmed with PROVENANCE `...-stub-r1-...` / run script). B reports `B-entered A-holds=1` while
  the lock word stays `0x00000000` the whole time (never written). No `ULOCK-W` wait/wake lines for
  the race word at all.
- `mode=real` (libsystem_platform `_os_unfair_lock_*` via dlsym): `ULOCK-RT-VERDICT pass n=3 bad=0`
  on 3/3 runs (`ulock-race-real-orig-r1/r2/r3` logs; also `ulock-race-trace-probe-1205-033306.log`).
  The word transitions show real ownership: A takes it (`word=0x00000707`, owner tid A), B blocks and
  enters only after A releases (`A-release word=0x00000706` -> B-enter `word=0x00000a02 A-holds=0`).

### Why stub mode "races" (mechanism, named)

The linked `os_unfair_lock_lock/unlock` resolve to libsystem_kernel's exported weak stubs, not the
real libplatform implementation:

```
$ nm -gU .../usr/lib/system/libsystem_kernel.dylib | grep os_unfair_lock
0000000000043e00 T _os_unfair_lock_lock
0000000000043df0 T _os_unfair_lock_unlock
```

Disassembly of the stub (objdump, libsystem_kernel.dylib): `push %rbp; mov %rsp,%rbp; mov %rdi,-0x8(%rbp); pop %rbp; ret`
(no atomic, no store to the lock word, no `__ulock_wait`/`__ulock_wake`). So "lock" is a no-op: the
word remains 0, A never publishes ownership, and B's "lock" also no-ops and enters immediately — which
the probe records as `B-entered A-holds=1`. This is a binding/stub artifact, not mutual-exclusion
failure inside the real unfair-lock algorithm.

Confirming bind of the probe: `nm -u tests/ulock-race-trace-probe-macho` -> `U _os_unfair_lock_lock` / `U _os_unfair_lock_unlock`
(undefined; resolved at load to the kernel stub). The real implementation lives in libsystem_platform
(`nm -gU .../libsystem_platform.dylib` exports `_os_unfair_lock_lock/_unlock` and contains
`_os_unfair_lock_lock_slow` / `__ulock_wait` / `__ulock_wake`).

### Per-call __ulock_wait/__ulock_wake trace (real implementation)

To satisfy the per-call trace requirement the real platform slow path (source
`src/external/libplatform/src/os/lock.c`) was instrumented to emit one async-signal-safe line per
`__ulock_wait`/`__ulock_wake` (`ULOCK-W t=<ns> op=wait|wake|unlock-fast addr=... tid=... ret=... word=... caller=...`)
and rebuilt as a temporary libsystem_platform.dylib (md5 41a51e5...), installed over the overlay for
the trace runs only, then restored to the original (md5 29ddebfb...). Trace of the race word
(`addr=0x0000000826e920c0`, one iteration, log `ulock-race-trace-probe-real-1205-031124.log`):

```
ULOCK-W t=251653708977000 op=unlock-fast addr=...820c0 tid=...0707 ret=0  word=0x0000000000000706 caller=...0b74   (A unlock slow-path entry / fast xchg logged)
ULOCK-W t=251653709937000 op=wake        addr=...820c0 tid=...0707 ret=0  word=0x0000000000000706 caller=...45c6   (__ulock_wake)
ULOCK-W t=251653710050000 op=wait        addr=...820c0 tid=...1403 ret=1  word=0x0000000000000706 caller=...3773   (B __ulock_wait returned 1 = waiter woke)
ULOCK-W t=251653712447000 op=unlock-fast addr=...820c0 tid=...1403 ret=0  word=0x0000000000001402 caller=...0ce3   (B unlock)
ULOCK-W t=251653713383000 op=wake        addr=...820c0 tid=...1403 ret=0  word=0x0000000000001402 caller=...45c6
```

Ordering against the RT events: B's `__ulock_wait` returns `ret=1` (woken, not -EAGAIN/fake-timeout)
only after A's `__ulock_wake` (`ret=0`), and B's `B-enter` (t=251653711160000, word=0x00001402) comes
after that wait return — i.e. B enters because A unlocked+woke it, not by spuriously acquiring.

### Source citations (candidates a/b, post-apply-patches)

`sys_ulock_wait` (`src/external/xnu/darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/impl/psynch/ulock_wait.c`):

```c
op = operation & XNU_UL_OPCODE_MASK;
if (op == XNU_UL_COMPARE_AND_WAIT || op == XNU_UL_UNFAIR_LOCK)
{
    ret = LINUX_SYSCALL(__NR_futex, addr, FUTEX_WAIT | FUTEX_PRIVATE_FLAG,
        value, (timeout != 0) ? & ts : NULL);
    // unlike ulock_wait(), futex(FUTEX_WAIT) does not return how many
    // other threads are now (still) waiting for the lock.
    // This hack makes userspace believe that there are other pending threads
    // and always take the slow path, which is the safe thing to do if we are unsure.
    if (ret == 0 || ret == -LINUX_EAGAIN)
        ret = 1;
}
...
if (ret < 0)
{
    // ULF_NO_ERRNO: ... return -errno untouched; without the flag the stub turns it into errno and -1.
    ret = errno_linux_to_bsd(ret);
}
return ret;
```

`sys_ulock_wake` (`.../psynch/ulock_wake.c`): returns `0` on success (`ret >= 0 -> ret = 0`), maps
errors via `errno_linux_to_bsd`; no `__ulock_wake` is skipped by this layer (it always issues FUTEX_WAKE).

Unlock fast/slow path (`src/external/libplatform/src/os/lock.c`, `_os_unfair_lock_unlock` /
`_os_unfair_lock_unlock_slow`): unlock does an atomic xchg of the word to `OS_LOCK_NO_OWNER` then
returns immediately on the uncontended fast path (`if (likely(current == self)) return;`). It calls
`_os_unfair_lock_unlock_slow` -> `__ulock_wake(UL_UNFAIR_LOCK | ULF_NO_ERRNO, l, 0)` only when the
word carried waiters/was not the plain owner value. This is the standard design (wake only when
contended) — consistent with the trace (wake emitted on the contended iteration, ret=0).

### Reconcile / verdict

- Candidate (a) "futex/nowaiters fake-waiter makes waiter spuriously acquire": **not observed**.
  In the real-implementation trace `__ulock_wait` returns `ret=1` only after a matching `__ulock_wake`
  ret=0, and B never enters while A holds (pass 3/3 x 3 runs). The fake-waiter (`ret==0||-EAGAIN -> 1`)
  exists in source but did not manifest as a bad acquire in this probe.
- Candidate (b) "unlock fast path issues no __ulock_wake so waiter hangs/misbehaves": **not the cause
  of the reported race**. Contended unlock did issue `__ulock_wake` (ret=0) and the waiter woke.
- The reported `B-entered A-holds=1` on 3/3 (lens-4 / post-fix note) reproduces ONLY when the lock
  resolves to libsystem_kernel's no-op weak stubs (mode=stub, word stays 0x0, no ULOCK-W). With the real
  libsystem_platform implementation the race does not reproduce (pass 3/3 x 3 runs).

**Named mechanism:** the observed "race" is an os_unfair_lock symbol-binding defect (calls bind to
libsystem_kernel empty stubs that never write the lock word), not a futex/nowaiters or wake-missing
defect in the ulock wait/wake path. Next lens should target why the guest binds os_unfair_lock to the
kernel stubs instead of libsystem_platform (symbol resolution / two-level namespace / weak-export
ordering), and re-run the race probe against the real bound symbol in the Chrome process context.

## Lens-6 (05.12, runtime git_head 4b7b20c74): WHY the guest binds os_unfair_lock to the kernel stub — umbrella reexport order, not weak-vs-strong

### The probe run (PROVENANCE in the log header, by content)

Both runs used `build-freebsd/run-ulock-race-trace-probe.sh` with `PROBE_ENV="DYLD_PRINT_BINDINGS=1"`,
one iteration each. PROVENANCE line (grep by content, `grep -a PROVENANCE <log>`):

```
PROVENANCE git_head=4b7b20c74807bb2a088768744818df20297ac091 overlay_libsystem_kernel_md5=a88d13b382425228252f9415ba4c9fe4 overlay_libsystem_platform_md5=29ddebfb02e9f4e3675f25d2fa476a43
```

Logs: `build/ulock-race-trace-probe-1205-080415.log` (mode=stub, `ULOCK-RT-VERDICT FAIL n=1 bad=1`),
`build/ulock-race-trace-probe-1205-080508.log` (mode=real, `ULOCK-RT-VERDICT pass n=1 bad=0`).

### Bind trace: the probe binds to the kernel stub, the system libs bind to platform

`grep -a 'bind:.*os_unfair_lock' <log>` (stub run; the real run shows the same two probe lines —
the probe's *linked* symbols bind to kernel in both modes, real mode only bypasses them via dlsym):

```
dyld: bind: libsystem_c.dylib:0xB2425EFB720 = libsystem_platform.dylib:_os_unfair_lock_lock, *0xB2425EFB720 = 0xB24262B2940
dyld: bind: libsystem_c.dylib:0xB2425EFB730 = libsystem_platform.dylib:_os_unfair_lock_unlock, *0xB2425EFB730 = 0xB24262B3650
dyld: bind: ulock-race-trace-probe-macho:0x8272E1008 = libsystem_kernel.dylib:_os_unfair_lock_unlock, *0x8272E1008 = 0xB2425FB3DF0
dyld: bind: ulock-race-trace-probe-macho:0x8272E1010 = libsystem_kernel.dylib:_os_unfair_lock_lock, *0x8272E1010 = 0xB2425FB3E00
dyld: lazy bind: libsystem_pthread.dylib:0xB24262A8240 = libsystem_platform.dylib:_os_unfair_lock_lock_with_options, ...
```

So the *same* symbol `_os_unfair_lock_lock` resolves to **libsystem_platform** for `libsystem_c` /
`libsystem_pthread`, but to **libsystem_kernel** for the probe. The difference is the reference, not the
symbol: the probe links the umbrella `libSystem.B.dylib` and its undefined symbols are `(from libSystem)`,
while libsystem_c/pthread carry a direct two-level reference `(from libsystem_platform)`:

```
$ llvm-nm -m tests/ulock-race-trace-probe-macho | grep os_unfair_lock
                 (undefined) external _os_unfair_lock_lock (from libSystem)
                 (undefined) external _os_unfair_lock_unlock (from libSystem)
$ llvm-nm -m overlay/usr/lib/system/libsystem_c.dylib | grep os_unfair_lock_lock
                 (undefined) external _os_unfair_lock_lock (from libsystem_platform)
```

### Named mechanism: umbrella reexport order puts the weak kernel stub first

`libSystem.B.dylib` reexports **both** libs, kernel before platform (`llvm-otool -L libSystem.B.dylib`,
numbered by `grep -n reexport`):

```
11:	/usr/lib/system/libsystem_kernel.dylib (..., reexport)
23:	/usr/lib/system/libsystem_platform.dylib (..., reexport)
```

A two-level reference *to the umbrella* is resolved by walking the umbrella's reexport list in order and
taking the first image that defines the symbol. Kernel is reexport #11, platform #23, so the umbrella
lookup hits kernel first. The kernel definition is a **weak external** no-op stub, the platform one a
strong external real implementation:

```
$ llvm-nm -m overlay/usr/lib/system/libsystem_kernel.dylib | grep _os_unfair_lock_lock
0000000000043e00 (__TEXT,__text) weak external _os_unfair_lock_lock
$ llvm-nm -m overlay/usr/lib/system/libsystem_platform.dylib | grep -E '_os_unfair_lock_(lock|unlock)$'
0000000000001940 (__TEXT,__text) external _os_unfair_lock_lock
0000000000002650 (__TEXT,__text) external _os_unfair_lock_unlock
```

Weak-vs-strong does **not** save the probe here: the two-level lookup through the umbrella stops at the
first reexport that defines the name (kernel), so the weak stub wins over the later strong platform
definition. libsystem_c/pthread escape it only because their reference names platform directly, bypassing
the umbrella order. The stub body is the no-op seen in lens-5 (`push rbp; mov rdi,-8(rbp); pop rbp; ret`,
no store to the lock word), which is why mode=stub leaves `word=0x0` and reports `B-entered A-holds=1`.

### Reconcile with lens-5 (stub FAIL 3/3 / real pass 3/3)

- mode=stub `FAIL n=1 bad=1` (word stays `0x00000000`, `B-enter A-holds=1`): the probe's linked
  `_os_unfair_lock_lock/unlock` bound to `libsystem_kernel.dylib` (trace above) — the no-op stub.
- mode=real `pass n=1 bad=0` (word `0x00000707` -> `0x00000706` -> `0x00000a02`, `B-enter A-holds=0`):
  the probe resolved the real `libsystem_platform` `_os_unfair_lock_*` via dlopen+dlsym, bypassing the
  umbrella order; real ownership transitions, no spurious acquire.
- This is the same split lens-5 measured 3/3 x 3 runs; lens-6 adds the *cause* of the stub bind (umbrella
  reexport order + weak kernel stub), which lens-5 left as the open "next lens" question.

### What to fix (NOT done in this branch)

The defect is the umbrella `libSystem.B.dylib` reexport order (kernel weak stub exported before the real
libsystem_platform), which makes any umbrella-linked guest bind os_unfair_lock to the no-op stub. Candidate
fixes (for a later branch, not here): reorder the umbrella reexport so libsystem_platform precedes
libsystem_kernel, or drop/retire the kernel weak `_os_unfair_lock_*` stub so the umbrella lookup falls
through to platform, or link guests that need the real lock directly against libsystem_platform. The
accept-gate stays red on purpose: this branch only names the mechanism and cites the bind, it does not
change the reexport order or the stub.

## Lens-7 (05.12, runtime git_head 2e62f7227, overlay kernel md5 cb55c4be): the guest dylib is rebuilt from the fixed source — 0 weak exports, the umbrella falls through to platform, stub mode passes 3/3

Lens-6 named the cause (umbrella reexport order puts the weak kernel stub first) but left the stub in
place: the guest `libsystem_kernel.dylib` still exported the two no-op `_os_unfair_lock_lock/unlock`
(weak external +0x43e00/+0x43df0, md5 a88d13b3), so the umbrella lookup stopped at kernel and the probe
bound to the stub (mode=stub FAIL). The source was already fixed (xnu 6ec4c52 drops the weak stubs and
imports the platform implementation), but the guest dylib had not been relinked. This lens rebuilds it.

### Which root the probe actually loads

`tests/launch-dynamic-smoke.c` sets `__mldr_DYLD_ROOT_PATH` to `$DARLING_OVERLAY` and stages the
overlay's `usr/lib/system` closure into a per-run local cache before exec'ing mldr; dyld then loads
every guest dylib from that overlay root. So the dylib the probe/Chrome loads is
`$DARLING_OVERLAY/usr/lib/system/libsystem_kernel.dylib` (the relink copies under `build/` are scratch
and not on the load path). The PROVENANCE header of the run log names it by md5
(`overlay_libsystem_kernel_md5=cb55c4be...`), so a stale overlay is distinguishable from the branch's code.

### What was rebuilt (md5 before -> after)

The two emulation objects that carried the weak stubs were recompiled from the fixed source and the
thin x86_64 kernel dylib relinked with the platform firstpass as an explicit input (its install name is
`/usr/lib/system/libsystem_platform.dylib`, it has no kernel dependency, so ld64 records the
LC_LOAD_DYLIB and resolves the now-undefined imports at static link):

```
$ sh build-freebsd/relink-libsystem-kernel-objs.sh <out> \
    .../emulation.dir/src/linux_premigration/ext/file_handle.c.o \
    .../emulation.dir/src/xnu_syscall/bsd/impl/bsdthread/workq_kernreturn.c.o
$ md5 -q <out>/libsystem_kernel.dylib      # cb55c4be8e351a54c7bcccc3b823c5c5 (was a88d13b382425228252f9415ba4c9fe4)
```

Installed over `$DARLING_OVERLAY/usr/lib/system/libsystem_kernel.dylib` (previous copy kept as
`<out>/libsystem_kernel.dylib.prev`, md5 a88d13b3). The relink script gained the platform link input:
the final-pass kernel link has no platform (platform is not a sibling), so without it ld64 fails with
`symbol(s) not found for architecture x86_64` on the now-undefined `_os_unfair_lock_*`.

### nm of the loaded dylib: 0 exports of _os_unfair_lock_*

```
$ llvm-nm -m $DARLING_OVERLAY/usr/lib/system/libsystem_kernel.dylib | grep -i os_unfair_lock
                 (undefined) external _os_unfair_lock_lock (from libsystem_platform)
                 (undefined) external _os_unfair_lock_unlock (from libsystem_platform)
$ llvm-otool -L $DARLING_OVERLAY/usr/lib/system/libsystem_kernel.dylib | grep -i platform
        /usr/lib/system/libsystem_platform.dylib (compatibility version 1.0.0, current version 0.0.0)
```

The kernel no longer *exports* either symbol (they are undefined imports bound two-level to platform),
and it now carries an LC_LOAD_DYLIB to platform. The umbrella reexport order (kernel #11 before
platform #23) no longer matters: the umbrella lookup walks its reexports and takes the first image that
*defines* the name — kernel no longer defines it, so the lookup falls through to platform.

### Bind line and verdicts (stub mode, PROVENANCE header by content)

```
$ PROBE_ENV="DYLD_PRINT_BINDINGS=1" sh build-freebsd/run-ulock-race-trace-probe.sh stub 1 120
PROVENANCE git_head=2e62f7227... overlay_libsystem_kernel_md5=cb55c4be... overlay_libsystem_platform_md5=29ddebfb...
dyld: bind: ulock-race-trace-probe-macho:0x... = libsystem_platform.dylib:_os_unfair_lock_unlock, ...
dyld: bind: ulock-race-trace-probe-macho:0x... = libsystem_platform.dylib:_os_unfair_lock_lock, ...
ULOCK-RT-VERDICT pass n=1 bad=0
```

The probe's linked `_os_unfair_lock_lock/unlock` now bind to **libsystem_platform** (was libsystem_kernel
in lens-6). The 3-iteration stub run (no bind trace) is `ULOCK-RT-VERDICT pass n=3 bad=0`, with real
ownership transitions in the word (`0x00000000 -> 0x00000707 -> ... -> A-holds=0`), not the no-op stub's
`word=0x0 / A-holds=1` FAIL that lens-5/6 measured.

### Reconcile with lens-6 (umbrella fall-through on platform)

Lens-6's "what to fix" listed three candidates; this lens takes the second — *drop/retire the kernel weak
`_os_unfair_lock_*` stub so the umbrella lookup falls through to platform* — which the source commit
(xnu 6ec4c52) already did. The missing step was the relink: the guest dylib was stale. With the rebuild,
the umbrella's first-defining-image walk skips kernel (no definition) and lands on platform's strong
implementation, exactly the fall-through lens-6 predicted. The accept-gate is now green on its own terms:
the probe binds to platform and mode=stub passes 3/3.
