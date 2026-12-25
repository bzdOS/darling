/* pasteboard-probe: the general pasteboard holds what is written to it, and it is the clipboard of the compositor:
 * what one program copies another pastes. The probe starts itself again as that other program: once as a second
 * AppKit program, and once as a bare Wayland client (clipboard-peer.h), which shows the MIME types and bytes on the
 * wire. They tell each other over pipes what they have done, and run their event loops while they wait: a selection
 * is sent by its owner when another program asks for it.
 * Needs a Wayland compositor with a clipboard, ext_data_control_v1 and the virtual input of virtual-input.h, as sway
 * under the window gate.
 * The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "PASTEBOARD <case> ok|FAIL" and then "PROBE-OK pasteboard: N cases" or "PROBE-FAIL pasteboard: F of N cases
 * failed"; exit code 0 / 1. A program that dies on the way prints no verdict. */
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

extern int _NSGetExecutablePath(char *, uint32_t *);
extern char **environ;

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double w, h; } Size;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, run_mode, window, board;
static id text_type, html_type;
static int failed, total;
/* what the owner of a promise was asked and told */
static int asked, lost;
static id promised_string;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL pasteboard: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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
#include "clipboard-peer.h"

static id str(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static int equal(id a, id b)
{
	return a && b && SEND(signed char, id)(a, S("isEqual:"), b);
}

/* a text no part of which looks like another, longer than the buffer of a pipe */
static id long_text(size_t length, int seed)
{
	char *bytes = malloc(length + 1);
	uint32_t state = seed;
	for (size_t i = 0; i < length; i++) {
		state = state * 1103515245 + 12345;
		bytes[i] = 'a' + (state >> 16) % 26;
	}
	bytes[length] = 0;
	id text = str(bytes);
	free(bytes);
	return text;
}

static double seconds(void)
{
	return SEND(double)(SEND(id)(C("NSProcessInfo"), S("processInfo")), S("systemUptime"));
}

static void turn(void)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.05);
	id event = SEND(id, unsigned long, id, id, signed char)(app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"),
	    ~0UL, until, run_mode, 1);
	if (event)
		SEND(void, id)(app, S("sendEvent:"), event);
}

static void pump(double time)
{
	for (double end = seconds() + time; seconds() < end;)
		turn();
}

static int is_key(void) { return SEND(signed char)(window, S("isKeyWindow")); }

static long change_count(void) { return SEND(long)(board, S("changeCount")); }

static id string_of(id type) { return SEND(id, id)(board, S("stringForType:"), type); }

static int set_string(id string, id type)
{
	return SEND(signed char, id, id)(board, S("setString:forType:"), string, type);
}

static int has_type(id type)
{
	return SEND(signed char, id)(SEND(id)(board, S("types")), S("containsObject:"), type);
}

static id pair(id first, id second)
{
	id array = SEND(id)(C("NSMutableArray"), S("array"));
	SEND(void, id)(array, S("addObject:"), first);
	if (second)
		SEND(void, id)(array, S("addObject:"), second);
	return array;
}

static long declare(id types, id owner)
{
	return SEND(long, id, id)(board, S("declareTypes:owner:"), types, owner);
}

static long clear(void) { return SEND(long)(board, S("clearContents")); }

static void provide(id self, SEL cmd, id sender, id type)
{
	asked++;
	SEND(signed char, id, id)(sender, S("setString:forType:"), promised_string, type);
}

static void changed_owner(id self, SEL cmd, id sender) { lost++; }

static id owner;

static void result(const char *who, const char *name, int ok)
{
	printf("%s %s %s\n", who, name, ok ? "ok" : "FAIL");
	fflush(stdout);
}

static void check(const char *name, int ok)
{
	result("PASTEBOARD", name, ok);
	total++;
	failed += !ok;
}

static id named(id name)
{
	return SEND(id, id)(C("NSPasteboard"), S("pasteboardWithName:"), name);
}

/* every name has a board the display makes itself; asking NSPasteboard for it again would have no end */
static int holds_a_string(id found, id text)
{
	id before = board;
	board = found;
	int ok = found != 0;
	if (ok) {
		clear();
		ok = set_string(text, text_type) && equal(string_of(text_type), text);
	}
	board = before;
	return ok;
}

static void check_named(const char *what, const char *name)
{
	id found = named(str(name));
	check(what, found != board && found == named(str(name)) && holds_a_string(found, str(name)));
}

static void open_app(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	text_type = *(id *)need(appkit, "NSPasteboardTypeString");
	html_type = *(id *)need(appkit, "NSPasteboardTypeHTML");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	SEND(id)(C("NSObject"), S("class"));
	id owner_class = allocate_class(C("NSObject"), "PasteboardProbeOwner", 0);
	add_method(owner_class, S("pasteboard:provideDataForType:"), (void *)provide, "v32@0:8@16@24");
	add_method(owner_class, S("pasteboardChangedOwner:"), (void *)changed_owner, "v24@0:8@16");
	register_class(owner_class);
	owner = SEND(id)(SEND(id)(C("PasteboardProbeOwner"), S("alloc")), S("init"));
}

static void open_window(void)
{
	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));
	Rect content = { 100, 100, 300, 200 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), content, 1 | 2 | 4, 2, 0);
	SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	for (double end = seconds() + 10; !is_key() && seconds() < end;)
		turn();
	if (!is_key())
		die("the window did not get the keyboard");
	/* the focus is followed by the offer of the selection */
	pump(0.3);
}

/* ---- the other program ---- */

/* one byte from the first program, the event loop running meanwhile */
static int told(int fd, double limit)
{
	struct pollfd in = { .fd = fd, .events = POLLIN };
	char byte;
	for (double end = seconds() + limit; seconds() < end; turn()) {
		if (poll(&in, 1, 0) > 0)
			return read(fd, &byte, 1) == 1;
	}
	return 0;
}

static int other_program(void)
{
	open_app();
	open_window();
	board = SEND(id)(C("NSPasteboard"), S("generalPasteboard"));

	id copied = long_text(1 << 20, 1);
	id got = 0;
	for (double end = seconds() + 10; !equal(got, copied) && seconds() < end; turn())
		got = string_of(text_type);
	result("OTHER", "reads-a-megabyte-of-text", equal(got, copied));
	result("OTHER", "reads-the-html-beside-it", equal(string_of(html_type), str("<p>from the first</p>")));
	result("OTHER", "gets-nothing-of-a-selection-too-large",
	    has_type(str("org.example.large")) && !SEND(id, id)(board, S("dataForType:"), str("org.example.large")));
	/* the owner lived through a reader that closed its end early */
	result("OTHER", "reads-again-from-the-same-owner", equal(string_of(text_type), copied));

	promised_string = long_text(300000, 2);
	declare(pair(text_type, html_type), owner);
	result("OTHER", "copies-with-the-focus", set_string(str("<i>from the other</i>"), html_type));
	pump(0.5);
	SEND(void)(window, S("close"));
	for (double end = seconds() + 10; is_key() && seconds() < end;)
		turn();
	pump(0.3);
	printf("OTHER copied\n");
	fflush(stdout);

	if (!told(0, 30))
		return 1;
	/* asked for by the first program only, never while this one had no one to send to */
	result("OTHER", "is-asked-for-the-promised-text", asked == 1);
	int refused = !SEND(signed char, id, id)(board, S("setData:forType:"),
	    SEND(id, id, unsigned long)(C("NSData"), S("dataWithBytes:length:"), (id) "late", 4), str("org.example.late"));
	result("OTHER", "is-refused-a-copy-without-the-focus", refused);
	return 0;
}

/* ---- the first program ---- */

/* this program again, its stdout in *from and, if asked for, its stdin from *to */
static pid_t start(const char *const *what, int *to, int *from)
{
	int down[2] = { -1, -1 }, up[2];
	static char path[1024];
	uint32_t path_size = sizeof path;
	if ((to && pipe(down)) || pipe(up) || _NSGetExecutablePath(path, &path_size))
		die("cannot prepare the other program");
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	if (to) {
		posix_spawn_file_actions_adddup2(&actions, down[0], 0);
		posix_spawn_file_actions_addclose(&actions, down[0]);
		posix_spawn_file_actions_addclose(&actions, down[1]);
		/* no later child may keep it open: its end is how this one is told to go */
		fcntl(down[1], F_SETFD, FD_CLOEXEC);
	}
	posix_spawn_file_actions_adddup2(&actions, up[1], 1);
	posix_spawn_file_actions_addclose(&actions, up[0]);
	posix_spawn_file_actions_addclose(&actions, up[1]);
	char *arguments[8] = { path };
	for (int i = 0; i < 6 && what[i]; i++)
		arguments[i + 1] = (char *)what[i];
	pid_t child;
	if (posix_spawn(&child, path, &actions, NULL, arguments, environ))
		die("cannot start the other program");
	posix_spawn_file_actions_destroy(&actions);
	if (to) {
		close(down[0]);
		*to = down[1];
	}
	close(up[1]);
	*from = up[0];
	return child;
}

/* the status of a child that ends within the limit, the event loop running; a child that does not is killed */
static int end_of(pid_t child, double limit)
{
	int status = 0;
	pid_t ended = 0;
	for (double end = seconds() + limit; !ended && seconds() < end; turn())
		ended = waitpid(child, &status, WNOHANG);
	if (!ended) {
		kill(child, SIGKILL);
		waitpid(child, &status, 0);
	}
	return status;
}

static char heard[16384];
static size_t heard_length;

/* takes what the other program has printed; a whole line is printed on */
static void listen_to(int fd)
{
	struct pollfd in = { .fd = fd, .events = POLLIN };
	static size_t printed;
	while (heard_length < sizeof heard - 1 && poll(&in, 1, 0) > 0) {
		ssize_t n = read(fd, heard + heard_length, sizeof heard - 1 - heard_length);
		if (n <= 0)
			break;
		heard_length += n;
		heard[heard_length] = 0;
	}
	for (char *end; (end = strchr(heard + printed, '\n')); printed = end + 1 - heard)
		printf("%.*s\n", (int)(end - heard - printed), heard + printed);
	fflush(stdout);
}

static int said(const char *line)
{
	return strstr(heard, line) != 0;
}

static void check_other(const char *name, const char *line)
{
	char ok[128];
	snprintf(ok, sizeof ok, "OTHER %s ok\n", line);
	check(name, said(ok));
}

static void two_programs(void)
{
	id copied = long_text(1 << 20, 1);
	id large = SEND(id, unsigned long)(C("NSMutableData"), S("dataWithLength:"), 65UL << 20);
	clear();
	int written = set_string(copied, text_type);
	written &= set_string(str("<p>from the first</p>"), html_type);
	written &= SEND(signed char, id, id)(board, S("setData:forType:"), large, str("org.example.large"));
	check("a-copy-with-the-focus-is-accepted", written);
	pump(0.5);
	long before = change_count();

	int to_other, from_other;
	pid_t other = start((const char *[]){ "other", 0 }, &to_other, &from_other);

	for (double end = seconds() + 40; !said("OTHER copied\n") && seconds() < end; turn())
		listen_to(from_other);

	id wanted = long_text(300000, 2);
	id got = 0;
	for (double end = seconds() + 10; !equal(got, wanted) && seconds() < end; turn())
		got = string_of(text_type);
	check("what-another-program-copied-is-pasted", equal(got, wanted));
	check("with-its-other-type", equal(string_of(html_type), str("<i>from the other</i>")));
	check("under-both-names-of-plain-text", has_type(str("NSStringPboardType")) &&
	    has_type(str("public.utf8-plain-text")));
	check("changeCount-grows-with-anothers-copy", change_count() > before);
	check("the-keyboard-came-back", is_key());

	int status = 0;
	/* a write to a program that has gone would end this one by a signal */
	pid_t ended = waitpid(other, &status, WNOHANG);
	if (!ended && write(to_other, "g", 1) != 1)
		die("cannot tell the other program");
	for (double end = seconds() + 20; !ended && seconds() < end; turn()) {
		ended = waitpid(other, &status, WNOHANG);
		listen_to(from_other);
	}
	if (!ended) {
		kill(other, SIGKILL);
		waitpid(other, &status, 0);
	}
	listen_to(from_other);
	close(to_other);
	close(from_other);

	check_other("what-this-program-copied-reaches-another", "reads-a-megabyte-of-text");
	check_other("with-the-html-beside-it", "reads-the-html-beside-it");
	check_other("a-selection-too-large-is-not-cut-short", "gets-nothing-of-a-selection-too-large");
	check_other("a-reader-that-leaves-early-ends-nothing", "reads-again-from-the-same-owner");
	check_other("the-other-program-copies", "copies-with-the-focus");
	check_other("a-promise-is-asked-for-by-the-reader", "is-asked-for-the-promised-text");
	check_other("a-copy-without-the-focus-is-refused", "is-refused-a-copy-without-the-focus");
}

/* ---- the client that is no AppKit program ---- */

/* what the peer prints for a command, this program serving meanwhile what it asks for */
static const char *peer_says(const char *command, const char *mime)
{
	static char said_by_peer[4096];
	int from;
	pid_t peer = start((const char *[]){ "peer", command, mime, 0 }, 0, &from);
	size_t length = 0;
	ssize_t got = 1;
	struct pollfd in = { .fd = from, .events = POLLIN };
	for (double end = seconds() + 15; got > 0 && seconds() < end; turn())
		while (got > 0 && poll(&in, 1, 0) > 0)
			if ((got = read(from, said_by_peer + length, sizeof said_by_peer - 1 - length)) > 0)
				length += got;
	said_by_peer[length] = 0;
	close(from);
	end_of(peer, 5);
	return said_by_peer;
}

/* a peer that owns the selection until *stop is closed or another takes it. The event loop runs while it starts,
 * unless this program is to stay unaware of it. */
static pid_t peer_serves(const char *const *what, int *stop, int running)
{
	int from;
	pid_t peer = start(what, stop, &from);
	struct pollfd in = { .fd = from, .events = POLLIN };
	for (double end = seconds() + 15; running && poll(&in, 1, 0) <= 0 && seconds() < end;)
		turn();
	char line[64];
	if (poll(&in, 1, running ? 0 : 15000) <= 0 || read(from, line, sizeof line) <= 0)
		printf("PASTEBOARD the peer did not start to serve\n");
	close(from);
	return peer;
}

static pid_t peer_copies(const char *mime, const char *text, int *stop)
{
	return peer_serves((const char *[]){ "peer", "copy", mime, text, 0 }, stop, 1);
}

static void pasted(const char *name, const char *mime, const char *wanted)
{
	const char *got = peer_says("paste", mime);
	if (strcmp(got, wanted))
		printf("PASTEBOARD the peer got for %s: %.200s\n", mime, got);
	check(name, !strcmp(got, wanted));
}

/* A compositor takes a selection only with a serial newer than the selection's: after another client's copy the
 * program needs an event of input, here a click in its window. */
static void click(void)
{
	move_pointer(500, 500);
	for (int down = 1; down >= 0; down--) {
		union wl_argument args[3];
		args[0].u = input_time += 10;
		args[1].u = 272; /* BTN_LEFT */
		args[2].u = down;
		marshal(virtual_pointer, 2, 0, 1, 0, args);
		marshal(virtual_pointer, 4, 0, 1, 0, args);
	}
	flush(wl);
	pump(0.5);
}

static void copy_with_a_click(id text)
{
	click();
	clear();
	set_string(text, text_type);
}

/* ---- a clipboard manager, a type that holds nothing, a copy that comes late ---- */
static void others_in_between(void)
{
	id kept = str("kept by a manager \xc3\xa9");
	copy_with_a_click(kept);
	pump(0.5);
	long before = change_count();
	int stop;
	pid_t peer = peer_serves((const char *[]){ "peer", "keep", 0 }, &stop, 1);
	pump(0.5);
	/* the manager repeats every type, the one that names this program's offers too */
	check("a-copy-a-clipboard-manager-took-over-is-still-pasted",
	    strstr(peer_says("types", 0), "application/x-darling-pasteboard-") != 0 && change_count() > before &&
	    equal(string_of(text_type), kept));
	close(stop);
	end_of(peer, 5);

	peer = peer_serves((const char *[]){ "peer", "copy", "text/uri-list", "http://example.org/a\r\n",
	    "text/plain;charset=utf-8", "http://example.org/a", 0 }, &stop, 1);
	id found = 0;
	for (double end = seconds() + 5; SEND(unsigned long)(found, S("count")) != 1 && seconds() < end; turn())
		found = SEND(id, id, id)(board, S("readObjectsForClasses:options:"), pair(C("NSURL"), C("NSString")), 0);
	check("a-list-without-files-gives-way-to-the-text", SEND(unsigned long)(found, S("count")) == 1 &&
	    equal(SEND(id, unsigned long)(found, S("objectAtIndex:"), 0), str("http://example.org/a")));
	close(stop);
	end_of(peer, 5);

	/* Another client takes the clipboard and this program writes before it has read of that. Whatever the
	 * compositor makes of the late copy, the program and the others see the same afterwards. */
	copy_with_a_click(str("before the other"));
	pump(0.5);
	peer = peer_serves((const char *[]){ "peer", "copy", "text/plain;charset=utf-8", "taken meanwhile", 0 }, &stop, 0);
	set_string(str("copied late"), text_type);
	pump(0.5);
	const char *others = peer_says("paste", "text/plain;charset=utf-8");
	check("a-late-copy-leaves-the-program-and-others-agreed", others[0] && equal(string_of(text_type), str(others)));
	close(stop);
	end_of(peer, 5);
}

static void another_client(void)
{
	clear();
	set_string(str("for another client \xc3\xa9\xe2\x82\xac"), text_type);
	set_string(str("<b>and its markup</b>"), html_type);
	pump(0.5);
	const char *types = peer_says("types", 0);
	check("another-client-is-offered-the-usual-types", strstr(types, "text/plain;charset=utf-8\n") &&
	    strstr(types, "UTF8_STRING\n") && strstr(types, "text/html\n"));
	pasted("another-client-pastes-the-text", "text/plain;charset=utf-8", "for another client \xc3\xa9\xe2\x82\xac");
	pasted("another-client-pastes-the-markup", "text/html", "<b>and its markup</b>");

	id one = SEND(id, id)(C("NSURL"), S("fileURLWithPath:"), str("/tmp/a file"));
	id two = SEND(id, id)(C("NSURL"), S("fileURLWithPath:"), str("/tmp/another"));
	clear();
	SEND(signed char, id)(board, S("writeObjects:"), pair(one, two));
	pump(0.5);
	pasted("another-client-gets-files-as-a-uri-list", "text/uri-list",
	    "file:///tmp/a%20file\r\nfile:///tmp/another\r\n");

	promised_string = str("never needed");
	declare(pair(text_type, 0), owner);
	pump(0.5);
	lost = 0;
	long before = change_count();
	int stop;
	pid_t peer = peer_copies("text/plain;charset=utf-8", "from another client \xc3\xa9", &stop);
	id wanted = str("from another client \xc3\xa9");
	for (double end = seconds() + 5; !(lost && equal(string_of(text_type), wanted)) && seconds() < end;)
		turn();
	check("an-owner-hears-that-another-client-took-the-clipboard", lost == 1);
	check("what-another-client-copies-is-pasted", equal(string_of(text_type), wanted) && change_count() > before);
	close(stop);
	end_of(peer, 5);

	peer = peer_copies("text/uri-list",
	    "# comment\r\nfile:///tmp/from%20outside\r\nhttp://example.org/\r\nfile:///tmp/second\r\n", &stop);
	id urls = 0;
	for (double end = seconds() + 5; SEND(unsigned long)(urls, S("count")) != 2 && seconds() < end; turn())
		urls = SEND(id, id, id)(board, S("readObjectsForClasses:options:"), pair(C("NSURL"), 0), 0);
	check("files-another-client-copied-are-read", SEND(unsigned long)(urls, S("count")) == 2 &&
	    equal(SEND(id)(SEND(id, unsigned long)(urls, S("objectAtIndex:"), 0), S("absoluteString")),
		str("file:///tmp/from%20outside")));
	close(stop);
	end_of(peer, 5);
}

/* ---- an image copied and pasted, including by a bare Wayland client ---- */

/* A 2x2 PNG with four different colours: red, green, blue and yellow. */
static const unsigned char picture_png[] = {
	0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
	0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
	0x08, 0x06, 0x00, 0x00, 0x00, 0x72, 0xb6, 0x0d, 0x24, 0x00, 0x00, 0x00,
	0x14, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0,
	0x1f, 0x0c, 0x81, 0x34, 0x10, 0x30, 0xfc, 0x07, 0x00, 0x47, 0xca, 0x08,
	0xf8, 0x8b, 0x4e, 0x43, 0x85, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
	0x44, 0xae, 0x42, 0x60, 0x82,
};

static double component(id color, const char *name)
{
	return SEND(double)(color, S(name));
}

static int same_color(id a, id b)
{
	const char *parts[] = { "redComponent", "greenComponent", "blueComponent", "alphaComponent" };
	if (!a || !b)
		return 0;
	for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
		double d = component(a, parts[i]) - component(b, parts[i]);
		if ((d < 0 ? -d : d) > 0.02)
			return 0;
	}
	return 1;
}

static id color_rgb(double r, double g, double b)
{
	return SEND(id, double, double, double, double)(C("NSColor"),
	    S("colorWithDeviceRed:green:blue:alpha:"), r, g, b, 1.0);
}

static int same_picture(id image)
{
	Size size = SEND(Size)(image, S("size"));
	id reps = SEND(id)(image, S("representations"));
	if (size.w != 2 || size.h != 2 || SEND(unsigned long)(reps, S("count")) != 1)
		return 0;
	id rep = SEND(id, unsigned long)(reps, S("objectAtIndex:"), 0);
	const int xs[] = { 0, 1, 0, 1 }, ys[] = { 0, 0, 1, 1 };
	const double rgb[4][3] = { {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0} };
	for (size_t i = 0; i < 4; i++) {
		id got = SEND(id, long, long)(rep, S("colorAtX:y:"), xs[i], ys[i]);
		id want = color_rgb(rgb[i][0], rgb[i][1], rgb[i][2]);
		if (!same_color(got, want))
			return 0;
	}
	return 1;
}

/* START_PROBE_TRANSLUCENT_IMAGES */
/* the colour of a picture's first pixel */
static id first_pixel(id rep)
{
	return rep ? SEND(id, long, long)(rep, S("colorAtX:y:"), 0, 0) : 0;
}

/* writes the image, leaves only its PNG on the board and reads that back */
static id first_pixel_of_the_copy(id image)
{
	id png_type = str("public.png");
	clear();
	SEND(signed char, id)(board, S("writeObjects:"), pair(image, 0));
	id png = SEND(id, id)(board, S("dataForType:"), png_type);
	if (!png)
		return 0;
	clear();
	SEND(signed char, id, id)(board, S("setData:forType:"), png, png_type);
	id copy = SEND(id, id)(SEND(id)(C("NSImage"), S("alloc")), S("initWithPasteboard:"), board);
	id reps = copy ? SEND(id)(copy, S("representations")) : 0;
	return reps && SEND(unsigned long)(reps, S("count")) == 1
	    ? first_pixel(SEND(id, unsigned long)(reps, S("objectAtIndex:"), 0)) : 0;
}

static id image_of(id rep)
{
	Size size = { 2, 2 };
	id image = SEND(id, Size)(SEND(id)(C("NSImage"), S("alloc")), S("initWithSize:"), size);
	if (rep)
		SEND(void, id)(image, S("addRepresentation:"), rep);
	return image;
}

/* half transparent orange, drawn by AppKit or given as the blue-first premultiplied bytes of a CGImage */
static void translucent_image_checks(void)
{
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW);
	void *cg = dlopen(FW "CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW);
	if (!appkit || !cg)
		die("cannot load the frameworks");
	void (*fill)(Rect) = need(appkit, "NSRectFill");
	id space_name = *(id *)need(appkit, "NSDeviceRGBColorSpace");
	id (*provider_of)(void *, const void *, size_t, void *) = need(cg, "CGDataProviderCreateWithData");
	id (*image_of_bytes)(size_t, size_t, size_t, size_t, size_t, id, uint32_t, id, const void *, int, int) =
	    need(cg, "CGImageCreate");
	id (*device_rgb)(void) = need(cg, "CGColorSpaceCreateDeviceRGB");
	id orange = SEND(id, double, double, double, double)(C("NSColor"),
	    S("colorWithDeviceRed:green:blue:alpha:"), 1.0, 0.5, 0.0, 0.5);

	id drawn = SEND(id, void *, int, int, int, int, signed char, signed char, id, int, int)(
	    SEND(id)(C("NSBitmapImageRep"), S("alloc")),
	    S("initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:"
	      "colorSpaceName:bytesPerRow:bitsPerPixel:"), 0, 2, 2, 8, 4, 1, 0, space_name, 0, 32);
	id before = SEND(id)(C("NSGraphicsContext"), S("currentContext"));
	SEND(void, id)(C("NSGraphicsContext"), S("setCurrentContext:"),
	    SEND(id, id)(C("NSGraphicsContext"), S("graphicsContextWithBitmapImageRep:"), drawn));
	SEND(void)(orange, S("set"));
	Rect all = { 0, 0, 2, 2 };
	fill(all);
	SEND(void, id)(C("NSGraphicsContext"), S("setCurrentContext:"), before);
	/* the alpha last, the colours multiplied by it */
	const unsigned char *bytes = SEND(const unsigned char *)(drawn, S("bitmapData"));
	check("a-bitmap-with-alpha-is-drawn-red-first",
	    bytes && bytes[0] >= 126 && bytes[0] <= 129 && bytes[1] >= 62 && bytes[1] <= 66 && bytes[2] <= 2 &&
	    bytes[3] >= 126 && bytes[3] <= 129);
	check("a-drawn-translucent-pixel-survives-a-copy", same_color(first_pixel_of_the_copy(image_of(drawn)), orange));

	/* blue, green, red, alpha, the colours multiplied by the alpha: the layout a browser hands over */
	static const unsigned char bgra[16] = {
		0, 64, 128, 128, 0, 64, 128, 128, 0, 64, 128, 128, 0, 64, 128, 128,
	};
	/* 2: premultiplied alpha first; 0x2000: 32-bit little endian */
	id image = image_of_bytes(2, 2, 8, 32, 8, device_rgb(), 2 | 0x2000,
	    provider_of(0, bgra, sizeof bgra, 0), 0, 0, 0);
	id blue_first = SEND(id, id)(SEND(id)(C("NSBitmapImageRep"), S("alloc")), S("initWithCGImage:"), image);
	check("the-colour-of-a-blue-first-image-is-straight", same_color(first_pixel(blue_first), orange));
	/* the planes of the decoded bitmap are red first, and its format says so (1: NSAlphaFirstBitmapFormat) */
	check("the-bitmap-of-a-blue-first-image-is-not-alpha-first",
	    (SEND(unsigned long)(blue_first, S("bitmapFormat")) & 1) == 0);
	check("a-blue-first-image-survives-a-copy",
	    same_color(first_pixel_of_the_copy(image_of(blue_first)), orange));

	id types = SEND(id, id)(image_of(0), S("writableTypesForPasteboard:"), board);
	check("an-image-without-a-representation-offers-no-type", SEND(unsigned long)(types, S("count")) == 0);
}
/* END_PROBE_TRANSLUCENT_IMAGES */

/* START_PROBE_OPAQUE_IMAGES */
/* writes the rep as a PNG and gives the first pixel of what is read back */
static id first_pixel_of_its_png(id rep)
{
	id properties = SEND(id)(C("NSDictionary"), S("dictionary"));
	/* 4: NSPNGFileType */
	id png = SEND(id, unsigned long, id)(rep, S("representationUsingType:properties:"), 4, properties);
	if (!png || !SEND(unsigned long)(png, S("length")))
		return 0;
	return first_pixel(SEND(id, id)(C("NSBitmapImageRep"), S("imageRepWithData:"), png));
}

/* images without alpha, as a browser hands over an opaque picture, and a gray one */
static void opaque_image_checks(void)
{
	void *cg = dlopen(FW "CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW);
	if (!cg)
		die("cannot load the frameworks");
	id (*provider_of)(void *, const void *, size_t, void *) = need(cg, "CGDataProviderCreateWithData");
	id (*image_of_bytes)(size_t, size_t, size_t, size_t, size_t, id, uint32_t, id, const void *, int, int) =
	    need(cg, "CGImageCreate");
	id (*device_rgb)(void) = need(cg, "CGColorSpaceCreateDeviceRGB");
	id (*device_gray)(void) = need(cg, "CGColorSpaceCreateDeviceGray");

	/* one orange pixel in each layout, the unused byte unlike any channel; 6: the unused byte named first,
	 * 5: named last; 0x2000 and 0x4000: the 32-bit byte orders, without either: the default one, which is big */
	static const struct {
		const char *name;
		uint32_t info;
		unsigned size;
		unsigned char pixel[4];
	} layouts[] = {
		{ "bgrx", 6 | 0x2000, 4, { 0, 128, 255, 64 } },
		{ "xbgr", 5 | 0x2000, 4, { 64, 0, 128, 255 } },
		{ "xrgb", 6 | 0x4000, 4, { 64, 255, 128, 0 } },
		{ "rgbx", 5 | 0x4000, 4, { 255, 128, 0, 64 } },
		{ "default-order-xrgb", 6, 4, { 64, 255, 128, 0 } },
		{ "default-order-rgbx", 5, 4, { 255, 128, 0, 64 } },
		{ "24-bit-rgb", 0, 3, { 255, 128, 0 } },
	};
	static unsigned char pixels[sizeof layouts / sizeof layouts[0]][16];
	id orange = color_rgb(1.0, 0.5, 0.0);
	char name[80];
	for (size_t i = 0; i < sizeof layouts / sizeof layouts[0]; i++) {
		unsigned size = layouts[i].size;
		for (unsigned p = 0; p < 4; p++)
			memcpy(pixels[i] + p * size, layouts[i].pixel, size);
		id image = image_of_bytes(2, 2, 8, 8 * size, 2 * size, device_rgb(), layouts[i].info,
		    provider_of(0, pixels[i], 4 * size, 0), 0, 0, 0);
		id rep = SEND(id, id)(SEND(id)(C("NSBitmapImageRep"), S("alloc")), S("initWithCGImage:"), image);
		snprintf(name, sizeof name, "an-opaque-%s-image-encodes-to-png", layouts[i].name);
		check(name, same_color(first_pixel_of_its_png(rep), orange));
		snprintf(name, sizeof name, "an-opaque-%s-image-gives-its-colour", layouts[i].name);
		check(name, same_color(SEND(id, long, long)(rep, S("colorAtX:y:"), 1, 1), orange));
	}

	/* 3x3: nine bytes, not a multiple of four. The guard bytes behind them must not turn up behind the bitmap */
	static unsigned char gray[16] = {
		128, 40, 70, 100, 130, 160, 190, 220, 250, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab, 0xab,
	};
	id image = image_of_bytes(3, 3, 8, 8, 3, device_gray(), 0, provider_of(0, gray, 9, 0), 0, 0, 0);
	id rep = SEND(id, id)(SEND(id)(C("NSBitmapImageRep"), S("alloc")), S("initWithCGImage:"), image);
	check("a-gray-image-encodes-to-png",
	    same_color(first_pixel_of_its_png(rep), color_rgb(128 / 255.0, 128 / 255.0, 128 / 255.0)));
	const unsigned char *data = SEND(const unsigned char *)(rep, S("bitmapData"));
	check("a-gray-bitmap-keeps-its-bytes", data && !memcmp(data, gray, 9));
	/* the block the allocator hands out for nine bytes has sixteen */
	int inside = data != 0;
	for (int i = 9; inside && i < 16; i++)
		inside = data[i] != 0xab;
	check("a-gray-bitmap-is-not-written-past-its-end", inside);
}
/* END_PROBE_OPAQUE_IMAGES */

/* START_PROBE_MADE_BITMAPS */
static id made_bitmap(int samples, signed char alpha, unsigned long format)
{
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW);
	if (!appkit)
		die("cannot load the frameworks");
	id space_name = *(id *)need(appkit, "NSDeviceRGBColorSpace");
	return SEND(id, void *, int, int, int, int, signed char, signed char, id, unsigned long, int, int)(
	    SEND(id)(C("NSBitmapImageRep"), S("alloc")),
	    S("initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:"
	      "colorSpaceName:bitmapFormat:bytesPerRow:bitsPerPixel:"), 0, 2, 2, 8, samples, alpha, 0, space_name, format,
	    0, 32);
}

/* 32-bit bitmaps a program makes: the components lie in their order, red first, and without alpha the last byte is
 * unused. 0x200: NSBitmapFormatThirtyTwoBitLittleEndian, the same pixel backwards */
static void made_bitmap_checks(void)
{
	static const struct {
		const char *name;
		int samples;
		signed char alpha;
		unsigned long format;
		unsigned char pixel[4];
	} made[] = {
		{ "rgb-bitmap", 3, 0, 0, { 255, 128, 0, 64 } },
		{ "rgba-bitmap", 4, 1, 0, { 255, 128, 0, 255 } },
		{ "little-endian-rgb-bitmap", 3, 0, 0x200, { 64, 0, 128, 255 } },
	};
	id orange = color_rgb(1.0, 0.5, 0.0);
	char name[80];
	for (size_t i = 0; i < sizeof made / sizeof made[0]; i++) {
		id rep = made_bitmap(made[i].samples, made[i].alpha, made[i].format);
		unsigned char *data = SEND(unsigned char *)(rep, S("bitmapData"));
		for (unsigned p = 0; data && p < 4; p++)
			memcpy(data + p * 4, made[i].pixel, 4);
		snprintf(name, sizeof name, "a-made-%s-encodes-to-png", made[i].name);
		check(name, data && same_color(first_pixel_of_its_png(rep), orange));
	}

	/* a colour set in a pixel, and one drawn into a bitmap with alpha, are stored in the order of the components */
	id painted = made_bitmap(4, 1, 0);
	SEND(void, id, long, long)(painted, S("setColor:atX:y:"), orange, 1, 1);
	const unsigned char *stored = SEND(const unsigned char *)(painted, S("bitmapData"));
	long at = stored ? SEND(long)(painted, S("bytesPerRow")) + 4 : 0;
	check("a-colour-set-in-a-bitmap-is-stored-red-first",
	    stored && stored[at] >= 253 && stored[at + 1] >= 126 && stored[at + 1] <= 128 && stored[at + 2] <= 2 &&
	    stored[at + 3] >= 253);

	/* and backwards in a little-endian one */
	painted = made_bitmap(3, 0, 0x200);
	SEND(void, id, long, long)(painted, S("setColor:atX:y:"), orange, 1, 1);
	stored = SEND(const unsigned char *)(painted, S("bitmapData"));
	at = stored ? SEND(long)(painted, S("bytesPerRow")) + 4 : 0;
	check("a-colour-set-in-a-little-endian-bitmap-is-stored-backwards",
	    stored && stored[at + 1] <= 2 && stored[at + 2] >= 126 && stored[at + 2] <= 128 && stored[at + 3] >= 253);

	id rep = made_bitmap(3, 0, 0);
	id context = SEND(id, id)(C("NSGraphicsContext"), S("graphicsContextWithBitmapImageRep:"), rep);
	if (context) {
		id before = SEND(id)(C("NSGraphicsContext"), S("currentContext"));
		void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW);
		void (*fill)(Rect) = need(appkit, "NSRectFill");
		SEND(void, id)(C("NSGraphicsContext"), S("setCurrentContext:"), context);
		SEND(void)(orange, S("set"));
		Rect all = { 0, 0, 2, 2 };
		fill(all);
		SEND(void, id)(C("NSGraphicsContext"), S("setCurrentContext:"), before);
	}
	const unsigned char *data = SEND(const unsigned char *)(rep, S("bitmapData"));
	check("a-bitmap-without-alpha-is-drawn-red-first",
	    context && data && data[0] >= 253 && data[1] >= 126 && data[1] <= 130 && data[2] <= 2);
}
/* END_PROBE_MADE_BITMAPS */

static void image_checks(void)
{
	id png_data = SEND(id, const void *, unsigned long)(C("NSData"),
	    S("dataWithBytes:length:"), picture_png, sizeof picture_png);
	id image = SEND(id, id)(SEND(id)(C("NSImage"), S("alloc")),
	    S("initWithData:"), png_data);
	check("an-image-is-made-from-png-bytes", image != 0 && same_picture(image));
	if (!image)
		return;

	id png_type = str("public.png"), tiff_type = str("public.tiff");
	clear();
	int written = SEND(signed char, id)(board, S("writeObjects:"), pair(image, 0));
	check("writeObjects-offers-png-and-tiff",
	    written && has_type(png_type) && has_type(tiff_type));
	if (!written)
		return;

	id from_pb = SEND(id, id)(SEND(id)(C("NSImage"), S("alloc")),
	    S("initWithPasteboard:"), board);
	check("initWithPasteboard-reads-the-image", from_pb != 0 && same_picture(from_pb));
	id objects = SEND(id, id, id)(board, S("readObjectsForClasses:options:"),
	    pair(C("NSImage"), 0), 0);
	check("readObjectsForClasses-gives-the-image",
	    SEND(unsigned long)(objects, S("count")) == 1 &&
	    same_picture(SEND(id, unsigned long)(objects, S("objectAtIndex:"), 0)));

	/* only PNG on the board, no TIFF at all */
	id only_png = SEND(id, id)(board, S("dataForType:"), png_type);
	clear();
	SEND(signed char, id, id)(board, S("setData:forType:"), only_png, png_type);
	id from_png = SEND(id, id)(SEND(id)(C("NSImage"), S("alloc")),
	    S("initWithPasteboard:"), board);
	check("only-png-on-the-board-is-read",
	    !has_type(tiff_type) && from_png != 0 && same_picture(from_png));

	clear();
	set_string(str("no image here"), text_type);
	check("text-only-is-not-an-image",
	    !SEND(signed char, id)(C("NSImage"), S("canInitWithPasteboard:"), board) &&
	    SEND(id, id)(SEND(id)(C("NSImage"), S("alloc")), S("initWithPasteboard:"), board) == 0);

	clear();
	SEND(signed char, id)(board, S("writeObjects:"), pair(image, 0));
	pump(0.5);
	const char *types = peer_says("types", 0);
	check("another-client-is-offered-image/png", strstr(types, "image/png\n") != 0);
	const char *got = peer_says("paste", "image/png");
	check("another-client-gets-the-png-signature", !memcmp(got, picture_png, 8));
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "peer"))
		return clipboard_peer(argc - 2, argv + 2);
	if (argc > 1 && !strcmp(argv[1], "other"))
		return other_program();
	open_app();
	make_input_devices();
	open_window();

	printf("PASTEBOARD asking for the general pasteboard\n");
	fflush(stdout);
	board = SEND(id)(C("NSPasteboard"), S("generalPasteboard"));
	check("the-general-pasteboard-is-there", board && board == named(str("NSGeneralPboard")));
	/* the keyboard of the compositor comes after the window: a copy is refused until then */
	for (double end = seconds() + 5; !set_string(str("first"), text_type) && seconds() < end;)
		turn();

	long first = change_count();
	clear();
	id hello = str("a line of text \xc3\xa9\xe2\x82\xac");
	int written = set_string(hello, text_type);
	check("a-string-written-is-read-back", written && equal(string_of(text_type), hello) && change_count() > first);
	check("under-its-other-name-too", equal(string_of(str("public.utf8-plain-text")), hello));

	long general = change_count();
	check_named("the-find-pasteboard", "NSFindPboard");
	check_named("the-drag-pasteboard", "NSDragPboard");
	check_named("the-font-pasteboard", "NSFontPboard");
	check_named("the-ruler-pasteboard", "NSRulerPboard");
	check_named("a-pasteboard-of-the-application", "org.example.probe.board");
	check("both-names-of-a-standard-pasteboard-are-one",
	    named(str("Apple CFPasteboard find")) == named(str("NSFindPboard")) &&
	    named(str("Apple CFPasteboard general")) == board);
	id first_unique = SEND(id)(C("NSPasteboard"), S("pasteboardWithUniqueName"));
	id second_unique = SEND(id)(C("NSPasteboard"), S("pasteboardWithUniqueName"));
	check("unique-pasteboards-are-apart", first_unique != second_unique &&
	    holds_a_string(first_unique, str("one")) && holds_a_string(second_unique, str("two")));
	check("the-others-leave-the-general-one-alone",
	    change_count() == general && equal(string_of(text_type), hello));
	long mine = change_count();
	pump(0.5);
	double since = seconds();
	/* the selection has come back to its own program by now */
	check("the-own-selection-is-read-without-waiting",
	    equal(string_of(text_type), hello) && seconds() - since < 1 && change_count() == mine);

	id item = SEND(id)(SEND(id)(C("NSPasteboardItem"), S("alloc")), S("init"));
	id plain = str("the plain one"), rich = str("<b>the rich one</b>");
	SEND(signed char, id, id)(item, S("setString:forType:"), plain, text_type);
	SEND(signed char, id, id)(item, S("setString:forType:"), rich, html_type);
	clear();
	written = SEND(signed char, id)(board, S("writeObjects:"), pair(item, 0));
	check("an-item-of-two-types-is-read-back",
	    written && equal(string_of(text_type), plain) && equal(string_of(html_type), rich));
	id items = SEND(id)(board, S("pasteboardItems"));
	id read_item = SEND(unsigned long)(items, S("count")) == 1 ? SEND(id, unsigned long)(items,
	    S("objectAtIndex:"), 0) : 0;
	check("as-one-item", read_item && equal(SEND(id, id)(read_item, S("stringForType:"), html_type), rich));
	id strings = SEND(id, id, id)(board, S("readObjectsForClasses:options:"), pair(C("NSString"), 0), 0);
	check("readObjectsForClasses-gives-the-string", SEND(unsigned long)(strings, S("count")) == 1 &&
	    equal(SEND(id, unsigned long)(strings, S("objectAtIndex:"), 0), plain));

	id one = SEND(id, id)(C("NSURL"), S("fileURLWithPath:"), str("/tmp/a file"));
	id two = SEND(id, id)(C("NSURL"), S("fileURLWithPath:"), str("/tmp/another"));
	clear();
	written = SEND(signed char, id)(board, S("writeObjects:"), pair(one, two));
	id urls = SEND(id, id, id)(board, S("readObjectsForClasses:options:"), pair(C("NSURL"), 0), 0);
	check("two-files-are-read-back", written && SEND(unsigned long)(urls, S("count")) == 2 &&
	    equal(SEND(id, unsigned long)(urls, S("objectAtIndex:"), 0), one) &&
	    equal(SEND(id, unsigned long)(urls, S("objectAtIndex:"), 1), two));

	promised_string = str("provided only when asked for");
	asked = lost = 0;
	declare(pair(text_type, 0), owner);
	pump(0.5);
	int quiet = !asked;
	check("a-lazy-owner-is-asked-when-read", quiet && equal(string_of(text_type), promised_string) && asked == 1);
	clear();
	check("an-owner-hears-that-it-lost-the-board", lost == 1);

	image_checks();
	translucent_image_checks();
	opaque_image_checks();
	made_bitmap_checks();
	two_programs();
	another_client();

	others_in_between();
	/* written with the keyboard, the window gone before the event loop ran: the copy still reaches others */
	copy_with_a_click(str("copied as the window closed"));
	SEND(void)(window, S("close"));
	pump(0.5);
	pasted("a-copy-made-as-the-window-closes-reaches-others", "text/plain;charset=utf-8", "copied as the window closed");
	if (failed)
		printf("PROBE-FAIL pasteboard: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK pasteboard: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
