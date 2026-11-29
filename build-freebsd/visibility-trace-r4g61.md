# Visibility trace (r4g61, post invalid-free)

## Step 0 — PROVENANCE mldr slot

- Provenance printer: `build-freebsd/chrome-wl-run.sh:63-67` prints
  `PROVENANCE mldr_installed=$(prov_md5 "$PROV_LIBEXEC/mldr") ... mldr_build=$(prov_md5 "$DARLING_BUILD_DIR/dserver/mldr-real/mldr")`
  and `GUARD-FAIL` when installed != build (lines 78-83).
- r4g61.log:2-4: `mldr_installed=fd53db37abe39ca518b1afe66d5f8295`,
  `mldr_build=ed063eeab481b7d9a18fdfe2399bebe2`, `darlingserver` matched.
- Sync: `cp $DARLING_BUILD_DIR/dserver/mldr-real/mldr $DARLING_INSTALLED_LIBEXEC/mldr` (sudo -n).
- After: `md5 $DARLING_INSTALLED_LIBEXEC/mldr` = `ed063eeab481b7d9a18fdfe2399bebe2` (matches mldr_build).
- Note: RESUME-delta 0xA in the run confirms the build mldr behavior was active; the installed slot was stale.

## Step 1 — visibility trace (window not reaching sway)

### Observed (r4g61.log)

- `26021: OCCL-STATE: mark pre visible=0 occlusion=0`
- `26028: OCCL-STATE: posted visible=1 occlusion=2 windows=1`
- `26036: ORDERFRONT-PROBE: create t=0s visible=1 occlusion=2 windows=1`
- `26061: OCCL-STATE: repost-setcontent visible=1 occlusion=2 windows=1`
- `26067: OCCL-STATE: repost-makefirst visible=1 occlusion=2 windows=1`
- `33876: SNAP windows=0 png=$DARLING_BUILD_DIR/chrome-sr-r4g61.png`
- `WRAPPER_RC=124 WRAPPER_DURATION=128s TIMEOUT=120s` (guest lived full timeout).
- No `WLCHAIN`/`wl_surface_commit`/`xdg_surface` configure/attach trace lines present.

### Code path (citations)

- `src/external/cocotron/AppKit/Wayland.backend/WaylandWindow.m:194-219` creates wl_surface/xdg_surface/xdg_toplevel,
  sets listeners, then does `wl_surface_commit(_surface)` with no attached buffer and blocks in
  `wl_display_dispatch` until `_hasPendingConfigure` clears.
- `WaylandWindow.m:231-240` `_handleInitialConfigure` clears `_hasPendingConfigure` on xdg_surface configure.
- `WaylandWindow.m:593-675` `flushBuffer` is the only path that attaches a wl_shm buffer, damages, commits, flushes,
  and sets `_mapped = YES` (line 675). Without a buffer attach+commit, an xdg_toplevel is not mapped by the compositor.
- `WaylandWindow.m:677-688` `showWindowWithoutActivation` is a no-op for mapping; `hideWindow` attaches NULL+commits.
- `src/external/cocotron/AppKit/NSWindow.m:1941` drives `flushBuffer` through platform window; Wayland backend
  `flushBuffer` is at `WaylandWindow.m:593`.
- `build-freebsd/stub-frameworks/behaviors/AppKitExtras.dylib/nsstart-probe.c:163-175` posts occlusion state; this
  makes AppKit/Chrome state visible=1 but does not perform Wayland buffer attach/commit.

### Verdict

AppKit window object exists and occlusion is forced visible (windows=1 in probes), but sway reports 0 windows.
The Wayland mapping boundary is `flushBuffer` buffer attach+commit (`WaylandWindow.m:645-675`); no WLCHAIN/flush
trace is present in r4g61.log. Most likely break: Chrome/AppKit never reached a Wayland `flushBuffer` that attached
a non-null wl_buffer after initial configure, so the xdg_toplevel stayed unmapped from sway's perspective. This is
a trace verdict, not a fix; next step is instrumenting WaylandWindow flushBuffer/commit/map with WLCHAIN markers and
capturing an r4g7 log.
