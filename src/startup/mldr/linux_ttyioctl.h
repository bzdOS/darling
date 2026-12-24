/*
 * linux_ttyioctl.h - the Linux terminal ioctls the guest library issues (terminal settings, window size, process
 * group, flush and flow, pseudo-terminal number and unlock), served by the host (FreeBSD) terminal ioctls. Handed on
 * under their Linux numbers they were all ENOTTY: no descriptor was a terminal and no pseudo-terminal could be opened.
 *
 * Included by freebsd_syscall_trap.c after freebsd_raw_syscall(). Everything runs inside the syscall trap: raw host
 * system calls and the stack only. Errors are host errnos as -errno (the trap translates).
 *
 * The Linux struct termios is 36 bytes: four 32 bit flag words, the line discipline and 19 control characters, the two
 * speeds being codes in the control flags. The host has other flag bits, other places for the control characters and
 * the speeds as numbers.
 *
 * Left out on purpose: TCGETA (the guest asks it only to tell a hung up Linux terminal from a failed read, and a
 * FreeBSD read says end of file by itself) and TIOCCONS (it would hand the console of the host to the guest).
 */
#ifndef LINUX_TTYIOCTL_H
#define LINUX_TTYIOCTL_H

#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/ttycom.h>
#include <termios.h>

/* START_TTY_TERMIOS_XLATE */
#define LTTY_NCC   19
#define LTTY_CBAUD 0010017u /* the speed code; the input speed, when it differs, is the same 16 bits higher */
#define LTTY_CSIZE 0000060u

struct ltty_termios {
    uint32_t iflag, oflag, cflag, lflag;
    uint8_t line;
    uint8_t cc[LTTY_NCC];
};
_Static_assert(sizeof(struct ltty_termios) == 36, "Linux struct termios");
_Static_assert((LTTY_CSIZE << 4) == CSIZE, "the character size moves by four bits");

struct ltty_flag {
    uint32_t guest;
    tcflag_t host;
};

static const struct ltty_flag ltty_iflags[] = {
    { 0000001, IGNBRK }, { 0000002, BRKINT }, { 0000004, IGNPAR }, { 0000010, PARMRK },
    { 0000020, INPCK },  { 0000040, ISTRIP }, { 0000100, INLCR },  { 0000200, IGNCR },
    { 0000400, ICRNL },  { 0002000, IXON },   { 0004000, IXANY },  { 0010000, IXOFF },
    { 0020000, IMAXBEL }, { 0040000, IUTF8 },
};
static const struct ltty_flag ltty_oflags[] = {
    { 0000001, OPOST }, { 0000004, ONLCR }, { 0000010, OCRNL }, { 0000020, ONOCR },
    { 0000040, ONLRET }, { 0014000, TAB3 },
};
static const struct ltty_flag ltty_cflags[] = {
    { 0000100, CSTOPB }, { 0000200, CREAD }, { 0000400, PARENB }, { 0001000, PARODD },
    { 0002000, HUPCL },  { 0004000, CLOCAL }, { 020000000000u, CCTS_OFLOW | CRTS_IFLOW },
};
static const struct ltty_flag ltty_lflags[] = {
    { 0000001, ISIG },    { 0000002, ICANON },  { 0000010, ECHO },    { 0000020, ECHOE },
    { 0000040, ECHOK },   { 0000100, ECHONL },  { 0000200, NOFLSH },  { 0000400, TOSTOP },
    { 0001000, ECHOCTL }, { 0002000, ECHOPRT }, { 0004000, ECHOKE },  { 0010000, FLUSHO },
    { 0040000, PENDIN },  { 0100000, IEXTEN },  { 0200000, EXTPROC },
};
#define LTTY_COUNT(map) (sizeof(map) / sizeof((map)[0]))

/* host index of each Linux control character place, -1 where the host has none (VSWTC) */
static const signed char ltty_cc[] = {
    VINTR, VQUIT, VERASE, VKILL, VEOF, VTIME, VMIN, -1, VSTART,
    VSTOP, VSUSP, VEOL, VREPRINT, VDISCARD, VWERASE, VLNEXT, VEOL2,
};

/* the speed of each Linux code: B0..B38400 are 0..15, the faster ones 010001 and on */
static const speed_t ltty_speeds[] = {
    0, 50, 75, 110, 134, 150, 200, 300, 600, 1200, 1800, 2400, 4800, 9600, 19200, 38400,
    57600, 115200, 230400, 460800, 500000, 576000, 921600, 1000000, 1152000, 1500000,
    2000000, 2500000, 3000000, 3500000, 4000000,
};

static uint32_t
ltty_speed_code(speed_t speed)
{
    unsigned n = LTTY_COUNT(ltty_speeds) - 1;

    while (n > 0 && ltty_speeds[n] > speed)
        n--;
    return n < 16 ? n : 010000u | (n - 15);
}

static speed_t
ltty_speed(uint32_t code)
{
    unsigned n = (code & 017u) + ((code & 010000u) ? 15 : 0);

    return ltty_speeds[n];
}

static uint32_t
ltty_flags_to_guest(const struct ltty_flag *map, unsigned count, tcflag_t host)
{
    uint32_t guest = 0;
    unsigned i;

    for (i = 0; i < count; i++)
        if (host & map[i].host)
            guest |= map[i].guest;
    return guest;
}

/* the bits of the host word that Linux has no name for stay as they are */
static tcflag_t
ltty_flags_to_host(const struct ltty_flag *map, unsigned count, uint32_t guest, tcflag_t host)
{
    unsigned i;

    for (i = 0; i < count; i++)
        host &= ~map[i].host;
    for (i = 0; i < count; i++)
        if ((guest & map[i].guest) == map[i].guest)
            host |= map[i].host;
    return host;
}

static void
ltty_from_host(const struct termios *host, struct ltty_termios *guest)
{
    uint32_t in = ltty_speed_code(host->c_ispeed), out = ltty_speed_code(host->c_ospeed);
    unsigned i;

    guest->iflag = ltty_flags_to_guest(ltty_iflags, LTTY_COUNT(ltty_iflags), host->c_iflag);
    guest->oflag = ltty_flags_to_guest(ltty_oflags, LTTY_COUNT(ltty_oflags), host->c_oflag);
    guest->lflag = ltty_flags_to_guest(ltty_lflags, LTTY_COUNT(ltty_lflags), host->c_lflag);
    guest->cflag = ltty_flags_to_guest(ltty_cflags, LTTY_COUNT(ltty_cflags), host->c_cflag)
        | ((host->c_cflag & CSIZE) >> 4) | out | (in != out ? in << 16 : 0);
    guest->line = 0;
    for (i = 0; i < LTTY_NCC; i++) {
        int at = i < LTTY_COUNT(ltty_cc) ? ltty_cc[i] : -1;
        cc_t c = at < 0 ? 0 : host->c_cc[at];

        /* VMIN and VTIME are numbers, the others are characters with a value meaning none */
        if (at >= 0 && at != VMIN && at != VTIME && c == _POSIX_VDISABLE)
            c = 0;
        guest->cc[i] = c;
    }
}

static void
ltty_to_host(const struct ltty_termios *guest, struct termios *host)
{
    uint32_t in = (guest->cflag >> 16) & LTTY_CBAUD;
    unsigned i;

    host->c_iflag = ltty_flags_to_host(ltty_iflags, LTTY_COUNT(ltty_iflags), guest->iflag, host->c_iflag);
    host->c_oflag = ltty_flags_to_host(ltty_oflags, LTTY_COUNT(ltty_oflags), guest->oflag, host->c_oflag);
    host->c_lflag = ltty_flags_to_host(ltty_lflags, LTTY_COUNT(ltty_lflags), guest->lflag, host->c_lflag);
    host->c_cflag = ltty_flags_to_host(ltty_cflags, LTTY_COUNT(ltty_cflags), guest->cflag, host->c_cflag);
    host->c_cflag = (host->c_cflag & ~CSIZE) | ((guest->cflag & LTTY_CSIZE) << 4);
    host->c_ospeed = ltty_speed(guest->cflag & LTTY_CBAUD);
    host->c_ispeed = in != 0 ? ltty_speed(in) : host->c_ospeed;
    for (i = 0; i < LTTY_COUNT(ltty_cc); i++) {
        int at = ltty_cc[i];
        cc_t c = guest->cc[i];

        if (at < 0)
            continue;
        if (at != VMIN && at != VTIME && c == 0)
            c = _POSIX_VDISABLE;
        host->c_cc[at] = c;
    }
}
/* END_TTY_TERMIOS_XLATE */

/* START_TTY_IOCTL_XLATE
 * contract: 1 when cmd is a Linux terminal request and *result has its answer, 0 when it is another request.
 */
static int
ltty_ioctl(long fd, uint32_t cmd, long arg, long *result)
{
    struct termios t;
    unsigned long host;
    long r;
    int which;

    switch (cmd) {
    case 0x5401: /* TCGETS */
        r = freebsd_raw_syscall(SYS_ioctl, fd, (long)TIOCGETA, (long)&t, 0, 0, 0);
        if (r == 0)
            ltty_from_host(&t, (struct ltty_termios *)arg);
        break;
    case 0x5402: /* TCSETS */
    case 0x5403: /* TCSETSW */
    case 0x5404: /* TCSETSF */
        host = cmd == 0x5402 ? TIOCSETA : cmd == 0x5403 ? TIOCSETAW : TIOCSETAF;
        r = freebsd_raw_syscall(SYS_ioctl, fd, (long)TIOCGETA, (long)&t, 0, 0, 0);
        if (r == 0) {
            ltty_to_host((const struct ltty_termios *)arg, &t);
            r = freebsd_raw_syscall(SYS_ioctl, fd, (long)host, (long)&t, 0, 0, 0);
        }
        break;
    case 0x5409: /* TCSBRK: with an argument it waits for the output to be sent; without one it is a break */
        if (arg == 0)
            return 0;
        r = freebsd_raw_syscall(SYS_ioctl, fd, (long)TIOCDRAIN, 0, 0, 0, 0);
        break;
    case 0x540A: /* TCXONC: 0 stops the output, 1 starts it */
        if (arg != 0 && arg != 1) {
            r = -EINVAL;
            break;
        }
        r = freebsd_raw_syscall(SYS_ioctl, fd, (long)(arg == 0 ? TIOCSTOP : TIOCSTART), 0, 0, 0, 0);
        break;
    case 0x540B: /* TCFLSH: input, output, both; the host takes FREAD, FWRITE, both */
        if (arg < 0 || arg > 2) {
            r = -EINVAL;
            break;
        }
        which = (int)arg + 1;
        r = freebsd_raw_syscall(SYS_ioctl, fd, (long)TIOCFLUSH, (long)&which, 0, 0, 0);
        break;
    case 0x40045431: /* TIOCSPTLCK: a host pseudo-terminal is never locked, so only unlocking a master succeeds */
        if (*(const int *)arg != 0) {
            r = -EINVAL;
            break;
        }
        r = freebsd_raw_syscall(SYS_ioctl, fd, (long)TIOCPTMASTER, 0, 0, 0, 0);
        break;
    default:
        /* the requests whose argument is the same on both sides */
        switch (cmd) {
        case 0x540E: host = TIOCSCTTY; break;
        case 0x540F: host = TIOCGPGRP; break;
        case 0x5410: host = TIOCSPGRP; break;
        case 0x5413: host = TIOCGWINSZ; break;
        case 0x5414: host = TIOCSWINSZ; break;
        case 0x5423: host = TIOCSETD; break;
        case 0x5424: host = TIOCGETD; break;
        case 0x5427: host = TIOCSBRK; break;
        case 0x5428: host = TIOCCBRK; break;
        case 0x80045430: host = TIOCGPTN; break;
        default:
            return 0;
        }
        r = freebsd_raw_syscall(SYS_ioctl, fd, (long)host, arg, 0, 0, 0);
        break;
    }
    *result = r;
    return 1;
}
/* END_TTY_IOCTL_XLATE */
#endif
