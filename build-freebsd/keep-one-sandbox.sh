# keep-one-sandbox.sh - sourced by every keep-one-*-test.sh that runs keep-one-check.sh.
# START_KEEP_ONE_SANDBOX
# Contract:
#   in:  $1 - a directory of the test
#   out: exported KEEPONE_SOCKETS, KEEPONE_STRAY_BUILD, KEEPONE_SCRATCH_TMP and KEEPONE_LIVE_PROCS: keep-one-check.sh sees
#        no socket, stray directory, scratch file or process of this machine
#   why: a guest that ends next to the test leaves sockets that turn stale in the middle of it, and a guest that runs
#        makes --apply refuse: the answer would depend on what else the machine does
keepone_sandbox() {
	KEEPONE_SOCKETS="$1/no-sockets"; KEEPONE_STRAY_BUILD=""; KEEPONE_SCRATCH_TMP="$1/no-scratch-*"; KEEPONE_LIVE_PROCS=""
	export KEEPONE_SOCKETS KEEPONE_STRAY_BUILD KEEPONE_SCRATCH_TMP KEEPONE_LIVE_PROCS
}
# END_KEEP_ONE_SANDBOX
