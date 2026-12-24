#!/bin/sh
# tree-owner-test.sh - tree-owner.sh on throwaway trees. No root and no sudo: stand-in id, ls, find, chown and
# sudo play them. A file named *.rootfile* is root's, a directory listed in ROOT_TREES is owned by root.
# Prints one line: TREE-OWNER-TEST pass|fail [checks]; exit 0 on pass.
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/tree-owner-test.XXXXXX") || { echo "TREE-OWNER-TEST fail mktemp"; exit 1; }
trap 'rm -rf "$T"' EXIT
tfail=""; ck() { [ "$2" = 0 ] || tfail="$tfail $1"; } # name, status of the condition

REAL_FIND=$(command -v find); REAL_ID=$(command -v id)
export REAL_FIND REAL_ID
mkdir "$T/bin"
tool() { cat >"$T/bin/$1"; chmod 755 "$T/bin/$1"; }
tool id <<'EOF'
#!/bin/sh
[ "$1" = -u ] && { echo "${FAKE_UID:-1001}"; exit 0; }
exec "$REAL_ID" "$@"
EOF
tool ls <<'EOF'
#!/bin/sh
# only "ls -ldnL PATH" is asked for; what chown was called on is the user's from then on
o=1001
case " ${ROOT_TREES:-} " in *" $2 "*) o=0 ;; esac
[ -f "${LOG:-}" ] && grep -qxF "chown 1001:1001 $2" "$LOG" && o=1001
echo "drwxr-xr-x 2 $o 1001 0 $2"
EOF
tool find <<'EOF'
#!/bin/sh
# "-user 0" becomes the names that stand for root's entries
n=$#; i=0
while [ "$i" -lt "$n" ]; do
	a=$1; shift; i=$((i+1))
	if [ "$a" = -user ]; then
		shift; i=$((i+1))
		set -- "$@" '(' -name '*.rootfile*' -o -name .install-canon.lock ')'
	else
		set -- "$@" "$a"
	fi
done
exec "$REAL_FIND" "$@"
EOF
tool chown <<'EOF'
#!/bin/sh
shift; own=$1; shift
for f in "$@"; do
	echo "chown $own $f" >>"$LOG"
	case "$f" in *.rootfile) mv "$f" "${f%.rootfile}.handed" ;; esac
done
EOF
tool sudo <<'EOF'
#!/bin/sh
echo "sudo $*" >>"$LOG"
[ -z "${SUDO_FAIL:-}" ] || exit 1
case "$1" in
-n) shift; exec "$@" ;;
-E) uid=${4#\#}; shift 4; FAKE_UID=$uid exec "$@" ;; # -E -H -u #uid command
*) exec "$@" ;;
esac
EOF

cat >"$T/entry.sh" <<'EOF'
set -eu
(set -o pipefail) 2>/dev/null && set -o pipefail
. "$HELPER"
use_tree_owner "$0" "$@"
trap 'check_tree_owner || exit 1' EXIT
echo "BODY uid=$(id -u) arg=${1:-}"
[ -z "${LEAVE:-}" ] || : >"$LEAVE"
exit "${BODY_RC:-0}"
EOF

# fresh trees and log
reset() {
	rm -rf "$T/s"
	mkdir -p "$T/s/src" "$T/s/build/cores" "$T/s/overlay" "$T/s/installed"
	LOG=$T/s/log; : >"$LOG"; export LOG
}
# run [VAR=value ...] - the entry point over the trees; sets OUT and RC
run() {
	OUT=$(env PATH="$T/bin:$PATH" HELPER="$HERE/tree-owner.sh" DARLING_SRC_DIR="$T/s/src" \
		DARLING_BUILD_DIR="$T/s/build" DARLING_OVERLAY="$T/s/overlay" \
		DARLING_INSTALLED_LIBEXEC="$T/s/installed" "$@" sh "$T/entry.sh" one 2>&1); RC=$?
}
has() { printf '%s\n' "$OUT" | grep -qF -- "$1"; }
logged() { grep -qF -- "$1" "$LOG"; }

reset; run
[ "$RC" = 0 ] && has "BODY uid=1001 arg=one" && [ ! -s "$LOG" ]; ck clean-tree-needs-no-sudo $?

# what a root run left goes back to the owner; the legal entries stay as they are
reset
: >"$T/s/build/a.rootfile"; : >"$T/s/overlay/b.rootfile"
: >"$T/s/build/cores/x.rootfile.core"; : >"$T/s/build/.install-canon.lock"
run
[ "$RC" = 0 ] && logged "chown 1001:1001 $T/s/build/a.rootfile" && logged "chown 1001:1001 $T/s/overlay/b.rootfile"
ck hands-back $?
logged "sudo -n find"; ck hands-back-through-sudo $?
! grep '^chown ' "$LOG" | grep -qE 'cores|install-canon'; ck leaves-the-legal-entries $?

# a second name of a file may be outside the tree: a chown as root would reach it, so it stays and is named
reset; : >"$T/s/outside"; ln "$T/s/outside" "$T/s/build/c.rootfile"
run
[ "$RC" = 1 ] && ! logged "chown " && has "OWNERCHK   $T/s/build/c.rootfile"; ck second-name-stays $?

# started as root: hand back without sudo, then go on as the owner with the same arguments
reset; : >"$T/s/build/a.rootfile"
run FAKE_UID=0
[ "$RC" = 0 ] && has "BODY uid=1001 arg=one" && [ "$(printf '%s\n' "$OUT" | grep -c '^BODY')" = 1 ]
ck root-goes-on-as-owner $?
logged "sudo -E -H -u #1001 sh $T/entry.sh one" && ! logged "sudo -n"; ck root-drop-command $?
logged "chown 1001:1001 $T/s/build/a.rootfile"; ck root-hands-back $?

# a step that left root's file makes a successful run red and is named
reset; run LEAVE="$T/s/build/new.rootfile"
[ "$RC" = 1 ] && has "OWNERCHK FAIL 1 entries of $T/s/build" && has "OWNERCHK   $T/s/build/new.rootfile"
ck guard-red $?
reset; run BODY_RC=3
[ "$RC" = 3 ]; ck guard-keeps-status $?

# a tree that root owns is neither handed back nor judged
reset; : >"$T/s/installed/mldr.rootfile"
run ROOT_TREES="$T/s/installed"
[ "$RC" = 0 ] && [ ! -s "$LOG" ] && [ -f "$T/s/installed/mldr.rootfile" ]; ck root-tree-left-alone $?

reset; : >"$T/s/build/a.rootfile"
run SUDO_FAIL=1
[ "$RC" != 0 ] && has "cannot be handed to 1001:1001" && ! has "BODY"; ck refuses-when-it-cannot $?

reset; : >"$T/s/build/a.rootfile"
run DARLING_BUILD_DIR=
[ "$RC" = 0 ] && has "BODY" && [ ! -s "$LOG" ]; ck no-build-dir-hands-nothing $?

# a step inside sudo leaves its directory and its file to the owner of the tree
wrap() { # ROOT_TREES uid
	OUT=$(env PATH="$T/bin:$PATH" FAKE_UID="$2" ROOT_TREES="$1" CORE_DIR="$T/s/build/cores" CORE_LIMIT_KB=0 \
		sh "$HERE/core-wrap.sh" run true 2>&1); RC=$?
}
exact() { grep -qxF -- "$1" "$LOG"; }
reset; wrap "$T/s/build/cores $T/s/build/cores/.run-start" 0
[ "$RC" = 0 ] && [ -s "$T/s/build/cores/.run-start" ] && exact "chown 1001:1001 $T/s/build/cores" &&
	exact "chown 1001:1001 $T/s/build/cores/.run-start"
ck core-wrap-inside-sudo $?
reset; wrap "$T/s/build $T/s/build/cores $T/s/build/cores/.run-start" 0
[ "$RC" = 0 ] && [ ! -s "$LOG" ]; ck core-wrap-in-a-root-tree $?
reset; wrap "" 0
[ "$RC" = 0 ] && [ ! -s "$LOG" ]; ck core-wrap-leaves-a-users-entries $?
reset; wrap "$T/s/build/cores/.run-start" 1001
[ "$RC" = 0 ] && [ ! -s "$LOG" ]; ck core-wrap-as-user $?

# --- wiring: the entry points use the helper first, and no script starts a build step as another user
for f in build-all.sh build-mldr-only.sh build-darlingserver.sh build-dtape.sh; do
	_u=$(grep -n -m1 '^use_tree_owner "\$0" "\$@"$' "$HERE/$f" | cut -d: -f1)
	_s=$(grep -n -m1 -E '^(python3 .*submodule-sync\.py|sh .*build-dtape\.sh|DRPC=)' "$HERE/$f" | cut -d: -f1)
	[ -n "$_u" ] && [ -n "$_s" ] && [ "$_u" -lt "$_s" ] && grep -qF '/tree-owner.sh"' "$HERE/$f"
	ck "wired:$f" $?
done
grep -q "^trap '.*check_tree_owner .*' EXIT\$" "$HERE/build-all.sh"; ck wired-guard $?
[ "$(grep -c '^[[:space:]]*trap .* EXIT' "$HERE/build-all.sh")" = 1 ]; ck guard-trap-not-replaced $?
bad=$(grep -n -E '^[[:space:]]*(sudo|su)[[:space:]].*build-[a-z0-9_-]+\.sh' "$HERE"/*.sh); [ -z "$bad" ]; ck no-build-under-sudo $?

for f in $(grep -lE '^[[:space:]]*exec sudo .*sh "\$0"' "$HERE"/*.sh); do
	grep -q '/tree-owner\.sh"$' "$f" && grep -q '^: >>"\$OUT"; own_as_parent "\$OUT"$' "$f"
	ck "runs-as-root:${f##*/}" $?
done

[ -z "$tfail" ] && { echo "TREE-OWNER-TEST pass"; exit 0; }
echo "TREE-OWNER-TEST fail$tfail"; printf '%s\n' "$bad" "$OUT" | tail -n 5; exit 1
