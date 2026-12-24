/*
 * linux_ifioctl.h - the Linux interface ioctls (SIOCGIFCONF, SIOCGIFHWADDR, SIOCGIFNETMASK, SIOCGIFBRDADDR)
 * that a guest library built before DARLING_PR_IFLIST issues for sysctl(NET_RT_IFLIST), translated to the host
 * (FreeBSD) interface ioctls on the same socket. Without them the host answered ENOTTY, sysctl(NET_RT_IFLIST)
 * failed and getifaddrs() returned -1 (Chrome: "getifaddrs: Inappropriate ioctl for device").
 *
 * Included by freebsd_syscall_trap.c after freebsd_raw_syscall(). Everything runs inside the syscall trap: only raw
 * host syscalls and stack buffers, no malloc and no stdio. Errors are host errnos as -errno (the trap translates).
 *
 * Linux struct ifreq is 40 bytes (name[16] + a 24-byte union, sockaddr family is 16 bit); host struct ifreq is 32 bytes
 * (sockaddr with a length byte). Linux ifconf = { int len; char *buf } holding 40-byte ifreq records; the host
 * SIOCGIFCONF returns variable-length records (name[16] + sockaddr of sa_len, at least 16).
 */
#ifndef LINUX_IFIOCTL_H
#define LINUX_IFIOCTL_H

#include "guest_copy.h"

/* START_IF_IOCTL_XLATE
 * contract: every Linux and host interface-ioctl number, the ifreq size and
 * AF_INET come from the const-schema table mldr_xlate_if_ioctl (one schema,
 * const-schema.toml); lif_value answers a named constant's own number, and
 * lif_host_cmd the host ioctl a Linux one dispatches to (0 when none does).
 */
static unsigned long
lif_value(const char *src_const)
{
    const mldr_const_xlate_entry *e = mldr_xlate_entry_by_name(
        mldr_xlate_if_ioctl,
        sizeof(mldr_xlate_if_ioctl) / sizeof(mldr_xlate_if_ioctl[0]),
        src_const);

    return e != NULL ? (unsigned long)mldr_xlate_src_value(e) : 0;
}

static unsigned long
lif_host_cmd(unsigned long cmd)
{
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_if_ioctl) / sizeof(mldr_xlate_if_ioctl[0]); i++) {
        e = &mldr_xlate_if_ioctl[i];
        if (e->direction[0] != 'l' || mldr_xlate_src_value(e) != (long)cmd)
            continue;
        if (mldr_xlate_dst_value(e) != 0)
            return (unsigned long)mldr_xlate_dst_value(e);
    }
    return 0;
}

static int lif_is_linux_if_ioctl(unsigned long cmd)
{
    return lif_host_cmd(cmd) != 0;
}

struct lif_host_ifreq { char name[16]; unsigned char sa_len, sa_family; unsigned char sa_data[14]; };
struct lif_host_ifconf { int len; int pad; char *buf; };

static void lif_zero(void *p, int n) { char *c = p; while (n-- > 0) *c++ = 0; }
static void lif_copy(void *d, const void *s, int n) { char *dc = d; const char *sc = s; while (n-- > 0) *dc++ = *sc++; }

/* Linux sockaddr_in image (family u16, port, addr) from the host sockaddr in a host ifreq. */
static void lif_sockaddr_to_linux(unsigned char *dst /* 16 bytes */, const unsigned char *hfamily /* sa_family */, const unsigned char *hdata /* 14 */)
{
    lif_zero(dst, 16);
    dst[0] = *hfamily; dst[1] = 0;
    lif_copy(dst + 2, hdata, 14);
}

static long linux_if_ioctl(long fd, unsigned long cmd, long arg)
{
    unsigned char lreq[40];
    unsigned long hcmd = lif_host_cmd(cmd);
    int ifreq_size = (int)lif_value("LIF_IFREQ_SIZE");
    int af_inet = (int)lif_value("LIF_AF_INET");

    if (hcmd == lif_value("LIF_H_SIOCGIFCONF")) {
        struct { int len; int pad; unsigned char *buf; } lc;
        char hbuf[4096];
        unsigned char obuf[4096];
        struct lif_host_ifconf hc = { (int)sizeof(hbuf), 0, hbuf };
        long r;

        if (mldr_copyin(&lc, (const void *)arg, sizeof(lc)) != 0)
            return -EFAULT;
        r = freebsd_raw_syscall(SYS_ioctl, fd, hcmd, (long)&hc, 0, 0, 0);
        if (r < 0)
            return r;
        int off = 0, out = 0;
        while (off + (int)sizeof(struct lif_host_ifreq) <= hc.len) {
            struct lif_host_ifreq *h = (struct lif_host_ifreq *)(hbuf + off);
            int salen = h->sa_len > 16 ? h->sa_len : 16;

            off += 16 + salen;
            if (h->sa_family != af_inet)
                continue;
            if (out + ifreq_size > lc.len || out + ifreq_size > (int)sizeof(obuf))
                break;
            lif_zero(obuf + out, ifreq_size);
            lif_copy(obuf + out, h->name, 16);
            lif_sockaddr_to_linux(obuf + out + 16, &h->sa_family, h->sa_data);
            out += ifreq_size;
        }
        if (out > 0 && mldr_copyout(lc.buf, obuf, (size_t)out) != 0)
            return -EFAULT;
        lc.len = out;
        if (mldr_copyout((void *)arg, &lc, sizeof(lc)) != 0)
            return -EFAULT;
        return 0;
    }
    if (arg == 0)
        return -EFAULT;
    if (mldr_copyin(lreq, (const void *)arg, sizeof(lreq)) != 0)
        return -EFAULT;
    struct lif_host_ifreq h;
    lif_zero(&h, sizeof h);
    lif_copy(h.name, lreq, 16);
    if (hcmd == lif_value("LIF_H_SIOCGIFFLAGS")) {
        long r = freebsd_raw_syscall(SYS_ioctl, fd, hcmd, (long)&h, 0, 0, 0);
        if (r < 0)
            return r;
        lif_zero(lreq + 16, 24);
        lreq[16] = h.sa_len; lreq[17] = h.sa_family; /* ifr_flags (short, host) */
        return mldr_copyout((void *)arg, lreq, sizeof(lreq)) == 0 ? 0 : -EFAULT;
    }
    if (hcmd == lif_value("LIF_H_SIOCGHWADDR")) {
        long r = freebsd_raw_syscall(SYS_ioctl, fd, hcmd, (long)&h, 0, 0, 0);
        lif_zero(lreq + 16, 24);
        lreq[16] = 1; /* ARPHRD_ETHER */
        if (r >= 0)
            lif_copy(lreq + 18, h.sa_data, 6);
        return mldr_copyout((void *)arg, lreq, sizeof(lreq)) == 0 ? 0 : -EFAULT;
    }
    unsigned long hcmd_addr = lif_value("LIF_H_SIOCGIFADDR");
    unsigned long hcmd_netmask = lif_value("LIF_H_SIOCGIFNETMASK");
    unsigned long hcmd_brdaddr = lif_value("LIF_H_SIOCGIFBRDADDR");
    unsigned long hcmd_other = hcmd == hcmd_addr ? hcmd_addr : hcmd == hcmd_netmask ? hcmd_netmask : hcmd_brdaddr;
    long r = freebsd_raw_syscall(SYS_ioctl, fd, hcmd_other, (long)&h, 0, 0, 0);
    if (r < 0) {
        if (hcmd == hcmd_brdaddr) { /* no broadcast address (loopback, point to point) */
            lif_zero(lreq + 16, 24);
            lreq[16] = af_inet;
        } else
            return r;
    } else {
        lif_zero(lreq + 16, 24);
        lif_sockaddr_to_linux(lreq + 16, &h.sa_family, h.sa_data);
    }
    return mldr_copyout((void *)arg, lreq, sizeof(lreq)) == 0 ? 0 : -EFAULT;
}
/* END_IF_IOCTL_XLATE */
#endif
