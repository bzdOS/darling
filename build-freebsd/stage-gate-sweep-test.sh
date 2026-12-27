#!/bin/sh
# stage-gate-sweep-test.sh - the gate's own TMPDIR artifacts swept mid-run: one defined "skipped" line per lost
# artifact, never a raw "cannot open" from a redirection and never a verdict invented from an absent baseline.
#   Prints one line:  STAGE-GATE-SWEEP-TEST pass|fail [failed checks]      exit 0 on pass.
# Reproduction (22.11): one working run lost stage-gate-pre.*, stage-gate-list.* and stage-gate-base.* from the
# role temp dir; the log then carried "stage-gate.sh: cannot open <...>/stage-gate-pre.*" and
# "comm: <...>/stage-gate-base.*: No such file or directory", and an absent baseline was read as "no old pids".
# Covers: orphan_check with the baseline gone (defined line, rc 0, no raw error), stage_check with list+hash gone
# (defined line, rc 0, no raw error), a live baseline still reporting a real orphan and a real mutation (the
# guard masks nothing), a foreign darlingserver from another tree (including a zombie, a root-prefix collision
# and shared scratch space) being green while our own tree or guest-root orphan stays red, the shm descriptor check
# selecting its server by the probe's own prefix, and sh -n of the gate.
HERE=$(cd "$(dirname "$0")" && pwd); GATE="$HERE/stage-gate.sh"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
BD="${DARLING_BUILD_DIR:-/opt/darling/build}"
mkdir -p "$BD/scratch" || { echo "STAGE-GATE-SWEEP-TEST fail no-scratch"; exit 1; }
T=$(mktemp -d "$BD/scratch/gsweep-test.XXXXXX") || { echo "STAGE-GATE-SWEEP-TEST fail mktemp"; exit 1; }
trap 'rm -rf "$T"' EXIT
bad=""; ck() { # name rc-of-the-condition(0 = ok)
	[ "$2" = 0 ] || bad="$bad $1"
}

# --- helpers from the gate (same extraction as stage-once-test.sh)
sed -n '/^# BEGIN stage-once helpers/,/^# END stage-once helpers/p' "$GATE" >"$T/helpers.sh"
[ -s "$T/helpers.sh" ]; ck helpers-extract $?
STAGE_FAILED=0; stage_fail() { STAGE_FAILED=1; }
. "$T/helpers.sh"

# --- baseline snapshot gone: defined line, rc 0, and the raw shell error nowhere (stdout or stderr)
out=$(orphan_check FSOPS "$T/stage-gate-pre.swept" 2>&1); rc=$?
[ "$rc" = 0 ]; ck orphan-lost-rc $?
case "$out" in "PROBE-ORPHAN skipped FSOPS (baseline snapshot lost mid-run"*) true;; *) false;; esac; ck orphan-lost-line $?
case "$out" in *"cannot open"*|*"No such file"*) false;; *) true;; esac; ck orphan-lost-no-raw $?
[ "$STAGE_FAILED" = 0 ]; ck orphan-lost-not-red $?

# --- a live baseline still reports a real orphan (the guard does not mask it)
PSF="$T/ps.txt"; STAGE_GATE_PS_CMD="cat '$PSF'"; STAGE_GATE_ORPHAN_WAIT=0
export STAGE_GATE_PS_CMD STAGE_GATE_ORPHAN_WAIT
echo "$$ 1 Tue Nov 18 10:00:00 2026 sh sh the-gate" >"$PSF"
echo "100 1 Tue Nov 18 10:00:00 2026 launch-dynamic /x/launch-dynamic" >>"$PSF"
orphan_begin; ck orphan-begin $?
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 0 ] && [ -z "$out" ]; ck orphan-live-baseline $?
echo "200 100 Tue Nov 18 10:01:00 2026 mldr /x/mldr-real/mldr /tmp/y/probe-macho" >>"$PSF"
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 1 ] && case "$out" in *"PROBE-ORPHAN FAIL FSOPS pids=200 "*"PROBE-ORPHAN-PS 200 100 "*) true;; *) false;; esac; ck orphan-reported $?
rm -f "$_OPRE"		# the sweep takes the snapshot between two comparisons
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 0 ]; ck orphan-swept-midrun-rc $?
case "$out" in *"cannot open"*|*"No such file"*) false;; *) true;; esac; ck orphan-swept-midrun-no-raw $?

# --- a foreign darlingserver from another tree is green; our own tree or guest-root orphan stays red
# Roots live outside $DARLING_BUILD_DIR, which is exported here as in the head's normal run.
FT=$(mktemp -d "/tmp/gsweep-foreign.XXXXXX") || { echo "STAGE-GATE-SWEEP-TEST fail mktemp-foreign"; exit 1; }
trap 'rm -rf "$T" "$FT"' EXIT
OROOT="$FT/own-guest"; FROOT="$FT/foreign-run"; mkdir -p "$OROOT" "$FROOT"
STAGE_GATE_OWN_ROOTS="$OROOT"; DARLING_BUILD_DIR="$BD"; export STAGE_GATE_OWN_ROOTS DARLING_BUILD_DIR
echo "$$ 1 Tue Nov 18 10:00:00 2026 sh sh the-gate" >"$PSF"
echo "100 $$ Tue Nov 18 10:00:01 2026 sh sh run-fsops-probe" >>"$PSF"
echo "800 1 Tue Nov 18 10:01:59 2026 sh sh foreign-accept-runner" >>"$PSF"
orphan_begin; ck foreign-tree-baseline $?
echo "900 800 Tue Nov 18 10:02:00 2026 darlingserver $FROOT/darlingserver $FROOT/lifetime" >>"$PSF"
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 0 ] && [ -z "$out" ]; ck foreign-server-green $?
echo "901 800 Tue Nov 18 10:02:00 2026 darlingserver <defunct>" >>"$PSF"
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 0 ] && [ -z "$out" ]; ck foreign-zombie-green $?
echo "902 800 Tue Nov 18 10:02:00 2026 darlingserver ${OROOT}-foreign/darlingserver" >>"$PSF"
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 0 ] && [ -z "$out" ]; ck foreign-prefix-green $?
echo "903 800 Tue Nov 18 10:02:00 2026 darlingserver $BD/scratch/foreign-run/darlingserver $BD/scratch/foreign-run/lifetime" >>"$PSF"
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 0 ] && [ -z "$out" ]; ck foreign-scratch-green $?
echo "72263 1 Fri Dec 25 21:29:58 2026 sh sh foreign-selftest-runner" >>"$PSF"
echo "72284 72263 Fri Dec 25 21:29:59 2026 darlingserver <defunct>" >>"$PSF"
echo "73238 73225 Fri Dec 25 21:30:00 2026 darlingserver $FROOT/selftest-xwnhxh7x/guest-contracts-test.IORdZQ/darlingserver $FROOT/selftest-xwnhxh7x/guest-contracts-test.IORdZQ/lifetime" >>"$PSF"
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 0 ] && [ -z "$out" ]; ck incident-foreign-green $?
echo "200 100 Tue Nov 18 10:02:01 2026 darlingserver <defunct>" >>"$PSF"
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 1 ] && case "$out" in *"PROBE-ORPHAN FAIL FSOPS pids=200 "*"PROBE-ORPHAN-PS 200 100 "*) true;; *) false;; esac; ck own-tree-zombie-red $?
echo "300 1 Tue Nov 18 10:02:02 2026 darlingserver $OROOT/darlingserver $OROOT/lifetime" >>"$PSF"
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 1 ] && case "$out" in *"PROBE-ORPHAN FAIL FSOPS pids=200 300 "*"PROBE-ORPHAN-PS 300 1 "*) true;; *) false;; esac; ck init-orphan-own-root-red $?

# --- an orphan reparented to init with no path in its args is our own leftover: red by default, not a foreign server
IPS="$T/ps-init.txt"; STAGE_GATE_PS_CMD="cat '$IPS'"; STAGE_GATE_ORPHAN_WAIT=0
echo "$$ 1 Tue Nov 18 10:03:00 2026 sh sh the-gate" >"$IPS"
orphan_begin; ck init-nopath-baseline $?
echo "777 1 Tue Nov 18 10:03:01 2026 launch-dynamic launch-dynamic arg" >>"$IPS"
out=$(orphan_check FSOPS "$_OPRE" 2>&1); rc=$?
[ "$rc" = 1 ] && case "$out" in *"PROBE-ORPHAN FAIL FSOPS pids=777 "*"PROBE-ORPHAN-PS 777 1 "*) true;; *) false;; esac; ck init-orphan-no-path-red $?
STAGE_GATE_PS_CMD="cat '$PSF'"; export STAGE_GATE_PS_CMD

# --- the shared-memory descriptor check selects this probe's server by the prefix in its own log
SHM="$HERE/shm-release-check.sh"
SB="$T/shmbin"; mkdir -p "$SB"
cat >"$SB/ps" <<'EOF'
#!/bin/sh
cat "$SHM_PS"
EOF
cat >"$SB/sudo" <<EOF
#!/bin/sh
printf '%s\n' "\$3" >"$T/shm-pid"
printf 'PID FD FDNAME FLAGS\n%s 3 shm r\n%s 4 shm h\n%s 5 shm h\n' "\$3" "\$3" "\$3"
EOF
chmod +x "$SB/ps" "$SB/sudo"
SHM_PS="$T/ps-shm.txt"; export SHM_PS
cat >"$SHM_PS" <<'EOF'
100 sh runner
300 darlingserver /tmp/darling-run.OWN123 1000 1000 3 0
400 darlingserver /tmp/darling-run.FOREIGN 1000 1000 3 0
EOF
SHM_LOG="$T/shared-unmap-probe.log"
printf 'prefix        : /tmp/darling-run.OWN123\nSHM-RELEASE-HOLD 12 3\n' >"$SHM_LOG"
( sleep 1; touch "$SHM_LOG" ) & _shm_w=$!
out=$(PATH="$SB:$PATH" sh "$SHM" "$SHM_LOG" 5 2>&1); rc=$?
wait "$_shm_w"
[ "$rc" = 0 ] && [ "$(cat "$T/shm-pid" 2>/dev/null)" = 300 ]; ck shm-own-prefix $?
case "$out" in "SHM-OK server holds 2 shm descriptors"*) true;; *) false;; esac; ck shm-own-lines $?

# --- staged overlay baseline gone: defined line, rc 0, no raw error, gate not reddened
SO="$T/overlay"; mkdir -p "$SO/usr/lib"; echo one >"$SO/usr/lib/libone.dylib"
SLIST="$T/list"; SBASE="$T/base"; SAFTR="$T/aftr"
stage_snapshot; ck snapshot $?
rm -f "$SLIST" "$SBASE"
STAGE_FAILED=0
out=$(stage_check 2>&1); rc=$?
[ "$rc" = 0 ]; ck check-lost-rc $?
case "$out" in "STAGED-MUTATED skipped (snapshot lost mid-run"*) true;; *) false;; esac; ck check-lost-line $?
case "$out" in *"cannot open"*|*"No such file"*|*"STAGED-MUTATED FAIL"*) false;; *) true;; esac; ck check-lost-no-raw $?
stage_check >/dev/null 2>&1 || stage_fail; [ "$STAGE_FAILED" = 0 ]; ck check-lost-not-red $?

# --- a real mutation is still a FAIL (the guard masks nothing)
stage_snapshot >/dev/null; ck snapshot-again $?
echo changed >"$SO/usr/lib/libone.dylib"
out=$(stage_check 2>&1); rc=$?
[ "$rc" = 1 ] && case "$out" in "STAGED-MUTATED FAIL staged tree mutated"*libone*) true;; *) false;; esac; ck check-changed-fails $?
STAGE_FAILED=0; stage_check >/dev/null 2>&1 || stage_fail; [ "$STAGE_FAILED" = 1 ]; ck mutation-sets-gate-red $?

sh -n "$GATE"; ck syntax-gate $?

if [ -z "$bad" ]; then echo "STAGE-GATE-SWEEP-TEST pass"; exit 0; fi
echo "STAGE-GATE-SWEEP-TEST fail$bad"; exit 1
