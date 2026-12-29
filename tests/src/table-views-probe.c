/* table-views-probe: an NSScrollView holding an NSTableView whose delegate makes NSTableCellView/NSTableRowView
 * instances (view-based rows). Two columns, 40 rows of 24 points. Prints per-case PASS/FAIL and a final
 * PROBE-OK/PROBE-FAIL line; exits 0 only when every case passes.
 * View-based cases are gated on instancesRespondToSelector:("viewAtColumn:row:makeIfNecessary:"), which is
 * false on the trunk (no view-based rows) so cases 1-9 and 11 fail there, and true with the draft's fix so they pass.
 * Case 10 is the cell-based fallback and must stay green on both trunk and draft.
 * PROBE-TRUNK: views are never asked for: cases 1 to 9 and 11 fail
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

enum {
    NSTableViewNoColumnAutoresizing = 0,
    NSTableViewUniformColumnAutoresizingStyle = 1 << 0,
};

extern void *objc_getClass(const char *);
extern void *sel_registerName(const char *);
extern void *objc_allocateClassPair(void *, const char *, unsigned long);
extern void objc_registerClassPair(void *);
extern int class_addMethod(void *, void *, void *, const char *);

static void *msg, *msg_stret, *objc_lib, *foundation_lib, *cg_lib;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
/* SEND(ret, Arg1Type, Arg2Type, ...)(receiver, selector, arg1, arg2, ...) */
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)
#define SEND_STRET(ret, ...) ((void (*)(ret *, id, SEL, ##__VA_ARGS__))msg_stret)

static void (*fill_color)(void *, double, double, double, double);
static void (*fill_rect)(void *, Rect);
static unsigned char *(*bitmap_data)(void *);
static size_t (*bitmap_stride)(void *);
static size_t (*bitmap_height)(void *);

static int failures;
static int view_calls;
static int made;
static int reused;
static long rows_count = 40;
static int selection_change_calls;
static long outline_view_calls;
static long cell_object_calls;
static id app, run_mode;
static int have_views, have_cell;

static id tree_top, tree_c0, tree_c1, tree_c2;

static void die(const char *what)
{
    const char *why = dlerror();
    printf("table-views-probe FATAL %s%s%s\n", what, why ? ": " : "", why ? why : "");
    fflush(stdout);
    exit(1);
}

static void on_hang(int sig)
{
    (void)sig;
    printf("PROBE-FAIL table-views: no answer in 60 s\n");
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
    failures += !ok;
    printf("table-views-probe %s: %s\n", name, ok ? "PASS" : "FAIL");
    fflush(stdout);
}

static int instances_respond(void *cls, const char *sel)
{
    return SEND(signed char, void *)(cls, S("instancesRespondToSelector:"), S(sel)) != 0;
}

static void pump(int tenths)
{
    id until, event;
    for (int turn = 0; turn < tenths; turn++) {
        until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.1);
        event = SEND(id, unsigned long, id, id, signed char)(app,
            S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
        if (event)
            SEND(void, id)(app, S("sendEvent:"), event);
    }
}

static Rect frame_of(id v)
{
    Rect r = { 0, 0, 0, 0 };
    SEND_STRET(Rect)(&r, v, S("frame"));
    return r;
}

static Rect frame_of_cell(id tv, long column, long row)
{
    Rect r = { 0, 0, 0, 0 };
    SEND_STRET(Rect, long, long)(&r, tv, S("frameOfCellAtColumn:row:"), column, row);
    return r;
}

static Rect rect_of_column(id tv, long column)
{
    Rect r = { 0, 0, 0, 0 };
    SEND_STRET(Rect, long)(&r, tv, S("rectOfColumn:"), column);
    return r;
}

/* the frame of a view in the coordinates of another one */
static Rect frame_in(id v, id other)
{
    Rect r = { 0, 0, 0, 0 };
    SEND_STRET(Rect, Rect, id)(&r, SEND(id)(v, S("superview")), S("convertRect:toView:"), frame_of(v), other);
    return r;
}

static int near(double a, double b)
{
    return a - b < 0.5 && b - a < 0.5;
}

/* The view of a cell lies where the table says the cell is, has the size of the column and of the row,
 * and stays inside the space that the column and the row take with the gaps between cells. */
static int view_fits_cell(id tv, long column, long row, double width, double height)
{
    id v = SEND(id, long, long, signed char)(tv, S("viewAtColumn:row:makeIfNecessary:"), column, row, 0);
    Point gap = SEND(Point)(tv, S("intercellSpacing"));
    double left = column * (width + gap.x), top = row * (height + gap.y);
    Rect is, cell;

    if (!v)
        return 0;
    is = frame_in(v, tv);
    cell = frame_of_cell(tv, column, row);
    printf("table-views-probe cell %ld,%ld view=%g,%g,%g,%g cell=%g,%g,%g,%g gap=%g,%g\n", column, row,
           is.x, is.y, is.w, is.h, cell.x, cell.y, cell.w, cell.h, gap.x, gap.y);
    return near(is.x, cell.x) && near(is.y, cell.y) && near(is.w, cell.w) && near(is.h, cell.h) &&
           near(is.w, width) && near(is.h, height) &&
           is.x >= left && is.x <= left + gap.x && is.y >= top && is.y <= top + gap.y;
}

static id make_string(const char *s)
{
    return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), s);
}

static void *make_column(void *tv, long number, double w)
{
    char buf[16];
    snprintf(buf, sizeof buf, "col%ld", number);
    void *col = SEND(id)(C("NSTableColumn"), S("alloc"));
    col = SEND(id, id)(col, S("initWithIdentifier:"), make_string(buf));
    SEND(void, double)(col, S("setWidth:"), w);
    SEND(void, id)(tv, S("addTableColumn:"), col);
    return col;
}

static void *window_port(id win)
{
    return SEND(void *)(SEND(id)(win, S("graphicsContext")), S("graphicsPort"));
}

/* the pixel of the window under a point of a view */
static unsigned pixel(id win, id v, double x, double y)
{
    Point at = { x, y }, w;
    void *port;
    size_t row;
    unsigned value = 0;

    w = SEND(Point, Point, id)(v, S("convertPoint:toView:"), at, 0);
    port = window_port(win);
    row = bitmap_height(port) - 1 - (size_t)w.y;
    memcpy(&value, bitmap_data(port) + row * bitmap_stride(port) + (size_t)w.x * 4, 4);
    return value;
}

/* ---- main table delegate / data source ---- */

static long delegate_number_of_rows(void *self, void *cmd, void *tv)
{
    (void)self, (void)cmd, (void)tv;
    return rows_count;
}

static id delegate_object_value(void *self, void *cmd, void *tv, void *col, long row)
{
    (void)self, (void)cmd, (void)tv, (void)col, (void)row;
    return make_string("value");
}

static long top_row_asked = -1;

static id delegate_view_for(void *self, void *cmd, void *tv, void *col, long row)
{
    id cv;
    (void)cmd, (void)col;
    if (row > top_row_asked)
        top_row_asked = row;
    if (!have_views)
        return 0;
    view_calls++;
    cv = SEND(id, id, id)(tv, S("makeViewWithIdentifier:owner:"), make_string("cell"), self);
    if (cv) {
        reused++;
        return cv;
    }
    made++;
    cv = SEND(id, Rect)(SEND(id)(C("TableProbeCell"), S("alloc")), S("initWithFrame:"),
                        (Rect){ 0, 0, 150, 24 });
    SEND(void, id)(cv, S("setIdentifier:"), make_string("cell"));
    return SEND(id)(cv, S("autorelease"));
}

static void delegate_selection_changed(void *self, void *cmd, void *note)
{
    (void)self, (void)cmd, (void)note;
    selection_change_calls++;
}

/* ---- a cell view that paints its own opaque fill, so pixels prove it drew ---- */

static void cell_draw_rect(id self, SEL cmd, Rect dirty)
{
    void *port;
    (void)cmd;
    (void)dirty;
    port = SEND(void *)(SEND(id)(C("NSGraphicsContext"), S("currentContext")), S("graphicsPort"));
    if (port) {
        fill_color(port, 0.85, 0.15, 0.15, 1.0);
        fill_rect(port, (Rect){ 0, 0, 4000, 4000 });
    }
}

/* ---- outline (tree) data source + delegate ---- */

static long tree_number_of_children(id self, SEL cmd, id ov, id item)
{
    (void)self, (void)cmd, (void)ov;
    if (item == 0)
        return 1; /* root: one top item */
    if (item == tree_top)
        return 3; /* the top item has three children */
    return 0;
}

static id tree_child(id self, SEL cmd, id ov, long index, id item)
{
    (void)self, (void)cmd, (void)ov;
    if (item == 0)
        return tree_top;
    if (item == tree_top) {
        if (index == 0)
            return tree_c0;
        if (index == 1)
            return tree_c1;
        return tree_c2;
    }
    return 0;
}

static signed char tree_expandable(id self, SEL cmd, id ov, id item)
{
    (void)self, (void)cmd, (void)ov;
    if (item == 0 || item == tree_top)
        return 1;
    return 0;
}

static id tree_object_value(id self, SEL cmd, id ov, id col, id item)
{
    (void)self, (void)cmd, (void)ov, (void)col, (void)item;
    return 0; /* the view of the delegate alone shows the item */
}

static id tree_view_for(id self, SEL cmd, id ov, id col, id item)
{
    id cv;
    (void)cmd, (void)col, (void)item;
    if (!have_views)
        return 0;
    outline_view_calls++;
    cv = SEND(id, id, id)(ov, S("makeViewWithIdentifier:owner:"), make_string("cell"), self);
    if (cv)
        return cv;
    cv = SEND(id, Rect)(SEND(id)(C("TableProbeCell"), S("alloc")), S("initWithFrame:"),
                        (Rect){ 0, 0, 150, 24 });
    SEND(void, id)(cv, S("setIdentifier:"), make_string("cell"));
    return SEND(id)(cv, S("autorelease"));
}

/* ---- plain cell-based table source: implements NO viewFor method ---- */

static long cell_number_of_rows(id self, SEL cmd, id tv)
{
    (void)self, (void)cmd, (void)tv;
    return 5;
}

static id cell_object_value(id self, SEL cmd, id tv, id col, long row)
{
    (void)self, (void)cmd, (void)tv, (void)col, (void)row;
    cell_object_calls++;
    return make_string("cell-text");
}

int main(void)
{
    int failures_seen;
    void *pool, *win, *scroll, *tv, *content, *cls;
    void *delegate_obj, *tree_obj, *cell_obj;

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
    run_mode = *(id *)need(foundation_lib, "NSDefaultRunLoopMode");
    fill_color = need(cg_lib, "CGContextSetRGBFillColor");
    fill_rect = need(cg_lib, "CGContextFillRect");
    bitmap_data = need(cg_lib, "CGBitmapContextGetData");
    bitmap_stride = need(cg_lib, "CGBitmapContextGetBytesPerRow");
    bitmap_height = need(cg_lib, "CGBitmapContextGetHeight");

    pool = SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));

    /* the cell view subclass the view-based delegate hands out */
    cls = objc_allocateClassPair(C("NSTableCellView"), "TableProbeCell", 0);
    class_addMethod(cls, S("drawRect:"), (void *)cell_draw_rect,
                    "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16");
    objc_registerClassPair(cls);

    /* main table delegate / data source */
    cls = objc_allocateClassPair(C("NSObject"), "TableProbeDelegate", 0);
    class_addMethod(cls, S("numberOfRowsInTableView:"), (void *)delegate_number_of_rows, "q@:@");
    class_addMethod(cls, S("tableView:objectValueForTableColumn:row:"),
                    (void *)delegate_object_value, "@@:@@q");
    class_addMethod(cls, S("tableView:viewForTableColumn:row:"), (void *)delegate_view_for, "@@:@@q");
    class_addMethod(cls, S("tableViewSelectionDidChange:"), (void *)delegate_selection_changed, "v@:@");
    objc_registerClassPair(cls);
    delegate_obj = SEND(id)(SEND(id)(cls, S("alloc")), S("init"));

    /* outline data source + delegate */
    tree_top = make_string("top");
    tree_c0 = make_string("c0");
    tree_c1 = make_string("c1");
    tree_c2 = make_string("c2");
    SEND(id)(tree_top, S("retain"));
    SEND(id)(tree_c0, S("retain"));
    SEND(id)(tree_c1, S("retain"));
    SEND(id)(tree_c2, S("retain"));

    cls = objc_allocateClassPair(C("NSObject"), "TreeProbeSource", 0);
    class_addMethod(cls, S("outlineView:numberOfChildrenOfItem:"),
                    (void *)tree_number_of_children, "q@:@@");
    class_addMethod(cls, S("outlineView:child:ofItem:"), (void *)tree_child, "@@:@q@");
    class_addMethod(cls, S("outlineView:isItemExpandable:"), (void *)tree_expandable, "c@:@@");
    class_addMethod(cls, S("outlineView:objectValueForTableColumn:byItem:"),
                    (void *)tree_object_value, "@@:@@@");
    class_addMethod(cls, S("outlineView:viewForTableColumn:item:"),
                    (void *)tree_view_for, "@@:@@@");
    objc_registerClassPair(cls);
    tree_obj = SEND(id)(SEND(id)(cls, S("alloc")), S("init"));

    /* cell-based table source: no viewFor method at all */
    cls = objc_allocateClassPair(C("NSObject"), "CellProbeSource", 0);
    class_addMethod(cls, S("numberOfRowsInTableView:"), (void *)cell_number_of_rows, "q@:@");
    class_addMethod(cls, S("tableView:objectValueForTableColumn:row:"),
                    (void *)cell_object_value, "@@:@@q");
    objc_registerClassPair(cls);
    cell_obj = SEND(id)(SEND(id)(cls, S("alloc")), S("init"));

    app = SEND(id)(C("NSApplication"), S("sharedApplication"));
    SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
    SEND(void)(app, S("finishLaunching"));

    have_views = instances_respond(C("NSTableView"), "viewAtColumn:row:makeIfNecessary:") &&
                 instances_respond(C("NSTableView"), "rowViewAtRow:makeIfNecessary:") &&
                 instances_respond(C("NSTableView"), "frameOfCellAtColumn:row:");
    have_cell = instances_respond(C("NSTableCellView"), "setObjectValue:") &&
                instances_respond(C("NSTableCellView"), "objectValue");

    /* ---- main window: view-based table, cases 1-8 ---- */
    win = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
        S("initWithContentRect:styleMask:backing:defer:"), (Rect){ 100, 100, 400, 300 }, 15UL, 2UL, 0);
    content = SEND(id)(win, S("contentView"));

    scroll = SEND(id, Rect)(SEND(id)(C("NSScrollView"), S("alloc")), S("initWithFrame:"),
                           (Rect){ 0, 0, 400, 300 });
    SEND(void, signed char)(scroll, S("setAutohidesScrollers:"), 1);

    tv = SEND(id, Rect)(SEND(id)(C("NSTableView"), S("alloc")), S("initWithFrame:"),
                       (Rect){ 0, 0, 400, 40 * 24 });
    SEND(void, double)(tv, S("setRowHeight:"), 24.0);

    make_column(tv, 0, 150);
    make_column(tv, 1, 150);

    SEND(void, id)(tv, S("setDataSource:"), delegate_obj);
    SEND(void, id)(tv, S("setDelegate:"), delegate_obj);

    SEND(void, id)(scroll, S("setDocumentView:"), tv);
    SEND(void, id)(content, S("addSubview:"), scroll);
    SEND(void, id)(win, S("makeKeyAndOrderFront:"), 0);

    pump(10);
    SEND(void)(tv, S("reloadData"));
    SEND(void)(tv, S("displayIfNeeded"));
    pump(10);

    /* Case 1: the delegate was asked for views; only visible rows, not all 40. */
    {
        view_calls = 0;
        SEND(void)(tv, S("reloadData"));
        SEND(void)(tv, S("displayIfNeeded"));
        pump(5);
        typedef struct { unsigned long location, length; } Range;
        Rect seen = { 0, 0, 0, 0 };
        SEND_STRET(Rect)(&seen, tv, S("visibleRect"));
        Range visible = SEND(Range, Rect)(tv, S("rowsInRect:"), seen);
        long visible_rows = (long)visible.length;
        int v39 = have_views &&
                  SEND(id, long, long, signed char)(tv, S("viewAtColumn:row:makeIfNecessary:"), 0, 39, 0) == 0;
        printf("table-views-probe asked=%ld visible-rows=%ld\n", (long)view_calls, visible_rows);
        record("case1-delegate-asked-for-views", have_views && visible_rows > 0 && visible_rows < 40 &&
               view_calls > 0 && view_calls <= 2 * (visible_rows + 2) && v39);
    }

    /* Case 2: the views of (0,0) and (1,1) lie exactly on their cells. */
    {
        int ok2 = have_views && view_fits_cell(tv, 0, 0, 150, 24);
        ok2 = have_views && view_fits_cell(tv, 1, 1, 150, 24) && ok2;
        record("case2-view-frame-equals-frameofcell", ok2);
    }

    /* Case 3: the cell views of rows 0 and 1 really drew their fill into the window. */
    {
        int ok3 = 0;
        if (have_views) {
            void *v0 = SEND(id, long, long, signed char)(tv,
                S("viewAtColumn:row:makeIfNecessary:"), 0, 0, 0);
            void *v1 = SEND(id, long, long, signed char)(tv,
                S("viewAtColumn:row:makeIfNecessary:"), 0, 1, 0);
            if (v0 && v1) {
                Rect f0 = frame_of(v0), f1 = frame_of(v1);
                /* a separate view of the same kind beside the table, right of its last column: colour reference */
                void *ref = SEND(id, Rect)(SEND(id)(C("TableProbeCell"), S("alloc")),
                    S("initWithFrame:"), (Rect){ 330, 100, 40, 40 });
                SEND(void, id)(content, S("addSubview:"), ref);
                SEND(void)(win, S("displayIfNeeded"));
                pump(5);
                {
                    unsigned p0 = pixel(win, v0, f0.w / 2, f0.h / 2);
                    unsigned p1 = pixel(win, v1, f1.w / 2, f1.h / 2);
                    unsigned pref = pixel(win, ref, 20, 20);
                    unsigned pempty = pixel(win, tv, 340, 12);
                    ok3 = p0 == pref && p1 == pref && p0 != pempty && p1 != pempty;
                }
                SEND(void)(ref, S("removeFromSuperview"));
            }
        }
        record("case3-cell-views-draw-their-colour", have_views && ok3);
    }

    /* Case 4: viewAtColumn:0 row:0 returns the same view; rowForView/columnForView answer 0/0; second call same pointer; also (1,1). */
    {
        void *v00 = have_views ? SEND(id, long, long, signed char)(tv,
            S("viewAtColumn:row:makeIfNecessary:"), 0, 0, 0) : 0;
        void *v00b = have_views ? SEND(id, long, long, signed char)(tv,
            S("viewAtColumn:row:makeIfNecessary:"), 0, 0, 0) : 0;
        void *v11 = have_views ? SEND(id, long, long, signed char)(tv,
            S("viewAtColumn:row:makeIfNecessary:"), 1, 1, 0) : 0;
        void *v11b = have_views ? SEND(id, long, long, signed char)(tv,
            S("viewAtColumn:row:makeIfNecessary:"), 1, 1, 0) : 0;
        int r0 = v00 ? (int)SEND(long, id)(tv, S("rowForView:"), v00) : -1;
        int c0 = v00 ? (int)SEND(long, id)(tv, S("columnForView:"), v00) : -1;
        int r1 = v11 ? (int)SEND(long, id)(tv, S("rowForView:"), v11) : -1;
        int c1 = v11 ? (int)SEND(long, id)(tv, S("columnForView:"), v11) : -1;
        record("case4-viewatcolumn-rowforview", have_views && v00 != 0 && v00 == v00b && r0 == 0 && c0 == 0 &&
               v11 != 0 && v11 == v11b && r1 == 1 && c1 == 1);
    }

    /* Case 5: selecting row 1 highlights it once; its row view reports isSelected. */
    {
        int ok5 = 0;
        if (have_views) {
            SEND(void, long, signed char)(tv, S("selectRow:byExtendingSelection:"), 1, 0);
            ok5 = SEND(signed char, long)(tv, S("isRowSelected:"), 1) && selection_change_calls == 1;
            if (ok5) {
                void *rv1 = SEND(id, long, signed char)(tv,
                    S("rowViewAtRow:makeIfNecessary:"), 1, 0);
                ok5 = rv1 != 0 && SEND(signed char)(rv1, S("isSelected")) != 0;
            }
        }
        record("case5-select-row-1", have_views && ok5);
    }

    /* Case 6: scrolling recycles and reuses views; not all cells are made, and making plateaus. */
    {
        int ok6 = 0;
        if (have_views) {
            int circle, made_after[2];
            made = 0; reused = 0;
            for (circle = 0; circle < 2; circle++) { /* 0 -> 39 -> 0, twice */
                SEND(void, long)(tv, S("scrollRowToVisible:"), 39);
                SEND(void)(tv, S("displayIfNeeded"));
                pump(3);
                SEND(void, long)(tv, S("scrollRowToVisible:"), 0);
                SEND(void)(tv, S("displayIfNeeded"));
                pump(3);
                made_after[circle] = made;
            }
            printf("table-views-probe made=%d,%d reused=%ld\n", made_after[0], made_after[1], (long)reused);
            ok6 = reused > 0 && made_after[1] == made_after[0]; /* the second circle makes no view */
        }
        record("case6-scroll-reuses-views", have_views && ok6);
    }

    /* Case 7: reload down to 3 rows: row 2 view exists, row views (incl. hidden) <= row count, no row >= 3 ask. */
    {
        int ok7 = 0;
        if (have_views) {
            long nrows, nsub, rv_count = 0, i;
            void *v2, *subs;
            rows_count = 3;
            top_row_asked = -1;
            SEND(void)(tv, S("reloadData"));
            SEND(void)(tv, S("displayIfNeeded"));
            pump(5);
            nrows = SEND(long)(tv, S("numberOfRows"));
            v2 = SEND(id, long, long, signed char)(tv,
                S("viewAtColumn:row:makeIfNecessary:"), 0, 2, 1);
            subs = SEND(id)(tv, S("subviews"));
            nsub = SEND(long)(subs, S("count"));
            for (i = 0; i < nsub; i++) {
                void *sv = SEND(id, long)(subs, S("objectAtIndex:"), i);
                int is_row = SEND(signed char, id)(sv, S("isKindOfClass:"), C("NSTableRowView"));
                if (!is_row)
                    continue;
                if (SEND(id)(sv, S("superview")) == tv)
                    rv_count++;
            }
            ok7 = nrows == 3 && v2 != 0 && rv_count <= 3 && top_row_asked >= 0 && top_row_asked <= 2;
            record("case7-reload-down-to-3", have_views && ok7);
            /* restore the full table for anything that follows */
            rows_count = 40;
            SEND(void)(tv, S("reloadData"));
            SEND(void)(tv, S("displayIfNeeded"));
            pump(3);
        } else {
            record("case7-reload-down-to-3", 0);
        }
    }

    /* Case 8: setObjectValue:/objectValue on NSTableCellView stores the value; compare with "stored" via isEqualToString:. */
    {
        int ok8 = 0;
        if (have_views) {
            void *cv = SEND(id)(C("NSTableCellView"), S("alloc"));
            cv = SEND(id, Rect)(cv, S("initWithFrame:"), (Rect){ 0, 0, 100, 24 });
            SEND(void, id)(cv, S("setObjectValue:"), make_string("stored"));
            ok8 = SEND(signed char, id)(SEND(id)(cv, S("objectValue")), S("isEqualToString:"), make_string("stored")) != 0;
        }
        record("case8-set-object-value", have_views && have_cell && ok8);
    }

    /* Case 9: outline tree: data source asked, one root row, expand adds the three children,
     * the nested child view is indented exactly one level and not left of its cell. */
    {
        int ok9 = 0;
        if (have_views) {
            void *w9 = SEND(id, Rect, unsigned long, unsigned long, signed char)(
                SEND(id)(C("NSWindow"), S("alloc")),
                S("initWithContentRect:styleMask:backing:defer:"),
                (Rect){ 120, 120, 400, 300 }, 15UL, 2UL, 0);
            void *c9 = SEND(id)(w9, S("contentView"));
            void *ov = SEND(id, Rect)(SEND(id)(C("NSOutlineView"), S("alloc")),
                S("initWithFrame:"), (Rect){ 0, 0, 400, 300 });
            void *col9;
            long n1, n4;
            double indent;
            void *v0, *v1;
            Point p0, p1;
            Rect cell1;

            SEND(void, double)(ov, S("setRowHeight:"), 24.0);
            col9 = make_column(ov, 0, 300);
            SEND(void, id)(ov, S("setOutlineTableColumn:"), col9);
            SEND(void, id)(ov, S("setDataSource:"), tree_obj);
            SEND(void, id)(ov, S("setDelegate:"), tree_obj);
            SEND(void, id)(c9, S("addSubview:"), ov);
            SEND(void, id)(w9, S("makeKeyAndOrderFront:"), 0);
            pump(5);
            SEND(void)(ov, S("reloadData"));
            SEND(void)(ov, S("displayIfNeeded"));
            pump(5);

            n1 = SEND(long)(ov, S("numberOfRows"));
            SEND(void, id)(ov, S("expandItem:"), tree_top);
            SEND(void)(ov, S("displayIfNeeded"));
            pump(5);
            n4 = SEND(long)(ov, S("numberOfRows"));

            double shift, indent_err, cell_err;
            v0 = SEND(id, long, long, signed char)(ov,
                S("viewAtColumn:row:makeIfNecessary:"), 0, 0, 1);
            v1 = SEND(id, long, long, signed char)(ov,
                S("viewAtColumn:row:makeIfNecessary:"), 0, 1, 1);
            p0 = SEND(Point, Point, id)(v0, S("convertPoint:toView:"), (Point){ 0, 0 }, ov);
            p1 = SEND(Point, Point, id)(v1, S("convertPoint:toView:"), (Point){ 0, 0 }, ov);
            indent = SEND(double)(ov, S("indentationPerLevel"));
            cell1 = frame_of_cell(ov, 0, 1);

            shift = p1.x - p0.x;
            indent_err = shift - indent;
            if (indent_err < 0)
                indent_err = -indent_err;
            cell_err = p1.x - cell1.x;
            if (cell_err < 0)
                cell_err = -cell_err;

            ok9 = n1 == 1 && n4 == 4 && outline_view_calls > 0 && v0 != 0 && v1 != 0 &&
                  indent > 1.0 && indent_err < 0.5 && cell_err < 0.5;
        }
        record("case9-outline-tree-indent-expand", have_views && ok9);
    }

    /* Case 10: a table whose delegate has NO viewFor method still draws cells: the data source is
     * asked for objectValue and text pixels appear. Must be green on trunk and with the fix. */
    {
        int ok10 = 0;
        void *w10 = SEND(id, Rect, unsigned long, unsigned long, signed char)(
            SEND(id)(C("NSWindow"), S("alloc")),
            S("initWithContentRect:styleMask:backing:defer:"),
            (Rect){ 140, 140, 400, 300 }, 15UL, 2UL, 0);
        void *c10 = SEND(id)(w10, S("contentView"));
        void *t10 = SEND(id, Rect)(SEND(id)(C("NSTableView"), S("alloc")),
            S("initWithFrame:"), (Rect){ 0, 0, 400, 300 });
        Rect cr;
        unsigned empty_px;
        long differing = 0;
        double x, y;

        make_column(t10, 0, 300);
        SEND(void, id)(t10, S("setDataSource:"), cell_obj);
        SEND(void, id)(t10, S("setDelegate:"), cell_obj);
        SEND(void, id)(c10, S("addSubview:"), t10);
        SEND(void, id)(w10, S("makeKeyAndOrderFront:"), 0);
        pump(5);
        SEND(void)(t10, S("reloadData"));
        SEND(void)(t10, S("displayIfNeeded"));
        pump(5);

        cr = frame_of_cell(t10, 0, 0);
        empty_px = pixel(w10, t10, 150, 200); /* the same column below the last of the 5 rows */
        for (y = cr.y + 1; y < cr.y + cr.h - 1; y++)
            for (x = cr.x + 1; x < cr.x + cr.w - 1; x++)
                if (pixel(w10, t10, x, y) != empty_px)
                    differing++;

        printf("table-views-probe cell-text pixels=%ld asked=%ld cell=%g,%g,%g,%g below=%08x\n", differing,
               cell_object_calls, cr.x, cr.y, cr.w, cr.h, empty_px);
        ok10 = cell_object_calls > 0 && cr.y + 5 * (cr.h + 8) < 200 && differing >= 20;
        record("case10-cell-based-fallback", ok10);
    }

    /* Case 11: hidden column - setHidden:1 on first column zeroes rectOfColumn:0, shifts
     * rectOfColumn:1 to x=0 and numberOfColumns stays; the last column fills the width of the clip
     * view, so it takes the space of the hidden one. setHidden:0 restores. */
    {
        int ok11 = 0;
        if (have_views && instances_respond(C("NSTableColumn"), "setHidden:")) {
            id col0 = SEND(id, long)(SEND(id)(tv, S("tableColumns")), S("objectAtIndex:"), 0);
            Rect was0 = rect_of_column(tv, 0), was1 = rect_of_column(tv, 1), now0, now1;
            long columns = SEND(long)(tv, S("numberOfColumns"));

            SEND(void, signed char)(col0, S("setHidden:"), 1);
            now0 = rect_of_column(tv, 0);
            now1 = rect_of_column(tv, 1);
            printf("table-views-probe columns %g+%g then %g+%g at %g\n", was0.w, was1.w, now0.w, now1.w, now1.x);
            ok11 = columns == 2 && was0.w >= 150 && near(was1.x, was0.w) && now0.w == 0 && now1.x == 0 &&
                   near(now1.w, was0.w + was1.w) && SEND(long)(tv, S("numberOfColumns")) == columns;
            SEND(void, signed char)(col0, S("setHidden:"), 0);
            now0 = rect_of_column(tv, 0);
            now1 = rect_of_column(tv, 1);
            ok11 = ok11 && near(now0.x, was0.x) && near(now0.w, was0.w) && near(now1.x, was1.x) &&
                   near(now1.w, was1.w);
        }
        record("case11-hidden-column", ok11);
    }

    /* Case 12: columnAutoresizingStyle stores what is set and resets to the default. */
    {
        int ok12 = 1;
        long cur;
        cur = (long)SEND(long)(tv, S("columnAutoresizingStyle"));
        ok12 = ok12 && cur == (long)NSTableViewNoColumnAutoresizing;
        SEND(void, long)(tv, S("setColumnAutoresizingStyle:"), (long)NSTableViewUniformColumnAutoresizingStyle);
        cur = (long)SEND(long)(tv, S("columnAutoresizingStyle"));
        ok12 = ok12 && cur == (long)NSTableViewUniformColumnAutoresizingStyle;
        SEND(void, long)(tv, S("setColumnAutoresizingStyle:"), (long)NSTableViewNoColumnAutoresizing);
        cur = (long)SEND(long)(tv, S("columnAutoresizingStyle"));
        ok12 = ok12 && cur == (long)NSTableViewNoColumnAutoresizing;
        record("case12-column-autoresizing-style", ok12);
    }

    failures_seen = failures;
    printf("table-views-probe failures=%d\n", failures_seen);
    fflush(stdout);
    if (failures_seen == 0)
        printf("PROBE-OK table-views: 12 cases\n");
    else
        printf("PROBE-FAIL table-views: %d of 12 cases failed\n", failures_seen);
    fflush(stdout);
    return failures_seen ? 1 : 0;
}
