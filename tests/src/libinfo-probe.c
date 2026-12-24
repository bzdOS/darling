/* libinfo-probe: the calls of libsystem_info that a browser makes at start: getaddrinfo (net/dns/host_resolver),
 * getpwuid (base::GetHomeDir, NSHomeDirectory), getifaddrs and if_indextoname (net/base/network_interfaces), with the
 * group, unknown user and membership calls that sit beside them. Each must come from
 * /usr/lib/system/libsystem_info.dylib and answer. A name in LIBINFO_HOST is resolved too and only printed.
 * The interface list is also read by its sysctl: the loopback record, a short buffer and the two filters.
 * The two supplement libraries must still load over it; another error of theirs is only printed.
 * Prints LIBINFO <step> ok|FAIL and the verdict PROBE-OK or PROBE-FAIL. */
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <grp.h>
#include <ifaddrs.h>
#include <membership.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <net/route.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet6/in6_var.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/sysctl.h>
#include <unistd.h>

static int bad;

static void res(const char *step, int ok, const char *info)
{
	printf("LIBINFO %s %s (%s)\n", step, ok ? "ok" : "FAIL", info ? info : "-");
	fflush(stdout);
	if (!ok)
		bad++;
}

static void from_libinfo(const char *step, const void *fn)
{
	Dl_info di;
	const char *path = dladdr(fn, &di) && di.dli_fname ? di.dli_fname : "(unknown)";
	res(step, strstr(path, "/libsystem_info.dylib") != 0, path);
}

/* the supplement libraries were linked against the packaged libsystem_info and record its version as required */
static void loads(const char *step, const char *path)
{
	const char *err = dlopen(path, RTLD_NOW) ? 0 : dlerror();
	res(step, !(err && strstr(err, "libsystem_info")), err ? err : "loaded");
}

/* returns 1 when the name resolves and one of the addresses is `want` (any address when want is 0) */
static int resolve(const char *host, int flags, const char *want)
{
	struct addrinfo hints, *list = 0, *p;
	int found = 0;

	memset(&hints, 0, sizeof hints);
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = flags;
	printf("LIBINFO getaddrinfo %s: asked\n", host);
	fflush(stdout);
	int rc = getaddrinfo(host, "80", &hints, &list);
	if (rc) {
		printf("LIBINFO getaddrinfo %s: rc=%d %s\n", host, rc, gai_strerror(rc));
		return 0;
	}
	for (p = list; p; p = p->ai_next) {
		char text[INET6_ADDRSTRLEN] = "?";
		const void *addr = p->ai_family == AF_INET ? (const void *)&((struct sockaddr_in *)p->ai_addr)->sin_addr
			: (const void *)&((struct sockaddr_in6 *)p->ai_addr)->sin6_addr;
		inet_ntop(p->ai_family, addr, text, sizeof text);
		printf("LIBINFO getaddrinfo %s: family=%d address=%s\n", host, p->ai_family, text);
		if (!want || !strcmp(text, want))
			found = 1;
	}
	freeaddrinfo(list);
	return found;
}

/* START_PROBE_MEMBERSHIP */
static void membership(uid_t uid)
{
	uuid_t uuid;
	id_t back = (id_t)-1;
	int type = -1;
	char info[64];
	int rc = mbr_uid_to_uuid(uid, uuid);
	int rc2 = rc ? -1 : mbr_uuid_to_id(uuid, &back, &type);

	snprintf(info, sizeof info, "uid=%u rc=%d,%d id=%u type=%d", uid, rc, rc2, back, type);
	res(uid ? "mbr-uid-roundtrip" : "mbr-root-roundtrip", !rc && !rc2 && back == uid && type == ID_TYPE_UID, info);
}
/* END_PROBE_MEMBERSHIP */

/* START_PROBE_IFADDRS */
/* lo0 as getifaddrs lists it: a link entry with the real index, loopback/8, the flags, and a link-local address */
static void interfaces(unsigned int index)
{
	const unsigned int want = IFF_UP | IFF_LOOPBACK | IFF_RUNNING | IFF_MULTICAST;
	struct ifaddrs *list = 0, *p;
	int links = 0, inet = 0, inet6 = 0, flags_ok = 1, local_ok = 0;
	char info[160] = "no link-local address", link[64] = "no link entry", mask[INET_ADDRSTRLEN] = "?";
	unsigned int flags = 0;

	int rc = getifaddrs(&list);
	res("getifaddrs", !rc && list, rc ? strerror(errno) : 0);
	if (rc)
		return;
	for (p = list; p; p = p->ifa_next) {
		int family = p->ifa_addr ? p->ifa_addr->sa_family : -1;
		printf("LIBINFO if %s family=%d flags=0x%x\n", p->ifa_name, family, p->ifa_flags);
		if (strcmp(p->ifa_name, "lo0"))
			continue;
		flags = p->ifa_flags;
		if ((flags & want) != want || (flags & IFF_BROADCAST))
			flags_ok = 0;
		if (family == AF_LINK) {
			const struct sockaddr_dl *dl = (const struct sockaddr_dl *)p->ifa_addr;
			snprintf(link, sizeof link, "index=%u/%u type=%u name=%.*s", dl->sdl_index, index, dl->sdl_type,
				dl->sdl_nlen, dl->sdl_data);
			if (dl->sdl_index == index && dl->sdl_type == IFT_LOOP && dl->sdl_nlen == 3 &&
			    !memcmp(dl->sdl_data, "lo0", 3))
				links++;
		} else if (family == AF_INET) {
			const struct sockaddr_in *a = (const struct sockaddr_in *)p->ifa_addr;
			if (a->sin_addr.s_addr != htonl(INADDR_LOOPBACK) || !p->ifa_netmask)
				continue;
			const struct sockaddr_in *m = (const struct sockaddr_in *)p->ifa_netmask;
			inet_ntop(AF_INET, &m->sin_addr, mask, sizeof mask);
			if (m->sin_addr.s_addr == htonl(0xff000000))
				inet++;
		} else if (family == AF_INET6) {
			const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)p->ifa_addr;
			inet6++;
			if (!IN6_IS_ADDR_LINKLOCAL(&a->sin6_addr) || !p->ifa_netmask)
				continue;
			/* binding it works with the host kernel's index for lo0 only: the index is not a made-up one */
			int s = socket(AF_INET6, SOCK_DGRAM, 0);
			int bound = s < 0 ? -1 : bind(s, p->ifa_addr, p->ifa_addr->sa_len);
			int err = bound ? errno : 0;
			const struct sockaddr_in6 *m = (const struct sockaddr_in6 *)p->ifa_netmask;
			snprintf(info, sizeof info, "scope=%u/%u len=%u mask=%02x%02x bind=%d errno=%d", a->sin6_scope_id,
				index, a->sin6_len, m->sin6_addr.s6_addr[7], m->sin6_addr.s6_addr[8], bound, err);
			local_ok = a->sin6_scope_id == index && m->sin6_addr.s6_addr[7] == 0xff &&
				m->sin6_addr.s6_addr[8] == 0 && !bound;
			if (s >= 0)
				close(s);
		}
	}
	freeifaddrs(list);

	char text[32];
	snprintf(text, sizeof text, "flags=0x%x", flags);
	res("getifaddrs-lo0-flags", flags && flags_ok, text);
	res("getifaddrs-lo0-link", links == 1, link);
	res("getifaddrs-lo0-inet", inet == 1, mask);
	res("getifaddrs-lo0-inet6", local_ok, info);

	/* the same list by its sysctl: a buffer one byte short, then lo0's IPv6 records alone */
	int mib[6] = { CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST, 0 };
	size_t need = 0;
	rc = sysctl(mib, 6, 0, &need, 0, 0);
	char *buf = rc || !need ? 0 : malloc(need);
	if (!buf) {
		res("iflist-size", 0, rc ? strerror(errno) : "empty");
		return;
	}
	size_t len = need - 1;
	errno = 0;
	rc = sysctl(mib, 6, buf, &len, 0, 0);
	snprintf(info, sizeof info, "rc=%d errno=%d need=%zu written=%zu", rc, errno, need, len);
	res("iflist-short-buffer", rc == -1 && errno == ENOMEM && len < need - 1, info);

	mib[3] = AF_INET6;
	mib[5] = (int)index;
	len = need;
	rc = sysctl(mib, 6, buf, &len, 0, 0);
	int heads = 0, addrs = 0, others = 0;
	for (size_t off = 0; !rc && off + sizeof(struct ifa_msghdr) <= len; ) {
		const struct if_msghdr *m = (const struct if_msghdr *)(buf + off);
		/* both kinds of header keep the index at the same place */
		if (!m->ifm_msglen)
			break;
		if (m->ifm_index != index)
			others++;
		else if (m->ifm_type == RTM_IFINFO)
			heads++;
		else if (m->ifm_type == RTM_NEWADDR)
			addrs++;
		off += m->ifm_msglen;
	}
	snprintf(info, sizeof info, "rc=%d interfaces=%d addresses=%d/%d foreign=%d", rc, heads, addrs, inet6, others);
	res("iflist-filter", !rc && heads == 1 && addrs && addrs == inet6 && !others, info);
	free(buf);
}
/* END_PROBE_IFADDRS */

/* START_PROBE_IN6_IOCTL */
/* one IPv6 address query about an address getifaddrs listed, asked the way a program asks it; returns errno */
static int in6_query(int s, unsigned long cmd, const char *name, const struct sockaddr *addr, struct in6_ifreq *req)
{
	memset(req, 0, sizeof *req);
	strlcpy(req->ifr_name, name, sizeof req->ifr_name);
	memcpy(&req->ifr_ifru.ifru_addr, addr, sizeof req->ifr_ifru.ifru_addr);
	return ioctl(s, cmd, req) ? errno : 0;
}

/* The ioctls carry a sockaddr_in6, whose family Darwin and the host number differently. The flags printed are to
 * be read next to the host's ifconfig; on lo0 it shows none. */
static void in6_ioctls(void)
{
	struct ifaddrs *list = 0, *p;
	int total = 0, answered = 0, local = 0, local_clean = 0, local_mask = 0, local_addr = 0, local_life = 0;
	int s = socket(AF_INET6, SOCK_DGRAM, 0);
	if (s < 0 || getifaddrs(&list)) {
		res("ioctl-in6-setup", 0, strerror(errno));
		return;
	}
	for (p = list; p; p = p->ifa_next) {
		if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET6)
			continue;
		const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)p->ifa_addr;
		struct in6_ifreq req;
		char text[INET6_ADDRSTRLEN] = "?";
		inet_ntop(AF_INET6, &a->sin6_addr, text, sizeof text);
		int err = in6_query(s, SIOCGIFAFLAG_IN6, p->ifa_name, p->ifa_addr, &req);
		int flags = err ? 0 : req.ifr_ifru.ifru_flags6;
		printf("LIBINFO ifaflag6 %s %s errno=%d flags=0x%x\n", p->ifa_name, text, err, flags);
		total++;
		answered += !err;
		if (strcmp(p->ifa_name, "lo0"))
			continue;
		local++;
		local_clean += !err && !flags;
		if (p->ifa_netmask && !in6_query(s, SIOCGIFNETMASK_IN6, p->ifa_name, p->ifa_addr, &req)) {
			const struct sockaddr_in6 *m = (const struct sockaddr_in6 *)p->ifa_netmask;
			local_mask += req.ifr_ifru.ifru_addr.sin6_family == AF_INET6 &&
				!memcmp(&req.ifr_ifru.ifru_addr.sin6_addr, &m->sin6_addr, sizeof m->sin6_addr);
		}
		if (!in6_query(s, SIOCGIFADDR_IN6, p->ifa_name, p->ifa_addr, &req))
			local_addr += req.ifr_ifru.ifru_addr.sin6_family == AF_INET6 &&
				!memcmp(&req.ifr_ifru.ifru_addr.sin6_addr, &a->sin6_addr, sizeof a->sin6_addr);
		if (!in6_query(s, SIOCGIFALIFETIME_IN6, p->ifa_name, p->ifa_addr, &req))
			local_life += !req.ifr_ifru.ifru_lifetime.ia6t_expire &&
				req.ifr_ifru.ifru_lifetime.ia6t_vltime == 0xffffffffu;
	}
	freeifaddrs(list);

	char info[96];
	snprintf(info, sizeof info, "answered=%d/%d", answered, total);
	res("ioctl-aflag6", total && answered == total, info);
	snprintf(info, sizeof info, "clean=%d/%d", local_clean, local);
	res("ioctl-aflag6-lo0", local >= 2 && local_clean == local, info);
	snprintf(info, sizeof info, "mask=%d addr=%d lifetime=%d of %d", local_mask, local_addr, local_life, local);
	res("ioctl-in6-lo0", local && local_mask == local && local_addr == local && local_life == local, info);

	/* Darwin's SIOCGIFCAP is the host's "take the interface back from a jail": refused, not passed on */
	struct ifreq ifr;
	memset(&ifr, 0, sizeof ifr);
	strlcpy(ifr.ifr_name, "lo0", sizeof ifr.ifr_name);
	int err = ioctl(s, SIOCGIFCAP, &ifr) ? errno : 0;
	snprintf(info, sizeof info, "errno=%d", err);
	res("ioctl-foreign-number", err == EOPNOTSUPP || err == ENOTSUP, info);
	close(s);
}
/* END_PROBE_IN6_IOCTL */

int main(void)
{
	from_libinfo("lib-getaddrinfo", (const void *)getaddrinfo);
	from_libinfo("lib-getpwuid", (const void *)getpwuid);
	from_libinfo("lib-if_indextoname", (const void *)if_indextoname);
	from_libinfo("lib-getifaddrs", (const void *)getifaddrs);
	from_libinfo("lib-getgrnam", (const void *)getgrnam);
	from_libinfo("lib-mbr_uid_to_uuid", (const void *)mbr_uid_to_uuid);

	loads("dlopen-suppl", "/usr/lib/suppl.dylib");
	loads("dlopen-cg-supl", "/usr/lib/cg-supl.dylib");

	struct passwd *pw = getpwuid(0);
	res("getpwuid-root", pw && !strcmp(pw->pw_name, "root"), pw ? pw->pw_dir : "no entry");
	pw = getpwuid(getuid());
	res("getpwuid-self", pw && pw->pw_uid == getuid() && pw->pw_dir && *pw->pw_dir, pw ? pw->pw_name : "no entry");

	struct group *gr = getgrnam("wheel");
	res("getgrnam-wheel", gr && gr->gr_gid == 0 && !strcmp(gr->gr_name, "wheel"), gr ? gr->gr_name : "no entry");
	printf("LIBINFO getpwnam of an unknown name: asked\n");
	fflush(stdout);
	pw = getpwnam("no-such-user-libinfo-probe");
	res("getpwnam-unknown", !pw, pw ? pw->pw_name : "no entry");

	membership(0);
	membership(501);

	unsigned int index = if_nametoindex("lo0");
	char name[IF_NAMESIZE] = "";
	res("if_nametoindex-lo0", index != 0, 0);
	res("if_indextoname", index && if_indextoname(index, name) && !strcmp(name, "lo0"), name);
	interfaces(index);
	in6_ioctls();

	res("getaddrinfo-numeric", resolve("127.0.0.1", AI_NUMERICHOST, "127.0.0.1"), 0);
	res("getaddrinfo-localhost", resolve("localhost", 0, "127.0.0.1"), 0);

	const char *host = getenv("LIBINFO_HOST");
	if (host)
		printf("LIBINFO host %s resolved=%d\n", host, resolve(host, 0, 0));

	if (bad)
		printf("PROBE-FAIL libinfo-probe: steps=%d\n", bad);
	else
		printf("PROBE-OK libinfo-probe\n");
	fflush(stdout);
	return bad != 0;
}
