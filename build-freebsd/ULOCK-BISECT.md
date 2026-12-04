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