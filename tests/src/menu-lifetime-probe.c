/* menu-lifetime-probe: a menu item is still alive when itemChanged: hears of its
 * removal, and upward pointers (an item's menu, a submenu's supermenu) are nil once
 * the menu they pointed at has died, including after a submenu replacement, a copy,
 * the death of the owning item, an archive round trip, and removeAllItems.
 * Deallocation is counted by subclasses that override dealloc; the item dealloc
 * records the address, and an itemChanged: override checks whether the item it
 * was handed is among the freed addresses before sending any message to it,
 * so a use after free is reported without reading dead memory.
 * The removeAllItems case also prints a MENU-LIFETIME-DIAG line with the freed-item
 * counters before and after, the item_is_freed calls and hits, the last item released
 * (its label, address and the probe phase that released it) and the last itemChanged:.
 * No window and no compositor are needed. Only libSystem is linked; everything else
 * is loaded at run time. Prints "MENU-LIFETIME <case> ok|FAIL" and then
 * "PROBE-OK menu-lifetime: N cases" or "PROBE-FAIL menu-lifetime: F of N cases failed";
 * exit code 0 / 1. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { id receiver; id super; } Super;

static void *msg, *msg_super;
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
static int item_deallocs, menu_deallocs;
static int item_changed_count, saw_dead_item;
static int check_live;
static id live_item, expected_title;
static id freed_items[64];
static int freed_item_count;
static id item_labels_id[64];
static const char *item_labels[64];
static int item_label_count;
static const char *probe_phase = "start";
static id last_freed;
static const char *last_freed_label = "?";
static const char *last_freed_phase = "?";
static id last_changed;
static const char *last_changed_label = "?";
static int last_changed_was_freed;
static int item_is_freed_calls, item_is_freed_hits;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL menu-lifetime: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static id str(const char *text) { return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text); }
static void release(id obj) { SEND(void)(obj, S("release")); }
static id copy(id obj) { return SEND(id)(obj, S("copy")); }

static void res(const char *name, int ok)
{
	printf("MENU-LIFETIME %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static const char *label_for(id item)
{
	int i;

	for (i = 0; i < item_label_count; i++)
		if (item_labels_id[i] == item)
			return item_labels[i];
	return "?";
}

static void item_dealloc(id self, SEL cmd)
{
	Super up = { self, C("NSMenuItem") };
	item_deallocs++;
	last_freed = self;
	last_freed_label = label_for(self);
	last_freed_phase = probe_phase;
	if (freed_item_count < (int)(sizeof(freed_items) / sizeof(freed_items[0])))
		freed_items[freed_item_count++] = self;
	((void (*)(Super *, SEL))msg_super)(&up, cmd);
}

static int item_is_freed(id item)
{
	int i;

	item_is_freed_calls++;
	for (i = 0; i < freed_item_count; i++) {
		if (freed_items[i] == item) {
			freed_items[i] = freed_items[--freed_item_count];
			item_is_freed_hits++;
			return 1;
		}
	}
	return 0;
}

static void menu_dealloc(id self, SEL cmd)
{
	Super up = { self, C("NSMenu") };
	menu_deallocs++;
	((void (*)(Super *, SEL))msg_super)(&up, cmd);
}

static void menu_item_changed(id self, SEL cmd, id item)
{
	Super up = { self, C("NSMenu") };
	item_changed_count++;
	last_changed = item;
	last_changed_label = label_for(item);
	if (check_live) {
		if (item_is_freed(item)) {
			last_changed_was_freed = 1;
			saw_dead_item = 1;
		} else {
			last_changed_was_freed = 0;
			if (item == live_item &&
			    !SEND(signed char, id)(SEND(id)(item, S("title")), S("isEqualToString:"), expected_title))
				saw_dead_item = 1;
		}
	}
	((void (*)(Super *, SEL, id))msg_super)(&up, cmd, item);
}

static id new_item(const char *title)
{
	id item = SEND(id, id, SEL, id)(SEND(id)(C("ProbeMenuItem"), S("alloc")),
	    S("initWithTitle:action:keyEquivalent:"), str(title), (void *)0, str(""));
	if (!item)
		die("cannot make an item");
	if (item_label_count < (int)(sizeof(item_labels) / sizeof(item_labels[0]))) {
		item_labels_id[item_label_count] = item;
		item_labels[item_label_count++] = title;
	}
	return item;
}

static id new_menu(const char *title)
{
	id menu = SEND(id, id)(SEND(id)(C("ProbeMenu"), S("alloc")), S("initWithTitle:"), str(title));
	if (!menu)
		die("cannot make a menu");
	return menu;
}

static int sole_item_removal(void)
{
	id menu = new_menu("M1"), item = new_item("sole");
	int before = item_deallocs, changes = item_changed_count, ok;

	SEND(void, id)(menu, S("addItem:"), item);
	release(item);
	changes = item_changed_count;
	expected_title = str("sole");
	live_item = item;
	freed_item_count = 0;
	check_live = 1;
	saw_dead_item = 0;
	SEND(void, id)(menu, S("removeItem:"), item);
	check_live = 0;
	ok = !saw_dead_item && item_changed_count == changes + 1 && item_deallocs == before + 1;
	release(menu);
	live_item = 0;
	return ok;
}

static int item_outlives_menu(void)
{
	id menu = new_menu("M2"), item = new_item("survivor");
	int before = menu_deallocs, ok;

	SEND(void, id)(menu, S("addItem:"), item);
	release(item);
	SEND(void)(item, S("retain"));
	release(menu);
	ok = menu_deallocs == before + 1 && SEND(id)(item, S("menu")) == (id)0;
	release(item);
	return ok;
}

static int submenu_outlives_parent(void)
{
	id parent = new_menu("P3"), sub = new_menu("S3"), item = new_item("sub");
	int had, before, ok;

	SEND(void, id)(parent, S("addItem:"), item);
	release(item);
	SEND(void, id)(item, S("setSubmenu:"), sub);
	had = SEND(id)(sub, S("supermenu")) == parent;
	before = menu_deallocs;
	release(parent);
	ok = had && menu_deallocs == before + 1 && SEND(id)(sub, S("supermenu")) == (id)0;
	release(sub);
	return ok;
}

static int replacing_submenu(void)
{
	id parent = new_menu("P4"), old = new_menu("Old4"), next = new_menu("New4");
	id item = new_item("r");
	int ok;

	SEND(void, id)(parent, S("addItem:"), item);
	release(item);
	SEND(void, id)(item, S("setSubmenu:"), old);
	SEND(void, id)(item, S("setSubmenu:"), next);
	ok = SEND(id)(old, S("supermenu")) == (id)0 && SEND(id)(next, S("supermenu")) == parent;
	release(old);
	release(next);
	release(parent);
	return ok;
}

static int copied_item_and_menu(void)
{
	id outer = new_menu("Outer5"), outer_item = new_item("o");
	id parent = new_menu("P5"), sub = new_menu("S5"), item = new_item("c");
	id item_copy, sub_copy, menu_copy;
	int ok;

	SEND(void, id)(outer, S("addItem:"), outer_item);
	release(outer_item);
	SEND(void, id)(outer_item, S("setSubmenu:"), parent);
	SEND(void, id)(parent, S("addItem:"), item);
	release(item);
	SEND(void, id)(item, S("setSubmenu:"), sub);
	item_copy = copy(item);
	sub_copy = SEND(id)(item_copy, S("submenu"));
	menu_copy = copy(parent);
	ok = sub_copy != (id)0 &&
	    SEND(id)(item_copy, S("menu")) == (id)0 &&
	    SEND(id)(sub_copy, S("supermenu")) == (id)0 &&
	    SEND(id)(menu_copy, S("supermenu")) == (id)0;
	release(item_copy);
	release(menu_copy);
	release(sub);
	release(parent);
	release(outer);
	return ok;
}

static int remove_all_items(void)
{
	id menu = new_menu("M6"), kept = new_item("k");
	int before = item_deallocs, changes = item_changed_count, ok;
	int freed_before, freed_after, calls_before, hits_before;
	int kept_freed;
	long items_left;
	id kept_menu;

	probe_phase = "build-menu";
	for (int i = 0; i < 3; i++) {
		id it = new_item("x");
		SEND(void, id)(menu, S("addItem:"), it);
		release(it);
	}
	SEND(void)(kept, S("retain"));
	SEND(void, id)(menu, S("addItem:"), kept);
	release(kept);
	changes = item_changed_count;
	expected_title = str("k");
	live_item = kept;
	freed_item_count = 0;
	freed_before = freed_item_count;
	calls_before = item_is_freed_calls;
	hits_before = item_is_freed_hits;
	check_live = 1;
	saw_dead_item = 0;
	probe_phase = "removeAllItems";
	SEND(void)(menu, S("removeAllItems"));
	probe_phase = "after-removeAllItems";
	check_live = 0;
	freed_after = freed_item_count;
	kept_freed = item_is_freed(kept);
	items_left = SEND(long)(menu, S("numberOfItems"));
	kept_menu = kept_freed ? (id)0 : SEND(id)(kept, S("menu"));
	ok = !saw_dead_item && item_changed_count == changes + 4 &&
	    item_deallocs == before + 3 && !kept_freed && items_left == 0 &&
	    kept_menu == (id)0;
	printf("MENU-LIFETIME-DIAG remove-all-items freed_items=%d->%d "
	       "item_is_freed_calls=%d hits=%d saw_dead_item=%d "
	       "changes=%d->%d deallocs=%d->%d kept_freed=%d items_left=%ld "
	       "kept_menu=%p last_freed=%s@%p phase=%s last_changed=%s@%p was_freed=%d\n",
	       freed_before, freed_after,
	       item_is_freed_calls - calls_before, item_is_freed_hits - hits_before,
	       saw_dead_item, changes, item_changed_count,
	       before, item_deallocs, kept_freed, items_left, (void *)kept_menu,
	       last_freed_label, (void *)last_freed, last_freed_phase,
	       last_changed_label, (void *)last_changed, last_changed_was_freed);
	probe_phase = "probe-release-kept";
	release(kept);
	probe_phase = "probe-release-menu";
	release(menu);
	live_item = 0;
	return ok;
}

static int submenu_outlives_item(void)
{
	id parent = new_menu("P7"), sub = new_menu("S7"), item = new_item("i");
	int before = item_deallocs, ok;

	SEND(void, id)(parent, S("addItem:"), item);
	release(item);
	SEND(void, id)(item, S("setSubmenu:"), sub);
	SEND(void)(sub, S("retain"));
	ok = SEND(id)(sub, S("supermenu")) == parent;
	release(parent);
	ok = ok && item_deallocs == before + 1 &&
	    SEND(id)(sub, S("supermenu")) == (id)0;
	release(sub);
	return ok;
}

static int archived_menu_backlinks(void)
{
	id menu = new_menu("A8"), sub = new_menu("S8"), item = new_item("a");
	id data, restored, restored_item, restored_sub;
	int before = menu_deallocs, ok;

	SEND(void, id)(menu, S("addItem:"), item);
	release(item);
	SEND(void, id)(item, S("setSubmenu:"), sub);
	release(sub);
	SEND(void)(item, S("retain"));
	data = SEND(id, id)(C("NSKeyedArchiver"), S("archivedDataWithRootObject:"), menu);
	restored = SEND(id, id)(C("NSKeyedUnarchiver"), S("unarchiveObjectWithData:"), data);
	if (!data || !restored || SEND(long)(restored, S("numberOfItems")) != 1)
		die("cannot round-trip a menu through the archive");
	restored_item = SEND(id, id)(restored, S("itemAtIndex:"), 0);
	restored_sub = SEND(id)(restored_item, S("submenu"));
	ok = SEND(id)(restored_item, S("menu")) == restored &&
	    restored_sub != (id)0 &&
	    SEND(id)(restored_sub, S("supermenu")) == restored &&
	    SEND(id)(item, S("menu")) == menu &&
	    SEND(id)(sub, S("supermenu")) == menu;
	release(menu);
	ok = ok && menu_deallocs == before + 1 &&
	    SEND(id)(item, S("menu")) == (id)0 &&
	    SEND(id)(sub, S("supermenu")) == (id)0;
	release(item);
	return ok;
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	id item_class, menu_class;
	void *pool;

	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	msg_super = need(objc, "objc_msgSendSuper");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	allocate_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	register_class = need(objc, "objc_registerClassPair");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	pool = pool_push();

	item_class = allocate_class(C("NSMenuItem"), "ProbeMenuItem", 0);
	menu_class = allocate_class(C("NSMenu"), "ProbeMenu", 0);
	if (!item_class || !menu_class)
		die("cannot allocate subclasses");
	if (!add_method(item_class, S("dealloc"), (void *)item_dealloc, "v16@0:8") ||
	    !add_method(menu_class, S("dealloc"), (void *)menu_dealloc, "v16@0:8") ||
	    !add_method(menu_class, S("itemChanged:"), (void *)menu_item_changed, "v24@0:8@16"))
		die("cannot add subclass methods");
	register_class(item_class);
	register_class(menu_class);

	res("removal-holds-the-last-referenced-item", sole_item_removal());
	res("an-item-outlives-its-menu-with-no-menu-pointer", item_outlives_menu());
	res("a-submenu-outlives-its-parent-with-no-supermenu", submenu_outlives_parent());
	res("replacing-a-submenu-clears-the-previous-supermenu", replacing_submenu());
	res("a-copied-item-and-menu-carry-no-foreign-back-pointer", copied_item_and_menu());
	res("remove-all-items-holds-every-item-until-item-changed", remove_all_items());
	res("submenu-outlives-its-item-with-no-supermenu", submenu_outlives_item());
	res("archived-menu-restores-item-menu-and-submenu-supermenu", archived_menu_backlinks());

	pool_pop(pool);
	if (failed)
		printf("PROBE-FAIL menu-lifetime: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK menu-lifetime: %d cases\n", total);
	return failed != 0;
}
