/* socket-defaults-probe: guest socket defaults match macOS/Darwin.
 * Cases:
 *   1 fresh IPv6 TCP and UDP sockets have IPV6_V6ONLY == 0 (dual-stack);
 *   2 a :: listener accepts an IPv4 loopback client and reports an IPv4-mapped peer
 *     in a Darwin sockaddr_in6 of length 28 and family AF_INET6;
 *   3 an explicitly set IPV6_V6ONLY=1 is kept and IPv4 connect is then refused;
 *   4 an unknown domain returns EAFNOSUPPORT; an unknown protocol or type is refused.
 * Every wait has a 5 s timeout; prints SD <case> ok|BAD ... and PROBE-OK / PROBE-FAIL. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static int failures;

static void say(const char *what, int ok, long got, long want)
{
    printf("SD %-32s %s (%ld/%ld)\n", what, ok ? "ok" : "BAD", got, want);
    if (!ok)
        failures++;
}

static void set_timeouts(int fd)
{
    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}

static void set_v4_loopback(struct sockaddr_in *sa, unsigned short port)
{
    memset(sa, 0, sizeof(*sa));
    sa->sin_len = sizeof(*sa);
    sa->sin_family = AF_INET;
    sa->sin_port = htons(port);
    sa->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
}

int main(void)
{
    int fd, err, c, a, v, port;
    socklen_t len;
    struct sockaddr_in6 any, peer;
    struct sockaddr_in to;

    /* 1: fresh IPv6 TCP and UDP sockets are dual-stack (V6ONLY == 0). */
    fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) {
        say("tcp6 socket", 0, (long)errno, 0);
        return 2;
    }
    len = sizeof(v);
    err = getsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v, &len);
    say("tcp6 v6only==0", err == 0 && v == 0, (long)v, 0L);
    close(fd);
    fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0) {
        say("udp6 socket", 0, (long)errno, 0);
        return 2;
    }
    len = sizeof(v);
    err = getsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v, &len);
    say("udp6 v6only==0", err == 0 && v == 0, (long)v, 0L);
    close(fd);

    /* 2: a :: listener accepts an IPv4 client; peer is IPv4-mapped in Darwin layout. */
    fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) {
        say("listen6 socket", 0, (long)errno, 0);
        return 2;
    }
    set_timeouts(fd);
    memset(&any, 0, sizeof(any));
    any.sin6_len = sizeof(any);
    any.sin6_family = AF_INET6;
    any.sin6_port = htons(0);
    if (bind(fd, (struct sockaddr *)&any, sizeof(any)) != 0 ||
        listen(fd, 4) != 0) {
        say("listen6 bind/listen", 0, (long)errno, 0);
        close(fd);
        return 2;
    }
    len = sizeof(any);
    if (getsockname(fd, (struct sockaddr *)&any, &len) != 0 ||
        len != sizeof(struct sockaddr_in6)) {
        say("listen6 getsockname", 0, (long)errno, (long)sizeof(struct sockaddr_in6));
        close(fd);
        return 2;
    }
    port = (int)ntohs(any.sin6_port);
    c = socket(AF_INET, SOCK_STREAM, 0);
    if (c < 0) {
        say("v4 client socket", 0, (long)errno, 0);
        close(fd);
        return 2;
    }
    set_timeouts(c);
    set_v4_loopback(&to, (unsigned short)port);
    if (connect(c, (struct sockaddr *)&to, sizeof(to)) != 0) {
        say("v4 connect to :: listener", 0, (long)errno, 0);
        close(c);
        close(fd);
        return 2;
    }
    a = accept(fd, NULL, NULL);
    if (a < 0) {
        say("listen6 accept", 0, (long)errno, 0);
        close(c);
        close(fd);
        return 2;
    }
    set_timeouts(a);
    len = sizeof(peer);
    memset(&peer, 0, sizeof(peer));
    err = getpeername(a, (struct sockaddr *)&peer, &len);
    say("peer len=28 fam=AF_INET6", err == 0 && len == sizeof(struct sockaddr_in6) &&
        peer.sin6_family == AF_INET6, (long)len, (long)sizeof(struct sockaddr_in6));
    say("peer is IPv4-mapped", err == 0 && IN6_IS_ADDR_V4MAPPED(&peer.sin6_addr),
        (long)(err < 0 ? errno : 0), 0L);
    close(a);
    close(c);
    close(fd);

    /* 3: explicit V6ONLY=1 kept; IPv4 connect refused on such a socket. */
    {
        int l = socket(AF_INET6, SOCK_STREAM, 0);
        int p;
        if (l < 0) {
            say("v6only listen socket", 0, (long)errno, 0);
            return 2;
        }
        set_timeouts(l);
        v = 1;
        setsockopt(l, IPPROTO_IPV6, IPV6_V6ONLY, &v, sizeof(v));
        len = sizeof(v);
        err = getsockopt(l, IPPROTO_IPV6, IPV6_V6ONLY, &v, &len);
        say("v6only==1 kept", err == 0 && v == 1, (long)v, 1L);
        memset(&any, 0, sizeof(any));
        any.sin6_len = sizeof(any);
        any.sin6_family = AF_INET6;
        any.sin6_port = htons(0);
        if (bind(l, (struct sockaddr *)&any, sizeof(any)) == 0 &&
            listen(l, 4) == 0) {
            len = sizeof(any);
            if (getsockname(l, (struct sockaddr *)&any, &len) == 0) {
                p = (int)ntohs(any.sin6_port);
                c = socket(AF_INET, SOCK_STREAM, 0);
                if (c >= 0) {
                    set_timeouts(c);
                    set_v4_loopback(&to, (unsigned short)p);
                    err = connect(c, (struct sockaddr *)&to, sizeof(to));
                    say("v4 connect refused (v6only=1)", err != 0,
                        (long)(err < 0 ? errno : 0), 0L);
                    close(c);
                }
            }
        }
        close(l);
    }

    /* 4: unknown domain -> EAFNOSUPPORT; unknown protocol and type are refused. */
    err = socket(999, SOCK_STREAM, 0);
    say("unknown domain EAFNOSUPPORT", err < 0 && errno == EAFNOSUPPORT,
        (long)(err < 0 ? errno : 0), (long)EAFNOSUPPORT);
    fd = socket(AF_INET6, SOCK_STREAM, 999);
    say("unknown protocol refused", fd < 0, (long)(fd < 0 ? errno : 0), 0L);
    if (fd >= 0)
        close(fd);
    fd = socket(AF_INET6, 999, 0);
    say("unknown type refused", fd < 0, (long)(fd < 0 ? errno : 0), 0L);
    if (fd >= 0)
        close(fd);

    if (failures == 0) {
        printf("PROBE-OK socket-defaults-probe\n");
        return 0;
    }
    printf("PROBE-FAIL socket-defaults-probe %d bad\n", failures);
    return 1;
}
