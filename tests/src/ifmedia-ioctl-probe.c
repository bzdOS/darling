/* ifmedia-ioctl-probe.c - ioctl(SIOCGIFMEDIA) and ioctl(SIOCGIFXMEDIA).
 *
 * START_AI_HEADER
 * MODULE: tests/src/ifmedia-ioctl-probe.c
 * PURPOSE: a program that asks for the media of an interface gets Darwin's answer: the type, the status and the
 *   words of an Ethernet interface, EOPNOTSUPP for one without media, ENXIO for a name nobody has. A short list
 *   is filled and is not an error, nothing is written behind it, and a bad address is EFAULT.
 * INTERFACE: no arguments. Prints PROBE-CASE lines and one final PROBE-OK / PROBE-FAIL verdict line, exit 0 or 1;
 *   PROBE-UNTESTED, exit 3, when no interface of the guest has media.
 * END_AI_HEADER
 */
#include <errno.h>
#include <net/if.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#define NAME "ifmedia-ioctl-probe"

#pragma pack(push, 4)
struct media_request {
	char name[IFNAMSIZ];
	int current, mask, status, active, count;
	int *list;
};
#pragma pack(pop)

#define GET_MEDIA  _IOWR('i', 56, struct media_request)
#define GET_XMEDIA _IOWR('i', 72, struct media_request)

/* net/if_media.h */
#define TYPE(word)    ((word) & 0xe0)
#define SUBTYPE(word) ((word) & 0xf001f)
#define ETHER    0x20
#define WIFI     0x80
#define NONE     2
#define OTHER    31
#define EXTENDED 0xf0000
#define VALID    1
#define ACTIVE   2

#define UNTOUCHED 0x55aa55aa
#define ROOM      64

static int bad, sock;

static void check(int ok, const char *what, long got)
{
	printf("PROBE-CASE %s %s (%#lx, errno %d)\n", what, ok ? "ok" : "FAIL", got, errno);
	bad += !ok;
}

static int ask(unsigned long command, struct media_request *request, const char *name, int count, int *list)
{
	memset(request, 0, sizeof(*request));
	strlcpy(request->name, name, sizeof(request->name));
	request->mask = UNTOUCHED;
	request->count = count;
	request->list = list;
	errno = 0;
	return ioctl(sock, command, request);
}

/* the words of the first `count` entries are of the type of the interface, the rest is as it was */
static int list_is(const int *list, int count, int type)
{
	for (int i = 0; i < ROOM; i++)
		if (i < count ? TYPE(list[i]) != type : list[i] != UNTOUCHED)
			return 0;
	return 1;
}

static void fill(int *list)
{
	for (int i = 0; i < ROOM; i++)
		list[i] = UNTOUCHED;
}

int main(void)
{
	struct if_nameindex *names = if_nameindex();
	struct media_request request, wide;
	int list[ROOM], total, type, r;
	const char *name = NULL;
	void *hole;

	setbuf(stdout, NULL);
	sock = socket(AF_INET, SOCK_DGRAM, 0);
	hole = mmap(NULL, getpagesize(), PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (names == NULL || sock < 0 || hole == MAP_FAILED) {
		printf("PROBE-FAIL " NAME " setup errno=%d\n", errno);
		return 1;
	}

	r = ask(GET_MEDIA, &request, "nosuch0", 0, NULL);
	check(r == -1 && errno == ENXIO, "unknown-name", r);
	r = ask(GET_XMEDIA, &request, "nosuch0", 0, NULL);
	check(r == -1 && errno == ENXIO, "unknown-name-extended", r);
	r = ask(GET_MEDIA, &request, "lo0", 0, NULL);
	check(r == -1 && errno == EOPNOTSUPP, "loopback-has-no-media", r);
	errno = 0;
	r = ioctl(sock, GET_MEDIA, hole);
	check(r == -1 && errno == EFAULT, "bad-request", r);

	for (struct if_nameindex *n = names; n->if_index != 0 && name == NULL; n++) {
		r = ask(GET_MEDIA, &request, n->if_name, 0, NULL);
		printf("interface %s: %d errno=%d current=%#x active=%#x status=%#x count=%d\n", n->if_name, r, errno,
		    request.current, request.active, request.status, request.count);
		if (r == 0 && request.count > 0)
			name = n->if_name;
	}
	if (name == NULL) {
		printf(bad ? "PROBE-FAIL " NAME " bad=%d\n" : "PROBE-UNTESTED " NAME " no interface has media\n", bad);
		return bad ? 1 : 3;
	}

	total = request.count;
	type = TYPE(request.current);
	check(type == ETHER || type == WIFI, "type", request.current);
	check(request.mask == UNTOUCHED, "mask-untouched", request.mask);
	check((request.status & VALID) != 0 && (request.status & ~(VALID | ACTIVE)) == 0, "status", request.status);
	/* a link that is up has a speed: IFM_NONE here is a host subtype read as Darwin's */
	check(!(request.status & ACTIVE) || SUBTYPE(request.active) != NONE, "active-word", request.active);
	check((request.active & EXTENDED) == 0, "active-word-is-compatible", request.active);

	r = ask(GET_XMEDIA, &wide, name, 0, NULL);
	check(r == 0 && wide.count == total && wide.status == request.status, "extended-count", r == 0 ? wide.count : r);
	check(wide.active == request.active || SUBTYPE(request.active) == OTHER, "extended-active", wide.active);

	fill(list);
	r = ask(GET_MEDIA, &request, name, ROOM, list);
	check(r == 0 && request.count == total && list_is(list, total, type), "whole-list", r == 0 ? request.count : r);
	fill(list);
	r = ask(GET_MEDIA, &request, name, 1, list);
	check(r == 0 && request.count == 1 && list_is(list, 1, type), "one-entry", r == 0 ? request.count : r);
	r = ask(GET_MEDIA, &request, name, ROOM, NULL);
	check(r == 0 && request.count == total, "no-list", r == 0 ? request.count : r);
	r = ask(GET_MEDIA, &request, name, ROOM, hole);
	check(r == -1 && errno == EFAULT, "bad-list", r);
	r = ask(GET_MEDIA, &request, name, -1, list);
	check(r == -1 && errno == EINVAL, "negative-count", r);

	if_freenameindex(names);
	printf(bad ? "PROBE-FAIL " NAME " bad=%d\n" : "PROBE-OK " NAME " all cases\n", bad);
	return bad != 0;
}
