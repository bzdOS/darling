#!/bin/sh
# sc-stubs-check.sh - two parts. On the host: what differs between two readings of the interface list, and the
# reachability flags, on given lists (the snapshot part of stub-frameworks/SystemConfigurationExtras.c alone); a
# guest cannot change the network to show it. Inside Darling: every SystemConfiguration symbol Chrome imports at
# startup resolves through suppl.dylib and returns non-NULL (proxies dictionary, host names, key strings,
# reachability object, constants). Builds tests/sc-stubs-probe-macho from tests/src/sc-stubs-probe.c and runs it
# under launch-dynamic.
# Usage: sh build-freebsd/sc-stubs-check.sh [wait-secs]    Env: DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR
#        SC_HOST_ONLY=1 stops after the host part (needs DARLING_SRC_DIR only; no guest is started).
# Prints SCCHK lines and a final "SCCHK RESULT pass|FAIL"; exit 0 on pass, 1 otherwise.
# Only the darlingserver processes this run started are stopped (by pid); a pre-existing one is left alone.
SRC="${DARLING_SRC_DIR:?}"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"

# START_SC_HOST
H=$(mktemp -d "${TMPDIR:-/tmp}/sc-diff.XXXXXX") || { echo "SCCHK RESULT FAIL (mktemp)"; exit 1; }
cat > "$H/diff.c" <<'EOF'
#include <stdio.h>
#include <string.h>
#define SC_SNAPSHOT_ONLY
#include "SystemConfigurationExtras.c"

#define UP (SC_IFF_UP | SC_IFF_RUNNING)
#define LO { "lo0", UP | SC_IFF_LOOPBACK, SC_AF_LINK, 0, {0} }, \
	{ "lo0", UP | SC_IFF_LOOPBACK, SC_AF_INET, 4, {127,0,0,1} }, \
	{ "lo0", UP | SC_IFF_LOOPBACK, SC_AF_INET6, 16, {[15] = 1} }
#define EM(flags, last4, last6) { "em0", flags, SC_AF_LINK, 6, {2,0,0,0,0,1} }, \
	{ "em0", flags, SC_AF_INET, 4, {192,168,1,last4} }, \
	{ "em0", flags, SC_AF_INET6, 16, {0xfe,0x80,[15] = last6} }
#define TAP { "tap0", UP, SC_AF_LINK, 6, {2,0,0,0,0,2} }
#define SNAP(a, primary) { a, sizeof a / sizeof *a, primary, "" }

static const struct sc_entry base[] = { LO, EM(UP, 10, 1), TAP };
static const struct sc_entry moved[] = { LO, EM(UP, 11, 1), TAP };
static const struct sc_entry linklocal[] = { LO, EM(UP, 10, 2), TAP };
static const struct sc_entry down[] = { LO, EM(SC_IFF_UP, 10, 1), TAP };
static const struct sc_entry notap[] = { LO, EM(UP, 10, 1) };
static const struct sc_entry only_lo[] = { LO };
static const struct sc_entry only_ll[] = { LO, { "em0", UP, SC_AF_INET6, 16, {0xfe,0x80,[15] = 1} } };

static char got[1024];
static void note(void *unused, const char *key) { strcat(got, key + strlen("State:/Network/")); strcat(got, " "); }

static int bad;
static void changes(const char *name, const struct sc_snapshot *a, const struct sc_snapshot *b, const char *want)
{
	got[0] = 0;
	sc_changes(a, b, note, 0);
	printf("SCCHK diff-%s %s [%s]\n", name, strcmp(got, want) ? "FAIL" : "ok", got);
	bad += strcmp(got, want) != 0;
}
static void flags(const char *name, const struct sc_snapshot *s, int family, const unsigned char *addr, unsigned want)
{
	unsigned f = sc_flags(s, family, addr);
	printf("SCCHK flags-%s %s [%#x]\n", name, f != want ? "FAIL" : "ok", f);
	bad += f != want;
}

int main(void)
{
	struct sc_snapshot b = SNAP(base, "em0"), m = SNAP(moved, "em0"), l = SNAP(linklocal, "em0"),
		d = SNAP(down, ""), n = SNAP(notap, "em0"), lo = SNAP(only_lo, ""), ll = SNAP(only_ll, "");
	static const unsigned char any[16], v4lo[4] = {127,0,0,1}, v6lo[16] = {[15] = 1}, own[4] = {192,168,1,10},
		far[4] = {8,8,8,8}, peer[16] = {0xfe,0x80,[15] = 9};

	changes("same", &b, &b, "");
	changes("address", &b, &m, "Interface/em0/IPv4 Global/IPv4 ");
	changes("linklocal", &b, &l, "Interface/em0/IPv6 ");
	changes("linkdown", &b, &d,
		"Interface/em0/Link Interface/em0/IPv4 Interface/em0/IPv6 Global/IPv4 Global/Interface ");
	/* an interface without an address comes and goes: no address change is reported */
	changes("tapgone", &b, &n, "Interface/tap0/Link Interface Global/Interface ");
	changes("tapback", &n, &b, "Interface/tap0/Link Interface Global/Interface ");
	flags("any", &b, 0, any, 2);
	flags("any-offline", &lo, 0, any, 0);
	flags("any-linklocal-only", &ll, 0, any, 0);
	flags("any-linkdown", &d, 0, any, 0);
	flags("loopback4", &lo, SC_AF_INET, v4lo, 0x10002);
	flags("loopback6", &lo, SC_AF_INET6, v6lo, 0x10002);
	flags("own-address", &b, SC_AF_INET, own, 0x10002);
	flags("remote", &b, SC_AF_INET, far, 2);
	flags("remote-offline", &d, SC_AF_INET, far, 0);
	/* a link-local peer needs no global address */
	flags("linklocal-peer", &ll, SC_AF_INET6, peer, 2);
	printf("SCCHK HOST %s\n", bad ? "FAIL" : "pass");
	return bad != 0;
}
EOF
if ${HOSTCC:-cc} -O1 -I"$SRC/build-freebsd/stub-frameworks" -o "$H/diff" "$H/diff.c" && "$H/diff"; then
	rm -rf "$H"
else
	rm -rf "$H"; echo "SCCHK RESULT FAIL (host part)"; exit 1
fi
# END_SC_HOST
[ "${SC_HOST_ONLY:-0}" = 1 ] && { echo "SCCHK RESULT pass (host part only)"; exit 0; }

BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"; WAIT="${1:-60}"
SDK_FLAT="$BD/bundle-principal-class-test/sdk-flat"; T=sc-stubs-probe-macho
W=$(mktemp -d "$BD/sc-stubs.XXXXXX") || { echo "FATAL: mktemp workdir failed for sc-stubs" >&2; exit 1; }
cleanup() { [ -n "${_pl_pid:-}" ] && probe_owned_kill; rm -rf "$W"; }
trap cleanup EXIT INT TERM HUP
[ -d "$SDK_FLAT/usr/include" ] || { echo "SCCHK RESULT FAIL (no flattened SDK)"; exit 1; }
clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -O1 -w \
	-I"$SRC/tests/vendor/fakesdk" -I"$SDK_FLAT/usr/include" -c "$SRC/tests/src/sc-stubs-probe.c" -o "$W/probe.o" &&
ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "$OD" -Z -o "$SRC/tests/$T" "$W/probe.o" "$OD/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" "$OD/usr/lib/libobjc.A.dylib" "$OD/usr/lib/libicucore.A.dylib" "$OD/usr/lib/libSystem.B.dylib" 2>/dev/null \
	|| { echo "SCCHK RESULT FAIL (build)"; exit 1; }
LOG="$BD/sc-stubs-check.log"
. "$(dirname "$0")/probe-launch.sh"
probe_launch "$LOG" "$WAIT" "SCCHK DONE" sudo timeout -k 5 "$(probe_outer_limit "$WAIT")" env "DARLING_SRC_DIR=$SRC" "DARLING_OVERLAY=$OD" "DARLING_BUILD_DIR=$BD" "DARLING_TEST_BINARY=$T" \
	DARLING_SMOKE_REFRESH=1 "$BD/launch-dynamic"
probe_owned_kill
probe_server_gate "$LOG" "SCCHK RESULT FAIL"
grep -a "^SCCHK" "$LOG"
if grep -qa "^SCCHK DONE fail=0" "$LOG" && ! grep -qa "^SCCHK .* NULL" "$LOG"; then echo "SCCHK RESULT pass"; exit 0; fi
echo "SCCHK RESULT FAIL"; exit 1
