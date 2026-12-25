/* resolver-threads-probe: getaddrinfo() and its siblings against a name server of the probe's own, on the loopback.
 * Eight threads ask for different names at once and every answer has to belong to its own name; a name that does not
 * exist is EAI_NONAME, a silent server ends the call, a truncated reply is asked again over TCP, both families are asked
 * at once and one that never comes does not hold the other back, the reverse lookup and the search list work, a name in
 * the hosts file never reaches the server, and no descriptor stays behind. The canonical name is the end of a chain of
 * CNAMEs, a success leaves no status of a failure behind, a temporary failure is TRY_AGAIN, and AI_V4MAPPED maps an
 * IPv4 line of the hosts file without losing an IPv6 address. A comment of the hosts file and its last line without a
 * newline are read as such, and a name server of resolv.conf keeps its zone and port. Needs no network: the fopen() slots of libresolv and
 * libsystem_info point at a function that hands this process a resolv.conf and a hosts file of the probe's own.
 * Prints PROBE-OK or one PROBE-FAIL line a failed check.
 * PROBE-LINK: usr/lib/libresolv.9.dylib */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <resolv.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define NAME "resolver-threads-probe"
#define THREADS 8
#define NAMES 25

static int fails;
static char conf_path[64], hosts_path[64];

static void fail(const char *what)
{
	printf("PROBE-FAIL " NAME " %s\n", what);
	fflush(stdout);
	fails++;
}

/* ---- only this process reads the probe's resolv.conf and hosts file ---- */
static FILE *probe_fopen(const char *path, const char *mode)
{
	if (strcmp(path, "/etc/resolv.conf") == 0)
		path = conf_path;
	else if (strcmp(path, "/etc/hosts") == 0)
		path = hosts_path;
	return fopen(path, mode);
}

static int rebind(const struct mach_header_64 *mh, intptr_t slide, const char *symbol, void *to)
{
	const struct load_command *lc = (const void *)(mh + 1);
	const struct symtab_command *st = 0;
	const struct dysymtab_command *dy = 0;
	const struct segment_command_64 *linkedit = 0, *data[8];
	int ndata = 0, done = 0;
	uint32_t i, j;
	int s;

	for (i = 0; i < mh->ncmds; i++, lc = (const void *)((const char *)lc + lc->cmdsize)) {
		if (lc->cmd == LC_SYMTAB)
			st = (const void *)lc;
		else if (lc->cmd == LC_DYSYMTAB)
			dy = (const void *)lc;
		else if (lc->cmd == LC_SEGMENT_64) {
			const struct segment_command_64 *seg = (const void *)lc;

			if (strcmp(seg->segname, "__LINKEDIT") == 0)
				linkedit = seg;
			else if (ndata < 8 && strncmp(seg->segname, "__DATA", 6) == 0)
				data[ndata++] = seg;
		}
	}
	if (!st || !dy || !linkedit)
		return 0;

	const char *base = (const char *)(uintptr_t)(slide + linkedit->vmaddr - linkedit->fileoff);
	const struct nlist_64 *syms = (const void *)(base + st->symoff);
	const uint32_t *indirect = (const void *)(base + dy->indirectsymoff);

	for (s = 0; s < ndata; s++) {
		const struct section_64 *sect = (const void *)(data[s] + 1);

		for (i = 0; i < data[s]->nsects; i++, sect++) {
			uint32_t type = sect->flags & SECTION_TYPE;
			void **slot = (void **)(uintptr_t)(slide + sect->addr);

			if (type != S_LAZY_SYMBOL_POINTERS && type != S_NON_LAZY_SYMBOL_POINTERS)
				continue;
			for (j = 0; j < sect->size / sizeof(void *); j++) {
				uint32_t n = indirect[sect->reserved1 + j];

				if (n & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS))
					continue;
				if (strcmp(base + st->stroff + syms[n].n_un.n_strx, symbol) != 0)
					continue;
				if (mprotect((void *)((uintptr_t)&slot[j] & ~(uintptr_t)4095), 4096, PROT_READ | PROT_WRITE) != 0)
					return 0;
				slot[j] = to;
				done++;
			}
		}
	}
	return done;
}

static int redirect_in(const char *image)
{
	uint32_t i;

	for (i = 0; i < _dyld_image_count(); i++) {
		const char *name = _dyld_get_image_name(i);
		const struct mach_header_64 *mh = (const void *)_dyld_get_image_header(i);

		if (name && strstr(name, image))
			return rebind(mh, _dyld_get_image_vmaddr_slide(i), "_fopen$DARWIN_EXTSN", (void *)probe_fopen)
			    + rebind(mh, _dyld_get_image_vmaddr_slide(i), "_fopen", (void *)probe_fopen);
	}
	return 0;
}

static int redirect_files(void)
{
	return redirect_in("/libresolv.9.dylib") && redirect_in("/libsystem_info.dylib");
}

/* ---- the name server ---- */
static int udp_fd, tcp_fd;
static int n_udp, n_tcp;
static const unsigned char v6_addr[16] = { 0x20, 0x01, 0x0d, 0xb8, 0x12, 0x34, 0x56, 0x78,
	0x9a, 0xbc, 0xde, 0xf0, 0x11, 0x22, 0x33, 0x44 };
static char rev4[64], rev6[96], rev_hosts[64];
static const unsigned char nas_addr[4] = { 10, 6, 0, 1 }, both_addr[4] = { 10, 6, 0, 2 };
static const unsigned char last_addr[4] = { 10, 6, 0, 8 };

/* A record of name kind k and number n */
static void addr4(unsigned char *a, int kind, int n)
{
	a[0] = 10; a[1] = kind; a[2] = n >> 8; a[3] = n & 255;
}

static void addr6(unsigned char *a, int n)
{
	memset(a, 0, 16);
	a[0] = 0xfd; a[7] = 2; a[14] = n >> 8; a[15] = n & 255;
}

static int put_name(unsigned char *p, const char *name)
{
	int n = 0;

	while (*name) {
		const char *dot = strchr(name, '.');
		int l = dot ? (int)(dot - name) : (int)strlen(name);

		p[n++] = l;
		memcpy(p + n, name, l);
		n += l;
		name += l + (dot ? 1 : 0);
	}
	p[n++] = 0;
	return n;
}

static int put_rr(unsigned char *p, const char *owner, int type, const void *data, int len)
{
	int n = put_name(p, owner);

	p[n++] = 0; p[n++] = type; p[n++] = 0; p[n++] = 1;
	p[n++] = 0; p[n++] = 0; p[n++] = 0; p[n++] = 60;
	p[n++] = len >> 8; p[n++] = len & 255;
	memcpy(p + n, data, len);
	return n + len;
}

static int ends(const char *s, const char *tail)
{
	size_t a = strlen(s), b = strlen(tail);

	return a >= b && strcmp(s + a - b, tail) == 0;
}

/* The reply into r, or -1 to say nothing */
static int answer(const unsigned char *q, int qlen, unsigned char *r, int tcp)
{
	char name[300], target[64];
	unsigned char a4[4], a16[16], rd[300];
	int i = 12, o = 0, type, n, num, an = 0, rcode = 0, tc = 0;
	const char *p;

	while (i < qlen && q[i] && o + q[i] + 2 < (int)sizeof(name)) {
		int l = q[i++];

		if (o)
			name[o++] = '.';
		memcpy(name + o, q + i, l);
		o += l;
		i += l;
	}
	name[o] = 0;
	if (i + 5 > qlen)
		return -1;
	type = q[i + 2];
	i += 5;
	memcpy(r, q, i);
	n = i;
	for (p = name; *p && (*p < '0' || *p > '9'); p++)
		;
	num = atoi(p);
	if (strncmp(name, "silent", 6) == 0)
		return -1;
	if (strncmp(name, "slow", 4) == 0 && strcmp(name, "slow6.test") != 0)
		sleep(1);

	if (ends(name, ".v4.test")) {
		addr4(a4, 1, num);
		if (type == 1) { n += put_rr(r + n, name, 1, a4, 4); an++; }
	} else if (ends(name, ".dual.test")) {
		addr4(a4, 2, num);
		addr6(a16, num);
		if (type == 1) { n += put_rr(r + n, name, 1, a4, 4); an++; }
		if (type == 28) { n += put_rr(r + n, name, 28, a16, 16); an++; }
	} else if (ends(name, ".cname.test")) {
		addr4(a4, 3, num);
		snprintf(target, sizeof(target), "t%d.target.test", num);
		n += put_rr(r + n, name, 5, rd, put_name(rd, target));
		an++;
		if (type == 1) { n += put_rr(r + n, target, 1, a4, 4); an++; }
	} else if (strcmp(name, "chain.test") == 0) {
		/* two CNAMEs in a row, in a case which is not the canonical one */
		addr4(a4, 11, 1);
		addr6(a16, 11);
		n += put_rr(r + n, name, 5, rd, put_name(rd, "Mid.Chain.test"));
		n += put_rr(r + n, "Mid.Chain.test", 5, rd, put_name(rd, "End.Chain.test"));
		an += 2;
		if (type == 1) { n += put_rr(r + n, "End.Chain.test", 1, a4, 4); an++; }
		if (type == 28) { n += put_rr(r + n, "End.Chain.test", 28, a16, 16); an++; }
	} else if (strcmp(name, "tryagain.test") == 0) {
		rcode = 2;	/* SERVFAIL */
	} else if (strcmp(name, "nx6.test") == 0) {
		if (type == 28)
			return -1;
		rcode = 3;	/* NXDOMAIN for A, no reply for AAAA */
	} else if (strcmp(name, "slow6.test") == 0) {
		addr6(a16, 6);
		if (type == 28) {
			usleep(2500000);	/* AAAA 2.5 s after A answered NOERROR without addresses */
			n += put_rr(r + n, name, 28, a16, 16);
			an++;
		}
	} else if (strcmp(name, "sixfail.test") == 0) {
		rcode = type == 28 ? 2 : 3;	/* SERVFAIL for AAAA, NXDOMAIN for A */
	} else if (strcmp(name, "only6.test") == 0) {
		addr6(a16, 6);
		if (type == 28) { n += put_rr(r + n, name, 28, a16, 16); an++; }
	} else if (strcmp(name, "half.test") == 0) {
		if (type == 28)
			return -1;
		addr4(a4, 6, 1);
		if (type == 1) { n += put_rr(r + n, name, 1, a4, 4); an++; }
	} else if (strcmp(name, "lag.test") == 0) {
		addr4(a4, 7, 1);
		addr6(a16, 7);
		if (type == 1) { n += put_rr(r + n, name, 1, a4, 4); an++; }
		if (type == 28) { sleep(1); n += put_rr(r + n, name, 28, a16, 16); an++; }
	} else if (strcmp(name, "big.test") == 0) {
		if (type == 1 && !tcp)
			tc = 1;
		else if (type == 1)
			for (num = 0; num < 200; num++) {
				addr4(a4, 4, num);
				n += put_rr(r + n, name, 1, a4, 4);
				an++;
			}
	} else if (strcmp(name, "nas.corp.test") == 0) {
		addr4(a4, 9, 1);
		if (type == 1) { n += put_rr(r + n, name, 1, a4, 4); an++; }
	} else if (type == 12 && strcmp(name, rev_hosts) == 0) {
		n += put_rr(r + n, name, 12, rd, put_name(rd, "ptr.test"));
		an++;
	} else if (strcmp(name, "host.corp.test") == 0) {
		addr4(a4, 5, 1);
		if (type == 1) { n += put_rr(r + n, name, 1, a4, 4); an++; }
	} else if (type == 12 && strcmp(name, rev4) == 0) {
		n += put_rr(r + n, name, 12, rd, put_name(rd, "rev4.test"));
		an++;
	} else if (type == 12 && strcmp(name, rev6) == 0) {
		n += put_rr(r + n, name, 12, rd, put_name(rd, "rev6.test"));
		an++;
	} else
		rcode = 3;
	r[2] = 0x81 | (tc << 1);
	r[3] = 0x80 | rcode;
	r[6] = an >> 8;
	r[7] = an & 255;
	r[8] = r[9] = r[10] = r[11] = 0;
	return n;
}

/* several of these on one socket: replies leave in another order than the queries came */
static void *udp_server(void *arg)
{
	for (;;) {
		unsigned char q[600], r[2048];
		struct sockaddr_in from;
		socklen_t fl = sizeof(from);
		int len = recvfrom(udp_fd, q, sizeof(q), 0, (struct sockaddr *)&from, &fl), n;

		if (len < 12)
			continue;
		__sync_add_and_fetch(&n_udp, 1);
		usleep((q[0] * 7 + q[1]) % 3000);
		n = answer(q, len, r, 0);
		if (n > 0)
			sendto(udp_fd, r, n, 0, (struct sockaddr *)&from, fl);
	}
	return arg;
}

static int read_all(int fd, void *p, int n)
{
	int done = 0;

	while (done < n) {
		int r = read(fd, (char *)p + done, n - done);

		if (r <= 0)
			return -1;
		done += r;
	}
	return 0;
}

static void *tcp_connection(void *arg)
{
	int fd = (int)(intptr_t)arg;
	unsigned char l[2], q[600], r[9000];

	while (read_all(fd, l, 2) == 0) {
		int len = l[0] << 8 | l[1], n;

		if (len < 12 || len > (int)sizeof(q) || read_all(fd, q, len) != 0)
			break;
		__sync_add_and_fetch(&n_tcp, 1);
		n = answer(q, len, r + 2, 1);
		if (n < 0)
			continue;
		r[0] = n >> 8;
		r[1] = n & 255;
		if (write(fd, r, n + 2) != n + 2)
			break;
	}
	close(fd);
	return 0;
}

static void *tcp_server(void *arg)
{
	for (;;) {
		int fd = accept(tcp_fd, 0, 0), on = 1;
		pthread_t t;

		if (fd < 0)
			continue;
		setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
		if (pthread_create(&t, 0, tcp_connection, (void *)(intptr_t)fd) != 0)
			close(fd);
		else
			pthread_detach(t);
	}
	return arg;
}

static int server_start(void)
{
	struct sockaddr_in s;
	socklen_t sl = sizeof(s);
	pthread_t t;
	FILE *f;
	int i, tries, port;

	memset(&s, 0, sizeof(s));
	s.sin_len = sizeof(s);
	s.sin_family = AF_INET;
	s.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	/* one port for both protocols */
	for (tries = 0;; tries++) {
		udp_fd = socket(AF_INET, SOCK_DGRAM, 0);
		tcp_fd = socket(AF_INET, SOCK_STREAM, 0);
		s.sin_port = 0;
		if (bind(udp_fd, (struct sockaddr *)&s, sizeof(s)) == 0
		    && getsockname(udp_fd, (struct sockaddr *)&s, &sl) == 0
		    && bind(tcp_fd, (struct sockaddr *)&s, sizeof(s)) == 0 && listen(tcp_fd, 64) == 0)
			break;
		close(udp_fd);
		close(tcp_fd);
		if (tries == 20)
			return 0;
	}
	port = ntohs(s.sin_port);

	for (i = 0; i < 16; i++)
		snprintf(rev6 + i * 4, 5, "%x.%x.", v6_addr[15 - i] & 15, v6_addr[15 - i] >> 4);
	strcpy(rev6 + 64, "ip6.arpa");
	snprintf(rev4, sizeof(rev4), "%d.%d.%d.%d.in-addr.arpa", 4, 3, 2, 1);
	snprintf(rev_hosts, sizeof(rev_hosts), "%d.%d.%d.%d.in-addr.arpa", nas_addr[3], nas_addr[2], nas_addr[1], nas_addr[0]);

	snprintf(conf_path, sizeof(conf_path), "/tmp/" NAME ".%d", (int)getpid());
	f = fopen(conf_path, "w");
	if (!f)
		return 0;
	fprintf(f, "search corp.test\nport %d\nnameserver %d.%d.%d.%d\noptions timeout:3 attempts:1\n", port, 127, 0, 0, 1);
	fclose(f);

	snprintf(hosts_path, sizeof(hosts_path), "/tmp/" NAME ".hosts.%d", (int)getpid());
	f = fopen(hosts_path, "w");
	if (!f)
		return 0;
	fprintf(f, "%d.%d.%d.%d nas\n", nas_addr[0], nas_addr[1], nas_addr[2], nas_addr[3]);
	fprintf(f, "%d.%d.%d.%d both.v4.test\n", both_addr[0], both_addr[1], both_addr[2], both_addr[3]);
	fprintf(f, "%d.%d.%d.%d d4.dual.test\n", 10, 6, 0, 4);
	fprintf(f, "%d.%d.%d.%d two.test\nfd06::5 two.test\n", 10, 6, 0, 5);
	fprintf(f, "%d.%d.%d.%d note.test # words of a comment\n", 10, 6, 0, 6);
	fprintf(f, "%d.%d.%d.%d glued.test#tail\n", 10, 6, 0, 7);
	/* the last line has no newline */
	fprintf(f, "%d.%d.%d.%d last.test", last_addr[0], last_addr[1], last_addr[2], last_addr[3]);
	fclose(f);

	for (i = 0; i < THREADS; i++)
		pthread_create(&t, 0, udp_server, 0);
	pthread_create(&t, 0, tcp_server, 0);
	return 1;
}

/* ---- the calls ---- */
static double now(void)
{
	struct timeval t;

	gettimeofday(&t, 0);
	return t.tv_sec + t.tv_usec / 1e6;
}

static int open_fds(void)
{
	int fd, n = 0;

	for (fd = 0; fd < 512; fd++)
		n += fcntl(fd, F_GETFD) >= 0;
	return n;
}

/* one baseline for the process, taken once the first lookup has opened what it opens for good */
static int fds_base;

/* a side query of an earlier check holds its socket until its own time limit (6 s here) */
static void wait_fds(void)
{
	int i;

	for (i = 0; i < 160 && open_fds() != fds_base; i++)
		usleep(50000);
}

static int is_socket_fd(int fd)
{
	struct stat st;
	int type = 0;
	socklen_t len = sizeof(type);

	if (fstat(fd, &st) == 0)
		return S_ISSOCK(st.st_mode);
	return getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) == 0;
}

static void fds_snapshot(unsigned char *seen)
{
	int fd;

	memset(seen, 0, 512);
	for (fd = 0; fd < 512; fd++)
		if (fcntl(fd, F_GETFD) >= 0)
			seen[fd] = 1;
}

/* count open descriptors, sockets, and those not in seen */
static void fds_scan(const unsigned char *seen, int *count, int *sockets, int *fresh, int *fresh_sockets)
{
	int fd;

	*count = *sockets = *fresh = *fresh_sockets = 0;
	for (fd = 0; fd < 512; fd++) {
		int new_fd;

		if (fcntl(fd, F_GETFD) < 0)
			continue;
		new_fd = seen != 0 && !seen[fd];
		(*count)++;
		if (new_fd)
			(*fresh)++;
		if (is_socket_fd(fd)) {
			(*sockets)++;
			if (new_fd)
				(*fresh_sockets)++;
		}
	}
}

static void fd_addr(const struct sockaddr *sa, char *out, size_t size)
{
	const struct sockaddr_in *s4 = (const struct sockaddr_in *)sa;
	const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)sa;
	char host[64];

	if (sa->sa_family == AF_INET && inet_ntop(AF_INET, &s4->sin_addr, host, sizeof(host)))
		snprintf(out, size, "%s:%u", host, (unsigned)ntohs(s4->sin_port));
	else if (sa->sa_family == AF_INET6 && inet_ntop(AF_INET6, &s6->sin6_addr, host, sizeof(host)))
		snprintf(out, size, "[%s]:%u", host, (unsigned)ntohs(s6->sin6_port));
	else
		snprintf(out, size, "af=%u", (unsigned)sa->sa_family);
}

static void print_fds(void)
{
	int fd;

	for (fd = 0; fd < 512; fd++) {
		struct stat st;
		struct sockaddr_storage local, peer;
		socklen_t local_len = sizeof(local), peer_len = sizeof(peer);
		int type = 0;
		socklen_t type_len = sizeof(type);
		char loc[128] = "-", rem[128] = "-";

		if (fcntl(fd, F_GETFD) < 0)
			continue;
		if (fstat(fd, &st) != 0) {
			printf(NAME " fd=%d fstat failed errno=%d (%s)\n", fd, errno, strerror(errno));
			continue;
		}
		if (S_ISSOCK(st.st_mode)) {
			const char *kind = "socket";

			if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_len) == 0) {
				if (type == SOCK_DGRAM)
					kind = "udp-socket";
				else if (type == SOCK_STREAM)
					kind = "tcp-socket";
			}
			if (getsockname(fd, (struct sockaddr *)&local, &local_len) == 0)
				fd_addr((struct sockaddr *)&local, loc, sizeof(loc));
			if (getpeername(fd, (struct sockaddr *)&peer, &peer_len) == 0)
				fd_addr((struct sockaddr *)&peer, rem, sizeof(rem));
			printf(NAME " fd=%d %s local=%s peer=%s\n", fd, kind, loc, rem);
		} else
			printf(NAME " fd=%d mode=%o\n", fd, (unsigned)(st.st_mode & 0177777));
	}
}

static void baseline_fail(const char *why, int before, int after)
{
	printf(NAME " first lookup: descriptor audit %d->%d\n", before, after);
	print_fds();
	fail(why);
}

struct fds_check
{
	int before, after;
};

static void settle_after(struct fds_check *c)
{
	wait_fds();
	c->after = open_fds();
}

/* every before/after comparison goes through here: a difference names every open descriptor */
static void with_fds(const char *what, const char *mismatch, void (*body)(struct fds_check *), struct fds_check *c)
{
	char msg[160];

	c->before = fds_base;
	c->after = fds_base;
	wait_fds();
	if (open_fds() != fds_base) {
		printf(NAME " %s: descriptor audit %d->%d\n", what, fds_base, open_fds());
		print_fds();
		snprintf(msg, sizeof(msg), "%s: a query of an earlier check kept a descriptor", what);
		fail(msg);
		return;
	}
	body(c);
	settle_after(c);
	if (c->after == c->before)
		return;
	printf(NAME " %s: descriptor audit %d->%d\n", what, c->before, c->after);
	print_fds();
	fail(mismatch);
}

static int lookup(const char *name, const char *service, int family, int flags, struct addrinfo **res)
{
	struct addrinfo hints;

	memset(&hints, 0, sizeof(hints));
	hints.ai_family = family;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_flags = flags;
	*res = 0;
	return getaddrinfo(name, service, &hints, res);
}

static int holds(const struct addrinfo *a, int family, const unsigned char *bytes)
{
	const void *got;

	if (a->ai_family != family)
		return 0;
	if (family == AF_INET)
		got = &((const struct sockaddr_in *)(const void *)a->ai_addr)->sin_addr;
	else
		got = &((const struct sockaddr_in6 *)(const void *)a->ai_addr)->sin6_addr;
	return memcmp(got, bytes, family == AF_INET ? 4 : 16) == 0;
}

/* exactly one address and it is this one */
static int only(const char *name, int family, int flags, int af, const unsigned char *bytes)
{
	struct addrinfo *res;
	int rc = lookup(name, "80", family, flags, &res);
	int ok = rc == 0 && res && !res->ai_next && holds(res, af, bytes);

	if (!ok)
		printf(NAME " %s: rc=%d family=%d\n", name, rc, res ? res->ai_family : 0);
	if (res)
		freeaddrinfo(res);
	return ok;
}

/* exactly these two IPv6 addresses, in either order */
static int two_of(const char *name, int flags, const unsigned char *one, const unsigned char *two)
{
	struct addrinfo *res, *a;
	int rc = lookup(name, "80", AF_INET6, flags, &res);
	int n = 0, got_one = 0, got_two = 0;

	for (a = res; a; a = a->ai_next, n++) {
		got_one |= holds(a, AF_INET6, one);
		got_two |= holds(a, AF_INET6, two);
	}
	if (rc != 0 || n != 2 || !got_one || !got_two)
		printf(NAME " %s: rc=%d addresses=%d\n", name, rc, n);
	if (res)
		freeaddrinfo(res);
	return rc == 0 && n == 2 && got_one && got_two;
}

/* the first entry has this canonical name, and the address is in the answer */
static int canon_is(const char *name, int family, const char *want, int af, const unsigned char *bytes)
{
	struct addrinfo *res, *a;
	int rc = lookup(name, "80", family, AI_CANONNAME, &res);
	const char *got = res && res->ai_canonname ? res->ai_canonname : "-";
	int named = rc == 0 && strcmp(got, want) == 0, found = 0;

	for (a = res; a; a = a->ai_next)
		found |= holds(a, af, bytes);
	if (!named || !found)
		printf(NAME " %s: rc=%d canonname=%s\n", name, rc, got);
	if (res)
		freeaddrinfo(res);
	return named && found;
}

/* the address of a hostent whose h_name is the end of chain.test and whose aliases are the names before it */
static int chain_ok(const struct hostent *h, const unsigned char *bytes)
{
	int i, first = 0, middle = 0;

	if (!h || strcmp(h->h_name, "end.chain.test") != 0 || memcmp(h->h_addr_list[0], bytes, h->h_length) != 0) {
		printf(NAME " chain.test: h_name=%s\n", h ? h->h_name : "-");
		return 0;
	}
	for (i = 0; h->h_aliases && h->h_aliases[i]; i++) {
		first |= strcmp(h->h_aliases[i], "chain.test") == 0;
		middle |= strcmp(h->h_aliases[i], "mid.chain.test") == 0;
	}
	if (i != 2 || !first || !middle)
		printf(NAME " chain.test: aliases=%d\n", i);
	return i == 2 && first && middle;
}

/* ---- checks ---- */
static int foreign, false_fail, false_ok, done_lookups;

static void *race_thread(void *arg)
{
	int t = (int)(intptr_t)arg, k;

	for (k = 0; k < NAMES; k++) {
		static const char *const form[4] = { "a%d.v4.test", "d%d.dual.test", "n%d.nx.test", "c%d.cname.test" };
		int num = 100 + t * NAMES + k, kind = k % 4, rc, own4 = 0, own6 = 0, other = 0;
		unsigned char a4[4], a16[16];
		struct addrinfo *res, *a;
		char name[64];

		snprintf(name, sizeof(name), form[kind], num);
		addr4(a4, kind == 0 ? 1 : kind == 1 ? 2 : 3, num);
		addr6(a16, num);
		rc = lookup(name, "80", AF_UNSPEC, AI_CANONNAME, &res);
		for (a = res; a; a = a->ai_next) {
			if (holds(a, AF_INET, a4))
				own4 = 1;
			else if (kind == 1 && holds(a, AF_INET6, a16))
				own6 = 1;
			else
				other = 1;
		}
		if (res)
			freeaddrinfo(res);
		if (kind == 2) {
			if (rc == 0)
				__sync_add_and_fetch(&false_ok, 1);
			else if (rc != EAI_NONAME)
				__sync_add_and_fetch(&false_fail, 1);
		} else if (other)
			__sync_add_and_fetch(&foreign, 1);
		else if (rc != 0 || !own4 || (kind == 1 && !own6))
			__sync_add_and_fetch(&false_fail, 1);
		__sync_add_and_fetch(&done_lookups, 1);
	}
	return 0;
}

static void race_fds(struct fds_check *c)
{
	pthread_t th[THREADS];
	int t, tcp = n_tcp;

	for (t = 0; t < THREADS; t++)
		pthread_create(&th[t], 0, race_thread, (void *)(intptr_t)t);
	for (t = 0; t < THREADS; t++)
		pthread_join(th[t], 0);
	usleep(500000);
	settle_after(c);
	printf(NAME " race: lookups=%d foreign=%d false-fail=%d false-ok=%d fds=%d->%d udp=%d tcp=%d\n",
	    done_lookups, foreign, false_fail, false_ok, c->before, c->after, n_udp, n_tcp);
	if (foreign || false_fail || false_ok || done_lookups != THREADS * NAMES)
		fail("race: an answer did not belong to its name");
	if (n_tcp != tcp)
		fail("race: a query went over TCP though its reply fits UDP");
}

static void check_race(void)
{
	struct fds_check c;

	with_fds("race", "race: the number of open descriptors changed", race_fds, &c);
}

static void check_errors(void)
{
	struct addrinfo *res;
	int rc = lookup("n1.nx.test", "80", AF_UNSPEC, AI_CANONNAME, &res);
	double t0;

	if (rc != EAI_NONAME)
		fail("nxdomain: not EAI_NONAME");
	/* macOS has EAI_NONAME for a server that does not answer as well; what matters is that the call ends */
	t0 = now();
	rc = lookup("silent1.test", "80", AF_UNSPEC, AI_CANONNAME, &res);
	printf(NAME " silent server: rc=%d after %.1fs\n", rc, now() - t0);
	if (rc != EAI_NONAME)
		fail("silent server: not EAI_NONAME");
}

static void check_replies(void)
{
	struct addrinfo *res, *a;
	unsigned char a4[4], mapped[16] = { 0 };
	struct hostent *h;
	double t0, took;
	int rc, n = 0;

	rc = lookup("big.test", "80", AF_INET, AI_CANONNAME, &res);
	for (a = res; a; a = a->ai_next)
		n++;
	if (res)
		freeaddrinfo(res);
	printf(NAME " truncated reply: rc=%d addresses=%d\n", rc, n);
	if (n != 200)
		fail("truncated reply: not all 200 addresses");

	t0 = now();
	rc = lookup("slow1.dual.test", "80", AF_UNSPEC, AI_CANONNAME, &res);
	took = now() - t0;
	if (res)
		freeaddrinfo(res);
	printf(NAME " both families, 1 s a reply: rc=%d in %.2fs\n", rc, took);
	if (rc != 0 || took > 1.8)
		fail("both families: not asked at once");

	addr4(a4, 1, 5);
	mapped[10] = mapped[11] = 0xff;
	memcpy(mapped + 12, a4, 4);
	if (!only("a5.v4.test", AF_INET6, AI_V4MAPPED, AF_INET6, mapped))
		fail("AI_V4MAPPED: not the mapped address");
	addr4(a4, 1, 6);
	if (!only("a6.v4.test", AF_UNSPEC, AI_ADDRCONFIG, AF_INET, a4))
		fail("AI_ADDRCONFIG: not the IPv4 address");
	addr4(a4, 5, 1);
	if (!only("host", AF_INET, AI_CANONNAME, AF_INET, a4))
		fail("search list: a name of one label was not found in the search domain");
	if (!canon_is("host", AF_INET, "host.corp.test", AF_INET, a4))
		fail("search list: the canonical name is not the one which was found");

	h = gethostbyname2("c7.cname.test", AF_INET6);
	if (h)
		fail("gethostbyname2: a host without an address of the family");
}

static void half_fds(struct fds_check *c)
{
	unsigned char a4[4];
	double t0, took;

	addr4(a4, 6, 1);
	t0 = now();
	if (!only("half.test", AF_UNSPEC, AI_CANONNAME, AF_INET, a4))
		fail("AAAA without a reply: not the IPv4 address");
	took = now() - t0;
	settle_after(c);
	printf(NAME " AAAA without a reply: A in %.2fs, fds=%d->%d\n", took, c->before, c->after);
	if (took > 4)
		fail("AAAA without a reply: the IPv4 address waited for the whole time limit");
}

/* AF_UNSPEC when the families differ: one has no record, comes later, or is never answered */
static void check_families(void)
{
	struct addrinfo *res, *a;
	unsigned char a16[16];
	double t0, took;
	int rc, n = 0;
	struct fds_check c;

	addr6(a16, 6);
	if (!only("only6.test", AF_UNSPEC, AI_CANONNAME, AF_INET6, a16))
		fail("a name with AAAA only: not its IPv6 address");

	rc = lookup("lag.test", "80", AF_UNSPEC, AI_CANONNAME, &res);
	for (a = res; a; a = a->ai_next)
		n++;
	if (res)
		freeaddrinfo(res);
	printf(NAME " AAAA 1 s after A: rc=%d addresses=%d\n", rc, n);
	if (n != 2)
		fail("AAAA one second after A: not in the answer");

	/* the whole time limit of a query without a reply is 6 s here */
	with_fds("AAAA without a reply", "AAAA without a reply: the query left behind kept a descriptor", half_fds, &c);

	/* A answered NXDOMAIN while AAAA is silent: this must not wait out the whole AAAA limit (6 s here) */
	t0 = now();
	rc = lookup("nx6.test", "80", AF_UNSPEC, AI_CANONNAME, &res);
	took = now() - t0;
	if (res)
		freeaddrinfo(res);
	printf(NAME " A failed, AAAA silent: rc=%d in %.2fs\n", rc, took);
	if (rc != EAI_NONAME || took > 4)
		fail("A failed, AAAA silent: waited for the whole time limit");

	/* A answered NOERROR without addresses while AAAA came later: the IPv6 address must survive */
	t0 = now();
	rc = lookup("slow6.test", "80", AF_UNSPEC, AI_CANONNAME, &res);
	took = now() - t0;
	for (n = 0, a = res; a; a = a->ai_next)
		if (a->ai_family == AF_INET6)
			n++;
	if (res)
		freeaddrinfo(res);
	printf(NAME " A no data, AAAA after 2.5 s: rc=%d v6=%d in %.2fs\n", rc, n, took);
	if (rc != 0 || n != 1 || took > 4)
		fail("A no data, AAAA after 2.5 s: the IPv6 address was lost");
}

static int reverse(const struct sockaddr *sa, socklen_t len, const char *want)
{
	char host[256] = "";
	int rc = getnameinfo(sa, len, host, sizeof(host), 0, 0, NI_NAMEREQD);

	printf(NAME " reverse: rc=%d name=%s\n", rc, rc == 0 ? host : "-");
	return rc == 0 && strcmp(host, want) == 0;
}

static void check_reverse(void)
{
	static const unsigned char four[4] = { 1, 2, 3, 4 };
	struct sockaddr_in s4;
	struct sockaddr_in6 s6;

	memset(&s4, 0, sizeof(s4));
	s4.sin_len = sizeof(s4);
	s4.sin_family = AF_INET;
	memcpy(&s4.sin_addr, four, 4);
	if (!reverse((struct sockaddr *)&s4, sizeof(s4), "rev4.test"))
		fail("reverse lookup of an IPv4 address");
	{
		char host[256];
		int asked = n_udp + n_tcp;

		s4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		getnameinfo((struct sockaddr *)&s4, sizeof(s4), host, sizeof(host), 0, 0, NI_NAMEREQD);
		if (n_udp + n_tcp != asked)
			fail("reverse lookup of the loopback address asked the name server");
	}
	memset(&s6, 0, sizeof(s6));
	s6.sin6_len = sizeof(s6);
	s6.sin6_family = AF_INET6;
	memcpy(&s6.sin6_addr, v6_addr, 16);
	if (!reverse((struct sockaddr *)&s6, sizeof(s6), "rev6.test"))
		fail("reverse lookup of an IPv6 address");
}

static void check_no_service(void)
{
	struct addrinfo *res;
	int rc;

	printf(NAME " AI_NUMERICSERV without a service\n");
	fflush(stdout);
	rc = lookup("a8.v4.test", 0, AF_INET, AI_NUMERICSERV, &res);
	if (rc != 0)
		fail("AI_NUMERICSERV without a service: no address");
	else
		freeaddrinfo(res);
}

/* the hosts file answers before the name server; a family it has no line for is still asked */
static void check_hosts(void)
{
	struct addrinfo *res;
	struct sockaddr_in s4;
	struct hostent *h;
	unsigned char a16[16];
	int asked = n_udp + n_tcp, rc;

	if (!only("nas", AF_UNSPEC, AI_CANONNAME, AF_INET, nas_addr))
		fail("hosts: a name of one label did not beat the search domain");
	if (!only("both.v4.test", AF_INET, AI_CANONNAME, AF_INET, both_addr))
		fail("hosts: the file did not beat the name server");
	if (!only("NAS", AF_INET, AI_CANONNAME, AF_INET, nas_addr))
		fail("hosts: the case of the name mattered");
	rc = lookup("nas", 0, AF_INET, AI_NUMERICSERV, &res);
	if (rc != 0 || !holds(res, AF_INET, nas_addr))
		fail("hosts: AI_NUMERICSERV without a service missed the file");
	if (rc == 0)
		freeaddrinfo(res);
	h = gethostbyname2("nas", AF_INET);
	if (!h || memcmp(h->h_addr_list[0], nas_addr, 4) != 0)
		fail("hosts: gethostbyname2 missed the file");
	memset(&s4, 0, sizeof(s4));
	s4.sin_len = sizeof(s4);
	s4.sin_family = AF_INET;
	memcpy(&s4.sin_addr, nas_addr, 4);
	if (!reverse((struct sockaddr *)&s4, sizeof(s4), "nas"))
		fail("hosts: the reverse lookup did not come from the file");
	h = gethostbyname2("note.test", AF_INET);
	if (!h || (h->h_aliases && h->h_aliases[0])) {
		printf(NAME " note.test: h=%d alias=%s\n", h != NULL, h && h->h_aliases ? h->h_aliases[0] : "-");
		fail("hosts: the words of a comment are aliases");
	}
	h = gethostbyname2("glued.test", AF_INET);
	if (!h || strcmp(h->h_name, "glued.test") != 0)
		fail("hosts: a comment right after a name is part of it");
	if (!only("last.test", AF_INET, AI_CANONNAME, AF_INET, last_addr))
		fail("hosts: the last line without a newline lost its end");
	printf(NAME " hosts: queries for names of the file=%d\n", n_udp + n_tcp - asked);
	if (n_udp + n_tcp != asked)
		fail("hosts: the name server was asked for a name of the file");
	addr6(a16, 4);
	if (!only("d4.dual.test", AF_INET6, AI_CANONNAME, AF_INET6, a16))
		fail("hosts: a name with an IPv4 line lost its IPv6 address at the name server");
}

/* the canonical name is the owner of the address records */
static void check_names(void)
{
	unsigned char a4[4], a16[16];
	struct hostent *h;

	addr4(a4, 11, 1);
	addr6(a16, 11);
	if (!canon_is("chain.test", AF_INET, "end.chain.test", AF_INET, a4))
		fail("canonical name: not the end of the chain of an A answer");
	if (!canon_is("chain.test", AF_INET6, "end.chain.test", AF_INET6, a16))
		fail("canonical name: not the end of the chain of an AAAA answer");
	if (!canon_is("chain.test", AF_UNSPEC, "end.chain.test", AF_INET6, a16))
		fail("canonical name: not the end of the chain with both families");
	if (!chain_ok(gethostbyname2("chain.test", AF_INET), a4))
		fail("gethostbyname2: not the canonical name and its aliases for IPv4");
	if (!chain_ok(gethostbyname2("chain.test", AF_INET6), a16))
		fail("gethostbyname2: not the canonical name and its aliases for IPv6");
	h = gethostbyname2("Mixed7.v4.test", AF_INET);
	if (!h || strcmp(h->h_name, "mixed7.v4.test") != 0)
		fail("gethostbyname2: the canonical name is not in lower case");
	addr4(a4, 1, 7);
	if (!canon_is("Mixed7.v4.test", AF_INET, "mixed7.v4.test", AF_INET, a4))
		fail("canonical name: not in lower case without a CNAME");
}

static void temporary(const char *name, const char *what, int family, int flags)
{
	int err = 0;
	struct hostent *h = getipnodebyname(name, family, flags, &err);

	if (h != NULL || err != TRY_AGAIN) {
		printf(NAME " getipnodebyname %s: error=%d\n", what, err);
		fail("getipnodebyname: a temporary failure is not TRY_AGAIN");
	}
	if (h)
		freehostent(h);
}

/* the hosts file answers "not found" for these names before the name server is asked */
static void check_status(void)
{
	struct hostent *h;
	int err = -1;

	h = gethostbyname2("a8.v4.test", AF_INET);
	if (!h || h_errno != 0) {
		printf(NAME " success: h=%d h_errno=%d\n", h != NULL, h_errno);
		fail("gethostbyname2: a success left a failure in h_errno");
	}
	h = getipnodebyname("a9.v4.test", AF_INET6, AI_V4MAPPED, &err);
	if (!h || err != 0) {
		printf(NAME " success: h=%d error=%d\n", h != NULL, err);
		fail("getipnodebyname: a success left a failure in the error number");
	}
	if (h)
		freehostent(h);
	h = gethostbyname2("tryagain.test", AF_INET);
	if (h != NULL || h_errno != TRY_AGAIN) {
		printf(NAME " tryagain: h_errno=%d\n", h_errno);
		fail("gethostbyname2: a temporary failure is not TRY_AGAIN");
	}
	temporary("tryagain.test", "IPv4", AF_INET, 0);
	temporary("tryagain.test", "IPv6", AF_INET6, 0);
	temporary("tryagain.test", "mapped", AF_INET6, AI_V4MAPPED);
	temporary("sixfail.test", "mapped, AAAA alone failed", AF_INET6, AI_V4MAPPED);
	temporary("sixfail.test", "mapped with AI_ALL, AAAA alone failed", AF_INET6, AI_V4MAPPED | AI_ALL);
	/* both families are asked, one has an answer */
	err = -1;
	h = getipnodebyname("only6.test", AF_INET6, AI_V4MAPPED | AI_ALL, &err);
	if (!h || err != 0) {
		printf(NAME " AAAA alone with AI_ALL: h=%d error=%d\n", h != NULL, err);
		fail("getipnodebyname: the family without an answer left its failure in the error number");
	}
	if (h)
		freehostent(h);
	h = gethostbyname2("n1.nx.test", AF_INET);
	if (h != NULL || h_errno != HOST_NOT_FOUND)
		fail("gethostbyname2: a name which does not exist is not HOST_NOT_FOUND");
}

/* AI_V4MAPPED with names of the hosts file */
static void check_mapped(void)
{
	static const unsigned char two6[16] = { 0xfd, 0x06, [15] = 5 };
	unsigned char mapped[16] = { [10] = 0xff, [11] = 0xff }, a16[16];
	int asked;

	memcpy(mapped + 12, nas_addr, 4);
	if (!only("nas", AF_INET6, AI_V4MAPPED, AF_INET6, mapped))
		fail("AI_V4MAPPED: not the mapped address of the hosts line");
	if (!only("nas", AF_INET6, AI_V4MAPPED | AI_ALL, AF_INET6, mapped))
		fail("AI_V4MAPPED with AI_ALL: not the mapped address of the hosts line");
	if (!only("nas", AF_INET6, AI_V4MAPPED_CFG, AF_INET6, mapped))
		fail("AI_V4MAPPED_CFG: not the mapped address of the hosts line");

	addr6(a16, 4);
	mapped[12] = 10; mapped[13] = 6; mapped[14] = 0; mapped[15] = 4;
	if (!only("d4.dual.test", AF_INET6, AI_V4MAPPED, AF_INET6, a16))
		fail("AI_V4MAPPED: an IPv4 line of the hosts file cost the name its IPv6 address");
	if (!two_of("d4.dual.test", AI_V4MAPPED | AI_ALL, a16, mapped))
		fail("AI_V4MAPPED with AI_ALL: not the IPv6 address of the server and the mapped hosts line");

	asked = n_udp + n_tcp;
	mapped[15] = 5;
	if (!only("two.test", AF_INET6, AI_V4MAPPED, AF_INET6, two6))
		fail("AI_V4MAPPED: not the IPv6 line alone");
	if (!two_of("two.test", AI_V4MAPPED | AI_ALL, two6, mapped))
		fail("AI_V4MAPPED with AI_ALL: not both lines of the hosts file");
	if (n_udp + n_tcp != asked)
		fail("AI_V4MAPPED: the name server was asked for a name with both lines");
}

static int server_is(const union res_sockaddr_union *s, const char *address, unsigned scope, int port)
{
	unsigned char want[16];

	if (strchr(address, ':'))
		return inet_pton(AF_INET6, address, want) == 1 && s->sin6.sin6_family == AF_INET6
		    && memcmp(&s->sin6.sin6_addr, want, 16) == 0 && s->sin6.sin6_scope_id == scope
		    && ntohs(s->sin6.sin6_port) == port;
	return inet_pton(AF_INET, address, want) == 1 && s->sin.sin_family == AF_INET
	    && memcmp(&s->sin.sin_addr, want, 4) == 0 && ntohs(s->sin.sin_port) == port;
}

/* what the resolver library reads from resolv.conf; nothing is sent to these servers */
static void check_zones(void)
{
	union res_sockaddr_union set[MAXNS];
	struct __res_state state;
	struct ifaddrs *list = 0, *it;
	char loopback[IF_NAMESIZE] = "", path[64], four[16];
	unsigned scope;
	int n, i;
	FILE *f;

	if (getifaddrs(&list) == 0) {
		for (it = list; it && !loopback[0]; it = it->ifa_next)
			if (it->ifa_flags & IFF_LOOPBACK)
				snprintf(loopback, sizeof(loopback), "%s", it->ifa_name);
		freeifaddrs(list);
	}
	scope = loopback[0] ? if_nametoindex(loopback) : 0;
	if (!scope) {
		fail("zone: no loopback interface with an index");
		return;
	}
	strcpy(path, conf_path);
	snprintf(conf_path, sizeof(conf_path), "/tmp/" NAME ".zone.%d", (int)getpid());
	f = fopen(conf_path, "w");
	if (f) {
		/* a zone which names no interface gives no server; the zone may be an index, and a port may follow it */
		fprintf(f, "nameserver fe80::1%%nosuchif\nnameserver fe80::2%%%s\nnameserver fe80::3%%%u.5353\n",
		    loopback, scope);
		snprintf(four, sizeof(four), "%d.%d.%d.%d", 127, 0, 0, 2);
		fprintf(f, "nameserver %s.5454\n", four);
		fclose(f);
		memset(&state, 0, sizeof(state));
		if (res_ninit(&state) == 0) {
			n = res_getservers(&state, set, MAXNS);
			if (n != 3 || !server_is(&set[0], "fe80::2", scope, 53) || !server_is(&set[1], "fe80::3", scope, 5353)
			    || !server_is(&set[2], four, 0, 5454)) {
				printf(NAME " zone: interface=%s index=%u servers=%d\n", loopback, scope, n);
				for (i = 0; i < n && i < MAXNS; i++)
					printf(NAME " zone: server %d family=%d port=%d scope=%u\n", i, set[i].sin.sin_family,
					    ntohs(set[i].sin.sin_port),
					    set[i].sin.sin_family == AF_INET6 ? set[i].sin6.sin6_scope_id : 0);
				fail("zone: not the name servers of the file");
			}
			res_ndestroy(&state);
		} else
			fail("zone: res_ninit failed");
		unlink(conf_path);
	} else
		fail("zone: no file for the configuration");
	strcpy(conf_path, path);
}

static void *cancelled_thread(void *arg)
{
	struct addrinfo *res;

	if (lookup("silent9.test", "80", AF_UNSPEC, AI_CANONNAME, &res) == 0)
		freeaddrinfo(res);
	pthread_testcancel();
	return arg;
}

static void cancel_fds(struct fds_check *c)
{
	pthread_t t;

	pthread_create(&t, 0, cancelled_thread, 0);
	usleep(500000);
	pthread_cancel(t);
	pthread_join(t, 0);
	settle_after(c);
	printf(NAME " cancel during a lookup: fds=%d->%d\n", c->before, c->after);
}

static void check_cancel(void)
{
	struct fds_check c;

	with_fds("cancel", "cancel: the number of open descriptors changed", cancel_fds, &c);
}

/* each check on its own thread: a lookup that never returns is a verdict, not a hung probe */
static volatile int check_done;

static void *run_check(void *arg)
{
	((void (*)(void))arg)();
	check_done = 1;
	return 0;
}

static void bounded(const char *what, void (*check)(void), int seconds)
{
	pthread_t t;
	int i;

	check_done = 0;
	pthread_create(&t, 0, run_check, (void *)check);
	for (i = 0; i < seconds * 20 && !check_done; i++)
		usleep(50000);
	if (!check_done) {
		printf("PROBE-FAIL " NAME " %s: a call never returned (lookups=%d foreign=%d false-fail=%d udp=%d tcp=%d)\n",
		    what, done_lookups, foreign, false_fail, n_udp, n_tcp);
		fflush(stdout);
		unlink(conf_path);
		unlink(hosts_path);
		_exit(1);
	}
	pthread_join(t, 0);
}

/* what a process opens once is open before anything is counted */
static void check_first(void)
{
	unsigned char a4[4];
	struct addrinfo *res;

	addr4(a4, 1, 1);
	if (!only("a1.v4.test", AF_INET, AI_CANONNAME, AF_INET, a4))
		fail("first lookup");
	if (lookup("d2.dual.test", "80", AF_UNSPEC, AI_CANONNAME, &res) == 0)
		freeaddrinfo(res);
	else
		fail("first lookup of both families");
}

int main(void)
{
	unsigned char before_first[512];
	int pre_count, pre_sockets, count, sockets, fresh, fresh_sockets, i;

	setvbuf(stdout, 0, _IOLBF, 0);
	if (!server_start()) {
		fail("no name server on the loopback");
		return 1;
	}
	if (!redirect_files()) {
		fail("no fopen slot in libresolv or libsystem_info");
		unlink(conf_path);
		unlink(hosts_path);
		return 1;
	}
	fds_snapshot(before_first);
	fds_scan(0, &pre_count, &pre_sockets, &fresh, &fresh_sockets);
	bounded("first lookup", check_first, 20);
	if (n_udp + n_tcp == 0) {
		fail("the resolver did not ask the probe's name server");
		unlink(conf_path);
		unlink(hosts_path);
		return 1;
	}
	for (i = 0; i < 160; i++) {
		fds_scan(before_first, &count, &sockets, &fresh, &fresh_sockets);
		if (sockets == pre_sockets)
			break;
		usleep(50000);
	}
	if (sockets != pre_sockets || fresh > 1 || fresh_sockets != 0) {
		baseline_fail("first lookup: a query left behind a descriptor or a socket", pre_count, count);
		unlink(conf_path);
		unlink(hosts_path);
		return 1;
	}
	fds_base = count;
	bounded("race", check_race, 30);
	bounded("errors", check_errors, 20);
	bounded("replies", check_replies, 20);
	bounded("families", check_families, 35);
	bounded("reverse", check_reverse, 20);
	bounded("no service", check_no_service, 15);
	bounded("hosts", check_hosts, 20);
	bounded("names", check_names, 20);
	bounded("status", check_status, 20);
	bounded("mapped", check_mapped, 20);
	bounded("zones", check_zones, 10);
	bounded("cancel", check_cancel, 30);
	unlink(conf_path);
	unlink(hosts_path);
	if (!fails)
		printf("PROBE-OK " NAME " lookups=%d foreign=0 false-fail=0 false-ok=0\n", done_lookups);
	return fails != 0;
}
