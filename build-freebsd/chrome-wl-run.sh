#!/bin/sh
# chrome-wl-run.sh - run Chrome (Mach-O) under Darling against a Wayland
# compositor, one log per run.
#
# usage: chrome-wl-run.sh SUFFIX TIMEOUT [ENV=val ...]
#
# Required environment (no defaults, nothing machine specific here):
#   DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR   as for launch-dynamic
#   CHROME_APP         host path of the .app bundle
#   XDG_RUNTIME_DIR    private (mode 0700) directory that holds the compositor
#                      socket; passed to the guest unchanged
#   WAYLAND_DISPLAY    socket name inside XDG_RUNTIME_DIR
# Optional:
#   DARLING_GUEST_EXPOSE  colon separated host directories linked into the guest
#                      root at the same path. Must cover XDG_RUNTIME_DIR (the
#                      socket is only connect()ed, so a link is enough).
#   DARLING_GUEST_MKDIR   colon separated guest directories created for real in
#                      the guest root (the profile directory). launch-dynamic
#                      makes /tmp itself.
#   DARLING_GUEST_DEV   colon separated device names (null, zero, urandom) linked
#                      into the guest /dev. Defaults to null:zero:urandom:
#                      without /dev/null crashpad's CloseStdio CHECK-fails at
#                      close_stdio.cc:39 before any window is created.
#   DARLING_GUEST_COPY    colon separated host=guest file pairs copied into the
#                      guest root (the local page).
#   CHROME_ARGS        space separated argv for Chrome (launch-dynamic splits
#                      DARLING_TEST_ARGS on spaces: no quoting, so no spaces
#                      inside one argument, at most 30 arguments, 1023 bytes)
#
# How the environment reaches the guest: this script runs launch-dynamic under
# `sudo env NAME=val ...` (sudo resets the environment, only explicit env
# arguments survive); launch-dynamic only adds to what it inherited and execs
# mldr, which hands the whole environment to the guest. DARLING_TEST_ARGS
# becomes the guest's argv[1..].
#
# CORE_DIR (optional): inside sudo (which resets the core limit to 0) core-wrap.sh sets ulimit -c to
# CORE_LIMIT_KB (default and maximum 2 GiB) and cds there, so core files (kern.corefile %N.core, in the
# cwd) land outside the repo.
# CHROME_LOG_PREFIX (default chrome-wl) names the log: $DARLING_BUILD_DIR/<prefix>-SUFFIX.log
#
# Other useful NAME=val arguments: DARLING_KEEP_LOCAL=1 (do not re-stage the
# frameworks), DARLING_RPC_LOG=1 (darlingserver call/reply log).
# The log is never overwritten. WRAPPER_RC and WRAPPER_DURATION are the last
# lines; a timeout kill is reported as rc 124 and proves nothing by itself.
# A run whose darlingserver crashed says so in a SERVER-CRASH line above them,
# and the script exits 1.
# At TIMEOUT the log gets a RUN-END line per output channel before the first
# signal, then the guest is stopped and the server last (START_RUN_END).
S=$1; T=$2; shift 2
# Export caller-passed NAME=val positional arguments as env vars so they are
# available both for the PROVENANCE header (line ~126) and for the sudo/env
# block that passes them into the guest (line ~262). Without this,
# MLDR_ABORT_TRACE passed via CHROME_SR_EXTRA in chrome-sr-batch.sh would be
# absent from the provenance print and only visible as a leftover positional arg.
for _p in "$@"; do case "$_p" in *=*) eval "export $_p"; esac; done
: "${DARLING_SRC_DIR:?}" "${DARLING_OVERLAY:?}" "${DARLING_BUILD_DIR:?}"
: "${CHROME_APP:?}" "${XDG_RUNTIME_DIR:?}" "${WAYLAND_DISPLAY:?}"
# START_CHECK_GUEST_IMAGES
# Contract: no guest starts on a kernel library or dyld that is not the recorded build of this tree.
# A stand-in launcher (CHROME_SR_LAUNCH, chrome-series.sh --dump-selftest) starts no guest.
[ -n "${CHROME_SR_LAUNCH:-}" ] || sh "$DARLING_SRC_DIR/build-freebsd/guest-images.sh" --check || exit 1
# END_CHECK_GUEST_IMAGES
LOG=$DARLING_BUILD_DIR/${CHROME_LOG_PREFIX:-chrome-wl}-$S.log
# START_LOG_ROTATE
# Rotate previous full logs of this chrome-* series before starting a new run:
# compress other plain .log files for the same prefix into .log.1.gz (skip if
# target exists), then keep only 3 newest .gz rotated logs for the prefix.
# The logs of the running series (CHROME_SR_SERIES) stay: the output of this very script goes to one of them, and
# the series counts them when it ends.
_CHROME_LOG_PREFIX="${CHROME_LOG_PREFIX:-chrome-wl}"
for _old in "$DARLING_BUILD_DIR"/${_CHROME_LOG_PREFIX}-*.log; do
	[ -f "$_old" ] || continue
	[ "$_old" = "$LOG" ] && continue
	if [ -n "${CHROME_SR_SERIES:-}" ]; then
		case ${_old##*/} in "$_CHROME_LOG_PREFIX-$CHROME_SR_SERIES"[0-9]*) continue ;; esac
	fi
	_ts=$(date -u +%Y%m%d%H%M%S 2>/dev/null || echo 0)
	_gz="${_old}.${_ts}.gz"
	gzip -c "$_old" > "$_gz" && rm -f "$_old"
done
# prune rotated gz logs older than 3 (newest kept) for this prefix
_n=0
for _gz in $(ls -1t "$DARLING_BUILD_DIR"/${_CHROME_LOG_PREFIX}-*.log.*.gz 2>/dev/null); do
	_n=$((_n+1))
	[ "$_n" -gt 3 ] && rm -f "$_gz"
done
# END_LOG_ROTATE
[ -e "$LOG" ] && { echo "exists $LOG"; exit 1; }

# Stage guard (overlay-stage timeout class): a full overlay copy (186M+) can exceed the
# run timeout and kill pax mid-stage, leaving a partial local overlay and no
# GUEST-EXEC. Before launching, refuse with a named reason when a full stage is
# likely and the timeout is too small. Incremental: when DARLING_KEEP_LOCAL is
# not set but the local overlay sentinel exists and the overlay size+mtime match
# the last staged marker, auto-promote to KEEP_LOCAL=1 (skip-if-unchanged by
# size/mtime; launch-dynamic's own per-tree md5 marker check is the content
# guard). A "full stage" is needed when sentinel is missing, refresh requested,
# or size/mtime changed.
_LOCAL="${DARLING_LOCAL_OVERLAY:-/tmp/darling-local-overlay}"
_OVERLAY_SZ_KB=$(du -sk "$DARLING_OVERLAY" 2>/dev/null | awk '{print $1+0}')
_OVERLAY_MTIME=$(stat -f '%m' "$DARLING_OVERLAY" 2>/dev/null || stat -c '%Y' "$DARLING_OVERLAY" 2>/dev/null || echo 0)
_SZ_MARKER="$DARLING_BUILD_DIR/.stage-overlay-size-kb"
_MTIME_MARKER="$DARLING_BUILD_DIR/.stage-overlay-mtime"
_FULL_STAGE=0
if [ "${DARLING_SMOKE_REFRESH:-}" = 1 ]; then
	_FULL_STAGE=1; _FULL_STAGE_WHY="DARLING_SMOKE_REFRESH=1 forces full restage"
elif [ ! -f "$_LOCAL/usr/lib/libSystem.B.dylib" ]; then
	_FULL_STAGE=1; _FULL_STAGE_WHY="local overlay sentinel missing ($_LOCAL/usr/lib/libSystem.B.dylib)"
elif [ "${DARLING_KEEP_LOCAL:-}" != 1 ]; then
	_OLD_SZ=$(cat "$_SZ_MARKER" 2>/dev/null)
	_OLD_MT=$(cat "$_MTIME_MARKER" 2>/dev/null)
	if [ -n "$_OLD_SZ" ] && [ "$_OLD_SZ" = "$_OVERLAY_SZ_KB" ] && [ "$_OLD_MT" = "$_OVERLAY_MTIME" ] && [ -d "$_LOCAL/usr/lib" ]; then
		export DARLING_KEEP_LOCAL=1
		_STAGE_AUTO_KEEP="STAGE-GUARD keep-local auto (overlay size/mtime unchanged ${_OVERLAY_SZ_KB}KB mtime=${_OVERLAY_MTIME})"
		echo "$_STAGE_AUTO_KEEP" >&2
	else
		_FULL_STAGE=1; _FULL_STAGE_WHY="DARLING_KEEP_LOCAL not set and overlay size/mtime changed (now=${_OVERLAY_SZ_KB}KB/${_OVERLAY_MTIME} prev=${_OLD_SZ:-none}/${_OLD_MT:-none})"
	fi
fi
# Measured full-copy time (seconds) is recorded by this wrapper after a run that
# performed a full stage; timeout floor = measured * 2. Fallback when unknown:
# 1s per 2MB of overlay, minimum 120s (conservative for 186M+ over virtiofs).
_STAGE_MEASURE="$DARLING_BUILD_DIR/.stage-full-seconds"
_MEASURED=""
[ -f "$_STAGE_MEASURE" ] && _MEASURED=$(awk '/^[0-9]+$/{print $1; exit}' "$_STAGE_MEASURE" 2>/dev/null)
_EST_STAGE_T=$((_OVERLAY_SZ_KB / 2048))
[ "$_EST_STAGE_T" -lt 120 ] && _EST_STAGE_T=120
if [ -n "$_MEASURED" ] && [ "$_MEASURED" -gt 0 ] 2>/dev/null; then
	_MIN_STAGE_T=$((_MEASURED * 2))
	# never go below size-based estimate (a stale/small measurement must not
	# undercut the guard; the defect was a 60s timeout vs 186M+ copy)
	[ "$_MIN_STAGE_T" -lt "$_EST_STAGE_T" ] && _MIN_STAGE_T=$_EST_STAGE_T
	_MIN_STAGE_SRC="max(measured-full-copy=${_MEASURED}s*2,estimate=${_EST_STAGE_T}s)"
else
	_MIN_STAGE_T=$_EST_STAGE_T
	_MIN_STAGE_SRC="estimate-overlay=${_OVERLAY_SZ_KB}KB/2048(min120)"
fi
# Guard only when a full stage is likely AND the overlay is large enough that
# the copy can overrun a short timeout. Small overlays (<64M) keep old behavior.
if [ "$_FULL_STAGE" -eq 1 ] && [ "$_OVERLAY_SZ_KB" -gt 65536 ] && [ "$T" -lt "$_MIN_STAGE_T" ] 2>/dev/null; then
	_msg="STAGE-GUARD FAIL reason=full-stage-needed but timeout-too-small overlay_kb=$_OVERLAY_SZ_KB timeout_s=$T min_timeout_s=$_MIN_STAGE_T ($_MIN_STAGE_SRC) why=$_FULL_STAGE_WHY"
	echo "$_msg" >&2
	echo "$_msg" >> "$LOG"
	exit 2
fi
export _FULL_STAGE _STAGE_MEASURE _STAGE_T0_MARKER
_STAGE_T0_MARKER=$(date +%s)

. "$DARLING_SRC_DIR/build-freebsd/dserver-prefix.sh"
. "$DARLING_SRC_DIR/build-freebsd/probe-launch.sh" # probe_server_crash
dsp_new || exit 1
# Contract: the owned launcher tree is killed and the per-run prefix is
# reaped when this script is killed (timeout/TERM/INT/HUP).
# START_OWNED_TEARDOWN
# Owned teardown: if this script is killed (timeout/TERM/INT/HUP) the background
# launcher subtree (sudo -> timeout -> launch-dynamic -> darlingserver -> mldr)
# must not outlive us, and the per-run prefix must be removed. dsp_new installs
# prefix-only traps; override them with one that also kills our owned tree.
# Idempotent: dsp_reap no-ops once DARLING_PREFIX is cleared.
_chrome_descendants() {
	_cd=$1
	for _cc in $(pgrep -P "$_cd" 2>/dev/null); do
		echo "$_cc"
		_chrome_descendants "$_cc"
	done
}
_chrome_cleanup() {
	_cb=${BGP:-}
	if [ -n "$_cb" ] && kill -0 "$_cb" 2>/dev/null; then
		_ctree=$(_chrome_descendants "$_cb")
		_call="$_cb $_ctree"
		for _cp in $_call; do /usr/local/bin/sudo -n kill -TERM "$_cp" 2>/dev/null; done
		_ci=0
		while [ "$_ci" -lt 20 ]; do
			_cleft=0
			for _cp in $_call; do ps -p "$_cp" >/dev/null 2>&1 && _cleft=$((_cleft+1)); done
			[ "$_cleft" -eq 0 ] && break
			sleep 0.1; _ci=$((_ci+1))
		done
		for _cp in $_call; do ps -p "$_cp" >/dev/null 2>&1 && /usr/local/bin/sudo -n kill -KILL "$_cp" 2>/dev/null; done
		wait "$_cb" 2>/dev/null
	fi
	[ -n "${WDP:-}" ] && kill "$WDP" 2>/dev/null
	[ -n "${ENDF:-}" ] && rm -f "$ENDF" "$ENDF.out" "$ENDF.err"
	# stop log readers (writer side closed by BGP exit); FIFOs removed below
	[ -n "${RDP:-}" ] && kill "$RDP" 2>/dev/null
	[ -n "${RDP2:-}" ] && kill "$RDP2" 2>/dev/null
	[ -n "${RDP:-}" ] && wait "$RDP" 2>/dev/null
	[ -n "${RDP2:-}" ] && wait "$RDP2" 2>/dev/null
	[ -n "${FIFO:-}" ] && rm -f "$FIFO" "$FIFO2"
	dsp_reap
}
trap _chrome_cleanup EXIT
trap '_chrome_cleanup; exit 130' INT
trap '_chrome_cleanup; exit 143' TERM
trap '_chrome_cleanup; exit 129' HUP
# END_OWNED_TEARDOWN
START=$(date +%s)
# Provenance header: a run whose binaries cannot be named is not evidence. Every batch log names the
# installed mldr and darlingserver by md5 plus the source HEAD, and repeats the build binaries that
# actually run (the installed pair may differ or be absent; MISSING says so, it is not a silent zero).
# DARLING_INSTALLED_LIBEXEC overrides the installed prefix (default: the standard Darling host prefix).
prov_md5() { [ -f "$1" ] || { echo MISSING; return; }; md5 -q "$1" 2>/dev/null || md5sum "$1" 2>/dev/null | cut -d' ' -f1; }
PROV_LIBEXEC=${DARLING_INSTALLED_LIBEXEC:-/usr/local/libexec/darling/usr/libexec/darling}
{
	echo "WRAPPER_START=$START timeout=$T"
	echo "PROVENANCE git_head=$(cd "$DARLING_SRC_DIR" 2>/dev/null && git rev-parse HEAD 2>/dev/null || echo unknown) overlay_appkitextras=$(prov_md5 "$DARLING_OVERLAY/usr/lib/AppKitExtras.dylib")"
	echo "PROVENANCE mldr_installed=$(prov_md5 "$PROV_LIBEXEC/mldr") darlingserver_installed=$(prov_md5 "$PROV_LIBEXEC/darlingserver")"
	echo "PROVENANCE mldr_build=$(prov_md5 "$DARLING_BUILD_DIR/dserver/mldr-real/mldr") darlingserver_build=$(prov_md5 "$DARLING_BUILD_DIR/dserver/darlingserver")"
	# The guest's AppKit and its Wayland backend bundle are separate images; a rebuild of one without
	# the other is undetectable from the log without their md5s (a series that rebuilt mid-way measured
	# its wall on two different binaries). MISSING says the file is absent, not a silent zero.
	echo "PROVENANCE appkit_overlay=$(prov_md5 "$DARLING_OVERLAY/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit") wayland_backend_overlay=$(prov_md5 "$DARLING_OVERLAY/System/Library/Frameworks/AppKit.framework/Versions/C/Resources/Backends/Wayland.backend/Contents/MacOS/Wayland")"
	# DARLING_KEEP_LOCAL=1 (chrome-sr-batch runs with it) skips re-staging: the guest root keeps the
	# probe dylib it already has, which can be older than the overlay copy this line above names.
	# Record the staged copy and say so explicitly instead of letting a run silently exercise a
	# different probe than the one its PROVENANCE named (measured 24.11: three runs reported the
	# fresh overlay md5 while the guest executed the morning copy).
	# The local staged cache is emptied at run start (run-smoke.sh) and filled by staging AFTER
	# this header, so measuring it here alone prints MISSING for a file the overlay does have
	# (r17: the guest resolved the font while the header said fonts_staged=MISSING). When the
	# cached copy is absent, measure the overlay source and label it, so a source hash is never
	# read as a staged one; when it is present, the staged hash is recorded as before (with
	# DARLING_KEEP_LOCAL=1 the guest runs exactly that cached copy, per the comment above).
	# START_PROV_STAGED_SOURCE
	# contract: _prov_staged <name> <cached path> <overlay path> -> PROVENANCE <name>=<md5>[(source=overlay)] or MISSING
	_prov_staged() {
		_v=$(prov_md5 "$2")
		[ "$_v" = MISSING ] && _v="$(prov_md5 "$3")(source=overlay)"
		echo "PROVENANCE $1=$_v"
	}
	_prov_staged appkitextras_staged /tmp/darling-local-overlay/usr/lib/AppKitExtras.dylib "$DARLING_OVERLAY/usr/lib/AppKitExtras.dylib"
	_font=$(ls "$DARLING_OVERLAY/usr/local/share/fonts" 2>/dev/null | grep -E '\.(ttf|otf)$' | head -n 1)
	_prov_staged fonts_staged "/tmp/darling-local-overlay/usr/local/share/fonts/$_font" "$DARLING_OVERLAY/usr/local/share/fonts/$_font"
	# END_PROV_STAGED_SOURCE
	# START_PROV_GUEST_IMAGES
	# Contract: the run names the guest kernel library and dyld: installed md5, fingerprint of the sources they
	# were built from, whether that is still this tree, and the copy in the guest root.
	sh "$DARLING_SRC_DIR/build-freebsd/guest-images.sh" --provenance
	_prov_staged libsystem_kernel_staged "$_LOCAL/usr/lib/system/libsystem_kernel.dylib" "$DARLING_OVERLAY/usr/lib/system/libsystem_kernel.dylib"
	_prov_staged dyld_staged "$_LOCAL/usr/lib/dyld" "$DARLING_OVERLAY/usr/lib/dyld"
	# END_PROV_GUEST_IMAGES
	# START_PROV_EXTRAS_PAIR
	# Contract: internal-log PROVENANCE for the marker extras, mirroring the mldr installed/build pair.
	# In a KEEP_LOCAL run the guest loads the staged local overlay ($_LOCAL), not the base DARLING_OVERLAY;
	# extras_build is the fresh build-staging md5 (md5-пара). MISSING is printed, never a silent zero.
	_extras_installed_md5=$(prov_md5 "$_LOCAL/usr/lib/darling-extras.dylib")
	_extras_build_md5=$(prov_md5 "${EXTRAS_BUILD_REF:-$DARLING_BUILD_DIR/real-macho/staged-overlay/usr/lib/darling-extras.dylib}")
	echo "PROVENANCE extras_installed=$_extras_installed_md5 extras_build=$_extras_build_md5"
	if [ "$_extras_installed_md5" != MISSING ] && [ "$_extras_build_md5" != MISSING ] && [ "$_extras_installed_md5" = "$_extras_build_md5" ]; then
		echo "CHECK extras_installed==extras_build yes ($_extras_installed_md5)"
	else
		echo "CHECK extras_installed==extras_build no (installed=$_extras_installed_md5 build=$_extras_build_md5)"
	fi
	# END_PROV_EXTRAS_PAIR
	# The guest's libsystem pair is the pair the stage holds, and r16 claimed "provably fresh" while
	# carrying an r131-era libsystem_c: this header named neither file, so nothing contradicted the
	# swap. Print md5/dyld-UUID per file (overlay, staged, build output) and mark the run red when the
	# stage differs from the build, or when the staged copy that will run differs from the overlay.
	# START_PROV_LIBSYSTEM
	prov_ident() { # file -> md5/dyld-UUID (MISSING when absent, md5 alone when there is no LC_UUID)
		[ -f "$1" ] || { echo MISSING; return; }
		_pi_m=$(md5 -q "$1" 2>/dev/null || md5sum "$1" 2>/dev/null | cut -d' ' -f1)
		if command -v llvm-otool >/dev/null 2>&1; then _pi_o=llvm-otool; else _pi_o=otool; fi
		_pi_u=$("$_pi_o" -l "$1" 2>/dev/null | awk '/LC_UUID/{getline; getline; print $2; exit}')
		echo "${_pi_m:-MISSING}${_pi_u:+/$_pi_u}"
	}
	prov_libsystem() { # <name> <path under the root> <build output>
		_pl_o=$(prov_ident "$DARLING_OVERLAY/$2")
		_pl_s=$(prov_ident "$_LOCAL/$2")
		_pl_b=$(prov_ident "$3")
		echo "PROVENANCE libsystem $1 overlay=$_pl_o staged=$_pl_s build=$_pl_b"
		if [ "$_pl_o" = MISSING ] || [ "$_pl_s" = MISSING ] || [ "$_pl_b" = MISSING ]; then
			echo "GUARD-FAIL libsystem $1 unverified (overlay=$_pl_o staged=$_pl_s build=$_pl_b)"
		else
			[ "$_pl_o" = "$_pl_b" ] || echo "GUARD-FAIL libsystem $1 overlay $_pl_o != build $_pl_b"
			if [ "$_pl_s" = "$_pl_o" ]; then :
			elif [ "${_FULL_STAGE:-0}" = 1 ]; then
				echo "PROVENANCE libsystem $1 staged_delta=pre-restage staged=$_pl_s overlay=$_pl_o (a full stage replaces it this run)"
			else
				echo "GUARD-FAIL libsystem $1 staged $_pl_s != overlay $_pl_o"
			fi
		fi
	}
	prov_libsystem libSystem.B usr/lib/libSystem.B.dylib "$DARLING_BUILD_DIR/src/external/libsystem/libSystem.B.dylib"
	prov_libsystem libsystem_c usr/lib/system/libsystem_c.dylib "$DARLING_BUILD_DIR/src/external/libc/libsystem_c.dylib"
	# END_PROV_LIBSYSTEM
	# Build-time gate result: every stability-dylib in overlay must have compat/current ≥ Chrome's gate. A build links
	# its library with a version; the run changes nothing, or the image would no longer be the recorded build.
	_GUARD_ZERO="$DARLING_SRC_DIR/build-freebsd/patch-overlay-dylibs.py"
	if [ -f "$_GUARD_ZERO" ] && [ -d "$DARLING_OVERLAY" ]; then
		python3 "$_GUARD_ZERO" --list "$DARLING_OVERLAY" 2>&1 |
			while read -r _zero; do echo "GUARD-FAIL dylib version 0.0.0: ${_zero#"$DARLING_OVERLAY"/}"; done
	else
		echo "PROVENANCE GUARD WARNING: $_GUARD_ZERO or overlay $DARLING_OVERLAY not found"
	fi
	_GUARD_VERS="$DARLING_SRC_DIR/build-freebsd/check-overlay-dylib-versions.py"
	if [ -f "$_GUARD_VERS" ] && [ -d "$DARLING_OVERLAY" ]; then
		_python3=$(command -v python3) && PYTHON="$_python3" || PYTHON=python3
		$PYTHON "$_GUARD_VERS" "$DARLING_OVERLAY" --min-major 45 --min-minor 0 2>&1
	else
		echo "PROVENANCE guard_version_check skipped: $_GUARD_VERS or $DARLING_OVERLAY missing"
	fi
	# Abort-probe env record: the run is only probe evidence when the guest actually
	# got MLDR_ABORT_TRACE and DYLD_PRINT_SEGMENTS (they reach the guest only when set
	# in this wrapper's environment; a ud2 death prints nothing either way, so without
	# this line the log cannot prove they were set).
	# START_PROV_ABORT_ENV
	echo "PROVENANCE env_mldr_abort_trace=${MLDR_ABORT_TRACE:-unset} env_dyld_print_segments=${DYLD_PRINT_SEGMENTS:-unset}"
	[ -n "${_STAGE_AUTO_KEEP:-}" ] && echo "$_STAGE_AUTO_KEEP"
	# END_PROV_ABORT_ENV
_GUARD_MLDR_B=$(prov_md5 "$DARLING_BUILD_DIR/dserver/mldr-real/mldr")
_GUARD_MLDR_I=$(prov_md5 "$PROV_LIBEXEC/mldr")
if [ "$_GUARD_MLDR_B" != "$_GUARD_MLDR_I" ] && [ "$_GUARD_MLDR_I" != "MISSING" ] && [ "$_GUARD_MLDR_B" != "MISSING" ]; then
    echo "GUARD-FAIL mldr installed $_GUARD_MLDR_I != build $_GUARD_MLDR_B — rebuild mldr or sync installed copy (explicit reject, not silent stale)"
fi
_GUARD_DS_B=$(prov_md5 "$DARLING_BUILD_DIR/dserver/darlingserver")
_GUARD_DS_I=$(prov_md5 "$PROV_LIBEXEC/darlingserver")
if [ "$_GUARD_DS_B" != "$_GUARD_DS_I" ] && [ "$_GUARD_DS_I" != "MISSING" ] && [ "$_GUARD_DS_B" != "MISSING" ]; then
    echo "GUARD-FAIL dserver installed $_GUARD_DS_I != build $_GUARD_DS_B — rebuild/install darlingserver (explicit reject, not silent stale)"
fi
} > "$LOG"
SUDO=${CHROME_SR_SUDO:-/usr/local/bin/sudo -n}
LAUNCH=${CHROME_SR_LAUNCH:-$DARLING_BUILD_DIR/launch-dynamic}
# DARLING_KTRACE=<file>: the launcher is run under `ktrace -i -t n -f <file>` INSIDE the sudo command below (the trace follows
# the exec of mldr and every guest process; a ktrace started outside sudo loses them at the privilege change). The file must
# lie inside DARLING_BUILD_DIR; anything else stops the run with a KTRACE FAIL line. Unset: nothing changes.
KT=""
if [ -n "$DARLING_KTRACE" ]; then
	case "$DARLING_KTRACE" in
	"$DARLING_BUILD_DIR"/*)
		# DARLING_KTRACE_POINTS: ktrace -t trace points, letters and + only (default n: path lookups); cn adds syscalls with results
		case "${DARLING_KTRACE_POINTS:-n}" in
		*[!a-zA-Z+]*) echo "KTRACE FAIL points=$DARLING_KTRACE_POINTS (allowed: letters and +)"; exit 2;;
		esac
		KT="ktrace -i -t ${DARLING_KTRACE_POINTS:-n} -f $DARLING_KTRACE";;
	*) echo "KTRACE FAIL path=$DARLING_KTRACE (not inside the build directory)"; exit 2;;
	esac
fi
BASE=$DARLING_BUILD_DIR/${CHROME_LOG_PREFIX:-chrome-wl}-$S
RCF=$BASE.rc.$$
ENDF=$BASE.end.$$
rm -f "$RCF" "$ENDF" "$ENDF.out" "$ENDF.err"
# Run in the background (own subshell, so kill -0 works on it) so that a hang can be dumped BEFORE timeout kills it.
# timeout without --foreground is the reaper (procctl) of the whole tree: on expiry every descendant gets TERM/KILL,
# so guest helpers whose parent died do not survive the run with ppid 1. Its expiry signals the server and the guest
# at the same moment, so TIMEOUT itself is kept by _run_end_watch and timeout's own limit is only the backstop.
# CHROME_SR_SERVER_LOG=<level> starts the server with DSERVER_LOG_LEVEL=<level>.
# Log cap: each channel of the run writes into its own FIFO, read by one awk (RDP for stdout, RDP2 for
# stderr) that drops the traplog/prctl lines (and the lone quote lines their multi-line records leave
# behind) and stops appending to the log after CHROME_SR_LOG_CAP bytes (default 200 MB; it keeps reading,
# so the run is never blocked or killed by the cap).
# stdout and stderr must NOT share one pipe: the two writers (guest stdio flush blocks are larger than
# PIPE_BUF, mldr writes its own warnings) interleave mid-write and tear records apart — measured:
# "dyld: Mapping" lines arrived as fragments interleaved with patch_linux_raw_syscalls warnings, while
# the direct run with no competing writer printed 38 whole lines from the same binary. One writer per
# FIFO keeps every source line one whole log record; both readers append the same log.
# Readers are stopped by pid once the run is over (daemons may keep the FIFOs open).
FIFO=$BASE.fifo.$$
FIFO2=$BASE.fifo2.$$
rm -f "$FIFO" "$FIFO2"; mkfifo "$FIFO" "$FIFO2" || exit 1
# The cap does not drop what a run is judged by: deaths after it would read as survival. The launcher's words about
# the server are part of that, and may follow a line the guest has not finished.
LC_ALL=C awk -v cap="${CHROME_SR_LOG_CAP:-209715200}" -v out="$LOG" -v seen="$ENDF.out" \
  '/^RUN-END / { print >> out; fflush(out); print > seen; close(seen); next }
   /^\[darling-mldr\] FATAL signal/ || /^\[launch\] GUEST-EXIT / || /\[launch\] DSERVER/ { print >> out; fflush(out); next }
   !/prctl/ && $0 != "\"" { if (n < cap) { n += length($0) + 1; print >> out; fflush(out) } else if (!w) { w = 1; print "LOG-CAPPED at " cap " bytes" >> out; fflush(out) } }' < "$FIFO" &
RDP=$!
LC_ALL=C awk -v cap="${CHROME_SR_LOG_CAP:-209715200}" -v out="$LOG" -v seen="$ENDF.err" \
  '/^RUN-END / { print >> out; fflush(out); print > seen; close(seen); next }
   /^\[darling-mldr\] FATAL signal/ || /^\[launch\] GUEST-EXIT / || /\[launch\] DSERVER/ { print >> out; fflush(out); next }
   !/prctl/ && $0 != "\"" { if (n < cap) { n += length($0) + 1; print >> out; fflush(out) } else if (!w) { w = 1; print "LOG-CAPPED at " cap " bytes" >> out; fflush(out) } }' < "$FIFO2" &
RDP2=$!
# START_RUN_END
# Contract: at TIMEOUT the run ends in an order its log can be judged by.
#   1. "RUN-END ... channel=out|err" goes into each of the two log pipes and nothing is signalled until both readers
#      have written it into the log: what a process wrote before the deadline stands above its channel's mark.
#   2. The guest goes first: every process under the reaper except the launcher and the server, SIGSTOP for all and
#      then SIGKILL, so that none of them runs code on seeing a peer die.
#   3. The launcher sees its guest gone and stops the server by closing the lifetime pipe.
#   4. What is left after CHROME_SR_END_WAIT seconds (default 20) goes to the reaper: SIGALRM makes timeout sweep the
#      tree as at its own limit. That limit is CHROME_SR_END_GRACE seconds (default 30) after TIMEOUT and covers a
#      watcher that died.
#   $ENDF exists when the run was ended here; the wrapper then reports rc 124, as for timeout's expiry.
#   fd 3 and fd 4 are write ends of the two pipes, opened before the run so that no open can block later.
_ps_all() { ps -axo pid,ppid,state,comm 2>/dev/null; }
# the outermost timeout process of the run subshell
_reaper() {
	_ps_all | awk -v r="$BGP" '
		$1 ~ /^[0-9]+$/ { par[$1] = $2; com[$1] = $4 }
		END {
			d[r] = 1
			do { ch = 0; for (p in par) if (!(p in d) && (par[p] in d)) { d[p] = 1; ch = 1 } } while (ch)
			for (p in d) if (com[p] == "timeout") {
				outer = 1
				for (u = p; u != r && (u in par); ) { u = par[u]; if (com[u] == "timeout") outer = 0 }
				if (outer) { print p; exit }
			}
		}'
}
# live descendants of $1, without the processes $2 and $3 themselves; what they started is listed (the server's
# launchd is guest code)
_tree_of() {
	_ps_all | awk -v top="$1" -v one="$2" -v two="$3" '
		$1 ~ /^[0-9]+$/ { par[$1] = $2; st[$1] = $3 }
		END {
			d[top] = 1
			do { ch = 0; for (p in par) if (!(p in d) && (par[p] in d)) { d[p] = 1; ch = 1 } } while (ch)
			for (p in d) if (p != top && p != one && p != two && st[p] !~ /^Z/) printf "%s ", p
		}'
}
_run_end_watch() {
	trap - EXIT INT TERM HUP # the teardown belongs to the wrapper, not to this subshell
	trap '' PIPE
	_due=$((LAUNCHED + T + 1)) # +1: whole seconds must not end the run early
	while [ "$(date +%s)" -lt "$_due" ]; do
		kill -0 "$BGP" 2>/dev/null || return 0
		sleep 1
	done
	_rp=$(_reaper)
	if [ -z "$_rp" ] || [ -z "$(_tree_of "$_rp")" ]; then
		# no mark: the log is judged as a run ended from outside
		[ -z "$(_tree_of "$BGP")" ] || echo "RUN-STOP marks=none reaper=not-found" >> "$LOG"
		return 0
	fi
	: > "$ENDF"
	_now=$(date +%s)
	_m="RUN-END t=$((_now - START))s epoch=$_now"
	printf '\n%s channel=out\n' "$_m" >&3
	printf '\n%s channel=err\n' "$_m" >&4
	exec 3>&- 4>&-
	_i=0
	while [ "$_i" -lt 50 ] && ! { [ -s "$ENDF.out" ] && [ -s "$ENDF.err" ]; }; do sleep 0.2; _i=$((_i + 1)); done
	_marks=missing
	[ -s "$ENDF.out" ] && [ -s "$ENDF.err" ] && _marks=logged
	_lp=$(grep -a -m1 'GUEST-EXEC pid=' "$LOG" | sed 's/.*GUEST-EXEC pid=\([0-9]*\).*/\1/')
	_sp=$(grep -a -m1 '^\[launch\] DSERVER pid=' "$LOG" | sed 's/.*pid=\([0-9]*\).*/\1/')
	_held=""
	for _pass in 1 2 3 4 5; do
		_new=""
		for _p in $(_tree_of "$_rp" "$_lp" "$_sp"); do
			case " $_held " in *" $_p "*) ;; *) _new="$_new $_p";; esac
		done
		[ -n "$_new" ] || break
		$SUDO kill -STOP $_new 2>/dev/null
		_held="$_held $_new"
	done
	[ -n "$_held" ] && $SUDO kill -KILL $_held 2>/dev/null
	_w=0
	while [ "$_w" -lt "${CHROME_SR_END_WAIT:-20}" ] && [ -n "$(_tree_of "$_rp")" ]; do sleep 1; _w=$((_w + 1)); done
	_left=$(_tree_of "$_rp")
	[ -n "$_left" ] && $SUDO kill -ALRM "$_rp" 2>/dev/null
	echo "RUN-STOP marks=$_marks guest=$(echo $_held | wc -w | tr -d ' ') waited=${_w}s swept=$(echo ${_left:-none} | tr ' ' ',')" >> "$LOG"
}
exec 3> "$FIFO" 4> "$FIFO2"
# END_RUN_END
# TIMEOUT counts from here, for the end of the run and for the hang dump alike: what the log header takes before the
# launch is not time of the run. The "t=" and "at=" of the marks count from WRAPPER_START.
LAUNCHED=$(date +%s)
# DARLING_TRAP_LOG from the environment, default 0; an empty value leaves the variable out of the guest
# environment altogether. The default was 1: the flood's per-syscall marker lines share guest stderr
# (one write(2) per marker) with dyld's own stderr output, and interleaving with dyld's larger stdio
# flush blocks tore records apart — measured on the probe run: with the flood on, "dyld: Mapping" and
# "__TEXT at" lines lost their heads around marker writes (0 whole records), with it off 38 whole
# Mapping lines with the mldr warnings intact. Lanes that want the markers set DARLING_TRAP_LOG=1
# explicitly; this log's reader drops marker lines either way.
TL=""; _tl="${DARLING_TRAP_LOG-0}"
[ -n "$_tl" ] && TL="DARLING_TRAP_LOG=$_tl"
# Probe variables set in the calling environment must be listed here explicitly: sudo resets
# the environment, so a name outside this list does not exist for the guest (measured: a flag
# set before the run arrived empty at the guest and cost a probe round). Names are the getenv
# readers in mldr (src/startup/mldr/freebsd_syscall_trap.c), not memory:
#   MLDR_ABORT_TRACE           ABORT-TRACE/ABORT-FRAME/ABORT-STR lines at guest kill(self,SIGABRT);
#                              parsed by guest-abort-symbolize.sh
#   MLDR_TRAP_AT MLDR_TRAP_RESUME_AT   trap/resume probes at guest addresses
#   MLDR_TRAP_WATCH MLDR_TRAP_WATCH_OFF    data-watchpoint probe
#   MLDR_TRAP_STR              trap when a pointed-to string matches
#   MLDR_LOG_MAPPINGS MLDR_LOG_EPOLL   exec-mapping / epoll log switches
#   DARLING_SIG65_COUNT        per-instance sig65 count diagnostic (mldr, sigaction_translate)
#   DARLING_INT3_RESUME        INT3-RESUME probe (mldr, sigaction_translate): swallow the
#                              app's own int3 (TRAP_BRKPT, si_addr==rip) instead of
#                              delivering it to the guest handler
#   DARLING_TRAP_LOG_HANDLERS  per-handler traplog filter (DARLING_TRAP_LOG is passed below)
#   DYLD_PRINT_SEGMENTS        guest-side dyld (not mldr): "dyld: Mapping"/"__TEXT at" lines,
#                              the segment table build-freebsd/decode-crash.py resolves against
#   DYLD_INSERT_LIBRARIES      injected probe dylib via launch-dynamic guest env (darling-bootstrap/dyld-trace)
#   DYLD_LIBRARY_PATH          guest dylib search override (step B probe)
# Contract: the guest always has /dev/null, /dev/zero and /dev/urandom.
# input:  DARLING_GUEST_DEV — the caller's colon list, may be unset or empty
# output: at least "null:zero:urandom", a value from the caller kept as it is
# sideEffects: launch-dynamic links <guest>/dev/<name> -> /Volumes/SystemRoot/dev/<name>
#   after the rebuild (DARLING_GUEST_DEV block in tests/launch-dynamic-smoke.c)
# Why it is here: without /dev/null crashpad dies on startup —
#   third_party/crashpad/crashpad/util/posix/close_stdio.cc:39
#   "Check failed: . open: No such file or directory (2)" (PLOG FATAL ->
#   ImmediateCrash), so the guest exits with status 0x5/0x4 before NSWindow is
#   ever created. Measured: chrome-wl-tsfix3 (2 FATAL lines, no "guest device:"
#   line, GUEST-EXIT status=0x5 t=15s, SNAP windows absent) and chrome-wl-tsdbg3
#   (FATAL present, GUEST-EXIT status=0x4 t=47s) against chrome-sr-ts7b1 with
#   DARLING_GUEST_DEV set by its caller (3 "guest device:" lines, 0 FATAL).
# START_GUEST_DEV
: "${DARLING_GUEST_DEV:=null:zero:urandom}"
# END_GUEST_DEV
( $SUDO env \
  DARLING_SRC_DIR="$DARLING_SRC_DIR" DARLING_OVERLAY="$DARLING_OVERLAY" \
  DARLING_BUILD_DIR="$DARLING_BUILD_DIR" CORE_DIR="$CORE_DIR" CORE_LIMIT_KB="$CORE_LIMIT_KB" DARLING_PREFIX="$DARLING_PREFIX" \
  DARLING_TEST_BINARY=chrome-macho \
  $TL \
  XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" WAYLAND_DISPLAY="$WAYLAND_DISPLAY" \
  DARLING_TEST_ARGS="$CHROME_ARGS" \
  DARLING_GUEST_EXPOSE="$DARLING_GUEST_EXPOSE" DARLING_GUEST_DEV="$DARLING_GUEST_DEV" \
  DARLING_GUEST_MKDIR="$DARLING_GUEST_MKDIR" DARLING_GUEST_COPY="$DARLING_GUEST_COPY" \
  ${CHROME_SR_SERVER_LOG:+DSERVER_LOG_LEVEL=$CHROME_SR_SERVER_LOG} \
  ${DSERVER_SOCKET_RCVBUF:+DSERVER_SOCKET_RCVBUF=$DSERVER_SOCKET_RCVBUF} \
  ${DARLING_SHIM_TRACE:+DARLING_SHIM_TRACE=$DARLING_SHIM_TRACE} \
  ${DARLING_APPKIT_TRACE:+DARLING_APPKIT_TRACE=$DARLING_APPKIT_TRACE} \
  ${DARLING_IOSURFACE_TRACE:+DARLING_IOSURFACE_TRACE=$DARLING_IOSURFACE_TRACE} \
  ${DSERVER_DIAG_RING:+DSERVER_DIAG_RING=$DSERVER_DIAG_RING} \
  ${MLDR_ABORT_TRACE:+MLDR_ABORT_TRACE=$MLDR_ABORT_TRACE} \
  ${DARLING_SIG65_COUNT:+DARLING_SIG65_COUNT=$DARLING_SIG65_COUNT} \
  ${DARLING_INT3_RESUME:+DARLING_INT3_RESUME=$DARLING_INT3_RESUME} \
  ${DARLING_TRAP_LOG_HANDLERS:+DARLING_TRAP_LOG_HANDLERS=$DARLING_TRAP_LOG_HANDLERS} \
  ${MLDR_TRAP_AT:+MLDR_TRAP_AT=$MLDR_TRAP_AT} ${MLDR_TRAP_RESUME_AT:+MLDR_TRAP_RESUME_AT=$MLDR_TRAP_RESUME_AT} \
  ${MLDR_TRAP_WATCH:+MLDR_TRAP_WATCH=$MLDR_TRAP_WATCH} ${MLDR_TRAP_WATCH_OFF:+MLDR_TRAP_WATCH_OFF=$MLDR_TRAP_WATCH_OFF} \
  ${MLDR_TRAP_STR:+MLDR_TRAP_STR=$MLDR_TRAP_STR} \
  ${MLDR_LOG_MAPPINGS:+MLDR_LOG_MAPPINGS=$MLDR_LOG_MAPPINGS} ${MLDR_LOG_EPOLL:+MLDR_LOG_EPOLL=$MLDR_LOG_EPOLL} \
  ${DYLD_PRINT_SEGMENTS:+DYLD_PRINT_SEGMENTS=$DYLD_PRINT_SEGMENTS} \
  ${DYLD_INSERT_LIBRARIES:+DYLD_INSERT_LIBRARIES=$DYLD_INSERT_LIBRARIES} \
  ${DYLD_LIBRARY_PATH:+DYLD_LIBRARY_PATH=$DYLD_LIBRARY_PATH} \
  ${OBJC_DISABLE_INITIALIZE_FORK_SAFETY:+OBJC_DISABLE_INITIALIZE_FORK_SAFETY=$OBJC_DISABLE_INITIALIZE_FORK_SAFETY} \
  "$@" CHROME_APP="$CHROME_APP" \
  sh -c 'if [ -n "$CORE_DIR" ]; then exec sh "$DARLING_SRC_DIR/build-freebsd/core-wrap.sh" run "$@"; fi; exec "$@"' sh \
  $KT timeout -k 5 "$((T + ${CHROME_SR_END_GRACE:-30}))" "$LAUNCH"; echo $? > "$RCF" ) 3>&- 4>&- > "$FIFO" 2> "$FIFO2" &
BGP=$!
_run_end_watch &
WDP=$!
exec 3>&- 4>&-
# Hang dump: CHROME_SR_DUMP_LEAD seconds (default 40) before the timeout, if the run is still alive, snapshot
# the process that carries Chrome's work and then run ds-microthreads-dump.sh on the server pid as a diagnostic.
# The server pid comes from the launcher's own log line ("[launch] DSERVER pid="); the carrier pid comes from the
# LIVE process tree (descendants of the "GUEST-EXEC pid=" launcher wrapper, most threads wins), never from the
# registry dump: lldb attach to the dserver can time out and leave a 0-byte dump, and the snapshot must not
# depend on it. The wrapper pid is only the last fallback, and the source is written to the log and to -guest.txt.
# CHROME_SR_DUMP=0 disables. Results: <log base>-guest.txt and -dsdump.txt.
LEAD=${CHROME_SR_DUMP_LEAD:-40}
[ "$LEAD" -lt "$T" ] || LEAD=$((T-1))
DUMPED=0
SEGVP=""
# START_CARRIER_PICK
# Contract: carrier_pick DSDDUMP_FILE WRAPPER_PID [SERVER_PID] [RUN_PID] -> one line
#   "pid source threads dsdump=<agree|disagree|absent>" on stdout.
#   The pid comes from the LIVE process tree, never from the registry dump: ps gives pid/ppid/nlwp,
#   and the walk starts from the run's reaper (the timeout process found under RUN_PID, which holds
#   the guest helpers once the wrapper dies) and from the wrapper while it lives; the roots, the
#   dserver and every darlingserver process are not candidates; the descendant with the most threads
#   is the carrier (source=proc-tree). This is what makes the pick independent of lldb: attaching to
#   the dserver can time out (timeout -k 5 30) and leave a 0-byte dump, and the browser pid must
#   survive that. The GUEST-EXEC wrapper is not a root by itself: after its guest tree is orphaned
#   it is dead while the reaper still holds live mldr processes.
#   The registry is a cross-check only: dsdump=agree when its busiest pid is the one picked,
#   disagree when it names another live pid, absent when the dump is empty.
#   No live descendant: the registry's busiest live pid (source=dsdump-registry), else the wrapper
#   (source=wrapper-fallback, or wrapper-fallback-dead when the wrapper is gone: a dead pid is
#   named, never attached to) - the caller always says plainly what it was.
carrier_pick() {
	_f=$1; _w=${2:-}; _s=${3:-}; _r=${4:-}
	_reg=""
	if [ -s "$_f" ]; then
		_reg=$(awk '
			/^=== Thread / {
				pid = ""; st = ""
				for (i = 1; i <= NF; i++) {
					if ($i ~ /^pid=/) pid = substr($i, 5)
					else if ($i ~ /^state=/) st = substr($i, 7)
				}
				if (pid !~ /^[0-9]+$/ || pid + 0 <= 0) next
				cnt[pid]++
				if (st ~ /^running/) run[pid]++
			}
			END { for (p in cnt) print p, cnt[p], run[p] + 0 }' "$_f" | sort -k2,2nr -k3,3nr -k1,1n | awk 'NR == 1 { print $1 }')
	fi
	# One process table for the whole pick: roots are the timeout processes under the
	# run subshell (the reaper that receives orphaned guest processes) and the wrapper
	# while it is alive. ps gives pid/ppid/nlwp/comm by fact, not a guessed ancestry.
	_ps=$(ps -axo pid,ppid,nlwp,comm 2>/dev/null)
	_roots=$(printf '%s\n' "$_ps" | awk -v w="$_w" -v r="$_r" '
		$1 ~ /^[0-9]+$/ { par[$1] = $2; com[$1] = $4; alive[$1] = 1 }
		END {
			if (r != "" && (r in alive)) {
				desc[r] = 1
				do {
					ch = 0
					for (p in par) if (!(p in desc) && (par[p] in desc)) { desc[p] = 1; ch = 1 }
				} while (ch)
				for (p in desc) if (com[p] == "timeout") print p
			}
			if (w != "" && (w in alive)) print w
		}' | tr '\n' ' ')
	_cand=""
	if [ -n "$_roots" ]; then
		_cand=$(printf '%s\n' "$_ps" | awk -v srv="$_s" -v roots="$_roots" '
			$1 ~ /^[0-9]+$/ { par[$1] = $2; thr[$1] = $3; com[$1] = $4 }
			END {
				n = split(roots, rl, " ")
				for (i = 1; i <= n; i++) if (rl[i] != "") root[rl[i]] = 1
				for (p in root) desc[p] = 1
				do {
					ch = 0
					for (p in par) if (!(p in desc) && (par[p] in desc)) { desc[p] = 1; ch = 1 }
				} while (ch)
				for (p in desc) {
					if (p in root || p == srv || com[p] ~ /darlingserver/) continue
					print p, thr[p] + 0
				}
			}' | sort -k2,2nr -k1,1n)
	fi
	if [ -n "$_cand" ]; then
		while read -r _p _n; do
			[ -n "$_p" ] || continue
			ps -p "$_p" >/dev/null 2>&1 || continue
			_ds=absent
			if [ -n "$_reg" ]; then
				if [ "$_reg" = "$_p" ]; then _ds=agree; else _ds=disagree; fi
			fi
			echo "$_p proc-tree $_n dsdump=$_ds"
			return 0
		done <<EOF
$_cand
EOF
	fi
	if [ -n "$_reg" ] && ps -p "$_reg" >/dev/null 2>&1; then
		echo "$_reg dsdump-registry 0 dsdump=agree"
		return 0
	fi
	if [ -n "$_w" ]; then
		if ps -p "$_w" >/dev/null 2>&1; then
			echo "$_w wrapper-fallback 0 dsdump=absent"
		else
			echo "$_w wrapper-fallback-dead 0 dsdump=absent"
		fi
	fi
}
# END_CARRIER_PICK
# START_GUEST_GROUP_REAP
# Contract: guest_group_reap <guest-pid> -> one GUEST-REAP line in the log; kills what is left
#   of the guest's own process group. launch-dynamic setpgid()s the guest into a group of its
#   own, so the group id is the guest pid. Called after the launcher logged GUEST-EXIT: the
#   main guest process is gone, its helpers are not, and on FreeBSD the timeout reaper waits
#   for them, so the wrapper reports timeout's 124 instead of the guest's honest 139 (SEGV)
#   or exit code. TERM to the group, CHROME_SR_GUEST_REAP_GRACE seconds (default 5) of grace
#   while pgrep -g still lists members, then KILL to the rest. Liveness by pgrep -g: on BSD
#   ps -g shows only the group leader. No-op on an empty group; the dserver is forked before
#   the guest and is not in this group, so it is never touched here.
guest_group_reap() {
	_rg=$1
	[ -n "$_rg" ] || return 0
	_rb=$(pgrep -g "$_rg" 2>/dev/null | tr '\n' ' ')
	[ -n "$_rb" ] || return 0
	$SUDO kill -TERM -"$_rg" 2>/dev/null
	_ri=0
	while [ "$_ri" -lt "${CHROME_SR_GUEST_REAP_GRACE:-5}" ] && [ -n "$(pgrep -g "$_rg" 2>/dev/null)" ]; do
		sleep 1; _ri=$((_ri + 1))
	done
	_ra=$(pgrep -g "$_rg" 2>/dev/null | tr '\n' ' ')
	[ -n "$_ra" ] && $SUDO kill -KILL -"$_rg" 2>/dev/null
	echo "GUEST-REAP pgid=$_rg before=$(printf '%s' "$_rb" | tr ' ' ',') grace=${_ri}s killed=$(printf '%s' "${_ra:-none}" | tr ' ' ',')" >> "$LOG"
}
# END_GUEST_GROUP_REAP
# CHROME_SR_SEGV=1: once the launcher logs GUEST-EXEC pid=, guest-segv-catch.sh attaches to that pid (dtrace probe on that pid; no ptrace) and writes <log base>-segv.txt ending in a SEGV-VERDICT line. Off by default; the guest is otherwise unchanged.
GEXIT_REAPED=0
while kill -0 $BGP 2>/dev/null; do
	if [ -z "$SEGVP" ] && [ "${CHROME_SR_SEGV:-0}" = 1 ]; then
		G2=$(grep -a 'GUEST-EXEC pid=' "$LOG" | tail -1 | sed 's/.*GUEST-EXEC pid=\([0-9]*\).*/\1/')
		if [ -n "$G2" ]; then
			sh "${CHROME_SR_SEGVCATCH:-$DARLING_SRC_DIR/build-freebsd/guest-segv-catch.sh}" "$G2" "$LOG" > "$BASE-segv.txt" 2>&1 &
			SEGVP=$!
		fi
	fi
	if [ $DUMPED -eq 0 ] && [ "${CHROME_SR_DUMP:-1}" != 0 ] && [ $(( $(date +%s) - LAUNCHED )) -ge $((T-LEAD)) ]; then
		DUMPED=1
		SPID=$(grep -a '^\[launch\] DSERVER pid=' "$LOG" | tail -1 | sed 's/.*pid=\([0-9]*\).*/\1/')
		WPID=$(grep -a 'GUEST-EXEC pid=' "$LOG" | tail -1 | sed 's/.*GUEST-EXEC pid=\([0-9]*\).*/\1/')
		echo "HANGDUMP server=${SPID:-none} guest=${WPID:-none} at=$(( $(date +%s) - START ))s" >> "$LOG"
		DDIR=$DARLING_SRC_DIR/build-freebsd
		# START_CARRIER_DUMP
		# Contract: -guest.txt starts with "GUEST-PID source=<proc-tree|dsdump-registry|wrapper-fallback>
		# pid=N threads=M wrapper=W" and then the snapshot of that pid, so the reader can tell the carrier
		# from the wrapper without cross-checking the registry by hand.
		# The snapshot goes FIRST: it is the evidence and must not sit behind a dserver attach that can hang.
		_cp=$(carrier_pick "" "$WPID" "$SPID" "$BGP")
		GPID=${_cp%% *}; _cp=${_cp#* }; GSRC=${_cp%% *}; _cp=${_cp#* }; GTHR=${_cp%% *}; GDS=${_cp#* }; GDS=${GDS#dsdump=}
		echo "GUEST-PID source=$GSRC pid=${GPID:-none} threads=${GTHR:-0} wrapper=${WPID:-none}" >> "$LOG"
		if [ -n "$GPID" ]; then
			{ echo "GUEST-PID source=$GSRC pid=$GPID threads=${GTHR:-0} wrapper=${WPID:-none}"
			  case "$GSRC" in
			  *-dead) echo "GUEST-SNAP-SKIP pid=$GPID source=$GSRC (dead pid is never attached)";;
			  *) $SUDO timeout -k 5 30 sh "${CHROME_SR_GUESTSNAP:-$DDIR/guest-threads-snapshot.sh}" "$GPID" "$LOG";;
			  esac; } > "$BASE-guest.txt" 2>&1
		fi
		# attach-pid guard: liveness check at attach time via proc-tree (same source
		# as GUEST-PID V1). If SPID is not alive or not a darlingserver, re-resolve
		# from the live processes of this run (another run on the host has a server of its own); if still
		# unresolvable, print ATTACH-PID-STALE
		# and skip attach (no fallback garbage).
		_ATTACH_PID=""
		if [ -n "$SPID" ] && ps -p "$SPID" >/dev/null 2>&1; then
			_SP_COMM=$(ps -p "$SPID" -o comm= 2>/dev/null)
			case "$_SP_COMM" in *darlingserver*) _ATTACH_PID="$SPID" ;; esac
		fi
		if [ -z "$_ATTACH_PID" ]; then
			for _p in $(_tree_of "$BGP"); do
				case "$(ps -p "$_p" -o comm= 2>/dev/null)" in *darlingserver*) _ATTACH_PID=$_p; break ;; esac
			done
		fi
		if [ -z "$_ATTACH_PID" ]; then
			echo "ATTACH-PID-STALE spid=${SPID:-none} resolved=none" >> "$LOG"
			: > "$BASE-dsdump.txt"
		else
			$SUDO timeout -k 5 30 sh "${CHROME_SR_DSDUMP:-$DDIR/ds-microthreads-dump.sh}" "$_ATTACH_PID" > "$BASE-dsdump.txt" 2>&1
		fi
		_cp=$(carrier_pick "$BASE-dsdump.txt" "$WPID" "$_ATTACH_PID" "$BGP")
		_tp=${_cp%% *}; _reg=${_cp##*dsdump=}
		echo "DSDUMP-CHECK registry=$([ -s "$BASE-dsdump.txt" ] && echo present || echo empty) tree=$_tp carrier=${GPID:-none} dsdump=$_reg attachpid=${_ATTACH_PID:-stale}" >> "$LOG"
		# END_CARRIER_DUMP
	fi
	# START_GUEST_EXIT_REAP
	# Contract: once per run, when the launcher has logged GUEST-EXIT, reap the guest group
	# (guest_group_reap) so timeout returns the guest's honest status instead of waiting for
	# the orphans and reporting 124. A true hang (main guest process still alive) logs no
	# GUEST-EXIT, so its HANGDUMP window above is untouched.
	if [ "$GEXIT_REAPED" -eq 0 ]; then
		_gx=$(grep -a 'GUEST-EXIT pid=' "$LOG" 2>/dev/null | tail -1 | sed 's/.*GUEST-EXIT pid=\([0-9]*\).*/\1/')
		if [ -n "$_gx" ]; then
			GEXIT_REAPED=1
			guest_group_reap "$_gx"
		fi
	fi
	# END_GUEST_EXIT_REAP
	sleep 1
done
wait $BGP
wait "$WDP" 2>/dev/null
WDP=""
[ -n "$SEGVP" ] && wait $SEGVP
RC=$(cat "$RCF" 2>/dev/null); RC=${RC:-1}
[ -e "$ENDF" ] && RC=124
rm -f "$RCF" "$ENDF" "$ENDF.out" "$ENDF.err"
# let the readers drain what is already in the FIFOs, then stop them by pid
i=0; while [ $i -lt 3 ] && { kill -0 $RDP 2>/dev/null || kill -0 $RDP2 2>/dev/null; }; do sleep 1; i=$((i+1)); done
kill $RDP $RDP2 2>/dev/null; wait $RDP $RDP2 2>/dev/null; rm -f "$FIFO" "$FIFO2"
# START_RUN_SERVER_CRASH
# Contract: the log is whole now; a crash of the run's server is named in it and in the exit status.
SERVER_CRASH=$(probe_server_crash "$LOG" 2>> "$LOG") || SERVER_CRASH=""
[ -z "$SERVER_CRASH" ] || { echo "SERVER-CRASH $SERVER_CRASH" >> "$LOG"; echo "SERVER-CRASH $SERVER_CRASH log=$LOG"; }
# END_RUN_SERVER_CRASH
# server log (only with CHROME_SR_SERVER_LOG), copied before the prefix is removed: the last 100 MB as text and the
# whole log compressed, since the tail of a debug run starts minutes after the browser. Whole logs of the 3 newest runs stay.
if [ -n "$CHROME_SR_SERVER_LOG" ]; then
	$SUDO tail -c 100000000 "$DARLING_PREFIX/private/var/log/dserver.log" > "$BASE-dserver.txt" 2>/dev/null
	$SUDO cat "$DARLING_PREFIX/private/var/log/dserver.log" 2>/dev/null | zstd -q -f -3 -T4 -o "$BASE-dserver-full.txt.zst" ||
		echo "SERVER-LOG-FULL not saved: $BASE-dserver-full.txt.zst" >&2
	_n=0
	for _full in $(ls -1t "$DARLING_BUILD_DIR"/${_CHROME_LOG_PREFIX}-*-dserver-full.txt.zst 2>/dev/null); do
		_n=$((_n+1))
		[ "$_n" -gt 3 ] && rm -f "$_full"
	done
fi
# full-rate DIAG resume ring (DSERVER_DIAG_RING), decoded oldest first
RING="$DARLING_PREFIX/private/var/log/dserver-diag-ring.bin"
if [ -n "$DSERVER_DIAG_RING" ] && $SUDO test -f "$RING"; then
	$SUDO cat "$RING" | python3 "$DARLING_SRC_DIR/build-freebsd/diag-ring-decode.py" /dev/stdin > "$BASE-diag-ring.log" 2>&1
fi
dsp_reap
_END=$(date +%s)
_DUR=$((_END - START))
# Record measured full-stage time so next run can compute timeout floor =
# measured*2. Use pre-dserver/GUEST-EXEC (staging finished) as completion marker.
# A killed-mid-stage run (no pre-dserver/GUEST-EXEC) must NOT record a partial time.
_STAGE_DONE=$(grep -aE '(STAGE-STEP pre-dserver|GUEST-EXEC pid=)' "$LOG" 2>/dev/null | tail -1 | sed 's/.*t=\([0-9]*\)s.*/\1/')
if [ -z "$_STAGE_DONE" ]; then
	_STAGE_DONE=""
fi
if [ "${_FULL_STAGE:-0}" -eq 1 ] && [ -n "${_STAGE_MEASURE:-}" ]; then
	if [ -n "$_STAGE_DONE" ] && [ "$_STAGE_DONE" -gt 0 ] 2>/dev/null; then
		echo "$_STAGE_DONE" > "$_STAGE_MEASURE"
		echo "STAGE-MEASURE recorded_full_stage_s=$_STAGE_DONE file=$_STAGE_MEASURE" >> "$LOG"
	fi
fi
# Record overlay size+mtime marker after a completed stage (any successful staging
# pass that reached a STAGE-STEP means local overlay is coherent for this overlay).
if [ -n "$_STAGE_DONE" ] && [ "$_STAGE_DONE" -gt 0 ] 2>/dev/null && [ -n "${_OVERLAY_SZ_KB:-}" ]; then
	echo "$_OVERLAY_SZ_KB" > "$DARLING_BUILD_DIR/.stage-overlay-size-kb"
	echo "${_OVERLAY_MTIME:-0}" > "$DARLING_BUILD_DIR/.stage-overlay-mtime"
fi
echo "WRAPPER_RC=$RC" >> "$LOG"
echo "WRAPPER_DURATION=${_DUR}s TIMEOUT=${T}s" >> "$LOG"
[ -z "$SERVER_CRASH" ]
