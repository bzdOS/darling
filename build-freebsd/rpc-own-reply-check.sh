#!/bin/sh
# Generates the darlingserver RPC wrappers into a temporary directory and drives them on the host: the client
# wrappers through unix datagram sockets (rpc-own-reply-check.c), the server class that returns the frame token
# with stand-ins for the server (rpc-own-reply-server-check.cpp), and nested signal frames, some of them left by
# longjmp, against a model of the server that routes replies and keeps the interrupt records with the server's
# own code (rpc-reply-model-check.c).
# RPC_WRAPPER_GENERATOR selects another generator, RPC_SERVER_SOURCES another tree with src/call.cpp and
# src/thread.cpp, RPC_CLIENT_HOOKS another guest library source with the push hook.
# Exit: 0 pass, 1 a case failed, 2 the check could not run.
D="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
S="$D/src/external/darlingserver"
GEN="${RPC_WRAPPER_GENERATOR:-$S/scripts/generate-rpc-wrappers.py}"
T=$(mktemp -d /tmp/rpc-check.XXXXXX) || exit 2
trap 'rm -rf "$T"' EXIT
python3 "$GEN" "$T/rpc.h" "$T/rpc.internal.h" "$T/rpc.c" '"rpc.h"' || exit 2
${CC:-clang} -O1 -I"$T" -I"$S/include" -o "$T/chk-client" "$D/build-freebsd/rpc-own-reply-check.c" || exit 2
# the InterruptEnter class, out of the macro that holds all server classes
awk '/^\tclass Call::InterruptEnter:/ { take = 1 } take { line = $0; sub(/ *\\$/, "", line); print line } take && /^\t}; \\$/ { exit }' \
	"$T/rpc.internal.h" > "$T/interrupt_enter.inc"
[ -s "$T/interrupt_enter.inc" ] || exit 2
${CXX:-clang++} -std=c++17 -O1 -I"$T" -I"$S/include" -o "$T/chk-server" "$D/build-freebsd/rpc-own-reply-server-check.cpp" || exit 2

# the model server is built from the server's own reply routing and the guest library's push datagram
SERVER="${RPC_SERVER_SOURCES:-$S}"
HOOKS="${RPC_CLIENT_HOOKS:-$D/src/external/xnu/darling/src/libsystem_kernel/emulation/src/linux_premigration/resources/dserver-rpc-defs.c}"
function_of() { awk -v start="$1" 'index($0, start) == 1 { take = 1 } take { print } take && /^};/ { exit }' "$2"; }
block() { awk "/START_$1/ { take = 1 } take { print } take && /END_$1/ { exit }" "$2"; }
awk '/header->number == dserver_callnum_push_reply/ { take = 1; next } /finally, let.s construct the call class/ { exit } take' \
	"$SERVER/src/call.cpp" > "$T/push_branch.inc"
function_of 'void DarlingServer::Call::InterruptExit::processCall(' "$SERVER/src/call.cpp" > "$T/interrupt_exit_process.inc"
# the tail of a signal handler, shared by interrupt_exit and interrupt_suspend
function_of 'void DarlingServer::Call::closeInterruptLevel(' "$SERVER/src/call.cpp" > "$T/close_level.inc"
function_of 'void DarlingServer::Call::InterruptSuspend::processCall(' "$SERVER/src/call.cpp" > "$T/interrupt_suspend_process.inc"
# a server from before the call refuses it, and the cases for it fail
[ -s "$T/interrupt_suspend_process.inc" ] || echo 'void DarlingServer::Call::InterruptSuspend::processCall() { sendBasicReply(-ENOSYS); }' > "$T/interrupt_suspend_process.inc"
function_of 'void DarlingServer::Thread::pushCallReply(' "$SERVER/src/thread.cpp" > "$T/push_call_reply.inc"
function_of 'DarlingServer::Thread::InterruptContext* DarlingServer::Thread::_interruptedRecordLocked(' "$SERVER/src/thread.cpp" > "$T/record.inc"
{ block COUNT_WAITING_INTERRUPT_ENTER "$SERVER/src/thread.cpp"; block OPEN_UNANSWERED_EXIT "$SERVER/src/thread.cpp"; } > "$T/pending_call.inc"
block TAKE_PENDING_PUSHED_REPLIES "$SERVER/src/thread.cpp" > "$T/make_active.inc"
block RETURNED_REPLIES "$SERVER/src/thread.cpp" > "$T/returned.inc"
block INTERRUPT_FRAMES "$SERVER/src/thread.cpp" > "$T/frames.inc"
# a server from before the frames has a record for every enter, and its exit takes the newest one
[ -s "$T/frames.inc" ] || cat > "$T/frames.inc" <<'FRAMES'
void DarlingServer::Thread::_openInterruptRecordLocked(uint64_t, uint64_t, uint64_t) { _interrupts.push_back({}); }
void DarlingServer::Thread::_dropAbandonedInterruptStates() {}
FRAMES
block PUSH_REPLY_BYTES "$HOOKS" > "$T/push_reply_bytes.inc"
# a guest library from before the bytes travelled in the datagram sends the call alone
[ -s "$T/push_reply_bytes.inc" ] || echo 'dserver_rpc_hooks_iovec_t call_data[1] = { { .iov_base = &call, .iov_len = sizeof(call) } };' > "$T/push_reply_bytes.inc"
awk '/^\tclass Call::InterruptExit:/ { take = 1 } take { line = $0; sub(/ *\\$/, "", line); print line } take && /^\t}; \\$/ { exit }' \
	"$T/rpc.internal.h" > "$T/interrupt_exit.inc"
awk '/^\tclass Call::InterruptSuspend:/ { take = 1 } take { line = $0; sub(/ *\\$/, "", line); print line } take && /^\t}; \\$/ { exit }' \
	"$T/rpc.internal.h" > "$T/interrupt_suspend.inc"
for part in push_branch interrupt_exit interrupt_exit_process interrupt_suspend push_call_reply; do
	[ -s "$T/$part.inc" ] || exit 2
done
${CC:-clang} -O1 -I"$T" -I"$S/include" -c -o "$T/model-client.o" "$D/build-freebsd/rpc-reply-model-check.c" || exit 2
${CXX:-clang++} -std=c++17 -O1 -pthread -I"$T" -I"$S/include" -c -o "$T/model-server.o" "$D/build-freebsd/rpc-reply-model-server.cpp" || exit 2
${CXX:-clang++} -pthread -o "$T/chk-model" "$T/model-client.o" "$T/model-server.o" || exit 2

rc=0
"$T/chk-client" "$T" || rc=1
"$T/chk-server" "$T" || rc=1
"$T/chk-model" "$T" || rc=1
exit $rc
