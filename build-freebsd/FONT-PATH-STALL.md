# Font-path stall: the third front (r3e1, the canon on the accepted tip)

Run `chrome-sr-r3e1.log` (line 2: `PROVENANCE git_head=b7bb881f12921ebc4e52d1b5cdb488b025f958ca`,
`overlay_appkitextras=540755118087c44015b20436b0669f28`). The canon never reaches the second
window: `grep -c 'NSSTART-PROBE:' = 0`, `grep -c 'No font found' = 0`, `SNAP windows=0`
(line 79304), no `ORDERFRONT-PROBE`.

## (a) The SIGILL is the fallthrough of `___simple_abort`, one second past the timeout

```
92959: genuine SIGILL (ud2, not a patched trampoline) at libsystem_kernel.dylib+0x2986a rip=0x28ace939986a rax=0x0
92000: KILL-AUDIT: pid=56272 sig=6 from libsystem_kernel.dylib+0x2d3e3
91999: sigexc: dserver_rpc_interrupt_enter failed code=-111 (continuing)
93150: [launch] GUEST-EXIT pid=56272 status=0x4 t=121s
93152: WRAPPER_RC=124
93153: WRAPPER_DURATION=150s TIMEOUT=120s
```

`llvm-objdump -d --start-address=0x29820 --stop-address=0x29880 libsystem_kernel.dylib`:

```
0000000000029850 <___simple_abort>:
  29854: callq 0x3c650 <_sys_getpid>
  29859: movl %eax, %edi
  2985b: movl $0x6, %esi
  29860: movl $0x1, %edx
  29865: callq 0x39b40 <_sys_kill>
  2986a: ud2
```

So the guest called `___simple_abort` (kill(getpid(), SIGABRT); ud2). The delivery of signal 6 to
the dserver fails (`code=-111`), the handler prints "continuing", `_sys_kill` returns, and the
`ud2` fallthrough executes: `FATAL signal 4 (code=5)`, `GUEST-EXIT status=0x4` at t=121s, one
second after `TIMEOUT=120s`, with `WRAPPER_RC=124`. Class: teardown-reentry at the 120 s
boundary (wt44) — not a genuine pre-timeout ud2.

## (b) The last guest marker, and why vis4b1 reached ORDERFRONT

r3e1: three `NSSTART-PROBE installed` (14501, 39683, 54975) and **no** `NSSTART-PROBE:` hit; the
last timestamped guest line is 56862 (`1129/042518`, t=11s); the last shim lines are
91990-91992 `CALLED: O2ColorSpaceCreateWithName`, then 91996-91998 `semaphore_timedwait failed
(internally): -111`; `SNAP windows=0` at 79304 (t=30s); `HANGDUMP ... at=80s` at 91950.

vis4b1 (`git_head=1b590c9a`, `overlay_appkitextras=5017cb8a`): 25581 `NSSTART-PROBE: NSApplication
run enter`, 26074 `ORDERFRONT-PROBE: create t=0s visible=1 occlusion=2 windows=1`, 26861
`GUEST-EXIT status=0x6 t=13s`, 50x `No font found`.

The only PROVENANCE difference between the runs is the font fix. vis4b1 aborted at 13 s on the
font path *after* the window existed; r3e1 never enters `NSApplication run` and goes silent at
t=11 s. Where exactly it stops is what the counted probe answers.

## Step 2: counted probe (this branch)

`font.c`: the one-shot `[appkit-font]` marker becomes a counted trace — the first 24 calls print
`[appkit-font] #n convertFont:toHaveTrait: (NSFont|NSFontManager) -> arg|self|Helvetica`. The last
line of a stalled canon then names the call the guest stopped at (or right after); zero lines
would mean the font path is not entered at all.

Repro: `sh build-freebsd/build-stub-data.sh --install` (recompiles the behaviours, installs
`AppKitExtras.dylib`; md5 540755118087c44015b20436b0669f28 -> ad4575190daa9cfafc09fbde340b5f37).

## Step 2 result (r4e2): the font path is not entered at all

Canon on the counted-trace tip (`git_head=5bd23115a`, `overlay_appkitextras=ad4575190daa9cfafc09fbde340b5f37`):
`sh build-freebsd/chrome-sr-batch.sh r4e2 1 120` -> `chrome-sr-r4e21.log`, GUEST-EXEC=4s, 125s,
`RC=124`, `SNAP windows=0`, GUEST-EXIT status=0x100 t=120s.

- **0 `[appkit-font]` lines**: `convertFont:toHaveTrait:` is never reached, so the font path is not
  where the guest stops. The probe moves earlier in the stack (graphics/display init), not deeper
  into the font code.
- last guest markers: `HANGDUMP ... at=80s` (25268), then `STUB CGError
  CGDisplayRegisterReconfigurationCallback` (x2) and 12x `CALLED: O2ColorSpaceCreateWithName`
  (25270-25282), then `semaphore_timedwait failed (internally): -111` (25283, ETIMEDOUT).
- death: `KILL-AUDIT pid=48476 sig=6 from libsystem_kernel.dylib+0x2d3e3` (abort), delivery fails
  (`sigexc dserver_rpc_interrupt_enter failed code=-111`), `___simple_abort` ud2 fallthrough ->
  `GUEST-EXIT status=0x100 t=120s`, `WRAPPER_RC=124`, `TIMEOUT=120s`. Same class as r3e1:
  teardown-reentry at the 120 s boundary (wt44), not a genuine pre-timeout crash.
- why vis4b1 reached ORDERFRONT and r3e1/r4e2 do not: vis4b1 aborted at 13 s on the font path
  *after* the first window existed; with the font fix the guest no longer aborts there but never
  enters `NSApplication run` — it stalls in graphics/display init (O2 color spaces + display
  reconfiguration callback) and waits on a semaphore the stubbed display path never signals.

## Step 3: move-earlier probe (this branch)

`Onyx2D/O2ColorSpace.m` (patch `cocotron-o2-colorspace-return-trace.patch`): each return path of
`O2ColorSpaceCreateWithName` prints `RETURN: O2ColorSpaceCreateWithName <sRGB|P3|NULL> <ptr>`, so
the last line before the `semaphore_timedwait` teardown names whether the last O2 call returned
(stall is after it, on the semaphore) or hung inside. Zero new information would mean the probe
must move to the semaphore wait itself.

Repro: `sh build-freebsd/build-gui.sh` (recompiles Onyx2D) then
`sh build-freebsd/chrome-sr-batch.sh r4e3 1 120` -> `$DARLING_BUILD_DIR/chrome-sr-r4e31.log`.