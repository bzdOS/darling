/* virtual-input.h: a pointer and a keyboard for the seat of a headless compositor, which has neither.
 * A window becomes the key window when the keyboard focus reaches it, so a probe of the key or the main window needs a
 * keyboard on the seat. The devices are spoken to the compositor over a connection of the probe's own, through the
 * guest's libwayland-client: zwlr_virtual_pointer_v1 and zwp_virtual_keyboard_v1.
 * Include it after die() and need(); make_input_devices() before the first window. move_pointer() moves the pointer; the
 * window under it gets the keyboard focus, if the compositor has the focus follow the pointer (sway does).
 * press_super_f() presses that chord: where sway has it bound to fullscreen, as in its default configuration and in the
 * window gate, the window with the focus goes full screen or comes back from it.
 * Define PROBE_NEED_OUTPUT_SIZE before including this header to bind wl_output and learn the output size. */
#ifndef PROBE_VIRTUAL_INPUT_H
#define PROBE_VIRTUAL_INPUT_H

#ifndef PROBE_NEED_OUTPUT_SIZE
#define PROBE_NEED_OUTPUT_SIZE 0
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>

struct wl_message { const char *name; const char *signature; const void **types; };
struct wl_interface {
	const char *name; int version;
	int method_count; const struct wl_message *methods;
	int event_count; const struct wl_message *events;
};
union wl_argument { int32_t i; uint32_t u; const char *s; void *o; uint32_t n; int32_t h; };

static const void *no_types[8];
static struct wl_interface pointer_if, pointer_manager_if, keyboard_if, keyboard_manager_if;
static const void *new_pointer_types[2], *new_keyboard_types[2];
static const struct wl_message pointer_requests[] = {
	{ "motion", "uff", no_types }, { "motion_absolute", "uuuuu", no_types }, { "button", "uuu", no_types },
	{ "axis", "uuf", no_types }, { "frame", "", no_types }, { "axis_source", "u", no_types },
	{ "axis_stop", "uu", no_types }, { "axis_discrete", "uufi", no_types }, { "destroy", "", no_types },
};
static const struct wl_message pointer_manager_requests[] = {
	{ "create_virtual_pointer", "?on", new_pointer_types }, { "destroy", "", no_types },
};
static const struct wl_message keyboard_requests[] = {
	{ "keymap", "uhu", no_types }, { "key", "uuu", no_types }, { "modifiers", "uuuu", no_types },
	{ "destroy", "", no_types },
};
static const struct wl_message keyboard_manager_requests[] = {
	{ "create_virtual_keyboard", "on", new_keyboard_types },
};

static void *(*marshal)(void *proxy, uint32_t opcode, const void *interface, uint32_t version, uint32_t flags,
		union wl_argument *args);
static int (*add_listener)(void *proxy, const void *listener, void *data);
static uint32_t (*proxy_version)(void *proxy);
static int (*roundtrip)(void *display);
static int (*flush)(void *display);
static void *registry_interface, *seat_interface, *output_interface;
static void *wl, *wl_seat, *pointer_manager, *keyboard_manager, *virtual_pointer, *virtual_keyboard;
#if PROBE_NEED_OUTPUT_SIZE
static int output_width, output_height;
#endif

static void *bind_global(void *registry, uint32_t name, const void *interface, const char *interface_name)
{
	union wl_argument args[4];
	args[0].u = name;
	args[1].s = interface_name;
	args[2].u = 1;
	args[3].n = 0;
	return marshal(registry, 0, interface, 1, 0, args);
}

#if PROBE_NEED_OUTPUT_SIZE
static void on_output_geometry(void *data, void *output, int32_t x, int32_t y,
	int32_t pw, int32_t ph, int32_t subpixel, const char *make, const char *model, int32_t transform)
{
	(void)data; (void)output; (void)x; (void)y; (void)pw; (void)ph;
	(void)subpixel; (void)make; (void)model; (void)transform;
}

static void on_output_mode(void *data, void *output, uint32_t flags,
	int32_t width, int32_t height, int32_t refresh)
{
	(void)data; (void)output; (void)refresh;
	if ((flags & 1) || !output_width) {
		output_width = width;
		output_height = height;
	}
}

static const struct {
	void (*geometry)(void *, void *, int32_t, int32_t, int32_t, int32_t, int32_t,
		const char *, const char *, int32_t);
	void (*mode)(void *, void *, uint32_t, int32_t, int32_t, int32_t);
} output_listener = { on_output_geometry, on_output_mode };
#endif

static void on_global(void *data, void *registry, uint32_t name, const char *interface, uint32_t version)
{
	(void)data;
	(void)version;
	if (!strcmp(interface, "wl_seat") && !wl_seat)
		wl_seat = bind_global(registry, name, seat_interface, "wl_seat");
#if PROBE_NEED_OUTPUT_SIZE
	else if (!strcmp(interface, "wl_output")) {
		void *output = bind_global(registry, name, output_interface, "wl_output");
		if (output)
			add_listener(output, &output_listener, 0);
	}
#endif
	else if (!strcmp(interface, "zwlr_virtual_pointer_manager_v1"))
		pointer_manager = bind_global(registry, name, &pointer_manager_if, pointer_manager_if.name);
	else if (!strcmp(interface, "zwp_virtual_keyboard_manager_v1"))
		keyboard_manager = bind_global(registry, name, &keyboard_manager_if, keyboard_manager_if.name);
}

static void on_global_remove(void *data, void *registry, uint32_t name)
{
	(void)data;
	(void)registry;
	(void)name;
}

static const struct {
	void (*global)(void *, void *, uint32_t, const char *, uint32_t);
	void (*global_remove)(void *, void *, uint32_t);
} registry_listener = { on_global, on_global_remove };

static void make_input_devices(void)
{
	void *lib = dlopen("/usr/lib/native/libwayland-client.dylib", RTLD_NOW);
	if (!lib)
		die("libwayland-client");
	void *(*display_connect)(const char *) = need(lib, "wl_display_connect");
	add_listener = need(lib, "wl_proxy_add_listener");
	marshal = need(lib, "wl_proxy_marshal_array_flags");
	proxy_version = need(lib, "wl_proxy_get_version");
	roundtrip = need(lib, "wl_display_roundtrip");
	flush = need(lib, "wl_display_flush");
	registry_interface = need(lib, "wl_registry_interface");
	seat_interface = need(lib, "wl_seat_interface");
#if PROBE_NEED_OUTPUT_SIZE
	output_interface = need(lib, "wl_output_interface");
#endif

	pointer_if = (struct wl_interface){ "zwlr_virtual_pointer_v1", 1, 9, pointer_requests, 0, 0 };
	pointer_manager_if = (struct wl_interface){ "zwlr_virtual_pointer_manager_v1", 1, 2,
			pointer_manager_requests, 0, 0 };
	keyboard_if = (struct wl_interface){ "zwp_virtual_keyboard_v1", 1, 4, keyboard_requests, 0, 0 };
	keyboard_manager_if = (struct wl_interface){ "zwp_virtual_keyboard_manager_v1", 1, 1,
			keyboard_manager_requests, 0, 0 };
	new_pointer_types[0] = seat_interface;
	new_pointer_types[1] = &pointer_if;
	new_keyboard_types[0] = seat_interface;
	new_keyboard_types[1] = &keyboard_if;

	wl = display_connect(0);
	if (!wl)
		die("no compositor");
	union wl_argument args[2];
	args[0].n = 0;
	void *registry = marshal(wl, 1, registry_interface, proxy_version(wl), 0, args);
	add_listener(registry, &registry_listener, 0);
	roundtrip(wl);
	if (!wl_seat || !pointer_manager || !keyboard_manager)
		die("compositor without a seat or without virtual input");
	args[0].o = wl_seat;
	args[1].n = 0;
	virtual_pointer = marshal(pointer_manager, 0, &pointer_if, 1, 0, args);
	virtual_keyboard = marshal(keyboard_manager, 0, &keyboard_if, 1, 0, args);
	roundtrip(wl);
}

static uint32_t input_time = 100;

/* x and y in thousandths of the output, from its top left corner */
static void move_pointer(uint32_t x, uint32_t y)
{
	union wl_argument args[5];
	args[0].u = input_time += 10;
	args[1].u = x;
	args[2].u = y;
	args[3].u = 1000;
	args[4].u = 1000;
	marshal(virtual_pointer, 1, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
}

/* the numbers of the keys are those of the kernel, 8 less than in the keymap */
#define KEY_NUMBER_F 33
#define KEY_NUMBER_ESC 1
#define SUPER_IS_DOWN 0x40

static const char super_f_keymap[] =
	"xkb_keymap { xkb_keycodes { minimum = 8; maximum = 255; <LWIN> = 133; <AC04> = 41; <ESC> = 9; <RTRN> = 36; <DOWN> = 116; };"
	" xkb_types { include \"complete\" }; xkb_compatibility { include \"complete\" };"
	" xkb_symbols { key <LWIN> { [ Super_L ] }; key <AC04> { [ f ] }; key <ESC> { [ Escape ] };"
	" key <RTRN> { [ Return ] }; key <DOWN> { [ Down ] };"
	" modifier_map Mod4 { <LWIN> }; }; };";

static void keyboard_request(uint32_t opcode, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	union wl_argument args[4];
	args[0].u = a;
	args[1].u = b;
	args[2].u = c;
	args[3].u = d;
	marshal(virtual_keyboard, opcode, 0, 1, 0, args);
}

static void ensure_keymap(void)
{
	static int has_keymap;
	if (has_keymap)
		return;
	char path[] = "/tmp/probe-keymap.XXXXXX";
	int file = mkstemp(path);
	if (file < 0 || write(file, super_f_keymap, sizeof super_f_keymap) != (ssize_t)sizeof super_f_keymap)
		die("no file for the keymap");
	unlink(path);
	union wl_argument args[3];
	args[0].u = 1; /* a text of xkb version 1 */
	args[1].h = file;
	args[2].u = sizeof super_f_keymap;
	marshal(virtual_keyboard, 0, 0, 1, 0, args);
	roundtrip(wl);
	close(file);
	has_keymap = 1;
}

static void press_super_f(void)
{
	ensure_keymap();
	keyboard_request(2, SUPER_IS_DOWN, 0, 0, 0);
	keyboard_request(1, input_time += 10, KEY_NUMBER_F, 1, 0);
	keyboard_request(1, input_time += 10, KEY_NUMBER_F, 0, 0);
	keyboard_request(2, 0, 0, 0, 0);
	flush(wl);
}

/* Escape cancels a drag held by the compositor. */
static void press_escape(void)
{
	ensure_keymap();
	keyboard_request(1, input_time += 10, KEY_NUMBER_ESC, 1, 0);
	keyboard_request(1, input_time += 10, KEY_NUMBER_ESC, 0, 0);
	flush(wl);
}

#endif
