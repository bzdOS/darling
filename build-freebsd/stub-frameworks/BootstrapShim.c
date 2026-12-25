/* BootstrapShim - darling-bootstrap.dylib. There is no launchd in a harness-started prefix (darlingserver cannot
 * start it on the FreeBSD port, see bootstrap-check.sh), so a guest starts with TASK_BOOTSTRAP_PORT == MACH_PORT_NULL
 * and bootstrap_check_in()/bootstrap_look_up() fail with "(ipc/send) invalid destination port".
 * Inserted through DYLD_INSERT_LIBRARIES. Its constructor does nothing when the task already has a bootstrap
 * port (a child of a process that has one inherits it and so talks to the same name table). Otherwise it starts
 * usr/lib/darling-bootstrapd (BootstrapServer.c), which gives this task its port and ends with the last process that
 * holds it. A guest that cannot start the server says so and goes on without names. */
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/message.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <stdlib.h>
#include <sys/wait.h>
#include "../../src/include/darling/env_switch.h"
#include <unistd.h>

extern mach_port_t bootstrap_port;
extern char ***_NSGetEnviron(void);
extern int dprintf(int, const char *, ...);

/* START_BOOTSTRAP_CLIENT */
#define SERVER "/usr/lib/darling-bootstrapd"

/* The environment without dyld's variables: the server needs no inserted library, and a dyld trace asked for the guest
 * is not about it. */
static char **server_environment(void)
{
	char **from = *_NSGetEnviron(), **to;
	int n = 0, kept = 0;

	while (from[n]) n++;
	if (!(to = calloc(n + 1, sizeof *to))) return 0;
	for (n = 0; from[n]; n++) if (strncmp(from[n], "DYLD_", 5)) to[kept++] = from[n];
	return to;
}

/* The status of the server's first process, which ends when its child has installed the port; -1 with errno set when
 * there was no such process. */
static int run_server(void)
{
	char *const argv[] = { SERVER, 0 };
	char **environment = server_environment();
	posix_spawn_file_actions_t files;
	posix_spawnattr_t attributes;
	sigset_t none, all;
	pid_t pid;
	int err, status;

	if (!environment) return -1;
	sigemptyset(&none);
	sigfillset(&all);
	posix_spawnattr_init(&attributes);
	posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
	posix_spawnattr_setsigdefault(&attributes, &all);
	posix_spawnattr_setsigmask(&attributes, &none);
	posix_spawn_file_actions_init(&files);
	posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
	if (fcntl(STDERR_FILENO, F_GETFD) >= 0) posix_spawn_file_actions_addinherit_np(&files, STDERR_FILENO);
	else posix_spawn_file_actions_addopen(&files, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
	err = posix_spawn(&pid, SERVER, &files, &attributes, argv, environment);
	posix_spawn_file_actions_destroy(&files);
	posix_spawnattr_destroy(&attributes);
	free(environment);
	if (err) { errno = err; return -1; }
	while (waitpid(pid, &status, 0) < 0) {
		if (errno == EINTR) continue;
		if (errno == ECHILD) return 0; /* SIGCHLD is ignored here: the process has ended and left no status */
		return -1;
	}
	return status;
}

static int bootstrap_port_lives(mach_port_t *port)
{
	mach_port_type_t type = 0;

	*port = MACH_PORT_NULL;
	return task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, port) == KERN_SUCCESS && MACH_PORT_VALID(*port) &&
	       mach_port_type(mach_task_self(), *port, &type) == KERN_SUCCESS && !(type & MACH_PORT_TYPE_DEAD_NAME);
}

__attribute__((constructor)) static void bootstrap_shim_init(void)
{
	mach_port_t port;
	int status;

	if (darling_env_switch("DARLING_NO_BOOTSTRAP_SHIM") || bootstrap_port_lives(&port)) return;
	errno = 0;
	status = run_server();
	if (status == 0 && bootstrap_port_lives(&port)) bootstrap_port = port;
	else dprintf(STDERR_FILENO, "darling-bootstrap: no name server for pid %d: " SERVER " status=0x%x errno=%d\n", getpid(), status, errno);
}
/* END_BOOTSTRAP_CLIENT */

/* DARLING_SHIM_TRACE=1: one "SHIM-TRACE ..." line on stderr per traced call (notify registration, the dns key, kevent64
 * changes), to see which step of a watcher setup fails in a real process. Off by default; the variable is read per call. */
extern int snprintf(char *, unsigned long, const char *, ...);
extern long write(int, const void *, unsigned long);
extern char *getenv(const char *);
static int shim_trace_budget = 200;
static void shim_trace(const char *fmt, long a, long b, long c, const char *s)
{
	char buf[256];
	int n;
	if (!darling_env_switch("DARLING_SHIM_TRACE") || __sync_fetch_and_sub(&shim_trace_budget, 1) <= 0) return;
	n = snprintf(buf, sizeof buf, fmt, a, b, c, s ? s : "(null)");
	if (n > 0) write(2, buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
}

/* notify(3) without a notification server. libnotify looks up com.apple.system.notification_center through
 * bootstrap and answers NOTIFY_STATUS_SERVER_NOT_FOUND (9) when nothing serves it (no launchd, no notifyd here);
 * Chrome's ThermalStateObserverMac logged "unable to register to power notifications. Result: 9".
 * The registration calls are interposed (dyld applies the __DATA,__interpose table of an inserted image to every
 * image): the real call runs first; only when it says SERVER_NOT_FOUND an inert registration succeeds, with a token
 * from a private range (0x7a000000..) that the follow-up calls recognise. No notification is ever delivered.
 * A token or name the real library accepted is passed through untouched. */
#define NTFY_OK 0
#define NTFY_NOT_FOUND 9
#define NTFY_FAILED 1000000
/* no notification server: libnotify answers SERVER_NOT_FOUND (9) or FAILED (1000000) depending on where the lookup stops */
#define NO_SERVER(r) ((r) == NTFY_NOT_FOUND || (r) == NTFY_FAILED)
#define NTFY_NULL_INPUT 10
#define FAKE_TOKEN_BASE 0x7a000000
#define IS_FAKE_TOKEN(t) ((((unsigned)(t)) & 0xff000000u) == FAKE_TOKEN_BASE)
extern int notify_register_dispatch(const char *, int *, void *, void *);
extern int notify_register_check(const char *, int *);
extern int notify_register_plain(const char *, int *);
extern int notify_register_signal(const char *, int, int *);
extern int notify_register_file_descriptor(const char *, int *, int, int *);
extern int notify_register_mach_port(const char *, mach_port_t *, int, int *);
extern int notify_check(int, int *);
extern int notify_get_state(int, unsigned long long *);
extern int notify_set_state(int, unsigned long long);
extern int notify_cancel(int);
extern int notify_suspend(int);
extern int notify_resume(int);
extern uint32_t notify_post(const char *);
extern _Bool notify_is_valid_token(int);
static int fake_token_next;
static int fake_register(int *out)
{
	if (!out) return NTFY_NULL_INPUT;
	*out = FAKE_TOKEN_BASE + (__sync_fetch_and_add(&fake_token_next, 1) & 0xffffff);
	return NTFY_OK;
}
static int shim_notify_register_dispatch(const char *n, int *out, void *q, void *b)
{ int r = notify_register_dispatch(n, out, q, b); return NO_SERVER(r) && n ? fake_register(out) : r; }
static int shim_notify_register_check(const char *n, int *out)
{ int r = notify_register_check(n, out); return NO_SERVER(r) && n ? fake_register(out) : r; }
static int shim_notify_register_plain(const char *n, int *out)
{ int r = notify_register_plain(n, out); return NO_SERVER(r) && n ? fake_register(out) : r; }
static int shim_notify_register_signal(const char *n, int sig, int *out)
{ int r = notify_register_signal(n, sig, out); return NO_SERVER(r) && n ? fake_register(out) : r; }
#define NOTIFY_REUSE 1
/* fd flavour: a pipe's read end stands for the notification descriptor (nothing is ever written to it). */
static int shim_notify_register_file_descriptor(const char *n, int *fd, int flags, int *out)
{
	int r = notify_register_file_descriptor(n, fd, flags, out);
	shim_trace("SHIM-TRACE notify_register_file_descriptor real=%ld flags=%ld name=%.0s%s\n", r, flags, 0, n);
	if (!NO_SERVER(r) || !n || !fd || !out) return r;
	if (!(flags & NOTIFY_REUSE)) {
		int p[2];
		if (pipe(p)) return r;
		*fd = p[0];
	}
	return fake_register(out);
}
static int shim_notify_register_mach_port(const char *n, mach_port_t *port, int flags, int *out)
{
	int r = notify_register_mach_port(n, port, flags, out);
	if (!NO_SERVER(r) || !n || !port || !out) return r;
	if (!(flags & NOTIFY_REUSE)) {
		mach_port_t p;
		if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p)) return r;
		mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND);
		*port = p;
	}
	return fake_register(out);
}
static int shim_notify_check(int t, int *c)
{ if (!IS_FAKE_TOKEN(t)) return notify_check(t, c); if (!c) return NTFY_NULL_INPUT; *c = 0; return NTFY_OK; }
static int shim_notify_get_state(int t, unsigned long long *s)
{ if (!IS_FAKE_TOKEN(t)) return notify_get_state(t, s); if (!s) return NTFY_NULL_INPUT; *s = 0; return NTFY_OK; }
static int shim_notify_set_state(int t, unsigned long long s)
{ return IS_FAKE_TOKEN(t) ? NTFY_OK : notify_set_state(t, s); }
static int shim_notify_cancel(int t) { return IS_FAKE_TOKEN(t) ? NTFY_OK : notify_cancel(t); }
static int shim_notify_suspend(int t) { return IS_FAKE_TOKEN(t) ? NTFY_OK : notify_suspend(t); }
static int shim_notify_resume(int t) { return IS_FAKE_TOKEN(t) ? NTFY_OK : notify_resume(t); }
static _Bool shim_notify_is_valid_token(int t) { return IS_FAKE_TOKEN(t) ? 1 : notify_is_valid_token(t); }
static uint32_t shim_notify_post(const char *n)
{ uint32_t r = notify_post(n); return NO_SERVER(r) ? NTFY_OK : r; }
struct interpose_tuple { const void *replacement; const void *replacee; };
#define INTERPOSE(f) { (const void *)shim_##f, (const void *)f }
__attribute__((used)) static const struct interpose_tuple notify_interposers[] __attribute__((section("__DATA,__interpose"))) = {
	INTERPOSE(notify_register_dispatch), INTERPOSE(notify_register_check), INTERPOSE(notify_register_plain),
	INTERPOSE(notify_register_signal), INTERPOSE(notify_check), INTERPOSE(notify_get_state), INTERPOSE(notify_set_state),
	INTERPOSE(notify_cancel), INTERPOSE(notify_suspend), INTERPOSE(notify_resume), INTERPOSE(notify_is_valid_token),
	INTERPOSE(notify_post), INTERPOSE(notify_register_file_descriptor), INTERPOSE(notify_register_mach_port),
};

/* kevent(2) without vnode watches. The guest kqueue implements EVFILT_VNODE through Linux inotify, which the host
 * does not have behind the syscall layer, so registering a vnode watch fails (Chrome: DNS hosts watch failed to start,
 * a kqueue watch of /etc/hosts). The real registration is tried first; a vnode add or delete that the real call
 * refuses is accepted instead, as a watch on which nothing ever happens. Every other change goes to the real call. */
struct shim_kevent { unsigned long ident; short filter; unsigned short flags; unsigned fflags; long data; void *udata; };
extern int kevent(int, const struct shim_kevent *, int, struct shim_kevent *, int, const void *);
#define SHIM_EVFILT_VNODE (-4)
static int shim_kevent_call(int kq, const struct shim_kevent *cl, int nch, struct shim_kevent *el, int nev, const void *ts)
{
	int i, any = 0;
	for (i = 0; i < nch; i++) if (cl[i].filter == SHIM_EVFILT_VNODE) any = 1;
	if (!any) return kevent(kq, cl, nch, el, nev, ts);
	for (i = 0; i < nch; i++) {
		if (kevent(kq, &cl[i], 1, 0, 0, 0) < 0 && cl[i].filter != SHIM_EVFILT_VNODE) return -1;
	}
	return nev > 0 ? kevent(kq, 0, 0, el, nev, ts) : 0;
}
__attribute__((used)) static const struct interpose_tuple kevent_interposers[] __attribute__((section("__DATA,__interpose"))) = {
	{ (const void *)shim_kevent_call, (const void *)kevent },
};

/* dnsinfo: libsystem_configuration's dns_configuration_notify_key() is a stub that returns NULL, and Chrome
 * (net/dns/dns_config_watcher_mac.cc) gives up on the DNS config watch ("DNS config watch failed to start") when the
 * key is NULL. The real answer is a fixed key name; the stub's NULL is replaced by it. */
extern const char *dns_configuration_notify_key(void);
static const char *shim_dns_configuration_notify_key(void)
{
	const char *k = dns_configuration_notify_key();
	shim_trace("SHIM-TRACE dns_configuration_notify_key real=%.0s%.0s%.0s%s\n", 0, 0, 0, k);
	return k ? k : "com.apple.system.SystemConfiguration.dns_configuration";
}
__attribute__((used)) static const struct interpose_tuple dnsinfo_interposers[] __attribute__((section("__DATA,__interpose"))) = {
	{ (const void *)shim_dns_configuration_notify_key, (const void *)dns_configuration_notify_key },
};

/* kevent64 (what Chrome's message pump registers its descriptors with): traced only, passed through. */
struct shim_kevent64 { unsigned long long ident; short filter; unsigned short flags; unsigned fflags; long long data; unsigned long long udata; unsigned long long ext[2]; };
extern int kevent64(int, const struct shim_kevent64 *, int, struct shim_kevent64 *, int, unsigned, const void *);
static int shim_kevent64_call(int kq, const struct shim_kevent64 *cl, int nch, struct shim_kevent64 *el, int nev, unsigned fl, const void *ts)
{
	int i, any = 0, r;
	for (i = 0; i < nch; i++) if (cl[i].filter == SHIM_EVFILT_VNODE) any = 1;
	if (!any) {
		r = kevent64(kq, cl, nch, el, nev, fl, ts);
		if (nch > 0 && cl && darling_env_switch("DARLING_SHIM_TRACE") && (r < 0 || (cl[0].flags & 1)))
			shim_trace("SHIM-TRACE kevent64 nch=%ld filter=%ld ret=%ld %.0s\n", nch, cl[0].filter, r, 0);
		return r;
	}
	/* vnode watches, as in shim_kevent_call: a refused vnode add or delete is accepted as a watch that never fires */
	for (i = 0; i < nch; i++) {
		r = kevent64(kq, &cl[i], 1, 0, 0, 0, 0);
		if (cl[i].filter == SHIM_EVFILT_VNODE)
			shim_trace("SHIM-TRACE kevent64 vnode real=%ld %.0s%.0s%.0s\n", r, 0, 0, 0);
		else if (r < 0)
			return -1;
	}
	return nev > 0 ? kevent64(kq, 0, 0, el, nev, fl, ts) : 0;
}
__attribute__((used)) static const struct interpose_tuple kevent64_interposers[] __attribute__((section("__DATA,__interpose"))) = {
	{ (const void *)shim_kevent64_call, (const void *)kevent64 },
};
