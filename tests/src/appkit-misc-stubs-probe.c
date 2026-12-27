/* appkit-misc-stubs-probe: AppKit misc stub contracts. NSAttributedString
 * dataFromRange:documentAttributes:error: refuses an unsupported document type
 * with nil and an NSError; NSBrowser setPath: resets on nil/empty paths and
 * selects rows by attributed titles, escaped slashes and delegate column
 * titles; NSEPSImageRep boundingBox reads the header box and the trailer box
 * when the header says (atend); NSView showDefinitionForAttributedString:
 * atPoint:, NSSound resume and NSWindowTemplate appearance answer their
 * documented fallback without logging an unimplemented method. Only libSystem
 * is linked; libobjc, Foundation and AppKit are loaded at run time. Prints
 * "APPKIT-MISC-STUBS <case> ok|FAIL" then "PROBE-OK ..." or "PROBE-FAIL ...";
 * exit code 0 / 1. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double a, b, c, d; } R;
typedef struct { double a, b; } P;
typedef struct { unsigned long a, b; } NR;

static void *msg;
static void *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static id (*allocate_class)(id, const char *, size_t);
static signed char (*add_method)(id, SEL, void *, const char *);
static void (*register_class)(id);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);

#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static int mode;
static id empty_string, title_alpha, title_beta, title_slash, title_leaf;
static id title_section0, title_section1, path_alpha, path_slash, path_sections;
static id doc_type_key, html_type;
static id delegate;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL appkit-misc-stubs: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static id sym_obj(void *lib, const char *name)
{
	void *address = need(lib, name);
	return *(id *)address;
}

static void res(const char *name, int ok)
{
	printf("APPKIT-MISC-STUBS %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static int call_without_unimplemented_log(void (*fn)(void *), void *ctx)
{
	FILE *capture = tmpfile();
	int saved = dup(2);
	char buf[4096];
	size_t n;
	int clean;

	if (!capture || saved < 0)
		die("cannot capture stderr");
	fflush(stderr);
	dup2(fileno(capture), 2);
	fn(ctx);
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	rewind(capture);
	n = fread(buf, 1, sizeof(buf) - 1, capture);
	buf[n] = 0;
	fclose(capture);
	clean = strstr(buf, "unimplemented") == NULL;
	return clean;
}

static void release(id obj)
{
	if (obj)
		SEND(void)(obj, S("release"));
}

static id mkstr(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static long browser_rows(id self, SEL cmd, id browser, long column)
{
	(void)self; (void)cmd; (void)browser; (void)column;
	return 1;
}

static void browser_display(id self, SEL cmd, id browser, id cell, long row, long column)
{
	id title;
	(void)self; (void)cmd; (void)browser; (void)row;

	if (mode == 2)
		title = column == 0 ? title_slash : title_leaf;
	else
		title = column == 0 ? title_alpha : title_beta;

	if (mode == 1) {
		id attr = SEND(id)(C("NSAttributedString"), S("alloc"));
		id dict = SEND(id)(C("NSDictionary"), S("dictionary"));
		attr = SEND(id, id, id)(attr, S("initWithString:attributes:"), title, dict);
		SEND(void, id)(cell, S("setAttributedStringValue:"), attr);
		release(attr);
	} else {
		SEND(void, id)(cell, S("setStringValue:"), title);
	}
	SEND(void, signed char)(cell, S("setLeaf:"), column > 0 ? 1 : 0);
}

static id browser_column_title(id self, SEL cmd, id browser, long column)
{
	(void)self; (void)cmd; (void)browser;
	if (mode == 3)
		return column == 0 ? title_section0 : title_section1;
	return column == 0 ? title_alpha : title_beta;
}

static id blank_cell_string(id self, SEL cmd)
{
	(void)self; (void)cmd;
	return empty_string;
}

static id make_browser(int which, int blank_cells)
{
	id browser;

	mode = which;
	browser = SEND(id, R)(SEND(id)(C("NSBrowser"), S("alloc")),
	    S("initWithFrame:"), (R){0, 0, 400, 300});
	if (!browser)
		return (id)0;
	if (blank_cells)
		SEND(void, id)(browser, S("setCellClass:"), C("ProbeBlankTitleCell"));
	SEND(void, id)(browser, S("setDelegate:"), delegate);
	SEND(void)(browser, S("tile"));
	return browser;
}

static int datafromrange_unsupported_errors(void)
{
	id astr = SEND(id)(C("NSAttributedString"), S("alloc"));
	id dict;
	id err = (id)0;
	id data;
	int ok;

	astr = SEND(id, id)(astr, S("initWithString:"), title_alpha);
	if (!astr)
		return 0;
	dict = SEND(id, id, id)(C("NSDictionary"),
	    S("dictionaryWithObject:forKey:"), html_type, doc_type_key);
	data = SEND(id, NR, id, id *)(astr,
	    S("dataFromRange:documentAttributes:error:"), (NR){0, 5}, dict, &err);
	ok = data == (id)0 && err != (id)0;
	release(astr);
	return ok;
}

static int setpath_reset(id path)
{
	id browser = make_browser(0, 0);
	int ok = 0;

	if (!browser)
		return 0;
	SEND(void)(browser, S("loadColumnZero"));
	SEND(void, long, long)(browser, S("selectRow:inColumn:"), 0, 0);
	SEND(void, long, long)(browser, S("selectRow:inColumn:"), 0, 1);
	if (SEND(long)(browser, S("selectedColumn")) == 1 &&
	    SEND(long, long)(browser, S("selectedRowInColumn:"), 1) == 0) {
		SEND(void, id)(browser, S("setPath:"), path);
		ok = SEND(long)(browser, S("lastColumn")) == 0 &&
		     SEND(id, long)(browser, S("selectedCellInColumn:"), 0) == (id)0 &&
		     SEND(long)(browser, S("selectedColumn")) == -1;
	}
	release(browser);
	return ok;
}

static int setpath_selects(int which, int blank_cells, id path)
{
	id browser = make_browser(which, blank_cells);
	int ok = 0;

	if (!browser)
		return 0;
	SEND(void, id)(browser, S("setPath:"), path);
	ok = SEND(long)(browser, S("selectedColumn")) == 1 &&
	     SEND(long, long)(browser, S("selectedRowInColumn:"), 0) == 0 &&
	     SEND(long, long)(browser, S("selectedRowInColumn:"), 1) == 0;
	release(browser);
	return ok;
}

static int eps_box(const char *body, double a, double b, double c, double d)
{
	id data = SEND(id, const void *, unsigned long)(C("NSData"),
	    S("dataWithBytes:length:"), body, (unsigned long)strlen(body));
	id rep = SEND(id)(C("NSEPSImageRep"), S("alloc"));
	R r = {0, 0, 0, 0};
	int ok;

	if (!rep)
		return 0;
	rep = SEND(id, id)(rep, S("initWithData:"), data);
	if (rep)
		((void (*)(R *, id, SEL))msg_stret)(&r, rep, S("boundingBox"));
	ok = rep != (id)0 && r.a == a && r.b == b && r.c == c && r.d == d;
	release(rep);
	return ok;
}

static void show_definition_call(void *ctx)
{
	id view = SEND(id)(C("NSView"), S("alloc"));
	id text = SEND(id)(C("NSAttributedString"), S("alloc"));

	if (view)
		view = SEND(id, R)(view, S("initWithFrame:"), (R){0, 0, 8, 8});
	if (text)
		text = SEND(id, id)(text, S("initWithString:"), title_alpha);
	*(int *)ctx = view != (id)0 && text != (id)0;
	if (*(int *)ctx)
		SEND(void, id, P)(view,
		    S("showDefinitionForAttributedString:atPoint:"), text, (P){4, 4});
	release(text);
	release(view);
}

static int show_definition_no_unimplemented_log(void)
{
	int called = 0;
	int clean = call_without_unimplemented_log(show_definition_call, &called);
	return clean && called;
}

static void sound_resume_call(void *ctx)
{
	id sound = SEND(id)(C("NSSound"), S("alloc"));

	if (sound)
		sound = SEND(id, id, signed char)(sound,
		    S("initWithContentsOfFile:byReference:"), empty_string, 0);
	if (sound)
		*(int *)ctx = SEND(signed char)(sound, S("resume")) == 0;
	release(sound);
}

static int sound_resume_no_unimplemented_log(void)
{
	int answered_no = 0;
	int clean = call_without_unimplemented_log(sound_resume_call, &answered_no);
	return clean && answered_no;
}

static void window_template_call(void *ctx)
{
	id tmpl = SEND(id)(C("NSWindowTemplate"), S("alloc"));

	if (tmpl)
		tmpl = SEND(id)(tmpl, S("init"));
	if (tmpl) {
		id appearance = SEND(id)(tmpl, S("appearance"));
		*(int *)ctx = appearance == (id)0;
	}
	release(tmpl);
}

static int window_template_appearance_no_unimplemented_log(void)
{
	int nil_answer = 0;
	int clean = call_without_unimplemented_log(window_template_call, &nil_answer);
	return clean && nil_answer;
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	void *pool;
	id delegate_class, cell_class;

	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	allocate_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	register_class = need(objc, "objc_registerClassPair");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	pool = pool_push();

	empty_string = mkstr("");
	title_alpha = mkstr("Alpha");
	title_beta = mkstr("Beta");
	title_slash = mkstr("a/b");
	title_leaf = mkstr("leaf");
	title_section0 = mkstr("Section0");
	title_section1 = mkstr("Section1");
	path_alpha = mkstr("/Alpha/Beta");
	path_slash = mkstr("/a\\/b/leaf");
	path_sections = mkstr("/Section0/Section1");
	doc_type_key = sym_obj(appkit, "NSDocumentTypeDocumentAttribute");
	html_type = sym_obj(appkit, "NSHTMLTextDocumentType");

	delegate_class = allocate_class(C("NSObject"), "MiscStubsBrowserDelegate", 0);
	cell_class = allocate_class(C("NSBrowserCell"), "ProbeBlankTitleCell", 0);
	if (!delegate_class || !cell_class)
		die("cannot allocate probe classes");
	if (!add_method(delegate_class, S("browser:numberOfRowsInColumn:"),
	    (void *)browser_rows, "q32@0:8@16q24") ||
	    !add_method(delegate_class, S("browser:willDisplayCell:atRow:column:"),
	    (void *)browser_display, "v48@0:8@16@24q32q40") ||
	    !add_method(delegate_class, S("browser:titleOfColumn:"),
	    (void *)browser_column_title, "@32@0:8@16q24") ||
	    !add_method(cell_class, S("stringValue"), (void *)blank_cell_string, "@16@0:8"))
		die("cannot add probe methods");
	register_class(delegate_class);
	register_class(cell_class);
	delegate = SEND(id)(C("MiscStubsBrowserDelegate"), S("alloc"));
	delegate = SEND(id)(delegate, S("init"));
	if (!delegate)
		die("cannot create the browser delegate");

	res("datafromrange-unsupported-type-errors", datafromrange_unsupported_errors());
	res("setpath-null-resets-column-zero", setpath_reset((id)0));
	res("setpath-empty-resets-column-zero", setpath_reset(empty_string));
	res("setpath-attributed-row-titles", setpath_selects(1, 1, path_alpha));
	res("setpath-escaped-slash", setpath_selects(2, 0, path_slash));
	res("setpath-delegate-column-titles", setpath_selects(3, 0, path_sections));
	res("eps-boundingbox-header", eps_box(
	    "%!PS-Adobe-3.0 EPSF-3.0\n%%BoundingBox: 5 6 105 206\n%%EOF\n",
	    5, 6, 100, 200));
	res("eps-boundingbox-atend-trailer", eps_box(
	    "%!PS-Adobe-3.0 EPSF-3.0\n%%BoundingBox: (atend)\n% body\n"
	    "%%Trailer\n%%BoundingBox: 10 20 110 220\n%%EOF\n",
	    10, 20, 100, 200));
	res("showdefinition-no-unimplemented-log",
	    show_definition_no_unimplemented_log());
	res("sound-resume-no-unimplemented-log",
	    sound_resume_no_unimplemented_log());
	res("windowtemplate-appearance-no-unimplemented-log",
	    window_template_appearance_no_unimplemented_log());

	pool_pop(pool);
	if (failed)
		printf("PROBE-FAIL appkit-misc-stubs: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK appkit-misc-stubs: %d cases\n", total);
	return failed != 0;
}
