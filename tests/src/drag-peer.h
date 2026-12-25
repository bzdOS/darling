/* drag-peer.h: a program that is not a Darling one, at the other end of a drag. It speaks to the compositor over a
 * connection of its own, through libwayland-client: a window of its own (xdg_wm_base, a blank shm buffer), the
 * pointer of the seat and wl_data_device_manager version 3.
 * Include it after virtual-input.h. drag_peer() is the whole program; it runs until its stdin ends:
 *   source <mime> <data>  starts a drag with the next press on its window and serves <data> for <mime>
 *   target <mime>         accepts a drag that offers <mime>, by copy, and prints what the drop gives
 *   refuse                accepts nothing
 * It prints "PEER ready" once its window is mapped, then what it sees, one line each. */
#ifndef PROBE_DRAG_PEER_H
#define PROBE_DRAG_PEER_H

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>

static struct wl_interface wm_base_if, xdg_surface_if, toplevel_if;
static const void *get_xdg_surface_types[2], *get_toplevel_types[1];
static const struct wl_message wm_base_requests[] = {
	{ "destroy", "", no_types }, { "create_positioner", "n", no_types },
	{ "get_xdg_surface", "no", get_xdg_surface_types }, { "pong", "u", no_types },
};
static const struct wl_message wm_base_events[] = { { "ping", "u", no_types } };
static const struct wl_message xdg_surface_requests[] = {
	{ "destroy", "", no_types }, { "get_toplevel", "n", get_toplevel_types }, { "get_popup", "n?oo", no_types },
	{ "set_window_geometry", "iiii", no_types }, { "ack_configure", "u", no_types },
};
static const struct wl_message xdg_surface_events[] = { { "configure", "u", no_types } };
static const struct wl_message toplevel_requests[] = {
	{ "destroy", "", no_types }, { "set_parent", "?o", no_types }, { "set_title", "s", no_types },
};
static const struct wl_message toplevel_events[] = { { "configure", "iia", no_types }, { "close", "", no_types } };

static struct {
	const char *mode, *mime, *data;
	void *compositor, *shm, *wm_base, *manager;
	void *surface, *xdg_surface, *pool, *device, *source, *offer;
	int offered; /* the offer has the MIME type asked for */
	int width, height, mapped;
} peer;

static int (*peer_add_listener)(void *, const void *, void *);
static void *compositor_interface, *surface_interface, *shm_interface, *pool_interface, *buffer_interface,
	*pointer_interface, *manager_interface, *source_interface, *device_interface;

static void peer_say(const char *what)
{
	printf("PEER %s\n", what);
	fflush(stdout);
}

static void request(void *object, uint32_t opcode, union wl_argument *args)
{
	marshal(object, opcode, 0, proxy_version(object), 0, args);
}

static void destroy_request(void *object, uint32_t opcode)
{
	marshal(object, opcode, 0, proxy_version(object), 1 /* WL_MARSHAL_FLAG_DESTROY */, 0);
}

static void *create(void *object, uint32_t opcode, const void *interface, union wl_argument *args)
{
	return marshal(object, opcode, interface, proxy_version(object), 0, args);
}

/* ---- the window ---- */

static void peer_on_ping(void *data, void *wm_base, uint32_t serial)
{
	(void)data;
	union wl_argument args[1];
	args[0].u = serial;
	request(wm_base, 3, args);
}
static const struct { void (*ping)(void *, void *, uint32_t); } wm_base_listener = { peer_on_ping };

static void peer_on_configure(void *data, void *xdg_surface, uint32_t serial)
{
	(void)data;
	union wl_argument args[6];
	args[0].u = serial;
	request(xdg_surface, 4, args);
	int width = peer.width > 0 ? peer.width : 300, height = peer.height > 0 ? peer.height : 300;
	args[0].n = 0;
	args[1].i = 0;
	args[2].i = width;
	args[3].i = height;
	args[4].i = width * 4;
	args[5].u = 1; /* XRGB8888 */
	void *buffer = create(peer.pool, 0, buffer_interface, args);
	args[0].o = buffer;
	args[1].i = args[2].i = 0;
	request(peer.surface, 1, args);
	args[0].i = args[1].i = 0;
	args[2].i = width;
	args[3].i = height;
	request(peer.surface, 2, args);
	request(peer.surface, 6, 0);
	peer.mapped = 1;
}
static const struct { void (*configure)(void *, void *, uint32_t); } xdg_surface_listener = { peer_on_configure };

static void peer_on_size(void *data, void *toplevel, int32_t width, int32_t height, void *states)
{
	(void)data;
	(void)toplevel;
	(void)states;
	if (width > 0 && height > 0 && width <= 1920 && height <= 1200) {
		peer.width = width;
		peer.height = height;
	}
}
static void peer_on_close(void *data, void *toplevel) { (void)data; (void)toplevel; }
static const struct {
	void (*configure)(void *, void *, int32_t, int32_t, void *);
	void (*close)(void *, void *);
} toplevel_listener = { peer_on_size, peer_on_close };

/* ---- the drag it starts ---- */

static void peer_on_target(void *data, void *source, const char *mime) { (void)data; (void)source; (void)mime; }
static void peer_on_send(void *data, void *source, const char *mime, int32_t file)
{
	(void)data;
	(void)source;
	if (!strcmp(mime, peer.mime) && write(file, peer.data, strlen(peer.data)) == (ssize_t)strlen(peer.data))
		peer_say("sent");
	close(file);
}
static void peer_on_cancelled(void *data, void *source) { (void)data; (void)source; peer_say("cancelled"); }
static void peer_on_performed(void *data, void *source) { (void)data; (void)source; peer_say("performed"); }
static uint32_t peer_action;
static void peer_on_finished(void *data, void *source)
{
	(void)data;
	(void)source;
	printf("PEER finished %u\n", peer_action);
	fflush(stdout);
}
static void peer_on_action(void *data, void *source, uint32_t action)
{
	(void)data;
	(void)source;
	peer_action = action;
}
static const struct {
	void (*target)(void *, void *, const char *);
	void (*send)(void *, void *, const char *, int32_t);
	void (*cancelled)(void *, void *);
	void (*dnd_drop_performed)(void *, void *);
	void (*dnd_finished)(void *, void *);
	void (*action)(void *, void *, uint32_t);
} source_listener = { peer_on_target, peer_on_send, peer_on_cancelled, peer_on_performed, peer_on_finished,
	peer_on_action };

static void peer_on_enter(void *data, void *pointer, uint32_t serial, void *surface, int32_t x, int32_t y)
{
	(void)data; (void)pointer; (void)serial; (void)surface; (void)x; (void)y;
}
static void peer_on_leave(void *data, void *pointer, uint32_t serial, void *surface)
{
	(void)data; (void)pointer; (void)serial; (void)surface;
}
static void peer_on_motion(void *data, void *pointer, uint32_t time, int32_t x, int32_t y)
{
	(void)data; (void)pointer; (void)time; (void)x; (void)y;
}
static void peer_on_button(void *data, void *pointer, uint32_t serial, uint32_t time, uint32_t button, uint32_t state)
{
	(void)data; (void)pointer; (void)time; (void)button;
	if (!state || strcmp(peer.mode, "source") || peer.source)
		return;
	union wl_argument args[4];
	args[0].n = 0;
	peer.source = create(peer.manager, 0, source_interface, args);
	peer_add_listener(peer.source, &source_listener, 0);
	args[0].s = peer.mime;
	request(peer.source, 0, args);
	args[0].u = 1 | 2; /* copy, move */
	request(peer.source, 2, args);
	args[0].o = peer.source;
	args[1].o = peer.surface;
	args[2].o = 0;
	args[3].u = serial;
	request(peer.device, 0, args);
	peer_say("dragging");
}
static void peer_on_axis(void *data, void *pointer, uint32_t time, uint32_t axis, int32_t value)
{
	(void)data; (void)pointer; (void)time; (void)axis; (void)value;
}
static const struct {
	void (*enter)(void *, void *, uint32_t, void *, int32_t, int32_t);
	void (*leave)(void *, void *, uint32_t, void *);
	void (*motion)(void *, void *, uint32_t, int32_t, int32_t);
	void (*button)(void *, void *, uint32_t, uint32_t, uint32_t, uint32_t);
	void (*axis)(void *, void *, uint32_t, uint32_t, int32_t);
} pointer_listener = { peer_on_enter, peer_on_leave, peer_on_motion, peer_on_button, peer_on_axis };

/* ---- the drag it is the target of ---- */

static void peer_on_type(void *data, void *offer, const char *mime)
{
	(void)data;
	(void)offer;
	if (peer.mime && !strcmp(mime, peer.mime))
		peer.offered = 1;
}
static void peer_on_source_actions(void *data, void *offer, uint32_t actions) { (void)data; (void)offer; (void)actions; }
static void peer_on_offer_action(void *data, void *offer, uint32_t action) { (void)data; (void)offer; (void)action; }
static const struct {
	void (*offer)(void *, void *, const char *);
	void (*source_actions)(void *, void *, uint32_t);
	void (*action)(void *, void *, uint32_t);
} offer_listener = { peer_on_type, peer_on_source_actions, peer_on_offer_action };

static void peer_on_data_offer(void *data, void *device, void *offer)
{
	(void)data;
	(void)device;
	peer.offered = 0;
	peer_add_listener(offer, &offer_listener, 0);
}
static void peer_on_drag_enter(void *data, void *device, uint32_t serial, void *surface, int32_t x, int32_t y,
		void *offer)
{
	(void)data; (void)device; (void)surface; (void)x; (void)y;
	peer.offer = offer;
	if (!offer || !strcmp(peer.mode, "source"))
		return;
	int takes = !strcmp(peer.mode, "target") && peer.offered;
	union wl_argument args[2];
	args[0].u = serial;
	args[1].s = takes ? peer.mime : 0;
	request(offer, 0, args);
	args[0].u = args[1].u = takes;
	request(offer, 4, args);
	peer_say("entered");
}
static void peer_on_drag_leave(void *data, void *device) { (void)data; (void)device; }
static void peer_on_drag_motion(void *data, void *device, uint32_t time, int32_t x, int32_t y)
{
	(void)data; (void)device; (void)time; (void)x; (void)y;
}
static void peer_on_drop(void *data, void *device)
{
	(void)data;
	(void)device;
	static char got[1024];
	int ends[2];
	if (!peer.offer || strcmp(peer.mode, "target") || pipe(ends))
		return;
	union wl_argument args[2];
	args[0].s = peer.mime;
	args[1].h = ends[1];
	request(peer.offer, 1, args);
	flush(wl);
	close(ends[1]);
	size_t length = 0;
	ssize_t more = 1;
	struct pollfd in = { .fd = ends[0], .events = POLLIN };
	while (more > 0 && length < sizeof got - 1 && poll(&in, 1, 10000) == 1)
		if ((more = read(ends[0], got + length, sizeof got - 1 - length)) > 0)
			length += more;
	close(ends[0]);
	got[length] = 0;
	printf("PEER got %s\n", got);
	fflush(stdout);
	request(peer.offer, 3, 0);
	destroy_request(peer.offer, 2);
	peer.offer = 0;
}
static void peer_on_selection(void *data, void *device, void *offer) { (void)data; (void)device; (void)offer; }
static const struct {
	void (*data_offer)(void *, void *, void *);
	void (*enter)(void *, void *, uint32_t, void *, int32_t, int32_t, void *);
	void (*leave)(void *, void *);
	void (*motion)(void *, void *, uint32_t, int32_t, int32_t);
	void (*drop)(void *, void *);
	void (*selection)(void *, void *, void *);
} device_listener = { peer_on_data_offer, peer_on_drag_enter, peer_on_drag_leave, peer_on_drag_motion, peer_on_drop,
	peer_on_selection };

/* ---- the program ---- */

static void *bind_version(void *registry, uint32_t name, const void *interface, const char *interface_name,
		uint32_t version)
{
	union wl_argument args[4];
	args[0].u = name;
	args[1].s = interface_name;
	args[2].u = version;
	args[3].n = 0;
	return marshal(registry, 0, interface, version, 0, args);
}

static void peer_on_global(void *data, void *registry, uint32_t name, const char *interface, uint32_t version)
{
	(void)data;
	if (!strcmp(interface, "wl_seat") && !wl_seat)
		wl_seat = bind_global(registry, name, seat_interface, "wl_seat");
	else if (!strcmp(interface, "wl_compositor"))
		peer.compositor = bind_version(registry, name, compositor_interface, "wl_compositor", 1);
	else if (!strcmp(interface, "wl_shm"))
		peer.shm = bind_version(registry, name, shm_interface, "wl_shm", 1);
	else if (!strcmp(interface, "xdg_wm_base"))
		peer.wm_base = bind_version(registry, name, &wm_base_if, "xdg_wm_base", 1);
	else if (!strcmp(interface, "wl_data_device_manager") && version >= 3)
		peer.manager = bind_version(registry, name, manager_interface, "wl_data_device_manager", 3);
}
static const struct {
	void (*global)(void *, void *, uint32_t, const char *, uint32_t);
	void (*global_remove)(void *, void *, uint32_t);
} peer_registry_listener = { peer_on_global, on_global_remove };

static int drag_peer(int argc, char **argv)
{
	peer.mode = argc >= 1 ? argv[0] : "";
	peer.mime = argc >= 2 ? argv[1] : 0;
	peer.data = argc >= 3 ? argv[2] : "";
	if (!(!strcmp(peer.mode, "source") && argc == 3) && !(!strcmp(peer.mode, "target") && argc == 2) &&
	    !(!strcmp(peer.mode, "refuse") && argc == 1))
		die("unknown command of the drag peer");

	void *lib = dlopen("/usr/lib/native/libwayland-client.dylib", RTLD_NOW);
	if (!lib)
		die("libwayland-client");
	void *(*display_connect)(const char *) = need(lib, "wl_display_connect");
	int (*dispatch)(void *) = need(lib, "wl_display_dispatch");
	int (*get_fd)(void *) = need(lib, "wl_display_get_fd");
	peer_add_listener = need(lib, "wl_proxy_add_listener");
	marshal = need(lib, "wl_proxy_marshal_array_flags");
	proxy_version = need(lib, "wl_proxy_get_version");
	roundtrip = need(lib, "wl_display_roundtrip");
	flush = need(lib, "wl_display_flush");
	registry_interface = need(lib, "wl_registry_interface");
	seat_interface = need(lib, "wl_seat_interface");
	compositor_interface = need(lib, "wl_compositor_interface");
	surface_interface = need(lib, "wl_surface_interface");
	shm_interface = need(lib, "wl_shm_interface");
	pool_interface = need(lib, "wl_shm_pool_interface");
	buffer_interface = need(lib, "wl_buffer_interface");
	pointer_interface = need(lib, "wl_pointer_interface");
	manager_interface = need(lib, "wl_data_device_manager_interface");
	source_interface = need(lib, "wl_data_source_interface");
	device_interface = need(lib, "wl_data_device_interface");

	wm_base_if = (struct wl_interface){ "xdg_wm_base", 1, 4, wm_base_requests, 1, wm_base_events };
	xdg_surface_if = (struct wl_interface){ "xdg_surface", 1, 5, xdg_surface_requests, 1, xdg_surface_events };
	toplevel_if = (struct wl_interface){ "xdg_toplevel", 1, 3, toplevel_requests, 2, toplevel_events };
	get_xdg_surface_types[0] = &xdg_surface_if;
	get_xdg_surface_types[1] = surface_interface;
	get_toplevel_types[0] = &toplevel_if;

	wl = display_connect(0);
	if (!wl)
		die("no compositor");
	union wl_argument args[4];
	args[0].n = 0;
	void *registry = marshal(wl, 1, registry_interface, proxy_version(wl), 0, args);
	peer_add_listener(registry, &peer_registry_listener, 0);
	roundtrip(wl);
	if (!wl_seat || !peer.compositor || !peer.shm || !peer.wm_base || !peer.manager)
		die("compositor without what a drag needs");
	peer_add_listener(peer.wm_base, &wm_base_listener, 0);

	char path[] = "/tmp/drag-peer-shm.XXXXXX";
	int file = mkstemp(path);
	if (file < 0 || ftruncate(file, 1920 * 1200 * 4))
		die("no file for the window");
	unlink(path);
	args[0].n = 0;
	args[1].h = file;
	args[2].i = 1920 * 1200 * 4;
	peer.pool = create(peer.shm, 0, pool_interface, args);

	args[0].n = 0;
	args[1].o = wl_seat;
	peer.device = create(peer.manager, 1, device_interface, args);
	peer_add_listener(peer.device, &device_listener, 0);
	args[0].n = 0;
	void *pointer = create(wl_seat, 0, pointer_interface, args);
	peer_add_listener(pointer, &pointer_listener, 0);

	args[0].n = 0;
	peer.surface = create(peer.compositor, 0, surface_interface, args);
	args[0].n = 0;
	args[1].o = peer.surface;
	peer.xdg_surface = create(peer.wm_base, 2, &xdg_surface_if, args);
	peer_add_listener(peer.xdg_surface, &xdg_surface_listener, 0);
	args[0].n = 0;
	void *toplevel = create(peer.xdg_surface, 1, &toplevel_if, args);
	peer_add_listener(toplevel, &toplevel_listener, 0);
	args[0].s = "drag-peer";
	request(toplevel, 2, args);
	request(peer.surface, 6, 0);
	for (int i = 0; i < 20 && !peer.mapped; i++)
		roundtrip(wl);
	if (!peer.mapped)
		die("the peer window was not configured");
	roundtrip(wl);
	peer_say("ready");

	for (;;) {
		flush(wl);
		struct pollfd in[2] = { { .fd = get_fd(wl), .events = POLLIN }, { .fd = 0, .events = POLLIN } };
		if (poll(in, 2, 60000) <= 0 || in[1].revents)
			return 0;
		if (in[0].revents && dispatch(wl) < 0)
			return 1;
	}
}

#endif
