/* wayland-drag-probe: NSDraggingDestination and -beginDraggingSessionWithItems: over wl_data_device. The other end of
 * a drag is a bare Wayland client (drag-peer.h), which this program starts as itself; the pointer is the virtual one
 * of virtual-input.h.
 * A drag of the peer over a view: the order of the messages, the text and the file name it reads, a destination that
 * refuses, one that answers only while the pointer rests, a drag that leaves. A drag of a view: to the peer, which
 * accepts or refuses, to another view of the program, and without a held button. The source hears of the end once,
 * never inside the call that began the drag, and the view gets no mouseUp for a drag session.
 * Needs a headless wlroots compositor with virtual input that tiles the two windows side by side (sway as the window
 * gate configures it). The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "DRAG <case> ok|FAIL (...)" and then "PROBE-OK wayland-drag: N cases" or
 * "PROBE-FAIL wayland-drag: F of N cases failed"; exit code 0 / 1. A program that dies on the way prints no verdict. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/time.h>

extern int _NSGetExecutablePath(char *, uint32_t *);
extern char **environ;

#define FW "/System/Library/Frameworks/"
#define BUTTON_LEFT 0x110
#define COPY 1UL

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double x, y; } Point;

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, run_mode, window, source_view, target_view;
static id text_type, url_type, files_type;
static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL wayland-drag: %s%s%s\n", what, why ? ": " : "", why ? why : "");
	fflush(stdout);
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

#include "virtual-input.h"
#include "drag-peer.h"

static void result(const char *name, int ok, const char *detail)
{
	printf("DRAG %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	failed += !ok;
}

static id str(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static const char *utf(id string)
{
	const char *text = string ? SEND(const char *)(string, S("UTF8String")) : 0;
	return text ? text : "";
}

/* ---- what the views heard ---- */

static char heard[256]; /* E entered, U updated, X exited, P prepare, D perform, C conclude */
static char dropped_text[256], dropped_path[512];
static unsigned long dropped_mask;
static int dropped_inside;
static int takes;          /* 0 nothing, 1 copy, 2 copy from the fifth update on */
static int updates;
static int downs, ups, begun, in_begin, ends, ended_in_begin, armed;
static unsigned long ended_operation;

static void hear(char what)
{
	size_t n = strlen(heard);
	if (n + 1 < sizeof heard) {
		heard[n] = what;
		heard[n + 1] = 0;
	}
}

static unsigned long answer(void)
{
	return takes == 1 || (takes == 2 && updates >= 5) ? COPY : 0;
}

static unsigned long view_entered(id self, SEL cmd, id info)
{
	(void)self; (void)cmd; (void)info;
	hear('E');
	return answer();
}

static unsigned long view_updated(id self, SEL cmd, id info)
{
	(void)self; (void)cmd; (void)info;
	updates++;
	hear('U');
	return answer();
}

static void view_exited(id self, SEL cmd, id info)
{
	(void)self; (void)cmd; (void)info;
	hear('X');
}

static signed char view_prepare(id self, SEL cmd, id info)
{
	(void)self; (void)cmd; (void)info;
	hear('P');
	return 1;
}

static signed char view_perform(id self, SEL cmd, id info)
{
	(void)cmd;
	hear('D');
	id board = SEND(id)(info, S("draggingPasteboard"));
	snprintf(dropped_text, sizeof dropped_text, "%s", utf(SEND(id, id)(board, S("stringForType:"), text_type)));
	id files = SEND(id, id)(board, S("propertyListForType:"), files_type);
	if (files && SEND(unsigned long)(files, S("count")) == 1)
		snprintf(dropped_path, sizeof dropped_path, "%s", utf(SEND(id, unsigned long)(files, S("objectAtIndex:"), 0)));
	dropped_mask = SEND(unsigned long)(info, S("draggingSourceOperationMask"));
	Point in_window = ((Point (*)(id, SEL))msg)(info, S("draggingLocation"));
	Point here = ((Point (*)(id, SEL, Point, id))msg)(self, S("convertPoint:fromView:"), in_window, 0);
	Rect bounds;
	((void (*)(Rect *, id, SEL))msg_stret)(&bounds, self, S("bounds"));
	dropped_inside = here.x >= 0 && here.y >= 0 && here.x < bounds.w && here.y < bounds.h;
	return 1;
}

static void view_conclude(id self, SEL cmd, id info)
{
	(void)self; (void)cmd; (void)info;
	hear('C');
}

static void view_down(id self, SEL cmd, id event)
{
	(void)self; (void)cmd; (void)event;
	downs++;
}

static void view_up(id self, SEL cmd, id event)
{
	(void)self; (void)cmd; (void)event;
	ups++;
}

static void begin_drag(id self, id event)
{
	id item = SEND(id)(SEND(id)(C("NSPasteboardItem"), S("alloc")), S("init"));
	SEND(signed char, id, id)(item, S("setString:forType:"), str("from-appkit"), text_type);
	id dragged = SEND(id, id)(SEND(id)(C("NSDraggingItem"), S("alloc")), S("initWithPasteboardWriter:"), item);
	Rect frame = { 0, 0, 16, 16 };
	SEND(void, Rect, id)(dragged, S("setDraggingFrame:contents:"), frame, 0);
	id items = SEND(id, id)(C("NSArray"), S("arrayWithObject:"), dragged);
	in_begin = 1;
	id session = SEND(id, id, id, id)(self, S("beginDraggingSessionWithItems:event:source:"), items, event, self);
	in_begin = 0;
	begun += session != 0;
}

static void view_dragged(id self, SEL cmd, id event)
{
	(void)cmd;
	if (armed) {
		armed = 0;
		begin_drag(self, event);
	}
}

static unsigned long source_mask(id self, SEL cmd, id session, long context)
{
	(void)self; (void)cmd; (void)session; (void)context;
	return COPY;
}

static void source_ended(id self, SEL cmd, id session, Point at, unsigned long operation)
{
	(void)self; (void)cmd; (void)session; (void)at;
	ends++;
	ended_operation = operation;
	ended_in_begin |= in_begin;
}

static void forget(void)
{
	heard[0] = dropped_text[0] = dropped_path[0] = 0;
	dropped_mask = 0;
	dropped_inside = 0;
	updates = downs = ups = begun = ends = ended_in_begin = armed = 0;
	ended_operation = 99;
}

/* E, any number of U, then the tail */
static int heard_is(const char *tail)
{
	const char *p = heard;
	if (*p++ != 'E')
		return 0;
	while (*p == 'U')
		p++;
	return !strcmp(p, tail);
}

/* ---- the event loop and the pointer ---- */

static double seconds(void)
{
	struct timeval now;
	gettimeofday(&now, 0);
	return now.tv_sec + now.tv_usec / 1e6;
}

/* what the peer has printed since it started */
static char peer_text[4096];
static size_t peer_length;
static int peer_out = -1, peer_in = -1;
static pid_t peer_pid;

static void listen_to_peer(void)
{
	struct pollfd in = { .fd = peer_out, .events = POLLIN };
	while (peer_out >= 0 && peer_length < sizeof peer_text - 1 && poll(&in, 1, 0) == 1) {
		ssize_t got = read(peer_out, peer_text + peer_length, sizeof peer_text - 1 - peer_length);
		if (got <= 0)
			break;
		peer_length += got;
		peer_text[peer_length] = 0;
	}
}

static void pump(double time)
{
	for (double end = seconds() + time; seconds() < end;) {
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.02);
		id event = SEND(id, unsigned long, id, id, signed char)(app,
			S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
		listen_to_peer();
	}
}

static int peer_said(const char *line)
{
	listen_to_peer();
	return strstr(peer_text, line) != 0;
}

/* thousandths of the output */
static void point_at(int x, int y)
{
	move_pointer(x, y);
	pump(0.15);
}

static void glide(int x0, int x1)
{
	for (int i = 1; i <= 6; i++)
		point_at(x0 + (x1 - x0) * i / 6, 500);
}

static void button(int down)
{
	union wl_argument args[3];
	args[0].u = input_time += 10;
	args[1].u = BUTTON_LEFT;
	args[2].u = down;
	marshal(virtual_pointer, 2, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
	pump(0.3);
}

/* the two views halve the window, whatever size the compositor gives it */
static void lay_out(void)
{
	id content = SEND(id)(window, S("contentView"));
	Rect all;
	((void (*)(Rect *, id, SEL))msg_stret)(&all, content, S("bounds"));
	Rect left = { 0, 0, all.w / 2, all.h }, right = { all.w / 2, 0, all.w - all.w / 2, all.h };
	SEND(void, Rect)(source_view, S("setFrame:"), left);
	SEND(void, Rect)(target_view, S("setFrame:"), right);
}

/* with a peer the window has the left half of the output and the peer the right one */
#define SOURCE_X 125
#define TARGET_X 375
#define PEER_X 750

static void start_peer(const char *mode, const char *mime, const char *data)
{
	static char path[1024];
	uint32_t path_size = sizeof path;
	int down[2], up[2];
	if (pipe(down) || pipe(up) || _NSGetExecutablePath(path, &path_size))
		die("cannot prepare the peer");
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, down[0], 0);
	posix_spawn_file_actions_adddup2(&actions, up[1], 1);
	posix_spawn_file_actions_addclose(&actions, down[0]);
	posix_spawn_file_actions_addclose(&actions, down[1]);
	posix_spawn_file_actions_addclose(&actions, up[0]);
	posix_spawn_file_actions_addclose(&actions, up[1]);
	char *arguments[] = { path, "peer", (char *)mode, (char *)mime, (char *)data, 0 };
	if (posix_spawn(&peer_pid, path, &actions, NULL, arguments, environ))
		die("cannot start the peer");
	posix_spawn_file_actions_destroy(&actions);
	close(down[0]);
	close(up[1]);
	fcntl(down[1], F_SETFD, FD_CLOEXEC);
	peer_in = down[1];
	peer_out = up[0];
	peer_length = 0;
	peer_text[0] = 0;
	for (double end = seconds() + 15; !peer_said("PEER ready") && seconds() < end;)
		pump(0.1);
	if (!peer_said("PEER ready")) {
		printf("DRAG the peer said: %s\n", peer_text);
		die("the peer did not get a window");
	}
	pump(0.8);
	lay_out();
}

static void stop_peer(void)
{
	int status = 0;
	close(peer_in);
	pid_t done = 0;
	for (double end = seconds() + 5; !done && seconds() < end; pump(0.05))
		done = waitpid(peer_pid, &status, WNOHANG);
	if (!done) {
		kill(peer_pid, SIGKILL);
		waitpid(peer_pid, &status, 0);
	}
	close(peer_out);
	peer_out = peer_in = -1;
	pump(0.8);
	lay_out();
}

/* ---- the program ---- */

static void open_app(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	id (*allocate)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*enter)(id) = need(objc, "objc_registerClassPair");
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	text_type = *(id *)need(appkit, "NSPasteboardTypeString");
	url_type = *(id *)need(appkit, "NSPasteboardTypeURL");
	files_type = *(id *)need(appkit, "NSFilenamesPboardType");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	id target = allocate(C("NSView"), "DragProbeTarget", 0);
	add(target, S("draggingEntered:"), (void *)view_entered, "Q24@0:8@16");
	add(target, S("draggingUpdated:"), (void *)view_updated, "Q24@0:8@16");
	add(target, S("draggingExited:"), (void *)view_exited, "v24@0:8@16");
	add(target, S("prepareForDragOperation:"), (void *)view_prepare, "c24@0:8@16");
	add(target, S("performDragOperation:"), (void *)view_perform, "c24@0:8@16");
	add(target, S("concludeDragOperation:"), (void *)view_conclude, "v24@0:8@16");
	enter(target);
	id source = allocate(C("NSView"), "DragProbeSource", 0);
	add(source, S("mouseDown:"), (void *)view_down, "v24@0:8@16");
	add(source, S("mouseDragged:"), (void *)view_dragged, "v24@0:8@16");
	add(source, S("mouseUp:"), (void *)view_up, "v24@0:8@16");
	add(source, S("draggingSession:sourceOperationMaskForDraggingContext:"), (void *)source_mask, "Q32@0:8@16q24");
	add(source, S("draggingSession:endedAtPoint:operation:"), (void *)source_ended, "v48@0:8@16{CGPoint=dd}24Q40");
	enter(source);
}

static void open_window(void)
{
	Rect content = { 100, 100, 400, 300 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), content, 1 | 2 | 4 | 8, 2, 0);
	SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
	SEND(void, id)(window, S("setTitle:"), str("drag-probe"));
	Rect half = { 0, 0, 200, 300 };
	source_view = SEND(id, Rect)(SEND(id)(C("DragProbeSource"), S("alloc")), S("initWithFrame:"), half);
	target_view = SEND(id, Rect)(SEND(id)(C("DragProbeTarget"), S("alloc")), S("initWithFrame:"), half);
	id types[] = { text_type, url_type, files_type };
	id wanted = SEND(id, const id *, unsigned long)(C("NSArray"), S("arrayWithObjects:count:"), types, 3);
	SEND(void, id)(target_view, S("registerForDraggedTypes:"), wanted);
	SEND(void, id)(SEND(id)(window, S("contentView")), S("addSubview:"), source_view);
	SEND(void, id)(SEND(id)(window, S("contentView")), S("addSubview:"), target_view);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(1.5);
	lay_out();
}

/* the peer drags from its window over the view and lets go there, or back over its own window */
static void peer_drags(const char *mime, const char *data, int accepts, int leaves)
{
	forget();
	takes = accepts;
	start_peer("source", mime, data);
	point_at(PEER_X + 5, 500);
	point_at(PEER_X, 500);
	button(1);
	glide(PEER_X, TARGET_X);
	if (leaves)
		glide(TARGET_X, PEER_X);
	button(0);
	pump(1.0);
}

/* the view starts a drag and lets go at x */
static void view_drags(int from, int to)
{
	forget();
	takes = 1;
	point_at(from + 5, 500);
	point_at(from, 500);
	armed = 1;
	button(1);
	point_at(from + 15, 500);
	glide(from + 15, to);
	button(0);
	pump(1.0);
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "peer"))
		return drag_peer(argc - 2, argv + 2);

	char detail[512];
	open_app();
	make_input_devices();
	open_window();

	peer_drags("text/plain;charset=utf-8", "from-the-peer", 1, 0);
	snprintf(detail, sizeof detail, "heard=%s text=%s mask=%lu inside=%d", heard, dropped_text, dropped_mask,
	    dropped_inside);
	result("foreign-drop-delivered", heard_is("PDC"), detail);
	result("foreign-drop-text", !strcmp(dropped_text, "from-the-peer"), detail);
	result("foreign-drop-mask-and-location", (dropped_mask & COPY) && dropped_inside, detail);
	snprintf(detail, sizeof detail, "dragging=%d performed=%d finished=%d", peer_said("PEER dragging"),
	    peer_said("PEER performed"), peer_said("PEER finished 1"));
	result("foreign-source-told-finished", peer_said("PEER finished 1"), detail);
	stop_peer();

	peer_drags("text/plain;charset=utf-8", "refused", 0, 0);
	snprintf(detail, sizeof detail, "heard=%s cancelled=%d", heard, peer_said("PEER cancelled"));
	result("refused-drop-not-performed", heard_is("X") && peer_said("PEER cancelled"), detail);
	stop_peer();

	peer_drags("text/plain;charset=utf-8", "left", 1, 1);
	snprintf(detail, sizeof detail, "heard=%s cancelled=%d", heard, peer_said("PEER cancelled"));
	result("leave-without-drop", heard_is("X"), detail);
	stop_peer();

	forget();
	takes = 2;
	start_peer("source", "text/plain;charset=utf-8", "late-answer");
	point_at(PEER_X + 5, 500);
	point_at(PEER_X, 500);
	button(1);
	point_at(TARGET_X, 500);
	pump(1.5);
	button(0);
	pump(1.0);
	snprintf(detail, sizeof detail, "heard=%.60s updates=%d text=%s", heard, updates, dropped_text);
	result("destination-asked-while-pointer-rests", !strcmp(dropped_text, "late-answer"), detail);
	stop_peer();

	peer_drags("text/uri-list", "file:///tmp/drag%20probe.txt\r\n", 1, 0);
	snprintf(detail, sizeof detail, "heard=%.60s path=%s", heard, dropped_path);
	result("uri-list-is-a-file-name", !strcmp(dropped_path, "/tmp/drag probe.txt"), detail);
	stop_peer();

	start_peer("target", "text/plain;charset=utf-8", 0);
	view_drags(SOURCE_X, PEER_X);
	snprintf(detail, sizeof detail, "begun=%d ends=%d operation=%lu in-begin=%d downs=%d ups=%d entered=%d got=%d",
	    begun, ends, ended_operation, ended_in_begin, downs, ups, peer_said("PEER entered"),
	    peer_said("PEER got from-appkit"));
	result("source-to-another-client", peer_said("PEER got from-appkit") && ends == 1 && ended_operation == COPY,
	    detail);
	result("source-end-comes-after-begin", begun == 1 && !ended_in_begin, detail);
	result("session-takes-the-mouse-up", downs == 1 && ups == 0, detail);
	stop_peer();

	start_peer("refuse", 0, 0);
	view_drags(SOURCE_X, PEER_X);
	snprintf(detail, sizeof detail, "begun=%d ends=%d operation=%lu", begun, ends, ended_operation);
	result("source-refused-ends-with-none", begun == 1 && ends == 1 && ended_operation == 0, detail);
	stop_peer();

	/* without a peer the window has the whole output */
	view_drags(SOURCE_X * 2, TARGET_X * 2);
	snprintf(detail, sizeof detail, "heard=%.60s text=%s ends=%d operation=%lu ups=%d", heard, dropped_text, ends,
	    ended_operation, ups);
	result("drag-within-the-program",
	    heard_is("PDC") && !strcmp(dropped_text, "from-appkit") && ends == 1 && ended_operation == COPY && ups == 0,
	    detail);

	forget();
	begin_drag(source_view, 0);
	int inside = ends;
	pump(0.5);
	snprintf(detail, sizeof detail, "begun=%d inside=%d ends=%d operation=%lu", begun, inside, ends, ended_operation);
	result("drag-without-a-press-ends-at-once", begun == 1 && inside == 0 && ends == 1 && ended_operation == 0, detail);

	if (failed)
		printf("PROBE-FAIL wayland-drag: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK wayland-drag: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
