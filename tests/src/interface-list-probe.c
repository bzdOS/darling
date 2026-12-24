/* interface-list-probe.c - sysctl(NET_RT_IFLIST) and getifaddrs().
 *
 * START_AI_HEADER
 * MODULE: tests/src/interface-list-probe.c
 * PURPOSE: the size question (a NULL buffer) is answered whatever the length held before the call: getifaddrs()
 *   asks it with an uninitialized one. A buffer that is too short is ENOMEM, a bad one is EFAULT, and the list
 *   itself is made of whole records and names the loopback interface.
 * INTERFACE: no arguments. Prints PROBE-CASE lines and one final PROBE-OK / PROBE-FAIL verdict line, exit 0 or 1.
 * END_AI_HEADER
 */
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define NAME "interface-list-probe"

static int bad;

static void check(int ok, const char *what, long got)
{
	printf("PROBE-CASE %s %s (%ld, errno %d)\n", what, ok ? "ok" : "FAIL", got, errno);
	bad += !ok;
}

static int list(void *old, size_t *len)
{
	int mib[6] = { CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST, 0 };

	errno = 0;
	return sysctl(mib, 6, old, len, NULL, 0);
}

int main(void)
{
	static const size_t before[] = { 0, 1, 64, 4096, 1u << 20, (size_t)-1 };
	static const char *const names[] = { "size-after-0", "size-after-1", "size-after-64", "size-after-4096",
		"size-after-1m", "size-after-max" };
	size_t need = 0, len;
	int r;

	setbuf(stdout, NULL);
	for (size_t i = 0; i < sizeof(before) / sizeof(before[0]); i++) {
		len = before[i];
		r = list(NULL, &len);
		if (i == 0)
			need = len;
		/* the list may change between two calls, not by an order of magnitude */
		check(r == 0 && len >= sizeof(struct if_msghdr) && len < need * 4 + 4096, names[i], r == 0 ? (long)len : r);
	}
	if (bad != 0 || need == 0) {
		printf("PROBE-FAIL %s bad=%d\n", NAME, bad);
		return 1;
	}

	size_t room = need * 2 + 4096;
	char *buf = malloc(room);
	if (buf == NULL) {
		printf("PROBE-FAIL %s malloc\n", NAME);
		return 1;
	}
	len = room;
	r = list(buf, &len);
	check(r == 0 && len > 0 && len <= room, "list", r == 0 ? (long)len : r);

	int interfaces = 0, addresses = 0, broken = 0;
	size_t off = 0;
	while (r == 0 && off < len) {
		const struct if_msghdr *m = (const struct if_msghdr *)(buf + off);

		if (m->ifm_msglen == 0 || m->ifm_msglen > len - off || m->ifm_version != RTM_VERSION) {
			broken = 1;
			break;
		}
		interfaces += m->ifm_type == RTM_IFINFO;
		addresses += m->ifm_type == RTM_NEWADDR;
		off += m->ifm_msglen;
	}
	check(r == 0 && !broken && off == len && interfaces > 0, "whole-records", interfaces);

	len = sizeof(struct if_msghdr) - 1;
	r = list(buf, &len);
	check(r == -1 && errno == ENOMEM, "short-buffer", r);

	char *none = mmap(NULL, (size_t)getpagesize(), PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	len = room;
	r = none == MAP_FAILED ? 0 : list(none, &len);
	check(r == -1 && errno == EFAULT, "bad-buffer", r);

	struct ifaddrs *all = NULL;
	int loopback = 0;
	errno = 0;
	r = getifaddrs(&all);
	for (const struct ifaddrs *a = r == 0 ? all : NULL; a != NULL; a = a->ifa_next)
		if ((a->ifa_flags & IFF_LOOPBACK) != 0 && a->ifa_addr != NULL && a->ifa_addr->sa_family == AF_INET &&
		    ((const struct sockaddr_in *)a->ifa_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK))
			loopback = 1;
	check(r == 0 && loopback, "getifaddrs-loopback", r);
	if (r == 0)
		freeifaddrs(all);
	free(buf);

	printf("%s %s interfaces=%d addresses=%d bad=%d\n", bad ? "PROBE-FAIL" : "PROBE-OK", NAME, interfaces, addresses, bad);
	return bad != 0;
}
