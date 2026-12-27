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
typedef struct { double w, h; } Size;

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

#define PROBE_NEED_OUTPUT_SIZE 1
#include "virtual-input.h"
#include "drag-peer.h"
#include "probe-await.h"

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

static char heard[256]; /* E entered, U updated, X exited, P prepare, D perform, C conclude, n draggingEnded */
static char dropped_text[256], dropped_path[512];
static char icon_colors[8][32], icon_error[256];
static int icon_requests;
static unsigned long dropped_mask;
static int dropped_inside;
static int takes;          /* 0 none, 1 copy, 2 late copy, 3 refuse perform, 4 refuse prepare */
static int updates, icon_case; /* icon_case: 0 none, 1 four quarters, 2 two items with components */
static int downs, ups, begun, in_begin, ends, ended_in_begin, armed, drag_ended, drag_ended_early;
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
	if (takes == 3 || takes == 4)
		return COPY;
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
	return takes != 4;
}

static signed char view_perform(id self, SEL cmd, id info)
{
	(void)cmd;
	hear('D');
	if (takes == 3)
		return 0;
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

static void view_ended(id self, SEL cmd, id info)
{
	(void)self; (void)cmd; (void)info;
	if (!strchr(heard, 'D'))
		drag_ended_early = 1;
	drag_ended++;
	hear('n');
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

/* Images and components for the drag-icon cases, built through NSBitmapImageRep
 * the same way bitmap-draw-probe paints one. */
static void paint_rect(Rect r, double red, double green, double blue)
{
	id color = ((id (*)(id, SEL, double, double, double, double))msg)(
		C("NSColor"), S("colorWithCalibratedRed:green:blue:alpha:"), red, green, blue, 1.0);
	SEND(void)(color, S("set"));
	((void (*)(id, SEL, Rect))msg)(C("NSBezierPath"), S("fillRect:"), r);
}

static id paint_image(int w, int h, int quarters, double red, double green, double blue)
{
	id space = *(id *)dlsym(RTLD_DEFAULT, "NSDeviceRGBColorSpace");
	if (!space)
		space = str("NSDeviceRGBColorSpace");
	id rep = ((id (*)(id, SEL, void **, int, int, int, int, signed char, signed char,
			id, unsigned long, int, int))msg)(
		SEND(id)(C("NSBitmapImageRep"), S("alloc")),
		S("initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:colorSpaceName:bitmapFormat:bytesPerRow:bitsPerPixel:"),
		0, w, h, 8, 4, 1, 0, space, 0, 0, 32);
	if (!rep)
		return 0;
	Size size = { w, h };
	id image = SEND(id, Size)(SEND(id)(C("NSImage"), S("alloc")), S("initWithSize:"), size);
	SEND(void, id)(image, S("addRepresentation:"), rep);
	SEND(void, id)(image, S("lockFocusOnRepresentation:"), rep);
	if (quarters == 1) {
		Rect r = { 0, 0, w / 2.0, h / 2.0 };
		paint_rect(r, 0.0, 0.0, 1.0);
		r.x = w / 2.0;
		paint_rect(r, 1.0, 1.0, 0.0);
		r.x = 0; r.y = h / 2.0;
		paint_rect(r, 1.0, 0.0, 0.0);
		r.x = w / 2.0;
		paint_rect(r, 0.0, 1.0, 0.0);
	} else if (quarters == 2) {
		Rect r = { 0, 0, w / 2.0, h };
		paint_rect(r, 1.0, 0.0, 0.0);
		r.x = w / 2.0;
		paint_rect(r, 0.0, 1.0, 0.0);
	} else {
		Rect r = { 0, 0, w, h };
		paint_rect(r, red, green, blue);
	}
	SEND(void)(image, S("unlockFocus"));
	SEND(void)(rep, S("release"));
	return image;
}

/* the same quarters as paint_image, handed over as CGImageRef (O2Image) */
static id paint_cgimage(int w, int h, int quarters)
{
	id space = *(id *)dlsym(RTLD_DEFAULT, "NSDeviceRGBColorSpace");
	if (!space)
		space = str("NSDeviceRGBColorSpace");
	id rep = ((id (*)(id, SEL, void **, int, int, int, int, signed char, signed char,
			id, unsigned long, int, int))msg)(
		SEND(id)(C("NSBitmapImageRep"), S("alloc")),
		S("initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:colorSpaceName:bitmapFormat:bytesPerRow:bitsPerPixel:"),
		0, w, h, 8, 4, 1, 0, space, 0, 0, 32);
	if (!rep)
		return 0;
	Size size = { w, h };
	id image = SEND(id, Size)(SEND(id)(C("NSImage"), S("alloc")), S("initWithSize:"), size);
	SEND(void, id)(image, S("addRepresentation:"), rep);
	SEND(void, id)(image, S("lockFocusOnRepresentation:"), rep);
	if (quarters == 1) {
		Rect r = { 0, 0, w / 2.0, h / 2.0 };
		paint_rect(r, 0.0, 0.0, 1.0);
		r.x = w / 2.0;
		paint_rect(r, 1.0, 1.0, 0.0);
		r.x = 0; r.y = h / 2.0;
		paint_rect(r, 1.0, 0.0, 0.0);
		r.x = w / 2.0;
		paint_rect(r, 0.0, 1.0, 0.0);
	} else {
		Rect r = { 0, 0, w, h };
		paint_rect(r, 1.0, 0.0, 0.0);
	}
	SEND(void)(image, S("unlockFocus"));
	id cg = ((id (*)(id, SEL))msg)(rep, S("CGImage"));
	if (cg)
		SEND(id)(cg, S("retain"));
	SEND(void)(rep, S("release"));
	SEND(void)(image, S("release"));
	return cg;
}

static id make_component(id key, id contents, Rect frame)
{
	id c = ((id (*)(id, SEL, id))msg)(
		C("NSDraggingImageComponent"), S("draggingImageComponentWithKey:"), key);
	if (!c)
		return 0;
	((void (*)(id, SEL, id))msg)(c, S("setContents:"), contents);
	((void (*)(id, SEL, Rect))msg)(c, S("setFrame:"), frame);
	return c;
}

/* setDraggingFrame:contents: makes one image component for the item, in the
 * item's frame, so a drag of it also uses the components path. */
static void check_item_components(void)
{
	id writer = SEND(id)(SEND(id)(C("NSPasteboardItem"), S("alloc")), S("init"));
	id dragged = SEND(id, id)(SEND(id)(C("NSDraggingItem"), S("alloc")),
		S("initWithPasteboardWriter:"), writer);
	Rect frame = { 17, 23, 40, 30 };
	id image = paint_image(40, 30, 0, 1.0, 0.0, 0.0);
	SEND(void, Rect, id)(dragged, S("setDraggingFrame:contents:"), frame, image);
	id parts = SEND(id)(dragged, S("imageComponents"));
	unsigned long count = parts ? SEND(unsigned long)(parts, S("count")) : 0;
	id part = count == 1 ? SEND(id, unsigned long)(parts, S("objectAtIndex:"), 0) : 0;
	id key = part ? SEND(id)(part, S("key")) : 0;
	id part_contents = part ? SEND(id)(part, S("contents")) : 0;
	Rect component = { -1, -1, -1, -1 };
	if (part)
		((void (*)(Rect *, id, SEL))msg_stret)(&component, part, S("frame"));
	int ok = count == 1 && key && !strcmp(utf(key), "icon") &&
	         part_contents == image && component.x == 0 && component.y == 0 &&
	         component.w == frame.w && component.h == frame.h;
	char detail[256];
	snprintf(detail, sizeof detail,
	    "count=%lu key=%s contents=%d frame=%.0f,%.0f,%.0f,%.0f",
	    count, utf(key), part_contents == image,
	    component.x, component.y, component.w, component.h);
	result("dragged-item-components-filled", ok, detail);
	SEND(void)(dragged, S("release"));
	SEND(void)(image, S("release"));
	SEND(void)(writer, S("release"));
}

static id provider_lower, provider_upper, provider_key;

typedef id (^components_provider)(void);

static components_provider parts_provider(void)
{
	return ^{
		Rect lower = { 0, 0, 40, 20 }, upper = { 0, 20, 40, 20 };
		const id parts[] = {
			make_component(provider_key, provider_lower, lower),
			make_component(provider_key, provider_upper, upper),
		};
		return SEND(id, const id *, unsigned long)(C("NSArray"), S("arrayWithObjects:count:"), parts, 2);
	};
}

static void begin_drag(id self, id event)
{
	id item = SEND(id)(SEND(id)(C("NSPasteboardItem"), S("alloc")), S("init"));
	SEND(signed char, id, id)(item, S("setString:forType:"), str("from-appkit"), text_type);
	id dragged = SEND(id, id)(SEND(id)(C("NSDraggingItem"), S("alloc")), S("initWithPasteboardWriter:"), item);
	Rect frame = { 0, 0, 16, 16 };
	id contents = 0;
	if (icon_case && event) {
		Point where = ((Point (*)(id, SEL))msg)(event, S("locationInWindow"));
		Point local = ((Point (*)(id, SEL, Point, id))msg)(
			self, S("convertPoint:fromView:"), where, 0);
		frame.x = local.x - 20;
		frame.y = local.y - 20;
		frame.w = frame.h = 40;
	}
	if (icon_case == 1) {
		contents = paint_image(40, 40, 1, 0, 0, 0);
		SEND(void, Rect, id)(dragged, S("setDraggingFrame:contents:"), frame, contents);
		SEND(void)(contents, S("release"));
		id items = SEND(id, id)(C("NSArray"), S("arrayWithObject:"), dragged);
		in_begin = 1;
		id session = SEND(id, id, id, id)(self, S("beginDraggingSessionWithItems:event:source:"), items, event, self);
		in_begin = 0;
		begun += session != 0;
		return;
	}
	if (icon_case == 2) {
		SEND(void, Rect, id)(dragged, S("setDraggingFrame:contents:"), frame, 0);
		if (!provider_key)
			provider_key = str("icon");
		if (!provider_lower)
			provider_lower = paint_image(40, 20, 0, 0.0, 0.0, 1.0);
		if (!provider_upper)
			provider_upper = paint_image(40, 20, 0, 1.0, 0.0, 0.0);
		((void (*)(id, SEL, components_provider))msg)(
			dragged, S("setImageComponentsProvider:"), parts_provider());
		id second = SEND(id, id)(SEND(id)(C("NSDraggingItem"), S("alloc")),
			S("initWithPasteboardWriter:"), item);
		Rect second_frame = { frame.x + 60, frame.y, 40, 40 };
		id green = paint_image(40, 40, 0, 0.0, 1.0, 0.0);
		SEND(void, Rect, id)(second, S("setDraggingFrame:contents:"), second_frame, green);
		SEND(void)(green, S("release"));
		const id both[] = { dragged, second };
		id items = SEND(id, const id *, unsigned long)(C("NSArray"), S("arrayWithObjects:count:"), both, 2);
		in_begin = 1;
		id session = SEND(id, id, id, id)(self, S("beginDraggingSessionWithItems:event:source:"), items, event, self);
		in_begin = 0;
		begun += session != 0;
		return;
	}
	if (icon_case == 3) {
		Point at = { frame.x, frame.y };
		Size offset = { 13, -7 }; /* -dragImage: ignores offset in AppKit */
		id img = paint_image(40, 40, 1, 0, 0, 0);
		id board = SEND(id, id)(C("NSPasteboard"), S("pasteboardWithName:"), str("NSDragPboard"));
		((void (*)(id, SEL, id, Point, Size, id, id, id, signed char))msg)(
			self, S("dragImage:at:offset:event:pasteboard:source:slideBack:"),
			img, at, offset, event, board, self, 0);
		SEND(void)(img, S("release"));
		begun = 1;
		return;
	}
	if (icon_case == 4) {
		Point where = ((Point (*)(id, SEL))msg)(event, S("locationInWindow"));
		Point local = ((Point (*)(id, SEL, Point, id))msg)(
			self, S("convertPoint:fromView:"), where, 0);
		Rect wide = { local.x - 550, local.y - 20, 1100, 40 };
		id img = paint_image(1100, 40, 2, 0, 0, 0);
		SEND(void, Rect, id)(dragged, S("setDraggingFrame:contents:"), wide, img);
		SEND(void)(img, S("release"));
		id items = SEND(id, id)(C("NSArray"), S("arrayWithObject:"), dragged);
		in_begin = 1;
		id session = SEND(id, id, id, id)(self, S("beginDraggingSessionWithItems:event:source:"), items, event, self);
		in_begin = 0;
		begun += session != 0;
		return;
	}
	if (icon_case == 5) {
		contents = paint_cgimage(40, 40, 1);
		SEND(void, Rect, id)(dragged, S("setDraggingFrame:contents:"), frame, contents);
		SEND(void)(contents, S("release"));
		id items = SEND(id, id)(C("NSArray"), S("arrayWithObject:"), dragged);
		in_begin = 1;
		id session = SEND(id, id, id, id)(self, S("beginDraggingSessionWithItems:event:source:"), items, event, self);
		in_begin = 0;
		begun += session != 0;
		return;
	}
	SEND(void, Rect, id)(dragged, S("setDraggingFrame:contents:"), frame, contents);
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
	updates = downs = ups = begun = ends = ended_in_begin = armed = drag_ended = drag_ended_early = 0;
	for (int i = 0; i < 8; i++)
		icon_colors[i][0] = 0;
	icon_error[0] = 0;
	ended_operation = 99;
}

static int hear_count(char what)
{
	int n = 0;
	for (const char *p = heard; *p; p++)
		n += *p == what;
	return n;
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

/* the host gate answers a request file with one RGB triple per point */
static int icon_sample(int x, int y, const int offsets[][2], int count)
{
	const char *xdg = getenv("XDG_RUNTIME_DIR");
	if (!xdg || count > 8) {
		snprintf(icon_error, sizeof icon_error, "no XDG_RUNTIME_DIR or too many points");
		return 0;
	}
	char req[1024], resp[1024], tmp[1024];
	int n = ++icon_requests;
	snprintf(req, sizeof req, "/Volumes/SystemRoot%s/drag-icon-req-%d", xdg, n);
	snprintf(resp, sizeof resp, "/Volumes/SystemRoot%s/drag-icon-resp-%d", xdg, n);
	snprintf(tmp, sizeof tmp, "/Volumes/SystemRoot%s/.drag-icon-req-%d.tmp", xdg, n);
	FILE *f = fopen(tmp, "w");
	if (!f) {
		snprintf(icon_error, sizeof icon_error, "cannot write %s", tmp);
		return 0;
	}
	fprintf(f, "%d %d", x, y);
	for (int i = 0; i < count; i++)
		fprintf(f, " %d %d", offsets[i][0], offsets[i][1]);
	fputs("\n", f);
	if (fclose(f) || rename(tmp, req)) {
		snprintf(icon_error, sizeof icon_error, "cannot publish %s", req);
		unlink(tmp);
		return 0;
	}
	for (double end = seconds() + 25; seconds() < end; pump(0.1)) {
		f = fopen(resp, "r");
		if (f)
			break;
	}
	if (!f) {
		snprintf(icon_error, sizeof icon_error, "no answer to request %d", n);
		return 0;
	}
	for (int i = 0; i < count; i++) {
		icon_colors[i][0] = 0;
		if (!fgets(icon_colors[i], sizeof icon_colors[i], f))
			break;
		size_t len = strlen(icon_colors[i]);
		while (len && (icon_colors[i][len - 1] == '\n' || icon_colors[i][len - 1] == '\r'))
			icon_colors[i][--len] = 0;
	}
	fclose(f);
	if (!strncmp(icon_colors[0], "ERROR", 5)) {
		snprintf(icon_error, sizeof icon_error, "host: %s", icon_colors[0]);
		return 0;
	}
	return icon_colors[0][0] != 0;
}

static int is_quarter_color(const char *s)
{
	return !strcmp(s, "255,0,0") || !strcmp(s, "0,255,0") ||
	       !strcmp(s, "0,0,255") || !strcmp(s, "255,255,0");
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
	add(target, S("draggingEnded:"), (void *)view_ended, "v24@0:8@16");
	enter(target);
	id source = allocate(C("NSView"), "DragProbeSource", 0);
	add(source, S("mouseDown:"), (void *)view_down, "v24@0:8@16");
	add(source, S("mouseDragged:"), (void *)view_dragged, "v24@0:8@16");
	add(source, S("mouseUp:"), (void *)view_up, "v24@0:8@16");
	add(source, S("draggingSession:sourceOperationMaskForDraggingContext:"), (void *)source_mask, "Q32@0:8@16q24");
	add(source, S("draggingSession:endedAtPoint:operation:"), (void *)source_ended, "v48@0:8@16{CGPoint=dd}24Q40");
	add(source, S("draggedImage:endedAt:operation:"), (void *)source_ended, "v48@0:8@16{CGPoint=dd}24Q40");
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

/* the peer drags over the view, leaves back to its own window, returns and drops there */
static void peer_drags_back(const char *mime, const char *data)
{
	forget();
	takes = 1;
	start_peer("source", mime, data);
	point_at(PEER_X + 5, 500);
	point_at(PEER_X, 500);
	button(1);
	glide(PEER_X, TARGET_X);
	glide(TARGET_X, PEER_X);
	glide(PEER_X, TARGET_X);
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

static int ready_icon_end(void *ctx)
{
	(void)ctx;
	return drag_ended > 0 && ends > 0;
}

static void describe_icon_end(void *ctx, char *buf, size_t size)
{
	(void)ctx;
	snprintf(buf, size, "heard=%s ends=%d drag_ended=%d operation=%lu",
		heard, ends, drag_ended, ended_operation);
}

/* the destination gets -draggingEnded: and the source gets -endedAtPoint: only after the button is up */
static int finish_icon_drag(void)
{
	button(0);
	return probe_await("drag-icon drop, -draggingEnded: and source end",
		ready_icon_end, describe_icon_end, 0, 3000);
}

/* a drag with a picture under the pointer; the host samples several points
 * around it and answers by a request/response file pair; no peer means the
 * window spans the output, so source and target are at twice the peer layout */
static void icon_drags(int mode)
{
	char detail[512];
	forget();
	takes = 1;
	icon_case = mode;
	point_at(SOURCE_X * 2 + 5, 500);
	point_at(SOURCE_X * 2, 500);
	armed = 1;
	button(1);
	point_at(SOURCE_X * 2 + 15, 500);
	point_at(TARGET_X * 2, 500);
	int dx = output_width ? 1000 * 10 / output_width : 8;
	int dy = output_height ? 1000 * 10 / output_height : 14;
	int far = output_width ? 1000 * 30 / output_width : 23;
	int far_y = output_height ? 1000 * 30 / output_height : 43;
	int other = output_width ? 1000 * 60 / output_width : 47;
	int ok, waited;
	if (mode == 1 || mode == 3 || mode == 5) {
		const int offsets[][2] = { { 0, 0 }, { -dx, -dy }, { dx, -dy },
			{ -dx, dy }, { dx, dy }, { far, 0 } };
		ok = icon_sample(TARGET_X * 2, 500, offsets, 6);
		waited = finish_icon_drag();
		snprintf(detail, sizeof detail,
			"heard=%s colors=%s %s %s %s %s %s ends=%d error=%s",
			heard, icon_colors[0], icon_colors[1], icon_colors[2],
			icon_colors[3], icon_colors[4], icon_colors[5], ends, icon_error);
		result(mode == 1 ? "drag-icon-four-quarters" :
			mode == 3 ? "drag-icon-legacy-offset-ignored" :
			"drag-icon-cgimage-contents", ok && waited &&
			is_quarter_color(icon_colors[0]) &&
			!strcmp(icon_colors[1], "255,0,0") &&
			!strcmp(icon_colors[2], "0,255,0") &&
			!strcmp(icon_colors[3], "0,0,255") &&
			!strcmp(icon_colors[4], "255,255,0") &&
			!is_quarter_color(icon_colors[5]) && drag_ended == 1 &&
			ended_operation == COPY, detail);
	} else if (mode == 4) {
		const int offsets[][2] = { { 0, 0 }, { -dx, 0 }, { dx, 0 }, { 0, far_y } };
		ok = icon_sample(TARGET_X * 2, 500, offsets, 4);
		waited = finish_icon_drag();
		snprintf(detail, sizeof detail,
			"heard=%s colors=%s %s %s %s ends=%d error=%s",
			heard, icon_colors[0], icon_colors[1], icon_colors[2],
			icon_colors[3], ends, icon_error);
		result("drag-icon-shrunk-to-limit", ok && waited &&
			!strcmp(icon_colors[1], "255,0,0") &&
			!strcmp(icon_colors[2], "0,255,0") &&
			!strcmp(icon_colors[3], "0,0,0") && drag_ended == 1, detail);
	} else {
		const int offsets[][2] = { { 0, 0 }, { -dx, -dy }, { -dx, dy },
			{ other, 0 }, { far, 0 } };
		ok = icon_sample(TARGET_X * 2, 500, offsets, 5);
		waited = finish_icon_drag();
		snprintf(detail, sizeof detail,
			"heard=%s colors=%s %s %s %s %s ends=%d error=%s",
			heard, icon_colors[0], icon_colors[1], icon_colors[2],
			icon_colors[3], icon_colors[4], ends, icon_error);
		result("drag-icon-component-frames", ok && waited &&
			!strcmp(icon_colors[1], "255,0,0") &&
			!strcmp(icon_colors[2], "0,0,255") &&
			!strcmp(icon_colors[3], "0,255,0") &&
			strcmp(icon_colors[4], "0,255,0") && drag_ended == 1, detail);
	}
	icon_case = 0;
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "peer"))
		return drag_peer(argc - 2, argv + 2);

	char detail[512];
	open_app();
	make_input_devices();
	open_window();
	check_item_components();

	peer_drags("text/plain;charset=utf-8", "from-the-peer", 1, 0);
	snprintf(detail, sizeof detail, "heard=%s text=%s mask=%lu inside=%d ended=%d", heard, dropped_text,
	    dropped_mask, dropped_inside, drag_ended);
	result("foreign-drop-delivered", heard_is("PDCn") && drag_ended == 1, detail);
	result("foreign-drop-text", !strcmp(dropped_text, "from-the-peer"), detail);
	result("foreign-drop-mask-and-location", (dropped_mask & COPY) && dropped_inside, detail);
	snprintf(detail, sizeof detail, "dragging=%d performed=%d finished=%d", peer_said("PEER dragging"),
	    peer_said("PEER performed"), peer_said("PEER finished 1"));
	result("foreign-source-told-finished", peer_said("PEER finished 1"), detail);
	stop_peer();

	peer_drags("text/plain;charset=utf-8", "refused", 0, 0);
	/* the refused target sends only leave, as in leave-without-drop:
	   no drop is performed and -draggingEnded: is not sent to the source */
	snprintf(detail, sizeof detail, "heard=%s ended=%d cancelled=%d", heard, drag_ended,
	    peer_said("PEER cancelled"));
	result("refused-drop-not-performed", heard_is("X") && drag_ended == 0 &&
	    peer_said("PEER cancelled"), detail);
	stop_peer();

	/* the destination refuses in -prepareForDragOperation:, once, and can drag again */
	peer_drags("text/plain;charset=utf-8", "prepare-refused", 4, 0);
	snprintf(detail, sizeof detail, "heard=%s ended=%d cancelled=%d", heard, drag_ended,
	    peer_said("PEER cancelled"));
	result("prepare-refused-sends-dragging-ended", heard_is("Pn") && drag_ended == 1, detail);
	stop_peer();

	/* the destination refuses in -performDragOperation:, once, and can drag again */
	peer_drags("text/plain;charset=utf-8", "perform-refused", 3, 0);
	snprintf(detail, sizeof detail, "heard=%s ended=%d cancelled=%d", heard, drag_ended,
	    peer_said("PEER cancelled"));
	result("perform-refused-sends-dragging-ended", heard_is("PDn") && drag_ended == 1, detail);
	stop_peer();

	peer_drags("text/plain;charset=utf-8", "after-refusal", 1, 0);
	snprintf(detail, sizeof detail, "heard=%s text=%s ended=%d", heard, dropped_text, drag_ended);
	result("repeated-drag-after-refusal", heard_is("PDCn") && drag_ended == 1 &&
	    !strcmp(dropped_text, "after-refusal"), detail);
	stop_peer();

	peer_drags("text/plain;charset=utf-8", "left", 1, 1);
	snprintf(detail, sizeof detail, "heard=%s ended=%d cancelled=%d", heard, drag_ended,
	    peer_said("PEER cancelled"));
	result("leave-without-drop", heard_is("X") && drag_ended == 0 && drag_ended_early == 0, detail);
	stop_peer();

	/* the pointer leaves our view to the peer and returns within the same drag:
	   -draggingEnded: comes once, after the drop, not on the leave */
	peer_drags_back("text/plain;charset=utf-8", "back-again");
	snprintf(detail, sizeof detail, "heard=%s text=%s ended=%d early=%d", heard, dropped_text,
	    drag_ended, drag_ended_early);
	result("leave-and-return-ends-once", drag_ended == 1 && drag_ended_early == 0 &&
	    !strcmp(dropped_text, "back-again") && hear_count('E') == 2 &&
	    hear_count('X') == 1 && hear_count('n') == 1, detail);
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
	    heard_is("PDCn") && !strcmp(dropped_text, "from-appkit") && ends == 1 && ended_operation == COPY && ups == 0,
	    detail);

	forget();
	begin_drag(source_view, 0);
	int inside = ends;
	pump(0.5);
	snprintf(detail, sizeof detail, "begun=%d inside=%d ends=%d operation=%lu", begun, inside, ends, ended_operation);
	result("drag-without-a-press-ends-at-once", begun == 1 && inside == 0 && ends == 1 && ended_operation == 0, detail);

	icon_drags(1);
	icon_drags(5);
	icon_drags(2);
	icon_drags(4);
	/* a legacy drag after the oversized one: the compositor connection is still alive */
	icon_drags(3);

	forget();
	takes = 1;
	point_at(SOURCE_X + 5, 500);
	point_at(SOURCE_X, 500);
	armed = 1;
	button(1);
	point_at(SOURCE_X + 15, 500);
	press_escape();
	pump(1.0);
	button(0);
	pump(0.5);
	snprintf(detail, sizeof detail, "begun=%d ends=%d operation=%lu", begun, ends, ended_operation);
	result("escape-cancels-with-none", begun == 1 && ends == 1 && ended_operation == 0, detail);

	if (failed)
		printf("PROBE-FAIL wayland-drag: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK wayland-drag: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
