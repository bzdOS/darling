/* wayland-connection-lost-probe: an application that loses the compositor ends, as an application of AppKit ends when
 * the window server goes away. The child opens a window, waits for events without a limit and has the socket of its
 * connection shut down under it; it has to exit with 1 and to say why. Left alone, the same child goes on.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem; everything
 * else is loaded at run time.
 * Prints "CONNECTION <case> ok|FAIL (...)" and then "PROBE-OK wayland-connection-lost: N cases" or
 * "PROBE-FAIL wayland-connection-lost: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <errno.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"
#define STILL_THERE 7
#define NOT_READY 9
/* seconds: the child shuts the socket down after the first, and is still there after the second */
#define CUT_AFTER 1
#define ALIVE_AFTER 10

extern char **environ;

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;

static void res(const char *name, int ok, int status)
{
	total++;
	failed += !ok;
	printf("CONNECTION %s %s (wait status 0x%x)\n", name, ok ? "ok" : "FAIL", status);
	fflush(stdout);
}

static void *need(void *lib, const char *name)
{
	void *symbol = lib ? dlsym(lib, name) : NULL;
	if (!symbol) {
		const char *why = dlerror();
		fprintf(stderr, "child: %s: %s\n", name, why ? why : "no library");
		_exit(NOT_READY);
	}
	return symbol;
}

static void still_there(int sig) { (void)sig; _exit(STILL_THERE); }

static void *cut(void *connection)
{
	sleep(CUT_AFTER);
	if (shutdown(*(int *)connection, SHUT_RDWR) != 0) {
		perror("child: shutdown");
		_exit(NOT_READY);
	}
	return NULL;
}

static void child(int cuts)
{
	static int connection;
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);

	need(appkit, "NSApplicationMain");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	id mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));
	id window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), (Rect){ 50, 50, 300, 200 }, 15, 2, 0);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);

	id display = SEND(id)(C("NSDisplay"), S("currentDisplay"));
	void *(*instance_variable)(id, const char *) = need(objc, "class_getInstanceVariable");
	long (*offset)(void *) = need(objc, "ivar_getOffset");
	void *variable = instance_variable(SEND(id)(display, S("class")), "_display");
	void *backend = NULL;
	for (uint32_t i = 0; i < _dyld_image_count() && !backend; i++)
		if (strstr(_dyld_get_image_name(i), "Wayland.backend/Contents/MacOS/Wayland"))
			backend = dlopen(_dyld_get_image_name(i), RTLD_NOLOAD | RTLD_LAZY);
	int (*get_fd)(void *) = need(backend, "wl_display_get_fd");
	if (!variable)
		_exit(NOT_READY);
	connection = get_fd(*(void **)((char *)display + offset(variable)));

	pthread_t thread;
	if (cuts && pthread_create(&thread, NULL, cut, &connection) != 0)
		_exit(NOT_READY);
	signal(SIGALRM, still_there);
	alarm(cuts ? ALIVE_AFTER : 2 * CUT_AFTER);
	id forever = SEND(id)(C("NSDate"), S("distantFuture"));
	for (;;) {
		id event = SEND(id, unsigned long, id, id, signed char)(app,
		    S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, forever, mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	}
}

/* the wait status of a child, with what it wrote to its standard error in said */
static int run(const char *what, char *said, size_t room)
{
	static char path[1024];
	uint32_t size = sizeof(path);
	posix_spawn_file_actions_t actions;
	char *args[] = { path, (char *)what, NULL };
	size_t used = 0;
	int output[2], status = -1;
	ssize_t got;
	pid_t pid;

	said[0] = 0;
	if (_NSGetExecutablePath(path, &size) != 0 || pipe(output) != 0)
		return -1;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, output[1], 2);
	posix_spawn_file_actions_addclose(&actions, output[0]);
	posix_spawn_file_actions_addclose(&actions, output[1]);
	int error = posix_spawn(&pid, path, &actions, NULL, args, environ);
	posix_spawn_file_actions_destroy(&actions);
	close(output[1]);
	/* the end of the output is the end of the child; what has no room is read all the same */
	char piece[512];
	while (error == 0 && ((got = read(output[0], piece, sizeof(piece))) > 0 || (got < 0 && errno == EINTR))) {
		for (ssize_t i = 0; i < got && used + 1 < room; i++)
			said[used++] = piece[i];
		if (got > 0)
			fwrite(piece, 1, (size_t)got, stderr);
	}
	said[used] = 0;
	close(output[0]);
	if (error != 0 || waitpid(pid, &status, 0) != pid)
		return -1;
	return status;
}

int main(int argc, char **argv)
{
	static char said[1 << 18];

	if (argc > 1)
		child(strcmp(argv[1], "cut") == 0);

	int status = run("leave", said, sizeof(said));
	/* guard */
	res("a-connection-left-alone-goes-on", status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == STILL_THERE,
	    status);
	status = run("cut", said, sizeof(said));
	res("a-lost-one-ends-the-application", status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 1, status);
	res("and-the-reason-is-said", strstr(said, "connection to the compositor lost") != NULL, status);

	if (failed)
		printf("PROBE-FAIL wayland-connection-lost: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK wayland-connection-lost: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
