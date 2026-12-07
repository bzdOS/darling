# Static Analysis: ECONNREFUSED (61) Path for `dserver_rpc_sigprocess`

## Problem Summary
When a guest thread is parked in `psynch_mutexwait`, signal delivery via
`dserver_rpc_sigprocess` returns host ECONNREFUSED (61), which maps to
guest errno Linux 111. The guest sees `-111` and aborts.

## Step 1(a): Where the RPC socket lives / closes on the server side

### Server socket architecture

DarlingServer uses a **single datagram listening socket**, NOT per-thread sockets:

**server.cpp:619–620** — creation:
```cpp
_listenerSocket = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
```

**server.cpp:663–667** — bind to `/var/run/darling-server`:
```cpp
struct sockaddr_un addr;
addr.sun_family = AF_UNIX;
addr.sun_path[0] = '\0'; /* abstract */
strncpy(addr.sun_path + 1, "/var/run/darling-server", sizeof(addr.sun_path) - 2);
if (bind(_listenerSocket, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
    throw std::system_error(errno, std::generic_category(), "Failed to bind socket");
}
```

The server reads from this single socket via epoll (`_inbox.receiveMany(_listenerSocket)`).
Each incoming message carries the **sender's source address** in `msghdr.msg_name`:

**message.cpp:740** — extracting sender address from each message:
```cpp
messages[i].setAddress(Address(*(const struct sockaddr_un*)mmsgs[i].msg_hdr.msg_name, mmsgs[i].msg_hdr.msg_namelen));
```

Replies are sent back through the **same listener socket** to that stored address:

**server.cpp:1035–1039** — queuing replies:
```cpp
void DarlingServer::Server::sendMessage(Message&& message) {
    if (message.data().size() >= sizeof(dserver_rpc_replyhdr_t)) {
        dsdiagRingEvent(9, -1, -1, reinterpret_cast<dserver_rpc_replyhdr_t*>(message.data().data())->number);
    }
    _outbox.push(std::move(message));
};
```

**message.cpp:686–690** — handling ECONNREFUSED on send:
```cpp
} else if (errno == EPIPE || errno == ECONNREFUSED || errno == ENOENT || errno == ECONNRESET || errno == ENOTCONN || errno == ECONNABORTED) {
    // this means that peer of the first message we tried to send has died
    // (ENOENT: its socket path is already gone, e.g. a thread that exited before the reply).
    // we'll just drop that message and try the others.
    _messages.pop_front();
    ret = 0;
}
```

### Per-thread "socket" equivalent

Each thread registers its **send address** (a `sockaddr_un` unique to the client process
that made the connection) when it checks in:

**call.cpp:148** — storing address on thread registration:
```cpp
tmp->setAddress(requestMessage.address());
```

**call.cpp:161**:
```cpp
thread->setAddress(requestMessage.address());
```

The Thread object stores this as `_address` (thread.hpp:85):
```cpp
Address _address;
```

This address is effectively the "per-thread socket" — it identifies where to send
replies. If the client process dies or closes its end, subsequent sends to that address
will get ECONNREFUSED/ENOTCONN (handled by message.cpp:686).

### Why a thread in `psynch_mutexwait` gets refused

When a guest thread calls `psynch_mutexwait`, it:
1. Sends an RPC request to the darlingserver socket
2. Waits (via Mach message receive in XNU duct-tape) for the server's reply
3. The thread parks in kernel-space waiting for a mach_msg_receive completion

If a signal arrives during this parking:
- The **guest-side** sigexc handler intercepts the signal
- It makes a NEW RPC call (`dserver_rpc_sigprocess`) on behalf of the parked thread
- The server processes this call — but the issue is not here; the issue is on the CLIENT side

The actual flow for `dserver_rpc_sigprocess`:

**sigexc.c:352–361** — guest-side RPC call and failure:
```c
int ret = dserver_rpc_sigprocess(bsd_signum, linux_signum, info->si_pid, info->si_code, info->si_addr, &tstate, &fstate, &bsd_signum);
if (ret < 0) {
    // the server could not classify the signal: with an app handler installed, forward
    // the signal as-is so the app's own handler (e.g. the crash reporter) still runs
    sigexc_note("dserver_rpc_sigprocess", ret);
    if (sig_handlers[linux_signum] && sig_handlers[linux_signum] != SIG_IGN) {
        handler_linux_to_bsd(linux_signum, info, ctxt);
    }
    goto out;
}
```

ECONNREFUSED (mapped to Linux 111 → guest sees -111) occurs when the **client-side**
sendto()/sendmsg() to the server fails because the server endpoint is no longer reachable.

For SOCK_DGRAM, ECONNREFUSED typically means:
- The destination socket was closed (server restart/rebind)
- A routing table change invalidated the address binding
- Kernel-level port/socket reuse conflict

## Signal → SigProcess → Socket path (code citations)

1. **Signal arrives** in guest → XNU kernel enters user signal handler context
2. **sigexc_handler** called (sigexc.c:~300)
3. `dserver_rpc_interrupt_enter()` → server acknowledges interruption
4. `dserver_rpc_sigprocess(...)` → main signal processing:

   **call.cpp:804–820** — server-side processing:
   ```cpp
   void DarlingServer::Call::Sigprocess::processCall() {
       int code = 0;
       int newBSDSignal = 0;

       if (auto thread = _thread.lock()) {
           try {
               thread->processSignal(_body.bsd_signal_number, _body.linux_signal_number, _body.code, _body.signal_address, _body.thread_state, _body.float_state);
               newBSDSignal = thread->pendingSignal();
           } catch (std::system_error e) {
               code = DSERVER_GUEST_ERR(e.code().value());
           }
       } else {
           code = -ESRCH;
       }

       _sendReply(code, newBSDSignal);
   };
   ```

5. **Thread::processSignal** (thread.cpp:1206–1228):
   ```cpp
   void DarlingServer::Thread::processSignal(int bsdSignalNumber, int linuxSignalNumber, int code, uintptr_t signalAddress, uintptr_t threadStateAddress, uintptr_t floatStateAddress) {
       loadStateFromUser(threadStateAddress, floatStateAddress);
       {
           std::unique_lock lock(_rwlock);
           _interrupts.top().signal = 0;
           _processingSignal = true;
       }
       dtape_thread_process_signal(_dtapeThread, bsdSignalNumber, linuxSignalNumber, code, signalAddress);
       dtape_thread_wait_while_user_suspended(_dtapeThread);
       ...
   }
   ```

6. **dtape_thread_process_signal** (thread.c:272–356) — kernel-space signal classification:
   ```c
   void dtape_thread_process_signal(dtape_thread_t* thread, int bsd_signal_number, int linux_signal_number, int code, uintptr_t signal_address) {
       ...
       if (code == LINUX_SI_USER) {
           if (task->has_sigexc) {
               bsd_exception(EXC_SOFT_SIGNAL, codes, 2);
           } else {
               dtape_hooks->thread_set_pending_signal(thread->context, bsd_signal_number);
           }
           goto out;
       }
       ...
       exception_triage_thread(mach_exception, codes, EXCEPTION_CODE_MAX, &thread->xnu_thread);
   out:
       thread->processing_signal = false;
   };
   ```

The RPC failure happens at step 3–4 **before** the server even calls into `processCall`.
The client cannot reach the server, meaning the error is in the **network/socket layer**
between guest process and darlingserver, not in the signal processing logic itself.

## Error mapping (FreeBSD → Linux guest)

**bsdos_linux_xlate.h:40** (referenced from previous analysis):
```c
// FreeBSD ECONNREFUSED=61 maps to Linux guest errno 111
```

**call.cpp:64–68** — the macro used:
```cpp
#ifdef DARLING_FREEBSD
    #include <bsdos_linux_xlate.h>
    #define DSERVER_GUEST_ERR(hostErrno) (-bsdos_errno_host_to_guest(hostErrno))
#else
    #define DSERVER_GUEST_ERR(hostErrno) (-(hostErrno))
#endif
```

So host errno 61 (ECONNREFUSED) → guest errno 111 (Linux ECONNREFUSED) → return value -111.

## Hypothesis on why the parking thread hits refusal

When Chrome creates many threads rapidly and they park in various synchronization primitives:
- Each thread opens its own Unix domain socket to connect to the server
- If a thread crashes or the parent process undergoes fork/exec races,
  the kernel may close that socket while messages are in flight
- The datagram server can't deliver to a socket that no longer exists → ECONNREFUSED
- All subsequent RPC calls from any thread using that channel fail
