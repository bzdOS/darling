# CFT sway live front — wl_display_connect succeeds against a live compositor; window not created; next death = jump to unmapped 0x400000000

State of Dec 3 (post-merge of 7416fb189 into pr-arm64): the post-fix probe
(CFT-READCLASS-POSTFIX.md) proved the readClass death gone, but died at
`wl_display_connect returned 0x0` because the probe environment had no
compositor socket. This probe re-runs the SAME differential scenario
(CFT-DLOPEN-FWSTAGE.md, CHROME_APP set) against a LIVE headless sway and
measures the real post-fix front. No fix attempted.

## The live sway (the only intended differential vs the rcfx run)

Headless sway per the §8.5 series recipe, on the shared test runtime dir
`XDG_RUNTIME_DIR=/tmp/wayland-test` (stale sockets from October runs
removed first):

```sh
WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman \
  XDG_RUNTIME_DIR=/tmp/wayland-test sway --unsupported-gpu
```

`swaymsg -t get_version` answered `1.12` before the run; sway stayed
alive through the whole run and its stderr shows only the two usual
headless lines (no config for output HEADLESS-1, tray user-bus) — no
client-communication error, no complaint at client death. The guest
reaches the socket through the runner's `DARLING_GUEST_EXPOSE` link (the
socket is only connect()ed, so a link is enough). Everything else is the
rcfx invocation unchanged: same overlay (`overlay_appkitextras` md5
ad457519… identical in both logs' PROVENANCE :2), same full re-staging
(no DARLING_KEEP_LOCAL), no CHROME_ARGS, 600 s timeout; the mldr
GUARD-FAIL line (installed 3ae2651d != build 8894896f) is byte-identical
in both logs — same condition as the accepted baseline, the run uses the
build's mldr.

## The run (Dec 3, CHROME_APP set, live sway)

`chrome-wl-run.sh 1 600` with `CHROME_LOG_PREFIX=chrome-wl-slf`. Log
`$DARLING_BUILD_DIR/chrome-wl-slf-1.log`; PROVENANCE by content (grep,
do not count — the wrapper prints lines before it):

```
$ grep -n 'PROVENANCE git_head' chrome-wl-slf-1.log
:2  PROVENANCE git_head=7416fb189ff9252b16a4ae4fd396998e85ee21d8 …
:29 [launch] STAGING end / GUEST-EXEC pid=53446 t=75s
:64 Chrome framework staged: /tmp/darling-local-overlay/Frameworks/Google Chrome for Testing Framework.framework
```

276 `dyld: loaded` images (the socketless rcfx run: 276) — the same
cascade; the staged framework is 267024384 bytes. The readClass fix
still holds: `grep -c 'libobjc.A.dylib+0x24686'` → 0.

## The measurement: wl_display_connect SUCCEEDS

Before (socketless probe env, chrome-wl-rcfx-1.log, Dec 3 14:10):

```
:25379 [WaylandDisplay] wl_display_connect returned 0x0
:25382 libc++abi: terminating with uncaught exception of type NSException
:25384 … Terminating app due to uncaught exception 'NSException', reason: 'Failed to connect to a window server. …
:25713 [darling-mldr] SEGV-SITE-PROBE: rip=0x28 0x28 <unknown> ok=00 …
:26046 [launch] GUEST-EXIT pid=32381 status=0xb t=98s
```

After (this run, live sway, chrome-wl-slf-1.log):

```
:25199 [WaylandDisplay] wl_display_connect called, WAYLAND_DISPLAY=wayland-1 XDG_RUNTIME_DIR=/tmp/wayland-test
:25207 [WaylandDisplay] wl_display_connect returned 0x348f91c6b000
:25214 [WaylandDisplay] fd=10 is_sock=1 flush=12
:25277 [WaylandDisplay] roundtrip1 returned 57, compositor=0x348f91c09500 shm=0x348f91c09440 wmBase=0x348f91c09560 output=0x348f91c09620 seat=0x348f91c095c0
:25283 [WaylandDisplay] seat.capabilities: keyboard=0 pointer=0 kbd_iface->name=wl_keyboard ptr_iface->name=wl_pointer
```

`grep -c 'wl_display_connect returned 0x0'` → 0. The connect returns a
real display pointer, the registry roundtrip binds all 57 globals the
live sway advertises (wl_compositor, wl_shm, xdg_wm_base, wl_seat,
wl_output), and the seat reports no input devices (headless without
input, expected). The socketless run's whole death chain (connect 0x0 →
NSException → abort → SEGV rip=0x28) is passed.

## The window: NOT created

The front reaches the AppKit window path — the probe hooks install:

```
:25284 WLPROBE: currentDisplay class=WaylandDisplay
:25285 WLPROBE: newWindowWithDelegate hooked on WaylandDisplay prev=0x348fa468a8e0
:25286 WLPROBE: WaylandWindow init+surface hooked
:25287 WAYLAND-EVENTS installed: blocking event wait in -[WaylandDisplay nextEventMatchingMask:...]
```

but no NSWindow is ever ordered front, and the compositor never sees a
view:

```
$ grep -c 'ORDERFRONT-PROBE' chrome-wl-slf-1.log
0
$ swaymsg -t get_tree | grep -c '"shell"'   # this sway's IPC, read-only
0
```

A `grim` snapshot was taken after the death (chrome-wl-slf-1.png, 6004
bytes): a blank headless frame — no surface was ever committed.

## Named next death point: SIGSEGV at unmapped rip=0x400000000 in the event path

After the event-wait install the guest spins in a signal-65/mig loop
(`[dserver-sendsignal] pid=74522 tid=100271 signal=65 ret=0x2f5f5f` →
`SIGDELIVERY-PRE signo=65` → `migprobe deliver id=3705/3703/3706` →
`recv-fail mr=0x10004003`, repeating from :25301), then dies:

```
:25526 [darling-mldr] CRASH-HANDLER-ENTER signal=011
:25542 [darling-mldr] SEGV-SITE-PROBE: rip=0x400000000 0x400000000 <unknown> ok=00 ins=0000000000000000 0000000000000000
:25637 Received signal 11 SEGV_MAPERR [migprobe] deliver id=3705 addr=0x348fc470b0dc size=44 bits=0x1200
:26067 [launch] GUEST-EXIT pid=74522 status=0xb t=78s
```

(:26067 as printed carries a torn record prefix from the log reader;
the record itself is the GUEST-EXIT line.)

The faulting rip is the constant 0x400000000, unmapped and unreadable
(ok=00, zero instruction bytes): a call/jump through a bad pointer. This
is NOT a CHECK death — the log contains no `Check failed` line
(`grep -c 'Check failed'` → 0) and the site is not inside the Chrome
framework. Secondary SEGVs follow inside the crash path (mldr+0x1f2b3
:25850; libsystem_kernel.dylib+0x2d3e5 :25865 — the 9090… int3 padding
is the crashpad handler's own traps), same abort-path noise shape the
rcfx run had at rip=0x28.

## Verdict (one line)

wl_display_connect = fixed by environment (0x0 → 0x348f91c6b000 against
live sway, 57 globals bound, seat seen); window NOT created (ORDERFRONT
0, sway views 0, grim blank); next death = jump to unmapped 0x400000000
after the AppKit event-wait install (:25542, signal-65/mig loop from
:25301), a bad-pointer call, not a CHECK; next action = symbolize where
the 0x400000000 call comes from (an abort-trace/trap run of the same
scenario) — repair is a separate step, not this branch.

## Repro

```sh
# 1. live headless sway on the test runtime dir (fresh sockets)
rm -f /tmp/wayland-test/wayland-* /tmp/wayland-test/sway-ipc.*
WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman \
  XDG_RUNTIME_DIR=/tmp/wayland-test sway --unsupported-gpu &
# wait for /tmp/wayland-test/wayland-1, then verify: swaymsg -t get_version
# 2. the differential run (CHROME_APP set; the socketless side of the
#    differential is the rcfx run: same invocation, empty mktemp XDG dir)
export PATH=/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin
export DARLING_SRC_DIR=<src> DARLING_OVERLAY=<overlay> DARLING_BUILD_DIR=<build>
export CHROME_APP='<chrome-cft>/chrome-mac-x64/Google Chrome for Testing.app'
export XDG_RUNTIME_DIR=/tmp/wayland-test WAYLAND_DISPLAY=wayland-1
export DARLING_GUEST_EXPOSE=/tmp/wayland-test CHROME_LOG_PREFIX=chrome-wl-slf
sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" 1 600
# check: grep -n 'wl_display_connect returned' <log> → non-zero pointer;
#        grep -c ORDERFRONT-PROBE <log> → 0; death quote rip=0x400000000
```

Result (this run): connect 0x348f91c6b000 (:25207), 57 globals bound
(:25277), window path entered (:25284-:25287), ORDERFRONT-PROBE 0, sway
get_tree views 0, GUEST-EXIT 0xb t=78s at SEGV rip=0x400000000 (:25542);
WRAPPER_RC=124 after WRAPPER_DURATION=610s — two crashpad children
outlived the dead guest until the 600 s timeout reaped the tree (same
design as rcfx's 629 s); the timeout kill itself proves nothing, the
guest-side measures above do.
