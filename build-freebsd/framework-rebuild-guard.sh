#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/framework-rebuild-guard.sh
# PURPOSE: an installed image follows its sources: rebuild it when their content changed, and prove it.
# INTENT: one row of the stage list = one build command, all the images it installs, all the sources it reads.
#         Staleness is content only: a branch switch touches files without changing them.
# DEPENDENCIES: framework-stage-list.txt, submodule-sync.py --key, md5, stat.
# PUBLIC_API: framework-rebuild-guard.sh [--rebuild|--check|--key|--nm <binary> <expected-kct>]
#   --rebuild  run the command of every stale row once and record md5 + sources of each image
#   --check    fail with the image name when an installed image is not the recorded build of these sources
#   --key      installed==recorded md5 of every image, for a PROVENANCE line
#   Env: DARLING_SRC_DIR, OVERLAY, BUILD (as in build-gui.sh); FRAMEWORK_LIST, FRAMEWORK_MD5, FRAMEWORK_LOG.
# END_AI_HEADER

mode="${1:---check}"
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd -P)}"
OVERLAY="${OVERLAY:-}"
BUILD="${BUILD:-}"
LIST="${FRAMEWORK_LIST:-$SRC/build-freebsd/framework-stage-list.txt}"
MD5F="${FRAMEWORK_MD5:-$BUILD/framework-build-md5.txt}"
LOG="${FRAMEWORK_LOG:-$BUILD/framework-rebuild.log}"
[ -f "$LIST" ] || { echo "FRAMEWORK-GUARD FAIL no stage list $LIST"; exit 1; }
[ -n "$OVERLAY" ] && [ -n "$BUILD" ] || { echo "FRAMEWORK-GUARD FAIL OVERLAY/BUILD unset"; exit 1; }

m() { md5 -q "$1" 2>/dev/null || echo none; }
trim() { sed 's/^[[:space:]]*//;s/[[:space:]]*$//'; }
log() { printf '%s %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" "$*" >>"$LOG"; }

# START_BUILD_RECORD
# Contract: $MD5F holds "image md5 source-hash" for the last successful build of each image.
recorded() { awk -v k="$1" -v n="$2" '$1 == k { print $n; exit }' "$MD5F" 2>/dev/null; }
record() {
	_tmp=$(mktemp "${MD5F}.XXXXXX") || return 1
	awk -v k="$1" '$1 != k' "$MD5F" >"$_tmp" 2>/dev/null
	printf '%s %s %s\n' "$1" "$2" "$3" >>"$_tmp"
	mv -f "$_tmp" "$MD5F"
}
# END_BUILD_RECORD

# START_SUBMODULE_KEYS
# Contract: one run of submodule-sync.py identifies every submodule the list names, KEYS holds "name key"
# lines. Starting it per source cost more than all the hashing. A name without a key is an error below.
KEYS=
load_keys() {
	_names=$(awk -F'|' '/^[[:space:]]*#/ || NF < 3 { next }
		{ n = split($2, s, " ")
		  for (i = 1; i <= n; i++) if (sub(/^submodule:/, "", s[i]) && !seen[s[i]]++) print s[i] }' "$LIST")
	[ -n "$_names" ] || return 0
	_out=$(DARLING_SRC_DIR="$SRC" python3 "$SRC/build-freebsd/submodule-sync.py" --key $_names) ||
		printf '%s\n' "$_out" | grep '^SUBMODULE-SYNC' >&2
	KEYS=$(printf '%s\n' "$_out" |
		awk -v names="$(echo $_names)" 'BEGIN { split(names, n, " ") } (NR in n) { print n[NR], $0 }')
}
# END_SUBMODULE_KEYS

# START_SOURCE_HASH
# Contract: a source is a file, a directory (trailing /) or submodule:<name> (its recorded commit + patches/series).
# A directory is its files and where its symlinks point. A source that is not there is an error: a hash of
# nothing never changes and would keep the image forever.
source_id() {
	case "$1" in
	submodule:*) printf '%s\n' "$KEYS" | awk -v s="${1#submodule:}" \
		'$1 == s && length($2) == 64 && $2 !~ /[^0-9a-f]/ { print $2; ok = 1 } END { exit !ok }' ;;
	# LC_ALL=C: the order of the files is part of the hash, and the gate and a run do not share a locale
	*/) [ -d "$SRC/$1" ] && (cd "$SRC/$1" && { find . -type f -print0 | LC_ALL=C sort -z | xargs -0 md5 -r
		find . -type l -print0 | LC_ALL=C sort -z | xargs -0 stat -f '%N %Y'; } | md5 -q) ;;
	*) md5 -q "$SRC/$1" 2>/dev/null ;;
	esac
}
src_hash() {
	_h=""
	for s in $1; do
		_id=$(source_id "$s") && [ -n "$_id" ] || { echo "$s"; return 1; }
		_h="${_h}${s}:${_id} "
	done
	printf '%s' "$_h" | md5 -q
}
# END_SOURCE_HASH

if [ "$mode" = "--nm" ]; then
	_bin="${2:-}"; _want="${3:-10}"
	[ -f "$_bin" ] || { echo "STAGECHK FAIL framework=CoreText nm=missing"; exit 1; }
	_got=$(nm -g "$_bin" 2>/dev/null | grep -c ' _kCT')
	if [ "$_got" != "$_want" ]; then
		echo "STAGECHK FAIL framework=CoreText nm_kCT=$_got expected=$_want"; exit 1
	fi
	echo "FRAMEWORK-NM ok framework=CoreText kCT=$_got"; exit 0
fi

# START_IMAGE_STATE
# Contract: why the installed image is not the recorded build of sources $2, or nothing when it is.
image_state() {
	_ib=$(m "$OVERLAY/$1"); _rs=$(recorded "$1" 3)
	if [ "$_ib" = none ]; then echo missing
	elif [ -z "$_rs" ]; then echo no-record
	elif [ "$_rs" != "$2" ]; then echo source-changed
	elif [ "$_ib" != "$(recorded "$1" 2)" ]; then echo md5-drift
	fi
}
# END_IMAGE_STATE

# START_REBUILD_ROW
# Contract: run $cmd once when any image of the row is stale, then record every image it installed.
rebuild_row() {
	why=""
	for rel in $images; do
		_w=$(image_state "$rel" "$sh"); [ -z "$_w" ] || why="$why${why:+,}$(basename "$rel"):$_w"
	done
	if [ -z "$why" ]; then
		for rel in $images; do echo "FRAMEWORK-REBUILD keep fw=$(basename "$rel") installed=$(m "$OVERLAY/$rel")"; done
		return 0
	fi
	[ -n "$cmd" ] || { echo "STAGECHK FAIL framework-rebuild=FAIL reason=$why: the row has no command"; return 1; }
	echo "FRAMEWORK-REBUILD stale $why"
	log "REBUILD reason=$why src_hash=$sh command: $cmd"
	if ! (cd "$SRC" && env SRC="$SRC" OVERLAY="$OVERLAY" BUILD="$BUILD" sh -c "$cmd") >>"$LOG" 2>&1 </dev/null; then
		log "REBUILD FAIL reason=$why"
		echo "STAGECHK FAIL framework-rebuild=FAIL reason=$why log=$LOG"; tail -5 "$LOG"; return 1
	fi
	for rel in $images; do
		_nb=$(m "$OVERLAY/$rel")
		[ "$_nb" != none ] || { echo "STAGECHK FAIL framework=$(basename "$rel") the command did not install it"; return 1; }
		record "$rel" "$_nb" "$sh" || { echo "STAGECHK FAIL framework=$(basename "$rel") record=FAIL"; return 1; }
		log "REBUILD OK fw=$(basename "$rel") md5_after=$_nb src_hash=$sh"
		echo "FRAMEWORK-REBUILD rebuilt fw=$(basename "$rel") md5_after=$_nb"
	done
}
# END_REBUILD_ROW

load_keys
rc=0
while IFS='|' read -r images srcs cmd; do
	images=$(printf '%s' "$images" | trim)
	case "$images" in ''|'#'*) continue;; esac
	srcs=$(printf '%s' "$srcs" | trim); cmd=$(printf '%s' "$cmd" | trim)
	if ! sh=$(src_hash "$srcs"); then
		echo "STAGECHK FAIL framework=$(basename "${images%% *}") no such source: $sh"; rc=1; continue
	fi
	case "$mode" in
	--rebuild) rebuild_row || rc=1 ;;
	--check)
		for rel in $images; do
			why=$(image_state "$rel" "$sh")
			if [ -n "$why" ]; then
				echo "STAGECHK FAIL framework=$(basename "$rel") installed=$(m "$OVERLAY/$rel") reason=$why"; rc=1
			else
				echo "FRAMEWORK-CHK ok framework=$(basename "$rel") installed=$(m "$OVERLAY/$rel")"
			fi
		done ;;
	--key)
		for rel in $images; do
			_ri=$(recorded "$rel" 2); printf 'fw=%s:%s==%s ' "$(basename "$rel")" "$(m "$OVERLAY/$rel")" "${_ri:-none}"
		done ;;
	*) echo "FRAMEWORK-GUARD FAIL unknown mode $mode"; exit 1 ;;
	esac
done <<EOT
$(cat "$LIST")
EOT
exit "$rc"
