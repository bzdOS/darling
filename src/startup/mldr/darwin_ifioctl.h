/*
 * darwin_ifioctl.h - interface ioctls a guest passes on under Darwin's command number.
 *
 * Darwin and the host (FreeBSD) share the command encoding, struct ifreq and struct in6_ifreq, so most of them
 * reach the host command of the same name and are answered as they are (the IPv4 address queries among them).
 * The ones handled here are not: a sockaddr_in6 carries family 30 where the host expects 28, so every IPv6
 * address query failed with EADDRNOTAVAIL; address flags, lifetimes and counters differ; and a few numbers name
 * another host command, some of which change the host. Commands that configure IPv6 are deliberately not
 * translated: the host keeps refusing them.
 *
 * Included by freebsd_syscall_trap.c after freebsd_raw_syscall() and DARLING_AF_INET6. Runs inside the syscall
 * trap: only raw host syscalls and stack buffers. Errors are host errnos as -errno (the trap translates).
 */
#ifndef DARWIN_IFIOCTL_H
#define DARWIN_IFIOCTL_H

#include <stddef.h>
#include <sys/sockio.h>
#include <net/if.h>
#include <net/if_var.h>
#include <netinet/in.h>
#include <netinet6/in6_var.h>
#include "darwin_media.h"
#include "guest_copy.h"

/* START_DARWIN_IN6_LAYOUT
 * contract: what the translation below relies on. Darwin's struct ifreq and struct in6_ifreq have the host's
 * sizes, so a shared command has one number on both. The IN6_IFF_ bits up to TEMPORARY are equal; above them
 * the host's 0x100 is PREFER_SOURCE, which Darwin reads as "assigned by DHCPv6". Darwin's struct in6_ifstat is
 * the host's 20 counters with one more before reass_fail and four more at the end.
 */
#define DARWIN_IN6_IFF_SHARED       0xff
#define DARWIN_IN6_IFSTAT_COUNTERS  25
#define DARWIN_IN6_IFSTAT_ATMFRAG   17
#define HOST_IN6_IFSTAT_COUNTERS    20

_Static_assert(sizeof(struct ifreq) == 32, "struct ifreq differs from Darwin's");
_Static_assert(sizeof(struct in6_ifreq) == 288, "struct in6_ifreq differs from Darwin's");
_Static_assert(IN6_IFF_ANYCAST == 0x01 && IN6_IFF_TENTATIVE == 0x02 && IN6_IFF_DUPLICATED == 0x04 &&
               IN6_IFF_DETACHED == 0x08 && IN6_IFF_DEPRECATED == 0x10 && IN6_IFF_TEMPORARY == 0x80,
               "IN6_IFF_ bits differ from Darwin's");
_Static_assert(sizeof(struct in6_ifstat) == HOST_IN6_IFSTAT_COUNTERS * sizeof(uint64_t) &&
               offsetof(struct in6_ifstat, ifs6_reass_fail) == DARWIN_IN6_IFSTAT_ATMFRAG * sizeof(uint64_t),
               "struct in6_ifstat layout changed");
/* END_DARWIN_IN6_LAYOUT */

/* purpose: a lifetime end the host counts in seconds of uptime, in Darwin's calendar time. 0 (never) and the
 * largest time (saturated) stay as they are. */
static time_t
dif_calendar_time(time_t t, time_t boot)
{
    return (t == 0 || t == INT64_MAX) ? t : t + boot;
}

/* START_DIF_IN6_QUERY
 * purpose: one IPv6 interface address query. The address in the request goes to the host with its family, the
 *          answer comes back in Darwin's terms. As with the host kernel, the guest's buffer is written only on
 *          success.
 */
static long
dif_in6_query(long fd, uint32_t cmd, void *guest)
{
    struct in6_ifreq req;

    if (mldr_copyin(&req, guest, sizeof(req)) != 0)
        return -EFAULT;

    if (req.ifr_ifru.ifru_addr.sin6_family == DARLING_AF_INET6)
        req.ifr_ifru.ifru_addr.sin6_family = AF_INET6;
    long r = freebsd_raw_syscall(SYS_ioctl, fd, (long)cmd, (long)&req, 0, 0, 0);
    if (r < 0)
        return r;

    if (cmd == (uint32_t)SIOCGIFAFLAG_IN6) {
        req.ifr_ifru.ifru_flags6 &= DARWIN_IN6_IFF_SHARED;
    } else if (cmd == (uint32_t)SIOCGIFALIFETIME_IN6) {
        struct timespec now, up;
        if (freebsd_raw_syscall(SYS_clock_gettime, CLOCK_REALTIME, (long)&now, 0, 0, 0, 0) == 0 &&
            freebsd_raw_syscall(SYS_clock_gettime, CLOCK_MONOTONIC, (long)&up, 0, 0, 0, 0) == 0) {
            struct in6_addrlifetime *lt = &req.ifr_ifru.ifru_lifetime;
            lt->ia6t_expire = dif_calendar_time(lt->ia6t_expire, now.tv_sec - up.tv_sec);
            lt->ia6t_preferred = dif_calendar_time(lt->ia6t_preferred, now.tv_sec - up.tv_sec);
        }
    } else if (req.ifr_ifru.ifru_addr.sin6_family == AF_INET6) {
        /* the address, destination or prefix mask the host answered with */
        req.ifr_ifru.ifru_addr.sin6_family = DARLING_AF_INET6;
    }
    return mldr_copyout(guest, &req, sizeof(req)) == 0 ? 0 : -EFAULT;
}
/* END_DIF_IN6_QUERY */

/* purpose: the per-interface IPv6 counters, each in Darwin's place. The ones the host does not keep read 0. */
static long
dif_in6_ifstat(long fd, uint32_t cmd, void *guest)
{
    struct in6_ifreq req;
    long r;

    if (mldr_copyin(&req, guest, sizeof(req)) != 0)
        return -EFAULT;
    r = freebsd_raw_syscall(SYS_ioctl, fd, (long)cmd, (long)&req, 0, 0, 0);
    if (r < 0)
        return r;

    uint64_t *counter = (uint64_t *)(void *)&req.ifr_ifru;
    for (int i = HOST_IN6_IFSTAT_COUNTERS; i > DARWIN_IN6_IFSTAT_ATMFRAG; i--)
        counter[i] = counter[i - 1];
    counter[DARWIN_IN6_IFSTAT_ATMFRAG] = 0;
    for (int i = HOST_IN6_IFSTAT_COUNTERS + 1; i < DARWIN_IN6_IFSTAT_COUNTERS; i++)
        counter[i] = 0;
    return mldr_copyout(guest, &req, sizeof(req)) == 0 ? 0 : -EFAULT;
}

/* START_DIF_IFMEDIA
 * Darwin's struct ifmediareq is packed to 4 bytes, so it is 44 bytes long where the host's is 48, and the size
 * is a part of the command number: the host knows neither SIOCGIFMEDIA nor SIOCGIFXMEDIA of Darwin.
 *
 * The answer is the one of XNU and its network family: an interface without media is EOPNOTSUPP; count 0 asks
 * for the number of words; a list shorter than that is filled and is not an error, and count comes back as the
 * number of words written; ifm_mask is not touched. SIOCGIFMEDIA shows an extended subtype as IFM_OTHER.
 * The host is always asked with room for the whole list, because it returns nothing but E2BIG otherwise: a list that
 * does not fit in the usual room gets a bigger one.
 */
#pragma pack(push, 4)
struct darwin_ifmediareq {
    char     ifm_name[IFNAMSIZ];
    int32_t  ifm_current;
    int32_t  ifm_mask;
    int32_t  ifm_status;
    int32_t  ifm_active;
    int32_t  ifm_count;
    uint64_t ifm_ulist;
};
#pragma pack(pop)

_Static_assert(sizeof(struct darwin_ifmediareq) == 44, "Darwin's struct ifmediareq is 44 bytes");

#define DARWIN_SIOCGIFMEDIA  _IOWR('i', 56, struct darwin_ifmediareq)
#define DARWIN_SIOCGIFXMEDIA _IOWR('i', 72, struct darwin_ifmediareq)
#define DIF_MEDIA_ROOM       256
#define DIF_MEDIA_ROOM_MAX   (DIF_MEDIA_ROOM << 8)

static int32_t
dif_media_word(int32_t host, int extended)
{
    int32_t word = darwin_media_word(host);
    return extended ? word : darwin_media_compat(word);
}

/* purpose: how a host driver answers a command it does not have. */
static int
dif_media_refused(long r)
{
    return r == -EINVAL || r == -ENOTTY || r == -EOPNOTSUPP;
}

static long
dif_media_ask(long fd, struct ifmediareq *host)
{
    long r = freebsd_raw_syscall(SYS_ioctl, fd, (long)SIOCGIFXMEDIA, (long)host, 0, 0, 0);

    if (dif_media_refused(r)) /* a driver may know the older command only */
        r = freebsd_raw_syscall(SYS_ioctl, fd, (long)SIOCGIFMEDIA, (long)host, 0, 0, 0);
    return dif_media_refused(r) ? -EOPNOTSUPP : r;
}

/* purpose: the answer to the guest from the one of the host; host->ifm_ulist has room for host->ifm_count words. */
static long
dif_media_answer(struct darwin_ifmediareq *req, const struct ifmediareq *host, int extended, void *guest)
{
    int32_t *list = host->ifm_ulist;

    if (req->ifm_count > 0) {
        int32_t count = req->ifm_count < host->ifm_count ? req->ifm_count : host->ifm_count;

        for (int32_t i = 0; i < count; i++)
            list[i] = dif_media_word(list[i], extended);
        if (req->ifm_ulist != 0) {
            if (mldr_copyout((void *)(uintptr_t)req->ifm_ulist, list, (size_t)count * sizeof(list[0])) != 0)
                return -EFAULT;
        } else if (count < host->ifm_count) {
            return -E2BIG;
        }
        req->ifm_count = count;
    } else {
        req->ifm_count = host->ifm_count;
    }
    req->ifm_current = dif_media_word(host->ifm_current, extended);
    req->ifm_active = dif_media_word(host->ifm_active, extended);
    req->ifm_status = host->ifm_status & (IFM_AVALID | IFM_ACTIVE);
    return mldr_copyout(guest, req, sizeof(*req)) == 0 ? 0 : -EFAULT;
}

static long
dif_ifmedia(long fd, int extended, void *guest)
{
    struct darwin_ifmediareq req;
    struct ifmediareq host = { 0 };
    int32_t usual[DIF_MEDIA_ROOM];
    size_t room = DIF_MEDIA_ROOM;
    long r;

    if (mldr_copyin(&req, guest, sizeof(req)) != 0)
        return -EFAULT;
    memcpy(host.ifm_name, req.ifm_name, sizeof(host.ifm_name));
    if (req.ifm_count < 0)
        return -EINVAL;
    if (req.ifm_count > 0) {
        host.ifm_count = (int)room;
        host.ifm_ulist = usual;
    }
    r = dif_media_ask(fd, &host);
    while (r == -E2BIG && room < DIF_MEDIA_ROOM_MAX) {
        if (host.ifm_ulist != usual)
            freebsd_raw_syscall(SYS_munmap, (long)host.ifm_ulist, (long)(room * sizeof(int)), 0, 0, 0, 0);
        room *= 4;
        r = freebsd_raw_syscall(SYS_mmap, 0, (long)(room * sizeof(int)), PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANON, -1, 0);
        if (r < 0)
            return r;
        host.ifm_count = (int)room;
        host.ifm_ulist = (int *)r;
        r = dif_media_ask(fd, &host);
    }
    if (r >= 0)
        r = dif_media_answer(&req, &host, extended, guest);
    if (host.ifm_ulist != NULL && host.ifm_ulist != usual)
        freebsd_raw_syscall(SYS_munmap, (long)host.ifm_ulist, (long)(room * sizeof(int)), 0, 0, 0, 0);
    return r;
}
/* END_DIF_IFMEDIA */

/* START_MLDR_DARWIN_IF_IOCTL
 * input:    a guest ioctl; cmd is the low 32 bits of the request, as the host kernel takes it.
 * output:   1 with *result when the command is answered here, 0 to pass it to the host unchanged.
 */
static int
mldr_darwin_if_ioctl(long fd, uint32_t cmd, long arg, long *result)
{
    switch (cmd) {
    case (uint32_t)SIOCGIFADDR_IN6:
    case (uint32_t)SIOCGIFDSTADDR_IN6:
    case (uint32_t)SIOCGIFNETMASK_IN6:
    case (uint32_t)SIOCGIFAFLAG_IN6:
    case (uint32_t)SIOCGIFALIFETIME_IN6:
        *result = dif_in6_query(fd, cmd, (void *)arg);
        return 1;
    case (uint32_t)SIOCGIFSTAT_IN6:
        *result = dif_in6_ifstat(fd, cmd, (void *)arg);
        return 1;
    case (uint32_t)DARWIN_SIOCGIFMEDIA:
    case (uint32_t)DARWIN_SIOCGIFXMEDIA:
        *result = dif_ifmedia(fd, cmd == (uint32_t)DARWIN_SIOCGIFXMEDIA, (void *)arg);
        return 1;
    /* Darwin's command -> what the host does under the same number. Nothing on the host answers the Darwin one. */
    case (uint32_t)_IOWR('i', 38, struct ifreq):  /* SIOCAUTOADDR     -> SIOCGIFMAC */
    case (uint32_t)_IOW('i', 39, struct ifreq):   /* SIOCAUTONETMASK  -> SIOCSIFMAC */
    case (uint32_t)_IOWR('i', 71, struct ifreq):  /* SIOCGIFBOND      -> SIOCGIFPSRCADDR */
    case (uint32_t)_IOWR('i', 72, struct ifreq):  /* SIOCGIFALTMTU    -> SIOCGIFPDSTADDR */
    case (uint32_t)_IOWR('i', 80, struct ifreq):  /* SIOCPROTOATTACH  -> SIOCGPRIVATE_0 */
    case (uint32_t)_IOWR('i', 81, struct ifreq):  /* SIOCPROTODETACH  -> SIOCGPRIVATE_1 */
    case (uint32_t)_IOWR('i', 91, struct ifreq):  /* SIOCGIFCAP       -> SIOCSIFRVNET */
    case (uint32_t)_IOWR('i', 124, struct ifreq): /* SIOCGIFASYNCMAP  -> SIOCIFCREATE2 */
    case (uint32_t)_IOWR('i', 156, struct ifreq): /* SIOCGIFLOG       -> SIOCGIFCAPNV */
    case (uint32_t)_IOWR('i', 157, struct ifreq): /* SIOCGIFDELEGATE  -> SIOCGUMBINFO */
    case (uint32_t)_IOWR('i', 159, struct ifreq): /* SIOCGIFTYPE      -> SIOCGUMBPARAM */
        *result = -EOPNOTSUPP;
        return 1;
    default:
        return 0;
    }
}
/* END_MLDR_DARWIN_IF_IOCTL */
#endif
