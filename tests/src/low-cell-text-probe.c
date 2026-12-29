/* low-cell-text-probe: a cell that is lower than a line of its text shows the line cut, not nothing.
 *
 * The standard table row is 16 points and leaves its cell 15, while a line of the 13 point system font
 * takes 16: the text of a table with the default row height is the first to vanish.
 *
 * PROBE-TRUNK: standard-row, low-field and low-row find no text at all
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 * PROBE-LINK: System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
 * PROBE-LINK: System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
 * PROBE-LINK: System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics
 * PROBE-LINK: usr/lib/AppKitExtras.dylib
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <dlfcn.h>

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double x, y; } Point;

static void *msg, *msg_stret, *objc_lib, *foundation_lib, *cg_lib;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static id (*new_class)(id, const char *, unsigned long);
static void (*register_class)(id);
static signed char (*add_method)(id, SEL, void *, const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
/* SEND(ret, Arg1Type, Arg2Type, ...)(receiver, selector, arg1, arg2, ...) */
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)
#define SEND_STRET(ret, ...) ((void (*)(ret *, id, SEL, ##__VA_ARGS__))msg_stret)

static unsigned char *(*bitmap_data)(void *);
static size_t (*bitmap_stride)(void *);
static size_t (*bitmap_height)(void *);
static size_t (*bitmap_width)(void *);

enum { ROWS = 3, WIDTH = 200 };
static int failures, cases;
static id app, run_mode;

static void die(const char *what)
{
    const char *why = dlerror();
    printf("PROBE-FAIL low-cell-text: %s%s%s\n", what, why ? ": " : "", why ? why : "");
    fflush(stdout);
    exit(1);
}

static void on_hang(int sig)
{
    (void)sig;
    printf("PROBE-FAIL timeout low-cell-text: no answer in 60 s\n");
    fflush(stdout);
    _exit(1);
}

static void *need(void *lib, const char *name)
{
    void *sym = dlsym(lib, name);
    if (!sym)
        die(name);
    return sym;
}

static void record(const char *name, int ok)
{
    cases++;
    failures += !ok;
    printf("low-cell-text-probe %s: %s\n", name, ok ? "PASS" : "FAIL");
    fflush(stdout);
}

static id string(const char *s)
{
    return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), s);
}

static void pump(int turns)
{
    while (turns-- > 0) {
        id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.1);
        id event = SEND(id, unsigned long, id, id, signed char)(app,
            S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
        if (event)
            SEND(void, id)(app, S("sendEvent:"), event);
    }
}

/* the pixel of the window under a point of a view */
static unsigned pixel(id win, id view, double x, double y)
{
    Point at = { x, y };
    id context = SEND(id)(win, S("graphicsContext"));
    void *port = context ? SEND(void *)(context, S("graphicsPort")) : 0;
    unsigned value = 0;

    if (!port)
        die("the window has no bitmap");
    at = SEND(Point, Point, id)(view, S("convertPoint:toView:"), at, 0);
    if (at.x < 0 || at.y < 0 || at.x >= bitmap_width(port) || at.y >= bitmap_height(port))
        die("a point is outside of the window");
    memcpy(&value, bitmap_data(port) + (bitmap_height(port) - 1 - (size_t)at.y) * bitmap_stride(port) +
                       (size_t)at.x * 4, 4);
    return value;
}

/* how many pixels of a rect of a view differ from the background */
static long ink(id win, id view, Rect r, unsigned background)
{
    long found = 0;
    for (double y = r.y + 0.5; y < r.y + r.h; y++)
        for (double x = r.x + 0.5; x < r.x + r.w; x++)
            found += pixel(win, view, x, y) != background;
    return found;
}

static long number_of_rows(id self, SEL cmd, id table)
{
    (void)self, (void)cmd, (void)table;
    return ROWS;
}

static id object_value(id self, SEL cmd, id table, id column, long row)
{
    (void)self, (void)cmd, (void)table, (void)column, (void)row;
    return string("Highly typical");
}

static Rect cell_frame(id table, long row)
{
    Rect r = { 0, 0, 0, 0 };
    SEND_STRET(Rect, long, long)(&r, table, S("frameOfCellAtColumn:row:"), 0, row);
    return r;
}

/* every row of the table shows its text, and nothing is drawn between the rows */
static void table_case(id win, id table, const char *name, double height)
{
    long least = -1, between = 0;
    unsigned background;
    Rect cell = { 0, 0, 0, 0 };

    SEND(void, double)(table, S("setRowHeight:"), height);
    SEND(void)(table, S("reloadData"));
    SEND(void, signed char)(table, S("setNeedsDisplay:"), 1);
    SEND(void)(win, S("displayIfNeeded"));
    pump(3);

    /* the same column, below the last row */
    background = pixel(win, table, WIDTH / 2, 110);
    for (long row = 0; row < ROWS; row++) {
        Rect next = cell_frame(table, row + 1 < ROWS ? row + 1 : row);
        long here;

        cell = cell_frame(table, row);
        here = ink(win, table, cell, background);
        least = least < 0 || here < least ? here : least;
        if (row + 1 < ROWS)
            between += ink(win, table, (Rect){ cell.x, cell.y + cell.h, cell.w, next.y - cell.y - cell.h }, background);
    }
    printf("low-cell-text-probe row=%g cell=%g least-ink=%ld between=%ld\n", height, cell.h, least, between);
    record(name, cell.h > 0 && least >= 20 && between == 0);
}

/* a plain label, one that is high enough and one that is not */
static void field_case(id win, id content, const char *name, double height, double y)
{
    Rect frame = { 220, y, 150, height };
    id field = SEND(id, Rect)(SEND(id)(C("NSTextField"), S("alloc")), S("initWithFrame:"), frame);
    unsigned background;
    long inside, outside;

    SEND(void, signed char)(field, S("setBezeled:"), 0);
    SEND(void, signed char)(field, S("setBordered:"), 0);
    SEND(void, signed char)(field, S("setDrawsBackground:"), 0);
    SEND(void, signed char)(field, S("setEditable:"), 0);
    SEND(void, id)(field, S("setStringValue:"), string("Highly typical"));
    SEND(void, id)(content, S("addSubview:"), field);
    SEND(void)(win, S("displayIfNeeded"));
    pump(3);

    background = pixel(win, content, frame.x + 5, y - 10);
    inside = ink(win, content, frame, background);
    outside = ink(win, content, (Rect){ frame.x, y - 8, frame.w, 8 }, background) +
              ink(win, content, (Rect){ frame.x, y + height, frame.w, 8 }, background);
    printf("low-cell-text-probe field=%g ink=%ld outside=%ld\n", height, inside, outside);
    record(name, inside >= 20 && outside == 0);
}

/* The marks of the first text are all in the upper half of the line, those of the second in the lower
 * half. The third number of a rect of the list is its height: the low ones have half a line. */
static const struct { const char *text; Rect at; } plain_cells[] = {
    { "\"\"\"\"\"\"", { 10, 10, 100, 8 } },
    { "______", { 10, 30, 100, 8 } },
    { "\"\"\"\"\"\"", { 10, 50, 100, 24 } },
    { "______", { 10, 90, 100, 24 } },
};

/* drawRect: of a view that keeps the coordinates of NSView, y grows upwards */
static void plain_draw(id self, SEL cmd, Rect dirty)
{
    for (int i = 0; i < 4; i++) {
        id cell = SEND(id, id)(SEND(id)(C("NSTextFieldCell"), S("alloc")), S("initTextCell:"),
                               string(plain_cells[i].text));
        SEND(void, signed char)(cell, S("setBezeled:"), 0);
        SEND(void, signed char)(cell, S("setBordered:"), 0);
        SEND(void, signed char)(cell, S("setDrawsBackground:"), 0);
        SEND(void, Rect, id)(cell, S("drawWithFrame:inView:"), plain_cells[i].at, self);
        SEND(void)(cell, S("release"));
    }
}

/* a low rect of a view that is not flipped shows the upper part of its line, as one of a flipped view */
static void plain_case(id win, id content)
{
    id view = new_class(C("NSView"), "LowCellPlain", 0);
    unsigned background;
    long seen[4], outside = 0;

    add_method(view, S("drawRect:"), (void *)plain_draw, "v@:{CGRect={CGPoint=dd}{CGSize=dd}}");
    register_class(view);
    view = SEND(id, Rect)(SEND(id)(view, S("alloc")), S("initWithFrame:"), (Rect){ 220, 200, 150, 130 });
    SEND(void, id)(content, S("addSubview:"), view);
    SEND(void)(win, S("displayIfNeeded"));
    pump(3);

    background = pixel(win, view, 130, 5);
    for (int i = 0; i < 4; i++) {
        Rect at = plain_cells[i].at;
        seen[i] = ink(win, view, at, background);
        outside += ink(win, view, (Rect){ at.x, at.y - 6, at.w, 6 }, background) +
                   ink(win, view, (Rect){ at.x, at.y + at.h, at.w, 6 }, background);
    }
    printf("low-cell-text-probe not-flipped: flipped=%d low upper=%ld lower=%ld roomy upper=%ld lower=%ld "
           "outside=%ld\n", SEND(signed char)(view, S("isFlipped")), seen[0], seen[1], seen[2], seen[3], outside);
    record("roomy-not-flipped", seen[2] >= 10 && seen[3] >= 10 && outside == 0);
    record("low-not-flipped", seen[0] >= 10 && seen[1] == 0 && outside == 0);
}

int main(void)
{
    id source, win, content, table, column;

    signal(SIGALRM, on_hang);
    alarm(60);

    objc_lib = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
    foundation_lib = dlopen("/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation",
                            RTLD_NOW | RTLD_GLOBAL);
    dlopen("/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
    cg_lib = dlopen("/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics",
                    RTLD_NOW | RTLD_GLOBAL);
    if (!objc_lib || !foundation_lib || !cg_lib)
        die("cannot load the frameworks");
    msg = need(objc_lib, "objc_msgSend");
    msg_stret = need(objc_lib, "objc_msgSend_stret");
    getClass = need(objc_lib, "objc_getClass");
    selector = need(objc_lib, "sel_registerName");
    new_class = need(objc_lib, "objc_allocateClassPair");
    register_class = need(objc_lib, "objc_registerClassPair");
    add_method = need(objc_lib, "class_addMethod");
    run_mode = *(id *)need(foundation_lib, "NSDefaultRunLoopMode");
    bitmap_data = need(cg_lib, "CGBitmapContextGetData");
    bitmap_stride = need(cg_lib, "CGBitmapContextGetBytesPerRow");
    bitmap_height = need(cg_lib, "CGBitmapContextGetHeight");
    bitmap_width = need(cg_lib, "CGBitmapContextGetWidth");

    SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));
    app = SEND(id)(C("NSApplication"), S("sharedApplication"));
    SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
    SEND(void)(app, S("finishLaunching"));

    source = new_class(C("NSObject"), "LowCellSource", 0);
    add_method(source, S("numberOfRowsInTableView:"), (void *)number_of_rows, "q@:@");
    add_method(source, S("tableView:objectValueForTableColumn:row:"), (void *)object_value, "@@:@@q");
    register_class(source);
    source = SEND(id)(SEND(id)(source, S("alloc")), S("init"));

    win = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
        S("initWithContentRect:styleMask:backing:defer:"), (Rect){ 140, 140, 400, 300 }, 15UL, 2UL, 0);
    content = SEND(id)(win, S("contentView"));
    table = SEND(id, Rect)(SEND(id)(C("NSTableView"), S("alloc")), S("initWithFrame:"),
                           (Rect){ 0, 0, WIDTH, 120 });
    column = SEND(id, id)(SEND(id)(C("NSTableColumn"), S("alloc")), S("initWithIdentifier:"), string("name"));
    SEND(void, double)(column, S("setWidth:"), WIDTH - 10);
    SEND(void, id)(table, S("addTableColumn:"), column);
    SEND(void, id)(table, S("setDataSource:"), source);
    SEND(void, id)(content, S("addSubview:"), table);
    SEND(void, id)(win, S("makeKeyAndOrderFront:"), 0);
    pump(5);

    /* the roomy cases hold on any build: they show that the reading itself is right */
    table_case(win, table, "roomy-row", 24);
    table_case(win, table, "standard-row", 16);
    table_case(win, table, "low-row", 11);
    field_case(win, content, "low-field", 13, 60);
    field_case(win, content, "roomy-field", 24, 160);
    plain_case(win, content);

    if (failures)
        printf("PROBE-FAIL low-cell-text: %d of %d cases failed\n", failures, cases);
    else
        printf("PROBE-OK low-cell-text: %d cases\n", cases);
    fflush(stdout);
    return failures != 0;
}
