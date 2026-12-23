/* libinfo-probe: the calls of libsystem_info that a browser makes at start: getaddrinfo (net/dns/host_resolver),
 * getpwuid (base::GetHomeDir, NSHomeDirectory) and if_indextoname (net/base/network_interfaces). Each must come from
 * /usr/lib/system/libsystem_info.dylib and answer. A name in LIBINFO_HOST is resolved too and only printed.
 * The two supplement libraries must still load over it; another error of theirs is only printed.
 * Prints LIBINFO <step> ok|FAIL and the verdict LIBINFO-OK or LIBINFO-FAIL. */
#include <arpa/inet.h>
#include <dlfcn.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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

int main(void)
{
	from_libinfo("lib-getaddrinfo", (const void *)getaddrinfo);
	from_libinfo("lib-getpwuid", (const void *)getpwuid);
	from_libinfo("lib-if_indextoname", (const void *)if_indextoname);

	loads("dlopen-suppl", "/usr/lib/suppl.dylib");
	loads("dlopen-cg-supl", "/usr/lib/cg-supl.dylib");

	struct passwd *pw = getpwuid(0);
	res("getpwuid-root", pw && !strcmp(pw->pw_name, "root"), pw ? pw->pw_dir : "no entry");
	pw = getpwuid(getuid());
	res("getpwuid-self", pw && pw->pw_uid == getuid() && pw->pw_dir && *pw->pw_dir, pw ? pw->pw_name : "no entry");

	unsigned int index = if_nametoindex("lo0");
	char name[IF_NAMESIZE] = "";
	res("if_nametoindex-lo0", index != 0, 0);
	res("if_indextoname", index && if_indextoname(index, name) && !strcmp(name, "lo0"), name);

	res("getaddrinfo-numeric", resolve("127.0.0.1", AI_NUMERICHOST, "127.0.0.1"), 0);
	res("getaddrinfo-localhost", resolve("localhost", 0, "127.0.0.1"), 0);

	const char *host = getenv("LIBINFO_HOST");
	if (host)
		printf("LIBINFO host %s resolved=%d\n", host, resolve(host, 0, 0));

	if (bad)
		printf("LIBINFO-FAIL steps=%d\n", bad);
	else
		printf("LIBINFO-OK\n");
	fflush(stdout);
	return bad != 0;
}
