#!/bin/sh
# gate-memory.sh - remembers one green run of the gate, so that the same tree with the same files is not gated twice.
#
#   gate-memory.sh check      prints one line; 0: the gate may be skipped, 1: it has to run
#   gate-memory.sh green LOG  records the run whose output is LOG, if it ended green and nothing moved under it
#   gate-memory.sh red        forgets the record
#
# The record holds one "name value" line for everything the gate reads and ends with "end <time>". A wrong hit costs
# the trust in the gate, a miss costs only time: what cannot be read, is cut short or is unknown is a miss. The key is
# taken from the files and the variables that are there; no list of images or of variable names is kept here.
set -u
: "${DARLING_SRC_DIR:?}" "${DARLING_BUILD_DIR:?}" "${DARLING_OVERLAY:?}" "${DARLING_INSTALLED_LIBEXEC:?}"
REC=$DARLING_BUILD_DIR/gate-green
MAX_AGE=21600

miss() { echo "GATE-MEMORY miss $*"; exit 1; }

# one md5 over the names, the contents and the link targets of a tree; an empty tree or an unreadable file is an error
tree_md5() (
	cd "$1" 2>/dev/null || exit 1
	f=$(find . -type f | sort | tr '\n' '\0' | xargs -0 md5 -r 2>/dev/null) && [ -n "$f" ] || exit 1
	l=$(find . -type l | sort | tr '\n' '\0' | xargs -0 stat -f '%N %Y') || exit 1
	printf '%s\n%s\n' "$f" "$l" | md5 -q
)

# prints the key, or the reason why there is none
key() {
	_t=$(git -C "$DARLING_SRC_DIR" rev-parse --verify -q 'HEAD^{tree}' 2>/dev/null) || { echo "tree unreadable"; return 1; }
	_d=$(git -C "$DARLING_SRC_DIR" status --porcelain --ignore-submodules=all 2>/dev/null) || { echo "tree unreadable"; return 1; }
	[ -z "$_d" ] || { echo "tree dirty"; return 1; }
	_o=$(tree_md5 "$DARLING_OVERLAY") || { echo "overlay unreadable"; return 1; }
	_i=$(tree_md5 "$DARLING_INSTALLED_LIBEXEC") || { echo "installed unreadable"; return 1; }
	_m=$(md5 -q "$DARLING_BUILD_DIR/dserver/mldr-real/mldr" 2>/dev/null) || { echo "mldr unreadable"; return 1; }
	_l=$(md5 -q "$DARLING_BUILD_DIR/launch-dynamic" 2>/dev/null) || { echo "launcher unreadable"; return 1; }
	_b=$(sysctl -n kern.boottime) && _r=$(sysctl -n kern.osreldate) || { echo "kernel unreadable"; return 1; }
	printf 'tree %s\noverlay %s\ninstalled %s\nmldr %s\nlauncher %s\nboot %s\nosreldate %s\n' "$_t" "$_o" "$_i" "$_m" "$_l" "$_b" "$_r"
	env | grep -E '^(STAGE_GATE_|SOLO_|KEEPONE_|DARLING_)' | sort | sed 's/^\([^=]*\)=/\1 /'
}

# the images of the guest's root are the ones of the overlay; another run may have left its own there
staged() {
	_root=${STAGED_OVERLAY:-/tmp/darling-local-overlay}; _list=$DARLING_BUILD_DIR/stub-data/images.txt
	[ -s "$_list" ] || { echo "staged no-list"; return 1; }
	while read -r _p; do
		cmp -s "$_p" "$_root/${_p#"$DARLING_OVERLAY"/}" || { echo "staged ${_p#"$DARLING_OVERLAY"/}"; return 1; }
	done < "$_list"
}

case "${1:-}" in
check)
	_k=$(key) || { rm -f "$REC.before"; miss "$_k"; }
	printf '%s\n' "$_k" > "$REC.before" # what the gate is about to look at; green compares it with what is there after it
	[ "${GATE_FRESH:-0}" = 1 ] && miss fresh-asked
	[ -f "$REC" ] && [ -f "$REC.log" ] || miss no-record
	_at=$(sed -n '$s/^end \([0-9][0-9]*\)$/\1/p' "$REC"); [ -n "$_at" ] || miss record-cut
	_age=$(($(date +%s) - _at)); [ "$_age" -ge 0 ] && [ "$_age" -lt "$MAX_AGE" ] || miss "age $_age"
	if [ "$_k" != "$(sed '$d' "$REC")" ]; then
		_f=$(printf '%s\n' "$_k" | grep -vxF -f "$REC" | head -1)
		[ -n "$_f" ] || _f=$(sed '$d' "$REC" | grep -vxF -f "$REC.before" | head -1)
		miss "${_f%% *}"
	fi
	_s=$(staged) || miss "$_s"
	echo "GATE-MEMORY hit green=$(date -u -r "$_at" +%Y-%m-%dT%H:%M:%SZ) age=$_age log=$REC.log"
	;;
green)
	rm -f "$REC"
	[ "$(sed -n 's/^GATE-ENDED rc=//p' "${2:?LOG}" | tail -1)" = 0 ] || { echo "GATE-MEMORY not recorded: the gate did not end green"; exit 1; }
	_k=$(key) || { echo "GATE-MEMORY not recorded: $_k"; exit 1; }
	[ "$_k" = "$(cat "$REC.before" 2>/dev/null)" ] || { echo "GATE-MEMORY not recorded: the key moved while the gate ran"; exit 1; }
	cp "$2" "$REC.log" && printf '%s\nend %s\n' "$_k" "$(date +%s)" > "$REC.new" && mv "$REC.new" "$REC" || exit 1
	echo "GATE-MEMORY recorded"
	;;
red) rm -f "$REC" ;;
*) echo "usage: gate-memory.sh check | green LOG | red" >&2; exit 2 ;;
esac
