# OSPROD-TRACE — lens-14: what the guest really gets from kern.osproductversion

Lens-14. **Probe only, no fix.** Lens-13 (CHECK-18C85B8.md) named the front of
both Dec 6 runs: a genuine `ud2` `ImmediateCrash` at CFT+0x18C85B8, reached from
`je 0x18c85b2` at CFT+0x18C82E7 (`cmpb $0,-0x38(%rbp)`) in the function at
CFT+0x18C8290 that parses `kern.osproductversion` through the call at CFT+0x18C8650.
The question this lens answers: **what value of `kern.osproductversion` reaches the
guest, what lands in `-0x38(%rbp)`, and why the `cmpb $0` takes the `je` to the
CHECK.** Answer: the guest is handed `"11.7."` (truncated, no trailing `4`), the
version parser splits it into `["11","7",""]`, the empty third component is what
the CHECK trips on.

Source log: `$DARLING_BUILD_DIR/chrome-sr-osprobe1.log` (2.2 MB), PROVENANCE
`git_head=c57bdf016811f10cd09a9877f6f1392636295070`, overlay libsystem_kernel
md5 `385692fcd283b20f1b08c02e3e5140b6` (the probe build; pre-probe backup
`2798c10768740565746ffe1f49e09e34` kept as `libsystem_kernel.dylib.pre-osprod`).

---

## 1. The probe

Two parts, both diagnostic, neither changes behaviour.

### (a) Trap-path probe in the guest kernel

`handle_osproductversion` in
`src/external/xnu/darling/src/libsystem_kernel/emulation/src/xnu_syscall/bsd/helper/misc/sysctl_kern.c`
now logs every query on the trap path (async-signal-safe raw write to fd 2, the
`__simple_fprintf` precedent): the caller's requested buffer length, the emulated
host value and its `strlen`, the reported `out_len`, and the hex of the bytes left
in the guest buffer. No `copyout_string` change -- the pre-patch `strlen` semantics
are left exactly as they were, so the probe measures the real behaviour.

Rebuild (one object, relinked, nothing written into the build tree):
```sh
sh build-freebsd/relink-libsystem-kernel-objs.sh <outdir> \
   src/external/xnu/darling/src/libsystem_kernel/emulation/CMakeFiles/emulation.dir/src/xnu_syscall/bsd/helper/misc/sysctl_kern.c.o
cp <outdir>/libsystem_kernel.dylib overlay/usr/lib/system/libsystem_kernel.dylib
# the batch runs with DARLING_KEEP_LOCAL=1, so the staged copy must match too:
sudo cp <outdir>/libsystem_kernel.dylib /tmp/darling-local-overlay/usr/lib/system/libsystem_kernel.dylib
```

The probe change lives in the `src/external/xnu` submodule (whose tree is dirty),
not committed there; it is captured as
`build-freebsd/patches/osprod-probe.patch` (`git -C src/external/xnu diff -- <that
one file>`). Apply with
`git -C $DARLING_SRC_DIR/src/external/xnu apply $DARLING_SRC_DIR/build-freebsd/patches/osprod-probe.patch`.

### (b) Mini guest probe

`tests/src/macos-version-parse-probe.c` (already in tree) does the browser's own
lookup -- size query (NULL buffer), read with exactly that size, drop the trailing
NUL, split on '.', every component must be a plain decimal integer -- and prints
`PROBE-OK`/`PROBE-FAIL`. It is the same parse the CFT function performs.

## 2. What the guest got (canon-12061 + probe, chrome-sr-osprobe1.log)

The two probe lines, verbatim (`:28967`, `:28968`), immediately before the death:

```
OSPROD-PROBE req_len=0 host="11.7.4" host_strlen=6 out_len=6 buf_hex=
OSPROD-PROBE req_len=6 host="11.7.4" host_strlen=6 out_len=6 buf_hex=31312e372e00
```

Reading the two calls:

- **Size query** (`req_len=0`): the guest asks how big the value is. The host
  value is `"11.7.4"` (`host_strlen=6`). `copyout_string` reports `out_len=6` --
  the `strlen`, **not** `strlen+1`. XNU reports the length *including* the NUL, so
  a caller that trusts `out_len` allocates 6 bytes and later drops the trailing NUL.
- **Read** (`req_len=6`): the guest reads into a 6-byte buffer. `buf_hex=31312e372e00`
  is `"11.7." + NUL` -- the `'4'` is gone. The buffer holds 5 characters and a NUL;
  the 6th byte the caller expected (the `'4'`) was never written because the buffer
  is one byte too small (it sized for `strlen`, not `strlen+1`).

So the value that reaches the guest is **`"11.7."`** (truncated), and the size the
guest was told (6) is one short of what a NUL-terminated `"11.7.4"` needs (7).

## 3. Why `cmpb $0,-0x38(%rbp)` takes the `je` (death, `:29055`–`:29067`)

CFT base for this run (`:2574`): `mh=0x28082d79f000`. Death RIP `0x28082f0675b8`:
`0x28082f0675b8 - 0x28082d79f000 = 0x18C85B8` -- the lens-13 CHECK site.

```
:29055  CHECK-SITE-OUTSIDE: rip=0x28082f0675b8 module_off=0x18c85b8 (CFT ud2 outside resume window, no resume)
:29056  genuine SIGILL (ud2, not a patched trampoline) at 0x28082f0675b8 <unknown> rip=0x28082f0675b8 rax=0x100000000
...
:29067  FATAL signal 4 (code=5) at addr=0x28082f0675b8
```

The function at CFT+0x18C8290 parses the version as `major*10000 + minor*100 +
patch` (`StringToInt` on three fields; the split call is at CFT+0x18C8650). Given
`"11.7."` the split on '.' yields `["11", "7", ""]`. The third component is the
empty string; `StringToInt("")` fails, the parse result byte at `-0x38(%rbp)` is
left **0**, and

```
18c82e3: cmpb $0x0,-0x38(%rbp)
18c82e7: je 0x18c85b2              ; byte==0 -> callq 0x53258a0 -> int3;ud2
```

takes the `je` to the `int3;ud2` `IMMEDIATE_CRASH()` at CFT+0x18C85B7/B8. That is
the death. `rax=0x100000000` is a stale predicate immediate (lens-13 §2), not the
CHECK's argument.

**Chain, end to end:** `copyout_string` reports `strlen` (6) not `strlen+1` (7) ->
guest sizes a 6-byte buffer and reads `"11.7."` -> version parser splits to
`["11","7",""]` -> empty third field fails `StringToInt` -> result byte
`-0x38(%rbp)=0` -> `cmpb $0` -> `je` -> `int3;ud2` at CFT+0x18C85B8.

## 4. Cross-check with the mini guest probe

`macos-version-parse-probe` performs exactly this lookup and, on the pre-patch
kernel, fails the same way (`component 2 of "11.7." is not an integer`). It is the
isolated, single-process form of the same measurement the CFT run shows in situ.

## 5. Verdict (no fix)

The guest receives `"11.7."`, not `"11.7.4"`: `copyout_string` reports the string
`strlen` (6) while XNU string sysctls report the length including the NUL (7), so a
caller that sizes a buffer from the reported length and then drops the trailing NUL
is one byte short and loses the final field. The CFT version parser turns that into
an empty third component, whose failed `StringToInt` leaves the `-0x38(%rbp)` byte
zero and trips the `kern.osproductversion` CHECK at CFT+0x18C85B8.

**No code change is proposed here.** The candidate fix (count the NUL, truncate to
the caller's buffer) already exists as
`build-freebsd/patches/xnu-sysctl-string-nul.patch` and is **not applied in this
branch** -- this lens only measures. Applying it is the next lens step's decision.