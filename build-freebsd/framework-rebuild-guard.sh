#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/framework-rebuild-guard.sh
# PURPOSE: an installed image follows its sources: rebuild it when their content changed, and prove it.
# INTENT: one row of the stage list = one build command, all the images it installs, all the sources it reads.
#         Staleness is content only: a branch switch touches files without changing them.
#         An image is a path under the overlay, build:<path> under $BUILD, or src:<path> under the tree. A source
#         is a path under the tree, build:<path> under $BUILD, submodule:<name> or tool:<name>. A row of
#         resources:<framework> alone stands for every resource that framework lists.
# DEPENDENCIES: framework-stage-list.txt, submodule-sync.py --key, framework-resources.py --list (rows of resources),
#               md5, stat, freebsd-version.
# PUBLIC_API: framework-rebuild-guard.sh [--rebuild [image]|--check|--key|--nm <binary> <expected-kct>]
#             framework-rebuild-guard.sh --inputs <image> | --record <image> <inputs>
#   --rebuild  run the command of every stale row once and record md5 + sources of each image; with <image>, only
#              the row that lists it
#   --check    fail with the image name when an installed image is not the recorded build of these sources
#   --key      installed==recorded md5 of every image, for a PROVENANCE line
#   --inputs   fingerprint of the sources of the row that lists <image>, for a build that records itself
#   --record   record the md5 of <image> as built from the sources with fingerprint <inputs>
#   Env: DARLING_SRC_DIR, OVERLAY, BUILD (as in build-gui.sh); FRAMEWORK_LIST, FRAMEWORK_MD5, FRAMEWORK_LOG,
#        FRAMEWORK_BUILD_MD5 (record of the build: images; default FRAMEWORK_MD5), FRAMEWORK_TOOL_PATH (where
#        tool:<name> is looked up).
# END_AI_HEADER

mode="${1:---check}"
ONLY=; [ "$mode" != --rebuild ] || ONLY="${2:-}"
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd -P)}"
OVERLAY="${OVERLAY:-}"
BUILD="${BUILD:-}"
LIST="${FRAMEWORK_LIST:-$SRC/build-freebsd/framework-stage-list.txt}"
MD5F="${FRAMEWORK_MD5:-$BUILD/framework-build-md5.txt}"
LOG="${FRAMEWORK_LOG:-$BUILD/framework-rebuild.log}"
[ -f "$LIST" ] || { echo "FRAMEWORK-GUARD FAIL no stage list $LIST"; exit 1; }
# --inputs reads only the tree, --record of a build: image needs no overlay
case "$mode:${2:-}" in
--inputs:*) ;;
--record:build:*) [ -n "$BUILD" ] || { echo "FRAMEWORK-GUARD FAIL BUILD unset"; exit 1; } ;;
*) [ -n "$OVERLAY" ] && [ -n "$BUILD" ] || { echo "FRAMEWORK-GUARD FAIL OVERLAY/BUILD unset"; exit 1; } ;;
esac

m() { md5 -q "$1" 2>/dev/null || echo none; }
trim() { sed 's/^[[:space:]]*//;s/[[:space:]]*$//'; }
log() { printf '%s %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" "$*" >>"$LOG"; }

# START_IMAGE_PATH
# Contract: an image of the list is a path under the overlay; build:<path> is under $BUILD, for a host binary
# that is run from there, and src:<path> under $SRC, for a host tool the build takes from the tree. Both are
# recorded apart from the overlay: they do not travel with it, and a build script can record without one.
MD5B="${FRAMEWORK_BUILD_MD5:-$MD5F}"
image_path() {
	case "$1" in
	build:*) printf '%s' "$BUILD/${1#build:}" ;;
	src:*) printf '%s' "$SRC/${1#src:}" ;;
	*) printf '%s' "$OVERLAY/$1" ;;
	esac
}
record_file() { case "$1" in build:*|src:*) printf '%s' "$MD5B" ;; *) printf '%s' "$MD5F" ;; esac; }
# END_IMAGE_PATH

# START_BUILD_RECORD
# Contract: the record file holds "image md5 source-hash" for the last successful build of each image.
recorded() { awk -v k="$1" -v n="$2" '$1 == k { print $n; exit }' "$(record_file "$1")" 2>/dev/null; }
record() {
	_rf=$(record_file "$1")
	_tmp=$(mktemp "${_rf}.XXXXXX") || return 1
	awk -v k="$1" '$1 != k' "$_rf" >"$_tmp" 2>/dev/null
	printf '%s %s %s\n' "$1" "$2" "$3" >>"$_tmp"
	# mktemp makes it private, and the run that checks may be another user than the one that built
	chmod 644 "$_tmp" && mv -f "$_tmp" "$_rf"
}
# END_BUILD_RECORD

# START_SUBMODULE_KEYS
# Contract: one run of submodule-sync.py identifies every submodule the list names, KEYS holds "name key"
# lines. Starting it per source cost more than all the hashing. A name without a key is an error below.
KEYS=
load_keys() {
	_names=$(awk -F'|' -v only="$ONLY" '/^[[:space:]]*#/ || NF < 3 { next }
		only != "" && !index(" " $1 " ", " " only " ") && $1 !~ /^resources:/ { next }
		{ n = split($2, s, " ")
		  for (i = 1; i <= n; i++) if (sub(/^submodule:/, "", s[i]) && !seen[s[i]]++) print s[i] }' "$LIST")
	[ -n "$_names" ] || return 0
	_out=$(DARLING_SRC_DIR="$SRC" python3 "$SRC/build-freebsd/submodule-sync.py" --key $_names) ||
		printf '%s\n' "$_out" | grep '^SUBMODULE-SYNC' >&2
	KEYS=$(printf '%s\n' "$_out" |
		awk -v names="$(echo $_names)" 'BEGIN { split(names, n, " ") } (NR in n) { print n[NR], $0 }')
}
# END_SUBMODULE_KEYS

# START_TOOL_ID
# Contract: tool:<name> is the program a build script finds under that name: its version, its file and the release
# of the system it runs on. TOOL_PATH is the PATH that those scripts set for themselves.
TOOL_PATH="${FRAMEWORK_TOOL_PATH:-/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin}"
tool_id() {
	_tp=$(PATH=$TOOL_PATH; command -v "$1") || return 1
	_tv=$("$_tp" --version 2>/dev/null) || return 1
	printf '%s\n%s\n%s\n' "$_tv" "$(stat -L -f '%z %m' "$_tp")" "$(freebsd-version -u)" | md5 -q
}
# END_TOOL_ID

# START_SOURCE_HASH
# Contract: a source is a file or a directory (trailing /) of the tree, build:<the same> under $BUILD,
# submodule:<name> (its recorded commit + patches/series) or tool:<name>. A directory is its files and where its
# symlinks point; one that cannot be read in full is an error. A source that is not there is an error: a hash of
# nothing never changes and would keep the image forever.
path_id() {
	case "$1" in
	# LC_ALL=C: the order of the files is part of the hash, and the gate and a run do not share a locale
	*/) [ -d "$1" ] && (set -o pipefail; cd "$1" && { find . -type f -print0 | LC_ALL=C sort -z |
		xargs -0 md5 -r && find . -type l -print0 | LC_ALL=C sort -z | xargs -0 stat -f '%N %Y'; } | md5 -q) ;;
	*) md5 -q "$1" 2>/dev/null ;;
	esac
}
source_id() {
	case "$1" in
	submodule:*) printf '%s\n' "$KEYS" | awk -v s="${1#submodule:}" \
		'$1 == s && length($2) == 64 && $2 !~ /[^0-9a-f]/ { print $2; ok = 1 } END { exit !ok }' ;;
	tool:*) tool_id "${1#tool:}" ;;
	build:*) [ -n "$BUILD" ] && path_id "$BUILD/${1#build:}" ;;
	*) path_id "$SRC/$1" ;;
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

if [ "$mode" = "--record" ]; then
	_p=$(image_path "$2"); _md=$(m "$_p")
	[ "$_md" != none ] || { echo "STAGECHK FAIL framework=$(basename "$2") nothing to record at $_p"; exit 1; }
	record "$2" "$_md" "$3" || { echo "STAGECHK FAIL framework=$(basename "$2") record=FAIL"; exit 1; }
	exit 0
fi

# START_SOURCE_PARTS
# Contract: $BUILD/source-parts/<source hash> keeps what a recorded hash was made of, a "name identity" line for each
# source and, for a submodule, for its commit and each patch of its series: a stale image then names what changed.
# It decides nothing: a tree without the file only loses the names.
source_parts() {
	_sm=
	for s in $1; do
		case "$s" in
		submodule:*) _sm="$_sm ${s#submodule:}" ;;
		*) _id=$(source_id "$s") || return 1; printf '%s %s\n' "$s" "$_id" ;;
		esac
	done
	[ -z "$_sm" ] || DARLING_SRC_DIR="$SRC" python3 "$SRC/build-freebsd/submodule-sync.py" --parts $_sm </dev/null
}
save_parts() {
	[ -n "$BUILD" ] && mkdir -p "$BUILD/source-parts" 2>/dev/null || return 0
	_pf="$BUILD/source-parts/$2"
	[ ! -f "$_pf" ] && [ -w "$BUILD/source-parts" ] || return 0
	source_parts "$1" >"$_pf.$$" 2>/dev/null && chmod 644 "$_pf.$$" && mv -f "$_pf.$$" "$_pf" || rm -f "$_pf.$$"
}
# one line for a row ($1 images, $2 sources, $3 their hash now) with an image built from other sources
report_changed() {
	for rel in $1; do
		[ "$(image_state "$rel" "$3")" = source-changed ] || continue
		_was="$BUILD/source-parts/$(recorded "$rel" 3)"
		[ -f "$_was" ] && _now=$(source_parts "$2") || return 0
		_names=$(printf '%s\n' "$_now" | awk 'NR == FNR { was[$1] = $2; next }
			{ if (was[$1] != $2) print $1; delete was[$1] }
			END { for (name in was) print name }' "$_was" - | paste -s -d , -)
		echo "FRAMEWORK-CHK changed framework=$(label "$rel") sources=${_names:-order-of-patches}"
		return 0
	done
}
# END_SOURCE_PARTS

# START_IMAGE_STATE
# Contract: why the installed image is not the recorded build of sources $2, or nothing when it is.
image_state() {
	_ib=$(m "$(image_path "$1")"); _rs=$(recorded "$1" 3)
	if [ "$_ib" = none ]; then echo missing
	elif [ -z "$_rs" ]; then echo no-record
	elif [ "$_rs" != "$2" ]; then echo source-changed
	elif [ "$_ib" != "$(recorded "$1" 2)" ]; then echo md5-drift
	fi
}
# END_IMAGE_STATE

# START_RESOURCE_ROW
# Contract: the images of a resources:<framework> row are the files that framework's CMakeLists.txt lists, each
# recorded by itself. They are named by their path below Frameworks/ (two frameworks have an Info.plist), and the
# ones which are as they should be are counted, not listed. A list that cannot be read is an error, never an empty row.
res=
resource_images() {
	_list=$(python3 "$SRC/build-freebsd/framework-resources.py" --src "$SRC" --list "$1") && [ -n "$_list" ] ||
		{ printf '%s\n' "$_list" >&2; return 1; }
	printf '%s' "$_list" | tr '\n' ' '
}
label() { if [ -n "$res" ]; then printf '%s' "${1#System/Library/Frameworks/}"; else basename "$1"; fi; }
# END_RESOURCE_ROW

# START_REBUILD_ROW
# Contract: run $cmd once when any image of the row is stale, then record every image it installed.
rebuild_row() {
	save_parts "$srcs" "$sh"
	report_changed "$images" "$srcs" "$sh"
	why=""
	for rel in $images; do
		_w=$(image_state "$rel" "$sh"); [ -z "$_w" ] || why="$why${why:+,}$(label "$rel"):$_w"
	done
	if [ -z "$why" ]; then
		if [ -n "$res" ]; then set -- $images; echo "FRAMEWORK-REBUILD keep resources=$res files=$#"; return 0; fi
		for rel in $images; do echo "FRAMEWORK-REBUILD keep fw=$(basename "$rel") installed=$(m "$(image_path "$rel")")"; done
		return 0
	fi
	[ -n "$cmd" ] || { echo "STAGECHK FAIL framework-rebuild=FAIL reason=$why: the row has no command"; return 1; }
	echo "FRAMEWORK-REBUILD stale $why"
	log "REBUILD reason=$why src_hash=$sh command: $cmd"
	if ! (cd "$SRC" && env SRC="$SRC" OVERLAY="$OVERLAY" BUILD="$BUILD" sh -c "$cmd") >>"$LOG" 2>&1 </dev/null; then
		log "REBUILD FAIL reason=$why"
		tail -n 40 "$LOG"; echo "STAGECHK FAIL framework-rebuild=FAIL reason=$why log=$LOG"; return 1
	fi
	for rel in $images; do
		_nb=$(m "$(image_path "$rel")")
		[ "$_nb" != none ] || { echo "STAGECHK FAIL framework=$(label "$rel") the command did not install it"; return 1; }
		record "$rel" "$_nb" "$sh" || { echo "STAGECHK FAIL framework=$(label "$rel") record=FAIL"; return 1; }
		log "REBUILD OK fw=$(label "$rel") md5_after=$_nb src_hash=$sh"
		[ -n "$res" ] || echo "FRAMEWORK-REBUILD rebuilt fw=$(basename "$rel") md5_after=$_nb"
	done
	if [ -n "$res" ]; then set -- $images; echo "FRAMEWORK-REBUILD rebuilt resources=$res files=$#"; fi
}
# END_REBUILD_ROW

load_keys
rc=0
listed=
while IFS='|' read -r images srcs cmd; do
	images=$(printf '%s' "$images" | trim)
	case "$images" in ''|'#'*) continue;; esac
	res=
	case "$images" in resources:*)
		res=${images#resources:}
		images=$(resource_images "$res") || { echo "STAGECHK FAIL framework=$res resources=no-list"; rc=1; continue; } ;;
	esac
	if [ "$mode" = --inputs ]; then case " $images " in *" ${2:-} "*) ;; *) continue ;; esac; fi
	if [ -n "$ONLY" ]; then case " $images " in *" $ONLY "*) listed=1 ;; *) continue ;; esac; fi
	srcs=$(printf '%s' "$srcs" | trim); cmd=$(printf '%s' "$cmd" | trim)
	if ! sh=$(src_hash "$srcs"); then
		echo "STAGECHK FAIL framework=$(basename "${images%% *}") no such source: $sh"; rc=1; continue
	fi
	case "$mode" in
	--inputs) save_parts "$srcs" "$sh"; printf '%s\n' "$sh"; exit 0 ;;
	--rebuild) rebuild_row || rc=1 ;;
	--check)
		_good=0
		for rel in $images; do
			why=$(image_state "$rel" "$sh")
			if [ -n "$why" ]; then
				echo "STAGECHK FAIL framework=$(label "$rel") installed=$(m "$(image_path "$rel")") reason=$why"; rc=1
			elif [ -n "$res" ]; then
				_good=$((_good + 1))
			else
				echo "FRAMEWORK-CHK ok framework=$(basename "$rel") installed=$(m "$(image_path "$rel")")"
			fi
		done
		[ -z "$res" ] || echo "FRAMEWORK-CHK resources=$res ok=$_good"
		report_changed "$images" "$srcs" "$sh" ;;
	--key)
		_good=0 _all=0
		for rel in $images; do
			_ri=$(recorded "$rel" 2)
			if [ -z "$res" ]; then printf 'fw=%s:%s==%s ' "$(basename "$rel")" "$(m "$(image_path "$rel")")" "${_ri:-none}"; continue; fi
			_all=$((_all + 1)); [ "$(m "$(image_path "$rel")")" != "${_ri:-none}" ] || _good=$((_good + 1))
		done
		[ -z "$res" ] || printf 'resources=%s:%s/%s ' "$res" "$_good" "$_all" ;;
	*) echo "FRAMEWORK-GUARD FAIL unknown mode $mode"; exit 1 ;;
	esac
done <<EOT
$(cat "$LIST")
EOT
if [ "$mode" = --inputs ] && [ "$rc" = 0 ]; then echo "FRAMEWORK-GUARD FAIL no row lists ${2:-}"; rc=1; fi
if [ -n "$ONLY" ] && [ -z "$listed" ]; then echo "FRAMEWORK-GUARD FAIL no row lists $ONLY"; rc=1; fi
exit "$rc"
