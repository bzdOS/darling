#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdio.h>
#include <signal.h>

#include <darlingserver/rpc-supplement.h>

#ifdef DARLING_FREEBSD
/* FreeBSD: no rtsig.h; define LINUX_SIGRTMIN as Linux uses value 32 */
#define LINUX_SIGRTMIN 32
#include <sys/thr.h>
#include <pthread_np.h>
static inline pid_t __freebsd_gettid(void) {
	long id;
	thr_self(&id);
	return (pid_t)id;
}
/* Main-thread check: on Linux pid==tid for main thread; FreeBSD uses pthread_main_np() */
#define __darling_is_main_thread() (pthread_main_np() != 0)
#else
#include <sys/syscall.h>
#include <rtsig.h>
#define __darling_is_main_thread() (getpid() == syscall(SYS_gettid))
#endif

#define dserver_rpc_hooks_msghdr_t struct msghdr
#define dserver_rpc_hooks_iovec_t struct iovec
#define dserver_rpc_hooks_cmsghdr_t struct cmsghdr
#define DSERVER_RPC_HOOKS_CMSG_SPACE CMSG_SPACE
#define DSERVER_RPC_HOOKS_CMSG_FIRSTHDR CMSG_FIRSTHDR
#define DSERVER_RPC_HOOKS_SOL_SOCKET SOL_SOCKET
#define DSERVER_RPC_HOOKS_SCM_RIGHTS SCM_RIGHTS
#define DSERVER_RPC_HOOKS_CMSG_LEN CMSG_LEN
#define DSERVER_RPC_HOOKS_CMSG_DATA CMSG_DATA
#define DSERVER_RPC_HOOKS_ATTRIBUTE static

#define dserver_rpc_hooks_get_pid getpid

#ifdef DARLING_FREEBSD
#define dserver_rpc_hooks_get_tid() __freebsd_gettid()
#else
#define dserver_rpc_hooks_get_tid() ((pid_t)syscall(SYS_gettid))
#endif

#if __x86_64__
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_x86_64
#elif __i386__
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_i386
#elif __aarch64__
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_arm64
#elif __arm__
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_arm32
#else
	#define dserver_rpc_hooks_get_architecture() dserver_rpc_architecture_invalid
#endif

extern struct sockaddr_un __dserver_socket_address_data;

#define dserver_rpc_hooks_get_server_address() ((void*)&__dserver_socket_address_data)

#define dserver_rpc_hooks_get_server_address_length() sizeof(__dserver_socket_address_data)

#define dserver_rpc_hooks_memcpy memcpy

static long int dserver_rpc_hooks_send_message(int socket, const dserver_rpc_hooks_msghdr_t* message) {
	ssize_t ret = sendmsg(socket, message, 0);
	if (ret < 0) {
		return -errno;
	}
	return ret;
};

static long int dserver_rpc_hooks_receive_message(int socket, dserver_rpc_hooks_msghdr_t* out_message) {
	ssize_t ret = recvmsg(socket, out_message, 0);
	if (ret < 0) {
		return -errno;
	}

	if (ret >= sizeof(dserver_s2c_callhdr_t)) {
		dserver_s2c_callhdr_t* callhdr = out_message->msg_iov->iov_base;
		if (callhdr->call_number == 0x52cca11) {
			// this is an S2C call
			// mldr shouldn't need to be doing S2C calls
			fprintf(stderr, "mldr darlingserver RPC hooks received S2C call\n");
			abort();
		}
	}

	return ret;
};

#define dserver_rpc_hooks_get_bad_message_status() (-EBADMSG)

/* ECOMM is Linux-only; map to ECONNRESET on FreeBSD */
#ifdef ECOMM
#define dserver_rpc_hooks_get_communication_error_status() (-ECOMM)
#else
#define dserver_rpc_hooks_get_communication_error_status() (-ECONNRESET)
#endif

#define dserver_rpc_hooks_get_broken_pipe_status() (-EPIPE)

#define dserver_rpc_hooks_close_fd close

extern int __dserver_main_thread_socket_fd;

/*
 * Every guest thread has its own RPC socket, assigned in darling_thread_entry;
 * __darling_thread_rpc_socket() returns it, falling back to the main thread's
 * socket for the main thread itself. Using __dserver_main_thread_socket_fd
 * directly here — as this did — routed EVERY thread's ordinary (non-explicit)
 * RPC over the main thread's socket.
 *
 * That is invisible while only one thread makes calls, and corrupts as soon as
 * two do: requests and replies from different threads interleave on one
 * socket, so a thread can consume another's reply. Seen on 185 as
 * psynch_mutexwait aborting with -70 while darlingserver's own log showed it
 * had answered that very call successfully — the reply had gone to the wrong
 * reader.
 */
extern int __darling_thread_rpc_socket(void);

#define dserver_rpc_hooks_get_socket() __darling_thread_rpc_socket()

#define dserver_rpc_hooks_printf(...) fprintf(stderr, ## __VA_ARGS__)

#define dserver_rpc_hooks_atomic_save_t sigset_t

static void dserver_rpc_hooks_atomic_begin(dserver_rpc_hooks_atomic_save_t* atomic_save) {
	sigset_t set;
	sigfillset(&set);
	sigdelset(&set, LINUX_SIGRTMIN);
	sigdelset(&set, LINUX_SIGRTMIN + 1);
	pthread_sigmask(SIG_BLOCK, &set, atomic_save);
};

static void dserver_rpc_hooks_atomic_end(dserver_rpc_hooks_atomic_save_t* atomic_save) {
	pthread_sigmask(SIG_SETMASK, atomic_save, NULL);
};

#define dserver_rpc_hooks_get_interrupt_status() (-EINTR)

static void dserver_rpc_hooks_push_reply(int socket, const dserver_rpc_hooks_msghdr_t* reply, size_t size) {
	// we shouldn't need to push any replies in mldr
	abort();
};

static void dserver_rpc_hooks_push_reply_behind_exit(int socket, const dserver_rpc_hooks_msghdr_t* reply, size_t size) {
	// mldr makes no interrupt_exit call
	abort();
};

static void dserver_rpc_hooks_fatal(const char* what, long int code) {
	fprintf(stderr, "%s (code=%ld, aborting)\n", what, code);
	abort();
};
