# CFT readClass post-fix probe — the fix works; next death = wl_display_connect (no compositor in the probe env)

State of Dec 3 (post-merge of ef959b61c into pr-arm64): the readClass fix
0ee9ccf4c "Fix NULL ObjC class exports in stub frameworks" had never been
exercised end-to-end — every run so far shared the pre-fix overlay stubs.
This probe rebuilds the three touched stubs into the overlay and re-runs the
differential scenario of CFT-DLOPEN-FWSTAGE.md (CHROME_APP set). Result:
the readClass SIGSEGV at `libobjc.A.dylib+0x24686` is GONE; chrome-macho
proceeds through the framework's full dependency cascade and Chromium's
main startup into the AppKit Wayland backend, and dies at
`wl_display_connect` — this probe environment has no compositor socket
(same fresh `mktemp -d` XDG_RUNTIME_DIR as the pre-fix differential, so the
comparison stays one-variable). No new fix attempted.

## The rebuild (the only differential variable vs the 13:14 run)

CoreData/QuartzCore/CoreImage recompiled from the fixed
`build-freebsd/stub-frameworks/*.m` and relinked with the exact flags of
build-gui.sh [3/4] (same clang target/SDK includes, same ld64.lld line,
`-compatibility_version 65535.255.255`), installed into
`$DARLING_OVERLAY/System/Library/Frameworks/`:

```
CoreData      8c4b674c… → f5ef4a2c…   Dec 3 14:09
QuartzCore    fc2958e7… → 7fa0b517…   Dec 3 14:09
CoreImage     82427737… → c181422d…   Dec 3 14:09
```

Class exports are real implementations now, not `.quad 0` —
`llvm-nm` on the new CoreData: `_OBJC_CLASS_$_NSFetchRequest` etc. as `S`
symbols at nonzero addresses (was: NULL absolute). The staged guest root
carried exactly these binaries (md5 of
`/tmp/darling-local-overlay/…/{CoreData,QuartzCore,CoreImage}` equal to the
overlay copies after the run — checked, not assumed).

## The run (Dec 3 14:10, CHROME_APP set, rebuilt overlay)

`chrome-wl-run.sh 1 600` with `CHROME_LOG_PREFIX=chrome-wl-rcfx`, fresh
`mktemp -d` XDG_RUNTIME_DIR, `WAYLAND_DISPLAY=wayland-1` (no socket —
intentionally, matches the dxfw differential). Log
`$DARLING_BUILD_DIR/chrome-wl-rcfx-1.log`; PROVENANCE by content (the
wrapper may print lines before it, so grep, don't count):

```
$ grep -n 'PROVENANCE git_head' chrome-wl-rcfx-1.log
:2  PROVENANCE git_head=ef959b61cbd35e6b23b4df12adcb61f14504c765 …
:27   [launch] STAGING end / GUEST-EXEC pid=26201 t=84s
:2190 dyld: loaded: <4C4C4409-5555-3144-A170-AD4644F310AD> //Frameworks/Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework
```

276 `dyld: loaded` lines total (the dxfw pre-fix run: 134) — the cascade
now reaches Chromium's helper spawn (`chrome_crashpad_handler` :14717) and
private frameworks (CoreBluetooth :2337).

## The measurement: readClass death is gone

Before (pre-fix overlay, chrome-wl-dxfw-1.log, Dec 3 13:14):

```
:14546 [darling-mldr] SEGV-SITE-PROBE: rip=0x38358260a686 libobjc.A.dylib+0x24686 ok=11 ins=a279c38948003a83 214c20438b4836eb
:14763 [launch] GUEST-EXIT pid=82110 status=0xb t=33s
```

After (this run, chrome-wl-rcfx-1.log):

```
$ grep -c 'libobjc.A.dylib+0x24686' chrome-wl-rcfx-1.log
0
```

Zero occurrences of the readClass site. The guest lives 33 s → 98 s and
gets ~14 s of real Chromium startup past the framework dlopen.

## Named next death point: wl_display_connect → uncaught NSException → abort → secondary SEGV at rip=0x28

```
:25379 [WaylandDisplay] wl_display_connect returned 0x0
:25382 libc++abi: terminating with uncaught exception of type NSException
:25383 2026-12-03 14:12:07.136 chrome-macho[32381:0] WaylandDisplay: wl_display_connect failed (WAYLAND_DISPLAY=wayland-1)
:25384 2026-12-03 14:12:07.137 chrome-macho[32381:0] Terminating app due to uncaught exception 'NSException', reason: 'Failed to connect to a window server. Available backends are: …Wayland.backend> (loaded)'
:25390 [darling-mldr] CRASH-HANDLER-ENTER signal=006
:25713 [darling-mldr] SEGV-SITE-PROBE: rip=0x28 0x28 <unknown> ok=00 ins=0000000000000000 0000000000000000
:26046 [launch] GUEST-EXIT pid=32381 status=0xb t=98s
```

Two separate things, in order:

1. **wl_display_connect returns 0x0** — no compositor on the probe's
   socket. This is the environment, not Darling: the pre-fix differential
   used the same socketless XDG dir and would have died here too, had it
   gotten past readClass. The AppKit backend loads and runs; it is the
   connect that fails.
2. **In the abort path, a call through a near-NULL pointer (rip=0x28,
   rdi=0x0)** turns the SIGABRT into the final SIGSEGV (status 0xb).
   Downstream of the NSException; not reachable in a run where the
   connect succeeds.

## Verdict (one line)

readClass SIGSEGV `libobjc.A.dylib+0x24686` = GONE (0 hits, guest 33 s →
98 s past the framework dlopen into Chromium main startup); next death =
`wl_display_connect returned 0x0` (:25379, socketless probe env — same as
the differential's other side), abort path then SEGVs at rip=0x28
(:25713); next action = re-run with a live compositor to measure the true
post-fix front toward the window.

## Repro

```sh
export PATH=/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin
export DARLING_SRC_DIR=<src> DARLING_OVERLAY=<overlay> DARLING_BUILD_DIR=<build>
# 1. rebuild the three stubs (flags per build-gui.sh [3/4]; sdk-flat and
#    staged-overlay already on disk from the last full GUI build)
clang <CLANG_BASE> <SDK includes> -w -O0 -c build-freebsd/stub-frameworks/CoreData.m   -o $DARLING_BUILD_DIR/gui/CoreData-stub.o
clang <CLANG_BASE> <SDK includes> -w -O0 -c build-freebsd/stub-frameworks/QuartzCore.m -o $DARLING_BUILD_DIR/gui/QuartzCore-stub.o
clang <CLANG_BASE> <SDK includes> -w -O0 -c build-freebsd/stub-frameworks/CoreImage.m  -o $DARLING_BUILD_DIR/gui/CoreImage-stub.o
ld64.lld -arch x86_64 -platform_version macos 10.10 10.10 -syslibroot <staged-overlay> -Z \
  -compatibility_version 65535.255.255 -current_version 65535.255.255 -dylib \
  -install_name /System/Library/Frameworks/<FW>.framework/Versions/A/<FW> \
  -o <staged-overlay>/System/Library/Frameworks/<FW>.framework/Versions/A/<FW> \
  <stub.o> <CoreFoundation> <Foundation for CoreData/QuartzCore> <libobjc> <libSystem>
cp <staged>/<FW> $DARLING_OVERLAY/System/Library/Frameworks/<FW>.framework/Versions/A/<FW>
# 2. differential run (CHROME_APP set — the only variable vs the pre-fix run)
export CHROME_APP='<chrome-cft>/chrome-mac-x64/Google Chrome for Testing.app'
XD=$(mktemp -d); chmod 700 "$XD"
export XDG_RUNTIME_DIR="$XD" WAYLAND_DISPLAY=wayland-1 CHROME_LOG_PREFIX=chrome-wl-rcfx
sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" 1 600
# check: grep -c 'libobjc.A.dylib+0x24686' <log> → 0; next death quote: wl_display_connect
```

Result (this run): readClass 0 hits, framework loads (:2190), 276 images,
guest 98 s, GUEST-EXIT 0xb at wl_display_connect abort, SEGV-SITE-PROBE
rip=0x28 (:25713). WRAPPER_RC=124 after WRAPPER_DURATION=629s: two
`chrome_crashpad_handler` children outlived the dead main guest and the
launcher waited for them until the 600 s timeout reaped the tree — the
timeout kill itself proves nothing; the guest-side measures above do.
