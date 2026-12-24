#!/bin/sh
# core-wrap.sh - core-file handling shared by chrome-wl-run.sh and chrome-series.sh.
#   core-wrap.sh run CMD...   set the core limit (CORE_LIMIT_KB, default 2097152 = 2 GiB, never above),
#                             cd to CORE_DIR (kern.corefile %N.core lands in the cwd) and exec CMD.
#                             Run it INSIDE sudo: sudo resets the limit to 0.
#   core-wrap.sh prune        keep only the newest *.core in CORE_DIR, delete the rest, print a CORES line.
#                             Freshness: a newest core older than the run start is NOT reported as kept
#                             (kept=none ... reason=core-not-from-this-run), so an old core can never pass
#                             for this run's evidence. The run start is CORE_SINCE (epoch) when given, else
#                             the $CORE_DIR/.run-start stamp written by `core-wrap.sh run`.
: "${CORE_DIR:?}"
L=${CORE_LIMIT_KB:-2097152}
case "$L" in ''|*[!0-9]*) L=2097152 ;; esac
[ "$L" -gt 2097152 ] && L=2097152
case "$1" in
run)
	. "$(dirname "$0")/tree-owner.sh"
	shift; mkdir -p "$CORE_DIR" || exit 1
	# START_RUN_STAMP
	# the run start, for prune's freshness check: a core older than it is from an earlier run
	date +%s > "$CORE_DIR/.run-start" 2>/dev/null
	# this half runs inside sudo: the directory and the stamp stay with the owner of the build directory
	own_as_parent "$CORE_DIR" "$CORE_DIR/.run-start"
	# END_RUN_STAMP
	ulimit -c "$L" || exit 1
	cd "$CORE_DIR" || exit 1
	exec "$@" ;;
prune)
	# START_PRUNE_FRESH
	# keep only the newest core, and call it kept only when it is not older than the run start
	n=0; kept=""; newest=""; newest_mt=0
	since=${CORE_SINCE:-}
	[ -n "$since" ] || since=$(cat "$CORE_DIR/.run-start" 2>/dev/null)
	case "$since" in ''|*[!0-9]*) since=0 ;; esac
	for f in $(ls -t "$CORE_DIR"/*.core 2>/dev/null); do
		n=$((n+1))
		if [ $n -eq 1 ]; then
			newest="$f"
			newest_mt=$(stat -f '%m' "$f" 2>/dev/null || stat -c '%Y' "$f" 2>/dev/null || echo 0)
			if [ "$since" -eq 0 ] || [ "$newest_mt" -ge "$since" ]; then
				kept="$f ($(du -h "$f" | cut -f1))"
			fi
		else
			rm -f "$f" 2>/dev/null || sudo -n rm -f "$f"
		fi
	done
	stale=""
	[ $n -gt 0 ] && [ -z "$kept" ] && stale=" stale=$newest mtime=$newest_mt since=$since reason=core-not-from-this-run"
	# END_PRUNE_FRESH
	echo "CORES found=$n kept=${kept:-none}${stale} dir=$CORE_DIR limit_kb=$L" ;;
*) echo "usage: core-wrap.sh run CMD... | prune" >&2; exit 2 ;;
esac
