#!/bin/sh
# keep-one-check.sh - "one tree, one final build, nothing grows" check. Read-only by default; only --clean-sockets (stale mldr sockets) and --apply (exactly the --list paths) delete.
# usage: keep-one-check.sh           prints exactly one line: KEEP-ONE verdict=pass|fail <details>; exit 1 on fail. Without KEEPONE_ROOT or DARLING_BUILD_DIR: rc 2, "KEEP-ONE usage error: KEEPONE_ROOT or DARLING_BUILD_DIR required" (a usage error, not a verdict).
#        keep-one-check.sh --clean-sockets  removes only stale /tmp/darling-mldr-<pid>-<fd> sockets (dead pid, >5 min); prints KEEP-ONE sockets removed=N kept_live=M
#        keep-one-check.sh --with-apply-check  the verdict, and on fail the answer of --apply-check for the candidates of the
#                                    same scan as a last field apply_check=ok|refused (one walk of the tree instead of two).
#        keep-one-check.sh --list    prints the candidate paths (one per line); still deletes nothing
#        keep-one-check.sh --apply   deletes exactly the paths --list prints, then prints the verdict again. Only paths whose
#                                    realpath is inside <root>/build or <root>/backup; any other path: refuse, delete nothing, rc 4.
#                                    Skipped (rc 3, "KEEP-ONE apply skipped: ...") while <root>/build/.darling-run.lock is held
#                                    or a darlingserver/mldr process is alive. rc 2 on usage error.
#        keep-one-check.sh --apply-check  validates the --list paths with the same rules as --apply but deletes nothing;
#                                    prints "KEEP-ONE apply-check ok paths=N" (rc 0) or "... refused n=K" (rc 4). For a gate
#                                    that must never apply: it tells "cleanup possible" from "cleanup refused" without doing it.
# The candidate set does not depend on the caller's CWD: every keep-list pattern is matched by case, never by the shell's
# own pathname expansion (from build-freebsd/ the globs hit the probe sources and 12 phantom dirs appeared, 22.11).
# Env: KEEPONE_ROOT (default: parent of DARLING_BUILD_DIR; one of the two is required)  KEEPONE_MAX_GB (default 18)
#      KEEPONE_ALLOW  extra build/ dir names (space separated globs) that are not experiment dirs
#      KEEPONE_ALLOW_FILES  extra top-level build/ file globs never candidates; a glob matching suspend-<kind>.log or .dump
#                           (e.g. suspend-cv.*) protects that pair and it does not count toward the limit below
#      KEEPONE_SUSPEND_KEEP (default 3)  newest complete log+dump pairs kept per suspend-(rwlock|mutex|cv) kind; older ones are candidates
# Checks:
#  (series files under 1 KB are aborted starts and are not counted as series)
#  1. build/ top-level *.log *.png *.core core.* chrome-sr-* series-*.out *-series.out only from the latest two
#     series (series = a series-<p>.out or <p>-series.out file, newest first by mtime; a chrome-sr-* file belongs
#     to the series with the longest matching prefix <p>; other logs/pngs/cores count as stale).
#  2. backup/ holds at most one entry per library (name with .pre-* and .dylib removed); older ones are candidates.
#  3. build/ top-level dirs are all keep-list/allowlist; anything else is an experiment dir (candidate).
#  4. total size of KEEPONE_ROOT under KEEPONE_MAX_GB.
#  5. stray build dirs: entries under KEEPONE_STRAY_BUILD (default "/var/darling-build /tmp/darling-build", the old
#     defaults of the build-*.sh scripts, now required DARLING_BUILD_DIR) are candidates (type stray, counted in
#     stray_builds, fail the verdict); the dir itself is kept. Skipped while anything inside changed in the last
#     10 minutes (a build in progress) or when the dir is the real build dir.
#  6. scratch files: top-level files in build/ matching KEEPONE_SCRATCH_BUILD (default "*.diagbak *.fixed *.condfix
#     fix*.py *-series-[0-9]*.out commitmsg-*.txt": source backups, edit scripts of a diagnosis, redirected
#     probe-series output, and the commit-message files a series writes for its commits — the last ones are written
#     once and never re-read, so they are removed by --apply and never by hand) and files matching KEEPONE_SCRATCH_TMP (default
#     "/tmp/fixcond-*.py /tmp/claude-*.txt") are candidates (type scratch / tmpscratch, counted in scratch_files, fail the verdict).
#     Also untracked or ignored *.orig files (patch leftovers) in the source tree <root>/src and its submodules, from
#     git status --porcelain --ignored (type srcorig, counted in scratch_files); apply re-checks each is untracked.
#     Also untracked (not ignored) *.txt directly in <root>/src, except names in KEEPONE_SRC_TXT_KEEP (space-separated,
#     default empty): stray redirected output (type srctxt, counted in scratch_files); apply re-checks untracked, top level.
#     Also files in <root>/src/build-freebsd/patches that are neither named in series nor tracked by git (type
#     patchstray, counted in scratch_files); apply re-checks both.
#  --apply refuses while a process named in KEEPONE_LIVE_PROCS (default "darlingserver mldr") runs.
#  Refinements: files modified within KEEPONE_MIN_AGE_MIN minutes (default 120), files whose name contains
#  KEEPONE_FOREIGN (default alt2-r, another owner's series) and files open in a live process (fstat) are never candidates.
# Never flagged: build/dserver/*, last-two-series files, /tmp/rs-* (outside the scanned dirs), and the dir keep-list
# below (sources not in git, dirs scripts write to).
ROOT="${KEEPONE_ROOT:-}"; [ -z "$ROOT" ] && [ -n "${DARLING_BUILD_DIR:-}" ] && ROOT=$(dirname "$DARLING_BUILD_DIR")
[ -n "$ROOT" ] || { echo "KEEP-ONE usage error: KEEPONE_ROOT or DARLING_BUILD_DIR required"; exit 2; }
B="$ROOT/build"; BK="$ROOT/backup"; MAXG="${KEEPONE_MAX_GB:-18}"
FOREIGN="${KEEPONE_FOREIGN:-alt2-r}"; AGE="${KEEPONE_MIN_AGE_MIN:-120}"
# flags combine in any order: --clean-sockets runs first, then --list / --apply / the check
# (only $1 used to be read, so "--apply --clean-sockets" silently skipped the socket cleanup)
MODE=check; CLEAN=0; WITH_AC=0
for _a in "$@"; do
	case "$_a" in
	--list) MODE=list;; --apply) MODE=apply;; --apply-check) MODE=applycheck;; --clean-sockets) CLEAN=1;;
	--with-apply-check) WITH_AC=1;;
	*) echo "KEEP-ONE verdict=fail unknown-arg $_a"; exit 2;;
	esac
done
SKEEP="${KEEPONE_SUSPEND_KEEP:-3}"
# --apply runs itself once under the run lock (lockf -t 0 as the series scripts do); lockf rc 73/75 = lock not available
if [ $MODE = apply ] && [ -z "$KEEPONE_LOCKED" ]; then
	[ -d "$B" ] || { echo "KEEP-ONE apply skipped: no $B"; exit 3; }
	KEEPONE_LOCKED=1 lockf -t 0 "$B/.darling-run.lock" sh "$0" "$@"; _rc=$?
	case $_rc in 73|75) echo "KEEP-ONE apply skipped: $B/.darling-run.lock is held (a series is running)"; exit 3;; esac
	exit $_rc
fi
# stale mldr RPC sockets: <dir>/darling-mldr-<pid>-<fd>, a socket, pid dead, nobody holds it, older than 5 min
# (every condition re-checked per entry). SOCKET_DIRS is a space-separated list: the default scans both the
# legacy on-disk /tmp and the in-memory loader directory the launcher mounts as tmpfs; KEEPONE_SOCKETS overrides
# the whole list (the host tests point it at one temporary directory).
SOCKET_DIRS="${KEEPONE_SOCKETS:-/tmp /var/run/darling-rpc}"
# START_STALE_SOCK
# Contract: stale_sock answers 0 only for a socket whose named pid is dead, whose path is held by no live process and which
# is older than 5 min. kill -0 gives EPERM for a live foreign-owned (root) pid, so EPERM and ps -p both mean "alive";
# fstat on a socket path never lists the process holding it, so the holder is looked up in procstat -f -a; an
# unreadable process table counts as held (never delete what cannot be inspected).
stale_sock() { # $1 = path
	[ -S "$1" ] || return 1
	_b=${1##*/}; _x=${_b#darling-mldr-}; _pid=${_x%%-*}
	case "$_pid" in ''|*[!0-9]*) return 1;; esac
	_k0=$(kill -0 "$_pid" 2>&1)
	case "$_k0" in *"Operation not permitted"*|*"EPERM"*) return 1;; esac
	ps -p "$_pid" >/dev/null 2>&1 && return 1
	[ -n "$(find "$1" -mmin +5 2>/dev/null)" ] || return 1
	# holders of a bound unix socket appear in procstat -f -a (root needs sudo -n), never in fstat on its path
	holders_load || return 1
	! printf '%s\n' "$HOLDERS" | awk -v s="$1" 'NR>1 && $NF == s { found = 1 } END { exit !found }'
}
# END_STALE_SOCK
# START_HOLDERS_LOAD
# contract: puts the table of open files of the node into HOLDERS once per run; call it in the current shell, a $( )
# around it would lose the table and read it again for every socket
HOLDERS=""
holders_load() {
	[ -n "$HOLDERS" ] && return 0
	if [ "$(id -u)" = 0 ]; then
		HOLDERS=$(procstat -f -a 2>/dev/null) || return 1
	else
		HOLDERS=$(sudo -n procstat -f -a 2>/dev/null) || return 1
	fi
	[ -n "$HOLDERS" ]
}
# END_HOLDERS_LOAD
# START_SOCKET_DIRS
# Contract: socket_files prints every existing mldr socket path across all configured directories
# (SOCKET_DIRS, space separated); a missing directory yields no matches. The clean and count walks
# share this one expansion so the legacy /tmp and the in-memory tmpfs directory are always both seen.
socket_files() {
	for _d in $SOCKET_DIRS; do
		for _f in "$_d"/darling-mldr-[0-9]*-[0-9]*; do
			[ -S "$_f" ] && printf '%s\n' "$_f"
		done
	done
}
# END_SOCKET_DIRS
if [ $CLEAN = 1 ]; then
	rm_n=0; live=0
	for _f in $(socket_files); do
		if stale_sock "$_f"; then { rm -f "$_f" 2>/dev/null || sudo -n rm -f "$_f" 2>/dev/null; } && [ ! -e "$_f" ] && rm_n=$((rm_n+1)); else live=$((live+1)); fi
	done
	echo "KEEP-ONE sockets removed=$rm_n kept_live=$live"
	[ $# -eq 1 ] && exit 0
fi
ns=0; for _f in $(socket_files); do stale_sock "$_f" && ns=$((ns+1)); done

# dirs holding sources that are not in git (cc.sh, link.sh, *.c, *.m, *.s, headers)
KEEP_SRC="dyld-raw *-relink* lsk-* me-lsk marker-suppl suppl-stubs* supl-bind* un-bind atomic-* extras-noobjc objc-suppl wl-debug-src"
# dirs the scripts write to
KEEP_OUT="dserver real-macho crash-probe coredata-coreservices wayland-window-test wayland-backend quartzcore stub-data cores src"
# build infrastructure and per-script scratch/output dirs (recreated by their scripts)
KEEP_INFRA="CMakeFiles Developer -I i386 x86_64 x86_64-apple-darwin20 dtape cg-supl suppl wl-debug-copy wlr-protocols-gen constdict-desc got-slot-undoc msgSend-imp-undoc bundle-principal-class-test sc-stubs extras-objc-classes opendirectory-stub bootstrap-shim bootstrap-probe cfinit const-objc window-draw-probe* screens objc-only tz-check *-probe-test scratch bitmap-check* bitmap-draw-check* nscgcolor-check* kqueue-close-probe* font-metrics-probe* throw-trace* appkit-only appkit-census* bootstrap-probe* const-objc* dns-check* fwdmiss-check* getifaddrs-check* notify-check* nsscreen-check* sandbox-chrome-bind-check* sc-chrome-bind-check* sc-stubs-check* vmregion-check*"
# work dirs of the current probes and of everything the gate (stage-gate.sh, probes/*.sh) rebuilds or uses
KEEP_PROBE="imageio imageio-probe* suspend-rwlock-probe suspend-mutex-probe suspend-cv-probe suspend-wake-probe* window-draw* netsegv* nullsrc* unwind-resume* v5store* catx-kvc-probe* psynch-ring-probe* ptattach-probe* port-construct-probe* font-families-probe* font-resolve-probe* syscall482-probe* throw-trace-selftest*"
KEEP_DIRS="$KEEP_SRC $KEEP_OUT $KEEP_INFRA $KEEP_PROBE $KEEPONE_ALLOW"
# top-level build/ files (KEEP_FILES) and backup/ entries (KEEP_BACKUPS) that are never candidates: the [keepone] lists of
# darling.toml, read as data from the generated $B/keepone.env, or straight from the toml (gen-from-schema.py --emit keepone)
# when it is not generated; neither readable: fail, never an empty keep list. KEEPONE_ALLOW_FILES/_BACKUPS add to them.
# (suspend-(rwlock|mutex|cv)-* pairs are limited to the newest KEEPONE_SUSPEND_KEEP per kind, see section 1b)
_HERE=$(dirname "$0")
if [ -f "$B/keepone.env" ]; then _kol=$(cat "$B/keepone.env")
else _kol=$(python3 "$_HERE/gen-from-schema.py" --emit keepone 2>/dev/null); fi
_kf=$(printf '%s\n' "$_kol" | sed -n "s/^KEEPONE_FILES='\(.*\)'$/\1/p")
_kb=$(printf '%s\n' "$_kol" | sed -n "s/^KEEPONE_BACKUPS='\(.*\)'$/\1/p")
{ [ -n "$_kf" ] && [ -n "$_kb" ]; } || { echo "KEEP-ONE verdict=fail no-keepone-list"; exit 2; }
KEEP_FILES="$_kf probe-summary.tsv $KEEPONE_ALLOW_FILES"  # probe-summary.tsv: durable per-run probe summaries, never a candidate
KEEP_BACKUPS="$_kb $KEEPONE_ALLOW_BACKUPS"

T=$(mktemp -t keepone.XXXXXX) || exit 2
trap 'rm -f "$T"' EXIT INT TERM

# ---- series, newest first ----
SER=""
if [ -d "$B" ]; then
	for f in $(cd "$B" && ls -t series-*.out *-series.out 2>/dev/null); do
		[ "$(stat -f %z "$B/$f" 2>/dev/null || echo 0)" -ge 1024 ] || continue	# under 1 KB: an aborted start, not a series
		case "$f" in series-*.out) p=${f#series-}; p=${p%.out};; *) p=${f%-series.out};; esac
		case " $SER " in *" $p "*) ;; *) SER="$SER $p";; esac
	done
fi
set -- $SER; KEEP1=$1; KEEP2=$2

# series that a chrome-sr-* file belongs to: longest prefix p such that the rest starts with a digit or -r<digit>
owner() {
	_n=${1#chrome-sr-}; _best=""
	for _p in $SER; do
		case "$_n" in
		"$_p"[0-9]*|"$_p"-r[0-9]*) [ ${#_p} -gt ${#_best} ] && _best=$_p;;
		esac
		# a series name with a trailing letter suffix (fix23c) also owns the logs named <base><N> (fix231)
		_b=${_p%[a-z]}
		if [ "$_b" != "$_p" ] && [ -n "$_b" ]; then
			case "$_n" in
			"$_b"[0-9]*|"$_b"-r[0-9]*) [ ${#_p} -gt ${#_best} ] && _best=$_p;;
			esac
		fi
	done
	printf '%s' "$_best"
}

# inodes open in a live process on the build filesystem
OPEN=" $(timeout 60 fstat -f "$B" 2>/dev/null | awk 'NR>1 && $6 ~ /^[0-9]+$/ {print $6}' | sort -u | tr '\n' ' ')"

# probe runner logs and traces (run-*-probe.sh): <kind>.log (or the old <kind>-MMDD-HHMMSS.log), -ktrace.out and -ring.bin (diag ring); handled in 1d only
# START_PROBE_CLASSIFY
# Contract: is_probe NAME and is_probe_old NAME answer like the two expressions below and start no process: they run
# several times for every file of build/, and a grep each took minutes on a loaded host.
#   is_probe      ^[a-z][a-z0-9-]*(\.log|-ktrace\.out|-ring\.bin|-dserver\.txt|-dserver-full\.txt|-dserver-head\.txt|-procstat\.txt|-srvgone\.txt|-server-stderr\.txt)$
#   is_probe_old  ^<prefix>[0-9]*-[0-9]+(\.log|-dserver(-head)?\.txt)$   with a prefix of PROBE_OLD_PREFIXES
# run_kind STEM sets _kd to the stem without a trailing -MMDD-HHMMSS.
is_probe() {
	case "$1" in
	*.log) _ps=${1%.log};;
	*-ktrace.out) _ps=${1%-ktrace.out};;
	*-ring.bin) _ps=${1%-ring.bin};;
	*-dserver.txt) _ps=${1%-dserver.txt};;
	*-dserver-full.txt) _ps=${1%-dserver-full.txt};;
	*-dserver-head.txt) _ps=${1%-dserver-head.txt};;
	*-procstat.txt) _ps=${1%-procstat.txt};;
	*-srvgone.txt) _ps=${1%-srvgone.txt};;
	*-server-stderr.txt) _ps=${1%-server-stderr.txt};;
	*) return 1;;
	esac
	# the letters are spelled out: a range in a shell pattern follows the collation of the locale
	case "$_ps" in
	*[!abcdefghijklmnopqrstuvwxyz0123456789-]*) return 1;;
	[abcdefghijklmnopqrstuvwxyz]*) return 0;;
	esac
	return 1
}
# Old sig-reentry-probe-run.sh naming (before <kind>-MMDD-HHMMSS): <prefix><run>-<i>.log and
# <prefix><run>-<i>-dserver[-head].txt, for the runner prefixes used on this tree. All of them are probe candidates.
PROBE_OLD_PREFIXES="cancelrpc abold abnew cnt sigre"
is_probe_old() {
	case "$1" in
	*-dserver-head.txt) _ps=${1%-dserver-head.txt};;
	*-dserver.txt) _ps=${1%-dserver.txt};;
	*.log) _ps=${1%.log};;
	*) return 1;;
	esac
	for _pp in $PROBE_OLD_PREFIXES; do
		case "$_ps" in "$_pp"*-*) ;; *) continue;; esac
		_pr=${_ps#"$_pp"}
		case "${_pr%%-*}" in *[!0123456789]*) continue;; esac
		case "${_pr#*-}" in ''|*[!0123456789]*) continue;; esac
		return 0
	done
	return 1
}
run_kind() {
	case "$1" in
	*-[0-9][0-9][0-9][0-9]-[0-9][0-9][0-9][0-9][0-9][0-9]) _kd=${1%-????-??????};;
	*) _kd=$1;;
	esac
}
# END_PROBE_CLASSIFY

# ---- 1. stale top-level logs/png/cores ----
if [ -d "$B" ]; then
	for f in $(cd "$B" && ls -p | grep -v / | grep -E '\.(log|png|core)$|^core\.|^chrome-sr-|^series-.*\.out$|-series\.out$|-series-out\.txt$'); do
		case "$f" in
		series-*.out) o=${f#series-}; o=${o%.out};;
		*-series.out) o=${f%-series.out};;
		chrome-sr-*) o=$(owner "$f");;
		*) o="";;
		esac
		case "$f" in suspend-*) continue;; esac	# suspend-(rwlock|mutex|cv) handled in 1b, other suspend-* (wake probe) protected
		is_probe "$f" && continue	# probe runner logs: section 1d
		is_probe_old "$f" && continue	# old-format probe runner logs: section 1d
		[ -n "$FOREIGN" ] && case "$f" in *"$FOREIGN"*) continue;; esac
		_k=0; set -f; for g in $KEEP_FILES; do case "$f" in $g) _k=1; break;; esac; done; set +f; [ $_k = 1 ] && continue
		[ -n "$(find "$B/$f" -mmin -"$AGE" 2>/dev/null)" ] && continue
		case "$OPEN" in *" $(stat -f %i "$B/$f") "*) continue;; esac
		if [ -n "$o" ] && { [ "$o" = "$KEEP1" ] || [ "$o" = "$KEEP2" ]; }; then continue; fi
		printf '%s\tlog\t%s\n' "$(stat -f %z "$B/$f" 2>/dev/null || echo 0)" "$B/$f"
	done >>"$T"
fi

# ---- 1b. suspend-(rwlock|mutex|cv) log+dump pairs: keep the newest $SKEEP complete pairs per kind (by name) ----
if [ -d "$B" ]; then
	for k in rwlock mutex cv; do
		_n=0
		for st in $(cd "$B" && ls -p | grep -E "^suspend-$k\.(log|dump)\$" | sed -E 's/\.(log|dump)$//' | sort -ur); do
			_k=0; set -f; for g in $KEEP_FILES; do case "$st.log" in $g) _k=1;; esac; case "$st.dump" in $g) _k=1;; esac; done; set +f
			[ $_k = 1 ] && continue
			if [ -f "$B/$st.log" ] && [ -f "$B/$st.dump" ]; then _n=$((_n+1)); [ $_n -le "$SKEEP" ] && continue; fi
			for e in log dump; do
				f=$st.$e; [ -f "$B/$f" ] || continue
				[ -n "$(find "$B/$f" -mmin -"$AGE" 2>/dev/null)" ] && continue
				case "$OPEN" in *" $(stat -f %i "$B/$f") "*) continue;; esac
				printf '%s\tlog\t%s\n' "$(stat -f %z "$B/$f" 2>/dev/null || echo 0)" "$B/$f"
			done
		done
	done >>"$T"
fi

# ---- 1c. ktrace traces (DARLING_KTRACE runs): <name>-ktrace.out, only the newest one is kept; older ones are stale logs
# (counted in stale_logs and shown by --list; KEEPONE_ALLOW_FILES does not protect them) ----
if [ -d "$B" ]; then
	_n=0
	for f in $(cd "$B" && ls -t -p | grep -v / | grep -E -- '-ktrace\.out$'); do
		is_probe "$f" && continue	# probe traces: section 1d, they never push a series trace out
		_n=$((_n+1)); [ $_n -le 1 ] && continue
		[ -n "$(find "$B/$f" -mmin -"$AGE" 2>/dev/null)" ] && continue
		case "$OPEN" in *" $(stat -f %i "$B/$f") "*) continue;; esac
		printf '%s\tlog\t%s\n' "$(stat -f %z "$B/$f" 2>/dev/null || echo 0)" "$B/$f"
	done >>"$T"
fi

# ---- 1d. probe runner artifacts (<stem> = <kind>: .log, -ktrace.out, -ring.bin, -dserver.txt, -dserver-full.txt,
# -dserver-head.txt, -procstat.txt, -srvgone.txt, -server-stderr.txt). A diag ring is 128 MB, so the retention is by run, not by file:
#   - the newest KEEPONE_RECENT_RUNS (default 5) runs of ANY kind are never removed (all artifacts of the stem: log, ring,
#     procstat, srvgone, server-stderr, ...), regardless of age or the rules below, which apply only beyond them. A run is a
#     stem <kind> (the old <kind>-MMDD-HHMMSS form is also recognized); "newest" is by file mtime, not by the name;
#   - stems listed in KEEPONE_KEEP_STEMS (default "nw10-1122-002606": evidence kept on purpose) are always kept;
#   - a FAILED run (its <stem>-dserver.txt or <stem>-procstat.txt exists) is kept for the newest KEEPONE_FAILED_KEEP (default 4) failed
#     runs, older failed runs are candidates;
#   - of the passing runs only the newest run of each kind is kept, and only for the newest KEEPONE_KINDS_KEEP (default 8) kinds.
# Everything else is type probe: shown by --list, removed by --apply, counted as probe_logs, never fails the verdict. ----
if [ -d "$B" ]; then
	_seen=""; _dec=""; _fn=0; _kn=0
	_keepstems="${KEEPONE_KEEP_STEMS-nw10-1122-002606}"
	_failkeep="${KEEPONE_FAILED_KEEP:-4}"; _kindkeep="${KEEPONE_KINDS_KEEP:-8}"
	# newest KEEPONE_RECENT_RUNS stems of any kind, by file mtime (newest first)
	_recent=" $(cd "$B" && ls -t -p | grep -v / | while read -r _x; do is_probe "$_x" && printf '%s\n' "$_x"; done \
		| sed -E 's/(\.log|-ktrace\.out|-ring\.bin|-dserver(-full|-head)?\.txt|-procstat\.txt|-srvgone\.txt|-server-stderr\.txt)$//' \
		| awk '!seen[$0]++' \
		| head -n "${KEEPONE_RECENT_RUNS:-5}" | tr '\n' ' ')"
	for f in $(cd "$B" && ls -t -p | grep -v /); do
		if is_probe_old "$f"; then
			case "$OPEN" in *" $(stat -f %i "$B/$f") "*) continue;; esac
			printf '%s\tprobe\t%s\n' "$(stat -f %z "$B/$f" 2>/dev/null || echo 0)" "$B/$f"
			continue
		fi
		is_probe "$f" || continue
		case "$f" in
		*-ktrace.out) _st=${f%-ktrace.out};;
		*-ring.bin) _st=${f%-ring.bin};;
		*-dserver-full.txt) _st=${f%-dserver-full.txt};;
		*-dserver-head.txt) _st=${f%-dserver-head.txt};;
		*-dserver.txt) _st=${f%-dserver.txt};;
		*-procstat.txt) _st=${f%-procstat.txt};;
		*-srvgone.txt) _st=${f%-srvgone.txt};;
		*-server-stderr.txt) _st=${f%-server-stderr.txt};;
		*) _st=${f%.log};; esac
		case " $_dec " in
		*" $_st=keep "*) _k=1;;
		*" $_st=del "*) _k=0;;
		*)
			run_kind "$_st"
			case " $_keepstems " in
			*" $_st "*) _k=1;;
			*)
			case "$_recent" in *" $_st "*) _k=1;; *)
				if [ -f "$B/$_st-dserver.txt" ] || [ -f "$B/$_st-procstat.txt" ] || [ -f "$B/$_st-srvgone.txt" ] || [ -f "$B/$_st-server-stderr.txt" ]; then
					_fn=$((_fn+1)); if [ $_fn -le "$_failkeep" ]; then _k=1; else _k=0; fi
				else
					case " $_seen " in
					*" $_kd "*) _k=0;;
					*) _seen="$_seen $_kd"; _kn=$((_kn+1)); if [ $_kn -le "$_kindkeep" ]; then _k=1; else _k=0; fi;;
					esac
				fi;;
			esac;;
			esac
			if [ $_k = 1 ]; then _dec="$_dec $_st=keep"; else _dec="$_dec $_st=del"; fi;;
		esac
		[ $_k = 1 ] && continue
		case "$OPEN" in *" $(stat -f %i "$B/$f") "*) continue;; esac
		printf '%s\tprobe\t%s\n' "$(stat -f %z "$B/$f" 2>/dev/null || echo 0)" "$B/$f"
	done >>"$T"
fi

# ---- 3. experiment dirs ----
# KEEP_DIRS is a list of patterns matched by case, so pathname expansion must be off while it is split: from
# build-freebsd/ the patterns hit the probe sources (font-metrics-probe* -> font-metrics-probe.sh), the literal patterns
# vanished and 12 keep-listed build/ dirs were reported as experiment dirs (22.11).
if [ -d "$B" ]; then
	for d in $(cd "$B" && ls -p -A | grep / | tr -d /); do
		keep=0
		set -f; for g in $KEEP_DIRS; do case "$d" in $g) keep=1; break;; esac; done; set +f
		[ $keep = 1 ] && continue
		printf '%s\tdir\t%s\n' "$(( $(timeout 60 du -sk "$B/./$d" 2>/dev/null | cut -f1) * 1024 ))" "$B/$d"
	done >>"$T"
fi

# ---- 5. stray build dirs outside <root>/build ----
# STRAY is a list of directory paths: globbing is off while it is split, and only the per-entry listing below globs.
STRAY="${KEEPONE_STRAY_BUILD-/var/darling-build /tmp/darling-build}"
RBX=$(realpath "$B" 2>/dev/null)
set -f; for sd in $STRAY; do set +f
	[ -d "$sd" ] || continue
	[ "$(realpath "$sd")" = "$RBX" ] && continue
	[ -n "$(find "$sd" -mmin -10 -print 2>/dev/null | head -1)" ] && continue
	for e in $(cd "$sd" && ls -A); do
		printf '%s\tstray\t%s\n' "$(( $(timeout 60 du -sk "$sd/$e" 2>/dev/null | cut -f1) * 1024 ))" "$sd/$e"
	done >>"$T"
	set -f
done; set +f

# ---- 6. scratch files of a diagnosis ----
# SCRB is a pattern list applied inside $B. The shell must not expand the patterns against the caller's CWD before the
# loop (the same trap as KEEP_DIRS: from build-freebsd/ fix*.py hit real files); each pattern is expanded only as "$B"/<pattern>.
SCRB="${KEEPONE_SCRATCH_BUILD-*.diagbak *.fixed *.condfix fix*.py *-series-[0-9]*.out commitmsg-*.txt}"
SCRT="${KEEPONE_SCRATCH_TMP-/tmp/fixcond-*.py /tmp/claude-*.txt}"
set -f; for g in $SCRB; do set +f
	for f in "$B"/$g; do
		[ -f "$f" ] || continue
		printf '%s\tscratch\t%s\n' "$(stat -f %z "$f" 2>/dev/null || echo 0)" "$f"
	done
	set -f
done >>"$T"; set +f
for f in $SCRT; do
	[ -f "$f" ] || continue
	printf '%s\ttmpscratch\t%s\n' "$(stat -f %z "$f" 2>/dev/null || echo 0)" "$f"
done >>"$T"

SRCT="$ROOT/src"
if [ -d "$SRCT/.git" ] || [ -f "$SRCT/.git" ]; then
	{
		git -C "$SRCT" status --porcelain --ignored -uall 2>/dev/null | sed -n "s|^[?!][?!] \\(.*\\.orig\\)\$|$SRCT/\\1|p"
		git -C "$SRCT" submodule foreach --quiet --recursive 'git status --porcelain --ignored -uall 2>/dev/null | sed -n "s|^[?!][?!] \(.*\.orig\)\$|$PWD/\1|p"' 2>/dev/null
	} | while IFS= read -r f; do
		[ -f "$f" ] || continue
		printf '%s\tsrcorig\t%s\n' "$(stat -f %z "$f" 2>/dev/null || echo 0)" "$f"
	done >>"$T"
	git -C "$SRCT" status --porcelain -uall 2>/dev/null | sed -n 's|^?? \([^/]*\.txt\)$|\1|p' | while IFS= read -r n; do
		case " $KEEPONE_SRC_TXT_KEEP " in *" $n "*) continue;; esac
		[ -f "$SRCT/$n" ] || continue
		printf '%s\tsrctxt\t%s\n' "$(stat -f %z "$SRCT/$n" 2>/dev/null || echo 0)" "$SRCT/$n"
	done >>"$T"
fi

PD="$ROOT/src/build-freebsd/patches"
if [ -f "$PD/series" ]; then
	for f in "$PD"/*; do
		[ -f "$f" ] && [ ! -L "$f" ] || continue
		_n=$(basename "$f"); [ "$_n" = series ] && continue
		grep -v "^#" "$PD/series" | grep -qwF "$_n" && continue
		git -C "$PD" ls-files --error-unmatch "$_n" >/dev/null 2>&1 && continue
		printf '%s\tpatchstray\t%s\n' "$(stat -f %z "$f" 2>/dev/null || echo 0)" "$f"
	done >>"$T"
fi

# ---- 2. backup/: one entry per library, newest kept ----
if [ -d "$BK" ]; then
	for f in $(cd "$BK" && ls -t); do
		l=${f%%.pre-*}; l=${l%.dylib}
		_k=0; set -f; for g in $KEEP_BACKUPS; do case "$f" in $g) _k=1; break;; esac; done; set +f; [ $_k = 1 ] && { SEEN="$SEEN $l"; continue; }
		case " $SEEN " in *" $l "*) printf '%s\tbackup\t%s\n' "$(( $(timeout 60 du -sk "$BK/$f" 2>/dev/null | cut -f1) * 1024 ))" "$BK/$f" >>"$T";; *) SEEN="$SEEN $l";; esac
	done
fi

if [ "$MODE" = list ]; then cut -f3 "$T"; exit 0; fi

# START_APPLY_VALIDATE
# Contract: validate_apply sets APPLY_BAD to the number of --list paths that --apply must refuse, and prints one
# "KEEP-ONE apply refused: ..." line per such path to stderr. It deletes nothing; --apply and --apply-check share it so
# "may be deleted" means exactly the same thing in both.
validate_apply() {
	RB=$(realpath "$B" 2>/dev/null); RK=$(realpath "$BK" 2>/dev/null)
	APPLY_BAD=0
	while IFS="$(printf '\t')" read -r _sz _ty _path; do
		_rp=$(realpath "$_path" 2>/dev/null)
		if [ "$_ty" = tmpscratch ]; then
			_ok=0; set -f; for g in $SCRT; do set +f; case "$_rp" in $g) _ok=1;; esac; set -f; done; set +f
			[ $_ok = 1 ] && [ ! -L "$_path" ] && continue
			APPLY_BAD=$((APPLY_BAD+1)); echo "KEEP-ONE apply refused: $_path resolves to $_rp, not a scratch file" >&2; continue
		fi
		if [ "$_ty" = srcorig ]; then
			_rs=$(realpath "$SRCT" 2>/dev/null)
			case "$_rp" in "$_rs"/*.orig) if [ -n "$_rs" ] && [ ! -L "$_path" ] && ! git -C "$(dirname "$_rp")" ls-files --error-unmatch "$(basename "$_rp")" >/dev/null 2>&1; then continue; fi;; esac
			APPLY_BAD=$((APPLY_BAD+1)); echo "KEEP-ONE apply refused: $_path ($_rp) is not an untracked .orig under $SRCT" >&2; continue
		fi
		if [ "$_ty" = srctxt ]; then
			_rs=$(realpath "$SRCT" 2>/dev/null); _n=$(basename "$_rp")
			case "$_rp" in "$_rs"/*.txt) if [ -n "$_rs" ] && [ "$(dirname "$_rp")" = "$_rs" ] && [ ! -L "$_path" ] && case " $KEEPONE_SRC_TXT_KEEP " in *" $_n "*) false;; *) true;; esac && [ -n "$(git -C "$_rs" status --porcelain -- "$_n" 2>/dev/null | grep '^??')" ]; then continue; fi;; esac
			APPLY_BAD=$((APPLY_BAD+1)); echo "KEEP-ONE apply refused: $_path ($_rp) is not an untracked top-level .txt in $SRCT" >&2; continue
		fi
		if [ "$_ty" = patchstray ]; then
			_rd=$(realpath "$PD" 2>/dev/null); _n=$(basename "$_rp")
			case "$_rp" in "$_rd"/*) if [ -n "$_rd" ] && [ "$(dirname "$_rp")" = "$_rd" ] && [ ! -L "$_path" ] && [ "$_n" != series ] && ! grep -v "^#" "$_rd/series" | grep -qwF "$_n" && ! git -C "$_rd" ls-files --error-unmatch "$_n" >/dev/null 2>&1; then continue; fi;; esac
			APPLY_BAD=$((APPLY_BAD+1)); echo "KEEP-ONE apply refused: $_path ($_rp) is listed in series, tracked, or outside $PD" >&2; continue
		fi
		if [ "$_ty" = stray ]; then
			_ok=0; for sd in $STRAY; do _rs=$(realpath "$sd" 2>/dev/null); case "$_rp" in "$_rs"/*) [ -n "$_rs" ] && _ok=1;; esac; done
			[ $_ok = 1 ] && continue
			APPLY_BAD=$((APPLY_BAD+1)); echo "KEEP-ONE apply refused: $_path resolves to $_rp, outside the stray build dirs" >&2; continue
		fi
		case "$_rp" in
		""|"$RB"|"$RK") APPLY_BAD=$((APPLY_BAD+1)); echo "KEEP-ONE apply refused: $_path (realpath '${_rp}')" >&2;;
		"$RB"/*|"$RK"/*) ;;
		*) APPLY_BAD=$((APPLY_BAD+1)); echo "KEEP-ONE apply refused: $_path resolves to $_rp, outside $RB and $RK" >&2;;
		esac
	done <"$T"
}
# END_APPLY_VALIDATE

# START_APPLY_CHECK
# Contract: --apply-check deletes nothing and prints one line: "KEEP-ONE apply-check ok paths=N" with rc 0 when every
# listed candidate is a path --apply is allowed to delete, or "KEEP-ONE apply-check refused n=K paths=N" with rc 4.
if [ "$MODE" = applycheck ]; then
	validate_apply
	_nc=$(awk 'END{print NR+0}' "$T")
	if [ $APPLY_BAD -gt 0 ]; then echo "KEEP-ONE apply-check refused n=$APPLY_BAD paths=$_nc"; exit 4; fi
	echo "KEEP-ONE apply-check ok paths=$_nc"; exit 0
fi
# END_APPLY_CHECK

# ---- --apply: delete exactly what --list prints, nothing outside <root>/build and <root>/backup ----
if [ "$MODE" = apply ]; then
	for _p in ${KEEPONE_LIVE_PROCS-darlingserver mldr}; do
		pgrep -x "$_p" >/dev/null 2>&1 && { echo "KEEP-ONE apply skipped: live process $_p"; exit 3; }
	done
	validate_apply
	if [ $APPLY_BAD -gt 0 ]; then echo "KEEP-ONE apply refused: $APPLY_BAD path(s) outside allowed prefixes, nothing deleted"; exit 4; fi
	fail=0; n=0
	while IFS="$(printf '\t')" read -r _sz _ty _path; do
		rm -rf "$_path" 2>/dev/null || sudo -n rm -rf "$_path" 2>/dev/null
		if [ -e "$_path" ] || [ -L "$_path" ]; then fail=$((fail+1)); echo "KEEP-ONE apply failed: $_path" >&2; else n=$((n+1)); echo "removed $_path"; fi
	done <"$T"
	echo "KEEP-ONE apply removed=$n failed=$fail"
	KEEPONE_LOCKED= sh "$0" || true
	[ $fail = 0 ]; exit $?
fi

# ---- 4. total size ----
kb=$(timeout 300 du -sk "$ROOT" 2>/dev/null | cut -f1); kb=${kb:-0}
over=0; [ "$kb" -gt $((MAXG*1024*1024)) ] && over=1
nl=$(grep -c "	log	" "$T"); nd=$(grep -c "	dir	" "$T"); nb=$(grep -c "	backup	" "$T")
np=$(grep -c "	probe	" "$T"); nsb=$(grep -c "	stray	" "$T"); nsc=$(grep -c -e "scratch	" -e "	srcorig	" -e "	srctxt	" -e "	patchstray	" "$T")
cb=$(awk -F'\t' '$2!="probe" {s+=$1} END{print s+0}' "$T")
gb=$(awk -v k="$kb" 'BEGIN{printf "%.1f", k/1048576}')
v=pass; { [ "$ns" -gt 0 ] || [ "$nl" -gt 0 ] || [ "$nd" -gt 0 ] || [ "$nb" -gt 0 ] || [ "$nsb" -gt 0 ] || [ "$nsc" -gt 0 ] || [ $over = 1 ]; } && v=fail
# START_VERDICT_APPLY_CHECK
# Contract: with --with-apply-check a failed verdict ends with apply_check=ok when --apply may delete every candidate of
# this scan and apply_check=refused when it may not (the rules of --apply-check); no field otherwise.
ac=""
if [ "$WITH_AC" = 1 ] && [ $v = fail ]; then
	validate_apply
	if [ "$APPLY_BAD" = 0 ]; then ac=" apply_check=ok"; else ac=" apply_check=refused"; fi
fi
# END_VERDICT_APPLY_CHECK
echo "KEEP-ONE verdict=$v series=${KEEP1:-none},${KEEP2:-none} stale_logs=$nl experiment_dirs=$nd backup_dups=$nb stale_sockets=$ns candidate_bytes=$cb total=${gb}G max=${MAXG}G probe_logs=$np stray_builds=$nsb scratch_files=$nsc over=$over$ac"
[ $v = pass ]
