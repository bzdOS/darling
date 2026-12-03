# CFT dlopen "image not found" — probe: the framework was never staged in the failing run

State of Dec 3: the smoke run at 06:45 died in the launcher's dlopen
with `image not found`. This probe names WHAT was not found and WHY,
gives the before/after measurement, and names the next death point.
No fix attempted. It also corrects the previous session report
(12:36), which claimed the staged framework was present — see
"Correction" below.

## The failing run (smoke, Dec 3 06:45)

Log `$DARLING_BUILD_DIR/smoke-chrome-macho-1203-064545.log` (this log
has no PROVENANCE header; the config fact it does record is at :36):

```
:36    CHROME_APP not set — chrome-macho will fail to find framework
:2154  [dyld-trace]   [43] mh=0x29b66230c000 libicucore.A.dylib <-NEW
:2155  [dyld-trace] done. count=44
:2156  dlopen //Frameworks/Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework: dlopen(//Frameworks/…, 261): image not found.[darling-mldr] CRASH-HANDLER-ENTER signal=006
:2484  [launch] GUEST-EXIT pid=22011 status=0x6 t=7s
```

WHAT is not found: the 267 MB framework Mach-O in the guest root
(`/tmp/darling-local-overlay/Frameworks/…`) — the dlopen candidate
dies at the first stat, nothing deeper runs.

WHY: `CHROME_APP` was unset, and the harness stages the framework
only inside the `CHROME_APP` branch. The launcher prints the warning
itself (:36). Source, `tests/launch-dynamic-smoke.c`:

```c
int fw_missing = (stat(fw_file, &fw_st) < 0) || (stat(fw_src_file, &fw_src_st) < 0);
int fw_size_mismatch = (!fw_missing) && (fw_st.st_size != fw_src_st.st_size);
int need_stage = (getenv("DARLING_SMOKE_REFRESH") != NULL) || fw_missing || fw_size_mismatch;
…
} else {
    printf("CHROME_APP not set — chrome-macho will fail to find framework\n");
}
```

The file itself is on disk — both host-side copies, same size:

```
$DARLING_OVERLAY/Frameworks/Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework
  267024384 bytes  (MH_MAGIC_64 x86_64, cf fa ed fe)
$CHROME_APP/Contents/Frameworks/Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework
  267024384 bytes
```

## The "//" spelling is not the refusal

October history (CFT-DLOPEN.md): the dyld silent drop was specific to
the `//../` spelling — Control #5: "the Control #4 drop is specific to
the `//../` spelling (candidate [2] still bare `image not found` in the
same run), while both non-`//../` spellings ([0] a `.framework` path,
[3] FWMACHO) reach openat". Control #6 then rewrote the launcher's
cstring template (offset 10928, `../Frameworks/…` → `Frameworks/…`);
after that "chrome-macho's own dlopen = further — `//Frameworks/…`
opens, maps, and the framework's dependency tree loads". The 06:45
run carries that patched template — its own dlopen line above is
`//Frameworks/…` with no `../`. So the October dyld-layer refusal
does not apply to this failure.

## Differential re-run (Dec 3 13:14, CHROME_APP set — the only variable changed)

`chrome-wl-run.sh 1 600` with `CHROME_LOG_PREFIX=chrome-wl-dxfw`,
git_head=571d467bfe7854b9491e5f3ceea9eb8391d29242 (PROVENANCE :2).
Same overlay as the 06:45 run (nothing was rebuilt in between — see
below), so the only differential variable is `CHROME_APP`.

Log `$DARLING_BUILD_DIR/chrome-wl-dxfw-1.log`:

```
:60    GUARD staged framework missing staged copy /tmp/darling-local-overlay/Frameworks/Google Chrome for Testing Framework.framework/Versions/Current/Google Chrome for Testing Framework
:61    Chrome framework staged: /tmp/darling-local-overlay/Frameworks/Google Chrome for Testing Framework.framework
:71    [launch] STAGING end / GUEST-EXEC pid=80298 t=31s
:2192  dyld: loaded: <4C4C4409-5555-3144-A170-AD4644F310AD> //Frameworks/Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework
:14546 [darling-mldr] SEGV-SITE-PROBE: rip=0x38358260a686 libobjc.A.dylib+0x24686 ok=11 ins=a279c38948003a83 214c20438b4836eb
:14763 [launch] GUEST-EXIT pid=82110 status=0xb t=33s
:14767 WRAPPER_RC=139
:14768 WRAPPER_DURATION=39s TIMEOUT=600s
```

Staged copy after the run: 267024384 bytes. 134 `dyld: loaded`
images in total — the framework's dependency cascade loads.

Before/after: with the framework staged, the same `//` dlopen
**succeeds** (the image loads at :2192); the guest lives 7 s → 33 s,
status 0x6 (SIGABRT in the dlopen error path) → 0xb (SIGSEGV), rc 139.

## Named next death point: readClass, again — the overlay predates the fix

The 13:14 crash site is the exact site of the pre-fix run cifx1
(Dec 3 05:40, git_head=253ed8a3eca7af33ba416c7bef9a669c614f9390):

```
cifx1 log :14547  [darling-mldr] SEGV-SITE-PROBE: rip=0x2d76b6a0a686 libobjc.A.dylib+0x24686 ok=11 ins=a279c38948003a83 214c20438b4836eb
```

same offset `libobjc.A.dylib+0x24686`, same instruction bytes. cifx1's
symbolized crash (`chrome-sr-cifx1-crash.txt`):

```
ABORT cifx1 rc=139 frames=libobjc.A.dylib+0x24686=__ZL9readClassP10objc_classbb+0xa6
 > libobjc.A.dylib+0x25dd6=__read_images+0x3f6 > libobjc.A.dylib+0x1b35f=_map_images_nolock+0x65f
 > libobjc.A.dylib+0x25396=_map_images+0x56 > chrome-macho+0xe626c9 > …
 > libdyld.dylib+0x45f6=__ZL15dlopen_internalPKciPv+0x136 > libdyld.dylib+0x448f=_dlopen+0x1f
```

i.e. readClass on a NULL class while dyld maps the framework's ObjC
images inside the dlopen.

The readClass fix — 0ee9ccf4c "Fix NULL ObjC class exports in stub
frameworks" (2026-12-03 06:47:56 +0000, one minute after the failing
smoke run) — touched
`build-freebsd/stub-frameworks/{CoreData,CoreImage,QuartzCore}.m`.
The overlay binaries were not rebuilt since:

```
$DARLING_OVERLAY/System/Library/Frameworks/CoreData.framework/Versions/A/CoreData      8640 bytes  Dec 2 23:16
$DARLING_OVERLAY/System/Library/Frameworks/CoreImage.framework/Versions/A/CoreImage     8904 bytes  Dec 3 05:39
$DARLING_OVERLAY/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore   8712 bytes  Dec 2 23:16
```

All three predate 06:47:56 (CoreImage 05:39 matches the earlier
CoreImage-stub commit). Both runs of this probe therefore shared the
pre-fix overlay, and the fix has never been exercised end-to-end.

## Correction of the previous session's report

The 12:36 report claimed the framework was present in the staging
root. In fact the 06:45 run had already re-staged the root without it
(`CHROME_APP` unset — :36), and the 12:22–12:27 probe runs were killed
by their own timeouts mid-staging, leaving a partial root (Resources
present, framework binary absent):

```
chrome-wl-probe-dyld4.log:18  pax: Signal caught, cleaning up.
chrome-wl-probe-dyld4.log:19  WRAPPER_RC=124
```

The 13:14 run restored the full staging; the quotes above are from
that root.

## Verdict (one line)

not found = the framework Mach-O in the guest root, cause =
`CHROME_APP` unset in the 06:45 run (harness skip, its own :36 line) —
not a dyld refusal of the `//` spelling, which loads at :2192 once
staged; next death = readClass SIGSEGV at `libobjc.A.dylib+0x24686`,
identical to pre-fix cifx1, because the overlay stubs predate
0ee9ccf4c; next action = rebuild the stub frameworks into the overlay
and re-run — only then is the true post-fix front measurable.

## Repro

```sh
export PATH=/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin
export DARLING_SRC_DIR=<src> DARLING_OVERLAY=<overlay> DARLING_BUILD_DIR=<build>
export CHROME_APP='<chrome-cft>/chrome-mac-x64/Google Chrome for Testing.app'
XD=$(mktemp -d); chmod 700 "$XD"
export XDG_RUNTIME_DIR="$XD" WAYLAND_DISPLAY=wayland-1 CHROME_LOG_PREFIX=chrome-wl-dxfw
sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" 1 600
# failing side of the differential: same invocation with CHROME_APP unset
```

Result (this run): staging 31 s, framework staged (267024384 bytes),
dlopen `//Frameworks/…` → `dyld: loaded` (:2192), GUEST-EXIT 0xb t=33s,
WRAPPER_RC=139, crash at `libobjc.A.dylib+0x24686` (readClass+0xa6).
