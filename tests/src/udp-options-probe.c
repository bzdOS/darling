/* udp-options-probe: the UDP socket options and control messages a QUIC client uses, over loopback.
 * Also the two neighbours which share numbers with them: LOCAL_PEERCRED / IP_OPTIONS and SCM_RIGHTS.
 * Prints UDP-OPTIONS <case> ok|FAIL and a final PROBE-OK / PROBE-FAIL line. */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/ucred.h>
#include <sys/un.h>
#include <netinet/in.h>

/* the numbers of XNU, for headers which hide them */
#ifndef IP_RECVTTL
#define IP_RECVTTL 24
#endif
#ifndef IP_RECVTOS
#define IP_RECVTOS 27
#endif
#ifndef IP_DONTFRAG
#define IP_DONTFRAG 28
#endif
#ifndef IPV6_RECVTCLASS
#define IPV6_RECVTCLASS 35
#endif
#ifndef IPV6_TCLASS
#define IPV6_TCLASS 36
#endif
#ifndef IPV6_DONTFRAG
#define IPV6_DONTFRAG 62
#endif
#ifndef SCM_TIMESTAMP
#define SCM_TIMESTAMP 2
#endif

#define NAME "udp-options-probe"

static int failed, total;

/* what the last receive or call of a case gave; printed when the case fails */
static struct {
	long rc;
	int err, flags;
	socklen_t length;
	union { struct cmsghdr align; unsigned char bytes[256]; } control;
} got;

static void check(const char *name, int ok)
{
	total++;
	if (ok) {
		printf("UDP-OPTIONS %s ok\n", name);
	} else {
		failed++;
		printf("UDP-OPTIONS %s FAIL rc=%ld errno=%d flags=%x control=%u:", name, got.rc, got.err, got.flags,
		       (unsigned)got.length);
		for (socklen_t i = 0; i < got.length && i < 64; i++)
			printf(" %02x", got.control.bytes[i]);
		printf("\n");
	}
	memset(&got, 0, sizeof(got));
}

static long noted(long rc)
{
	got.rc = rc;
	got.err = rc < 0 ? errno : 0;
	return rc;
}

static int set(int fd, int level, int option, int value)
{
	return noted(setsockopt(fd, level, option, &value, sizeof(value))) == 0;
}

static int reads(int fd, int level, int option, int expected)
{
	int value = -1;
	socklen_t length = sizeof(value);

	return noted(getsockopt(fd, level, option, &value, &length)) == 0 && value == expected;
}

static void on_and_off(const char *name, int family, int level, int option)
{
	int fd = socket(family, SOCK_DGRAM, 0);

	check(name, set(fd, level, option, 1) && reads(fd, level, option, 1) &&
	      set(fd, level, option, 0) && reads(fd, level, option, 0));
	close(fd);
}

struct udp {
	int rx, tx;
	struct sockaddr_storage to;
	socklen_t length;
};

/* a receiver on a port the system chose and a sender; 0 when the loopback of the family is not there */
static int udp_open(struct udp *u, int family)
{
	memset(u, 0, sizeof(*u));
	u->to.ss_family = family;
	if (family == AF_INET) {
		struct sockaddr_in *a = (struct sockaddr_in *)&u->to;

		a->sin_len = u->length = sizeof(*a);
		a->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	} else {
		struct sockaddr_in6 *a = (struct sockaddr_in6 *)&u->to;

		a->sin6_len = u->length = sizeof(*a);
		a->sin6_addr = in6addr_loopback;
	}
	u->rx = socket(family, SOCK_DGRAM, 0);
	u->tx = socket(family, SOCK_DGRAM, 0);
	return noted(bind(u->rx, (struct sockaddr *)&u->to, u->length)) == 0 &&
	       noted(getsockname(u->rx, (struct sockaddr *)&u->to, &u->length)) == 0;
}

static void udp_close(struct udp *u)
{
	close(u->rx);
	close(u->tx);
}

static int udp_send(struct udp *u, size_t size)
{
	static char data[4096];

	return noted(sendto(u->tx, data, size, 0, (struct sockaddr *)&u->to, u->length)) == (long)size;
}

/* one datagram carrying one int control message */
static int udp_send_with(struct udp *u, int level, int type, int value)
{
	union { struct cmsghdr align; char bytes[CMSG_SPACE(sizeof(int))]; } control;
	char byte = 'q';
	struct iovec iov = { &byte, 1 };
	struct msghdr m;
	struct cmsghdr *c;

	memset(&m, 0, sizeof(m));
	memset(&control, 0, sizeof(control));
	m.msg_name = &u->to;
	m.msg_namelen = u->length;
	m.msg_iov = &iov;
	m.msg_iovlen = 1;
	m.msg_control = control.bytes;
	m.msg_controllen = sizeof(control.bytes);
	c = CMSG_FIRSTHDR(&m);
	c->cmsg_level = level;
	c->cmsg_type = type;
	c->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(c), &value, sizeof(value));
	return noted(sendmsg(u->tx, &m, 0)) == 1;
}

/* the length of the datagram, with its control messages in `got`; never waits more than 2 s */
static long take(int fd, size_t room)
{
	char data[4096];
	struct iovec iov = { data, sizeof(data) };
	struct msghdr m;
	struct pollfd p = { fd, POLLIN, 0 };

	if (poll(&p, 1, 2000) != 1) {
		printf("UDP-OPTIONS no datagram\n");
		return noted(-1);
	}
	memset(&m, 0, sizeof(m));
	m.msg_iov = &iov;
	m.msg_iovlen = 1;
	m.msg_control = got.control.bytes;
	m.msg_controllen = room;
	noted(recvmsg(fd, &m, 0));
	got.flags = m.msg_flags;
	got.length = got.rc < 0 ? 0 : m.msg_controllen;
	return got.rc;
}

/* the data of the received control message of this kind and size, or 0 */
static const unsigned char *message(int level, int type, size_t size)
{
	struct msghdr m;
	struct cmsghdr *c;

	memset(&m, 0, sizeof(m));
	m.msg_control = got.control.bytes;
	m.msg_controllen = got.length;
	if (got.length < sizeof(struct cmsghdr))
		return 0;
	for (c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
		if (c->cmsg_level == level && c->cmsg_type == type && c->cmsg_len == CMSG_LEN(size))
			return (const unsigned char *)CMSG_DATA(c);
	return 0;
}

static int byte_message(int level, int type, int value)
{
	const unsigned char *data = message(level, type, 1);

	return data && *data == value;
}

static int int_message(int level, int type, int value)
{
	const unsigned char *data = message(level, type, sizeof(int));
	int seen;

	if (!data)
		return 0;
	memcpy(&seen, data, sizeof(seen));
	return seen == value;
}

static int time_message(void)
{
	const unsigned char *data = message(SOL_SOCKET, SCM_TIMESTAMP, sizeof(struct timeval));
	struct timeval when;
	time_t now = time(0);

	if (!data)
		return 0;
	memcpy(&when, data, sizeof(when));
	return when.tv_sec >= now - 5 && when.tv_sec <= now + 5;
}

static void v4_messages(void)
{
	struct udp u;

	udp_open(&u, AF_INET);
	check("v4-quiet", udp_send(&u, 2) && take(u.rx, 256) == 2 && got.length == 0);
	check("v4-tos-arrives", set(u.rx, IPPROTO_IP, IP_RECVTOS, 1) && set(u.tx, IPPROTO_IP, IP_TOS, 2) &&
	      udp_send(&u, 2) && take(u.rx, 256) == 2 && byte_message(IPPROTO_IP, IP_RECVTOS, 2));
	/* XNU takes a sent IP_TOS as an int */
	check("v4-tos-sent-in-message", udp_send_with(&u, IPPROTO_IP, IP_TOS, 1) && take(u.rx, 256) == 1 &&
	      byte_message(IPPROTO_IP, IP_RECVTOS, 1));
	udp_close(&u);

	udp_open(&u, AF_INET);
	check("v4-ttl-arrives", set(u.rx, IPPROTO_IP, IP_RECVTTL, 1) && set(u.tx, IPPROTO_IP, IP_TTL, 7) &&
	      udp_send(&u, 2) && take(u.rx, 256) == 2 && byte_message(IPPROTO_IP, IP_RECVTTL, 7));
	udp_close(&u);

	udp_open(&u, AF_INET);
	check("timestamp-arrives", set(u.rx, SOL_SOCKET, SO_TIMESTAMP, 1) && udp_send(&u, 2) &&
	      take(u.rx, 256) == 2 && time_message());
	/* a buffer of exactly the three messages holds all three */
	check("three-messages-fit", set(u.rx, IPPROTO_IP, IP_RECVTOS, 1) && set(u.rx, IPPROTO_IP, IP_RECVTTL, 1) &&
	      set(u.tx, IPPROTO_IP, IP_TOS, 2) && set(u.tx, IPPROTO_IP, IP_TTL, 7) && udp_send(&u, 2) &&
	      take(u.rx, CMSG_SPACE(sizeof(struct timeval)) + 2 * CMSG_SPACE(1)) == 2 && !(got.flags & MSG_CTRUNC) &&
	      time_message() && byte_message(IPPROTO_IP, IP_RECVTOS, 2) && byte_message(IPPROTO_IP, IP_RECVTTL, 7));
	check("short-buffer", udp_send(&u, 2) && take(u.rx, CMSG_LEN(4)) == 2 && (got.flags & MSG_CTRUNC));
	udp_close(&u);

	udp_open(&u, AF_INET);
	check("dontfrag-2000", set(u.tx, IPPROTO_IP, IP_DONTFRAG, 1) && udp_send(&u, 2000) && take(u.rx, 256) == 2000);
	udp_close(&u);
}

static void v6_messages(void)
{
	struct udp u;

	if (!udp_open(&u, AF_INET6)) {
		printf("PROBE-SKIP udp-options v6: no ::1, errno=%d\n", got.err);
		memset(&got, 0, sizeof(got));
		udp_close(&u);
		return;
	}
	on_and_off("v6-dontfrag", AF_INET6, IPPROTO_IPV6, IPV6_DONTFRAG);
	on_and_off("v6-recvtclass", AF_INET6, IPPROTO_IPV6, IPV6_RECVTCLASS);
	check("v6-tclass-arrives", set(u.rx, IPPROTO_IPV6, IPV6_RECVTCLASS, 1) &&
	      set(u.tx, IPPROTO_IPV6, IPV6_TCLASS, 2) && udp_send(&u, 2) && take(u.rx, 256) == 2 &&
	      int_message(IPPROTO_IPV6, IPV6_TCLASS, 2));
	check("v6-tclass-sent-in-message", udp_send_with(&u, IPPROTO_IPV6, IPV6_TCLASS, 1) && take(u.rx, 256) == 1 &&
	      int_message(IPPROTO_IPV6, IPV6_TCLASS, 1));
	udp_close(&u);
}

static void unknown_and_options(void)
{
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	unsigned char options[64];
	socklen_t length = sizeof(options);

	check("unknown-option", !set(fd, IPPROTO_IP, 999, 1) && got.err == ENOPROTOOPT);
	/* IP_OPTIONS has the level and the number of LOCAL_PEERCRED */
	check("ip-options-empty", noted(getsockopt(fd, IPPROTO_IP, IP_OPTIONS, options, &length)) == 0 && length == 0);
	close(fd);
}

static void local_peer(void)
{
	struct xucred cred;
	socklen_t length = sizeof(cred);
	int pair[2], alone;
	uid_t uid = -1;
	gid_t gid = -1;

	memset(&cred, 0xff, sizeof(cred));
	check("local-peercred", noted(socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) == 0 &&
	      noted(getsockopt(pair[0], 0 /* SOL_LOCAL */, LOCAL_PEERCRED, &cred, &length)) == 0 &&
	      length == sizeof(cred) && cred.cr_version == XUCRED_VERSION && cred.cr_uid == geteuid() &&
	      cred.cr_ngroups >= 1);
	check("getpeereid", noted(getpeereid(pair[0], &uid, &gid)) == 0 && uid == geteuid() && gid == getegid());
	close(pair[0]);
	close(pair[1]);

	alone = socket(AF_UNIX, SOCK_STREAM, 0);
	length = sizeof(cred);
	check("peercred-unconnected", noted(getsockopt(alone, 0, LOCAL_PEERCRED, &cred, &length)) == -1 &&
	      got.err == ENOTCONN);
	close(alone);
}

static void rights(void)
{
	union { struct cmsghdr align; char bytes[CMSG_SPACE(sizeof(int))]; } control;
	int pair[2], through[2], received = -1;
	char byte = 'r';
	struct iovec iov = { &byte, 1 };
	struct msghdr m;
	struct cmsghdr *c;
	const unsigned char *data;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0 || pipe(through) != 0) {
		check("scm-rights", 0);
		return;
	}
	memset(&m, 0, sizeof(m));
	memset(&control, 0, sizeof(control));
	m.msg_iov = &iov;
	m.msg_iovlen = 1;
	m.msg_control = control.bytes;
	m.msg_controllen = sizeof(control.bytes);
	c = CMSG_FIRSTHDR(&m);
	c->cmsg_level = SOL_SOCKET;
	c->cmsg_type = SCM_RIGHTS;
	c->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(c), &through[1], sizeof(int));
	if (noted(sendmsg(pair[0], &m, 0)) == 1 && take(pair[1], sizeof(control.bytes)) == 1 &&
	    (data = message(SOL_SOCKET, SCM_RIGHTS, sizeof(int))))
		memcpy(&received, data, sizeof(int));
	byte = 0;
	check("scm-rights", received >= 0 && noted(write(received, "w", 1)) == 1 &&
	      noted(read(through[0], &byte, 1)) == 1 && byte == 'w');
	if (received >= 0)
		close(received);
	close(through[0]);
	close(through[1]);
	close(pair[0]);
	close(pair[1]);
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	on_and_off("v4-dontfrag", AF_INET, IPPROTO_IP, IP_DONTFRAG);
	on_and_off("v4-recvtos", AF_INET, IPPROTO_IP, IP_RECVTOS);
	on_and_off("v4-recvttl", AF_INET, IPPROTO_IP, IP_RECVTTL);
	v4_messages();
	v6_messages();
	unknown_and_options();
	local_peer();
	rights();
	printf("PROBE-%s %s ok=%d fail=%d\n", failed ? "FAIL" : "OK", NAME, total - failed, failed);
	return failed ? 1 : 0;
}
