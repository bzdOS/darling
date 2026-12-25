/* clipboard-peer.h: a program that is not a Darling one, for the other end of the clipboard. It speaks to the
 * compositor over a connection of its own, through libwayland-client, with ext_data_control_v1: that needs no window
 * and no keyboard focus, and it shows the MIME types and the bytes as any Wayland client gets them.
 * Include it after virtual-input.h. clipboard_peer() is the whole program:
 *   types               prints the offered MIME types of the selection, one a line
 *   paste <mime>        writes what the selection gives for the type to stdout; exit 2 if it is not offered
 *   copy <mime> <text> [<mime> <text>]
 *                       sets the selection, prints "PEER serving" and serves it until stdin ends or another takes it
 *   keep                does as a clipboard manager: takes the selection over with every type it has, the same bytes
 *                       for each, and serves it as copy does */
#ifndef PROBE_CLIPBOARD_PEER_H
#define PROBE_CLIPBOARD_PEER_H

#include <poll.h>
#include <stdio.h>

static struct wl_interface control_manager_if, control_device_if, control_source_if, control_offer_if;
static const void *control_offer_types[1], *control_source_types[1], *control_new_source_types[1];
static const void *control_new_device_types[2];
static const struct wl_message control_manager_requests[] = {
	{ "create_data_source", "n", control_new_source_types }, { "get_data_device", "no", control_new_device_types },
	{ "destroy", "", no_types },
};
static const struct wl_message control_device_requests[] = {
	{ "set_selection", "?o", control_source_types }, { "destroy", "", no_types },
	{ "set_primary_selection", "?o", control_source_types },
};
static const struct wl_message control_device_events[] = {
	{ "data_offer", "n", control_offer_types }, { "selection", "?o", control_offer_types },
	{ "finished", "", no_types }, { "primary_selection", "?o", control_offer_types },
};
static const struct wl_message control_source_requests[] = { { "offer", "s", no_types }, { "destroy", "", no_types } };
static const struct wl_message control_source_events[] = { { "send", "sh", no_types }, { "cancelled", "", no_types } };
static const struct wl_message control_offer_requests[] = {
	{ "receive", "sh", no_types }, { "destroy", "", no_types },
};
static const struct wl_message control_offer_events[] = { { "offer", "s", no_types } };

#define PEER_TYPES 64
#define PEER_BYTES 4096
static struct {
	const char *mime;
	char bytes[PEER_BYTES];
	size_t length;
} peer_served[PEER_TYPES];
static int peer_served_count;
static struct {
	void *offer;
	int count;
	char types[PEER_TYPES][128];
} peer_announced, peer_selected;
static void *control_manager;
static int peer_cancelled;
static int (*peer_add_listener)(void *, const void *, void *);

static void peer_on_type(void *data, void *offer, const char *mime)
{
	(void)data;
	if (offer == peer_announced.offer && peer_announced.count < PEER_TYPES)
		snprintf(peer_announced.types[peer_announced.count++], sizeof peer_announced.types[0], "%s", mime);
}
static const struct { void (*offer)(void *, void *, const char *); } peer_offer_listener = { peer_on_type };

static void peer_on_data_offer(void *data, void *device, void *offer)
{
	(void)data;
	(void)device;
	peer_announced.offer = offer;
	peer_announced.count = 0;
	peer_add_listener(offer, &peer_offer_listener, 0);
}
static void peer_on_selection(void *data, void *device, void *offer)
{
	(void)data;
	(void)device;
	if (offer && offer == peer_announced.offer)
		peer_selected = peer_announced;
	else
		peer_selected.offer = 0, peer_selected.count = 0;
}
static void peer_on_finished(void *data, void *device) { (void)data; (void)device; }
static void peer_on_primary(void *data, void *device, void *offer) { (void)data; (void)device; (void)offer; }
static const struct {
	void (*data_offer)(void *, void *, void *);
	void (*selection)(void *, void *, void *);
	void (*finished)(void *, void *);
	void (*primary_selection)(void *, void *, void *);
} peer_device_listener = { peer_on_data_offer, peer_on_selection, peer_on_finished, peer_on_primary };

static void peer_on_send(void *data, void *source, const char *mime, int32_t file)
{
	(void)data;
	(void)source;
	for (int i = 0; i < peer_served_count; i++) {
		if (strcmp(peer_served[i].mime, mime))
			continue;
		for (size_t sent = 0; sent < peer_served[i].length;) {
			ssize_t put = write(file, peer_served[i].bytes + sent, peer_served[i].length - sent);
			if (put <= 0)
				break;
			sent += put;
		}
		break;
	}
	close(file);
}
static void peer_on_cancelled(void *data, void *source) { (void)data; (void)source; peer_cancelled = 1; }
static const struct {
	void (*send)(void *, void *, const char *, int32_t);
	void (*cancelled)(void *, void *);
} peer_source_listener = { peer_on_send, peer_on_cancelled };

static void peer_on_global(void *data, void *registry, uint32_t name, const char *interface, uint32_t version)
{
	(void)data;
	(void)version;
	if (!strcmp(interface, "wl_seat") && !wl_seat)
		wl_seat = bind_global(registry, name, seat_interface, "wl_seat");
	else if (!strcmp(interface, control_manager_if.name))
		control_manager = bind_global(registry, name, &control_manager_if, control_manager_if.name);
}
static const struct {
	void (*global)(void *, void *, uint32_t, const char *, uint32_t);
	void (*global_remove)(void *, void *, uint32_t);
} peer_registry_listener = { peer_on_global, on_global_remove };

/* all the selection gives for one of its types; -1 if it does not end within the time or the space */
static long peer_receive(const char *mime, char *bytes, size_t space)
{
	int ends[2];
	union wl_argument args[2];
	if (pipe(ends))
		return -1;
	args[0].s = mime;
	args[1].h = ends[1];
	marshal(peer_selected.offer, 0, 0, 1, 0, args);
	flush(wl);
	close(ends[1]);
	size_t length = 0;
	ssize_t got = -1;
	struct pollfd in = { .fd = ends[0], .events = POLLIN };
	while (length < space && poll(&in, 1, 10000) == 1 && (got = read(ends[0], bytes + length, space - length)) > 0)
		length += got;
	close(ends[0]);
	return got == 0 ? (long)length : -1;
}

static int clipboard_peer(int argc, char **argv)
{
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

	control_manager_if = (struct wl_interface){ "ext_data_control_manager_v1", 1, 3, control_manager_requests, 0, 0 };
	control_device_if = (struct wl_interface){ "ext_data_control_device_v1", 1, 3, control_device_requests, 4,
			control_device_events };
	control_source_if = (struct wl_interface){ "ext_data_control_source_v1", 1, 2, control_source_requests, 2,
			control_source_events };
	control_offer_if = (struct wl_interface){ "ext_data_control_offer_v1", 1, 2, control_offer_requests, 1,
			control_offer_events };
	control_offer_types[0] = &control_offer_if;
	control_source_types[0] = &control_source_if;
	control_new_source_types[0] = &control_source_if;
	control_new_device_types[0] = &control_device_if;
	control_new_device_types[1] = seat_interface;

	wl = display_connect(0);
	if (!wl)
		die("no compositor");
	union wl_argument args[2];
	args[0].n = 0;
	void *registry = marshal(wl, 1, registry_interface, proxy_version(wl), 0, args);
	peer_add_listener(registry, &peer_registry_listener, 0);
	roundtrip(wl);
	if (!wl_seat || !control_manager)
		die("compositor without a seat or without ext_data_control_manager_v1");
	args[0].n = 0;
	args[1].o = wl_seat;
	void *device = marshal(control_manager, 1, &control_device_if, 1, 0, args);
	peer_add_listener(device, &peer_device_listener, 0);
	roundtrip(wl);

	if (argc == 1 && !strcmp(argv[0], "types")) {
		for (int i = 0; i < peer_selected.count; i++)
			printf("%s\n", peer_selected.types[i]);
		return 0;
	}
	if (argc == 2 && !strcmp(argv[0], "paste")) {
		int offered = 0, ends[2];
		for (int i = 0; i < peer_selected.count; i++)
			offered |= !strcmp(peer_selected.types[i], argv[1]);
		if (!offered || pipe(ends))
			return 2;
		args[0].s = argv[1];
		args[1].h = ends[1];
		marshal(peer_selected.offer, 0, 0, 1, 0, args);
		flush(wl);
		close(ends[1]);
		char bytes[4096];
		struct pollfd in = { .fd = ends[0], .events = POLLIN };
		while (poll(&in, 1, 10000) == 1) {
			ssize_t got = read(ends[0], bytes, sizeof bytes);
			if (got <= 0)
				return got != 0;
			if (write(1, bytes, got) != got)
				return 1;
		}
		return 1;
	}
	int copy = argc >= 3 && argc % 2 == 1 && !strcmp(argv[0], "copy");
	if (copy) {
		for (int i = 1; i + 1 < argc && peer_served_count < PEER_TYPES; i += 2) {
			peer_served[peer_served_count].mime = argv[i];
			peer_served[peer_served_count].length = strlen(argv[i + 1]);
			if (peer_served[peer_served_count].length > PEER_BYTES)
				die("too much to copy");
			memcpy(peer_served[peer_served_count++].bytes, argv[i + 1], strlen(argv[i + 1]));
		}
	}
	int keep = argc == 1 && !strcmp(argv[0], "keep");
	if (keep) {
		for (int i = 0; i < peer_selected.count; i++) {
			long length = peer_receive(peer_selected.types[i], peer_served[i].bytes, PEER_BYTES);
			if (length < 0)
				die("the selection could not be kept");
			peer_served[i].mime = peer_selected.types[i];
			peer_served[i].length = length;
			peer_served_count++;
		}
		if (!peer_served_count)
			die("there is nothing to keep");
	}
	if (copy || keep) {
		args[0].n = 0;
		void *source = marshal(control_manager, 0, &control_source_if, 1, 0, args);
		peer_add_listener(source, &peer_source_listener, 0);
		for (int i = 0; i < peer_served_count; i++) {
			args[0].s = peer_served[i].mime;
			marshal(source, 0, 0, 1, 0, args);
		}
		args[0].o = source;
		marshal(device, 0, 0, 1, 0, args);
		roundtrip(wl);
		printf("PEER serving\n");
		fflush(stdout);
		while (!peer_cancelled) {
			flush(wl);
			struct pollfd in[2] = { { .fd = get_fd(wl), .events = POLLIN }, { .fd = 0, .events = POLLIN } };
			if (poll(in, 2, 60000) <= 0 || in[1].revents)
				break;
			if (in[0].revents && dispatch(wl) < 0)
				return 1;
		}
		return 0;
	}
	die("unknown command of the clipboard peer");
	return 1;
}

#endif
