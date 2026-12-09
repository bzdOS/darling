/*
 * epoll_ctl_flags_probe.c — probe for epoll_ctl flags/mod semantics.
 *
 * Guest-side (Linux ABI, runs under mldr trap) probe, built against the local
 * shim in tests/shim/sys/epoll.h (the guest __linux_* entry points):
 *   1) epoll_create1(0)
 *   2) pipe(); write 1 byte to pipe[1] (makes pipe[0] readable)
 *   3) epoll_ctl(ADD, pipe[0], EPOLLIN|EPOLLET|EPOLLRDHUP)   -- ET+RDHUP requested
 *   4) epoll_wait -> expect EPOLLIN (readable)
 *   5) drain 1 byte; epoll_wait(timeout=0) -> expect 0 (ET: no re-report without new data)
 *      [on broken trap EV_CLEAR not set => level-triggered kqueue re-reports => BUG]
 *   5b) ET/LT discriminator: write 2 bytes, epoll_wait (expect EPOLLIN),
 *      epoll_wait again with no read in between: level-triggered re-reports
 *      EPOLLIN, edge-triggered reports nothing (EV_CLEAR cleared it, and no
 *      new data arrived). No read may sit between the two waits: a read on
 *      the pipe re-activates the knote (pipe_read's pipeselwakeup) and both
 *      modes would report again. Step 5 alone cannot tell them apart:
 *      write 1 then read 1 leaves the buffer empty.
 *   6b) ADD pipe[1] EPOLLIN|EPOLLOUT, confirm EPOLLOUT is reported,
 *       then MOD pipe[1] EPOLLIN only, epoll_wait -> expect NO EPOLLOUT.
 *       [on broken trap WRITE filter stays registered => EPOLLOUT still reported => BUG]
 *   7) RDHUP: close pipe[1] (peer write half), epoll_wait on pipe[0] ->
 *      expect EPOLLRDHUP|EPOLLHUP|EPOLLIN (EOF).
 *
 * Build: sh build-freebsd/build-epoll-ctl-flags-probe.sh
 * Run under mldr: DARLING_TEST_BINARY=epoll-ctl-flags-probe-macho launch-dynamic
 *
 * Expected on CURRENT (broken) trap (measured 2026-12-09, live guest run):
 *   ADD pipe[0] EPOLLIN|EPOLLET|EPOLLRDHUP -> ok (but EPOLLET dropped)
 *   wait1 events=0x1 (EPOLLIN only)
 *   wait2-after-drain-ET-expect0 rc=0 events=0x0  -- the empty buffer hides LT:
 *       both modes report nothing, which is why 5b exists
 *   wait2c-no-read-ET-expect0 rc=1 events=0x1      -- BUG: level-triggered, EV_CLEAR missing
 *   ADD pipe[1] EPOLLIN|EPOLLOUT -> ok; wait3 has EPOLLOUT
 *   MOD pipe[1] EPOLLIN only -> ok (but WRITE filter not removed, upsert-only)
 *   wait4 events=0x4                           -- BUG: WRITE still registered
 *   close peer; wait5 events=0x2011 (IN|HUP|RDHUP) -- RDHUP guard: 0x2000 must stay
 *
 * Expected AFTER fix (measured 2026-12-09, live guest run):
 *   wait2-after-drain-ET-expect0 rc=0 events=0x0
 *   wait2c-no-read-ET-expect0 rc=0 events=0x0
 *   wait4-p1-after-MOD-no-OUT-expect0 rc=0 events=0x0
 *   wait5 keeps 0x2000 (EPOLLRDHUP) and wait3 stays 0x4 (EPOLLOUT)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <unistd.h>

static void pd(const char *tag, int rc, uint32_t ev) {
    printf("%s rc=%d events=0x%x errno=%d(%s)\n", tag, rc, ev, errno, strerror(errno));
}

int main(void) {
    int ep = epoll_create1(0);
    printf("epoll_create1 ep=%d errno=%d\n", ep, errno);
    if (ep < 0) return 2;

    int p[2];
    if (pipe(p) < 0) { perror("pipe"); return 2; }
    char b = 'x';
    if (write(p[1], &b, 1) != 1) { perror("write"); return 2; }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    /* Linux: EPOLLIN=0x001 EPOLLOUT=0x004 EPOLLRDHUP=0x2000 EPOLLET=0x80000000 */
    ev.events = EPOLLIN | EPOLLRDHUP | EPOLLET;
    ev.data.fd = p[0];
    int rc = epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &ev);
    pd("ADD-p0-IN|RDHUP|ET", rc, 0);

    struct epoll_event out;
    memset(&out, 0, sizeof(out));
    rc = epoll_wait(ep, &out, 1, 0);
    pd("wait1-after-write", rc, rc == 1 ? out.events : 0);

    char r;
    if (read(p[0], &r, 1) != 1) perror("read");
    memset(&out, 0, sizeof(out));
    rc = epoll_wait(ep, &out, 1, 0);
    pd("wait2-after-drain-ET-expect0", rc, rc == 1 ? out.events : 0);

    /* ET/LT discriminator: 2 bytes in, then two waits with NO read between
     * them. LT re-reports EPOLLIN; ET does not (EV_CLEAR consumed the edge,
     * and no new data arrived). A read here would re-activate the knote
     * (pipe_read's pipeselwakeup) and hide the difference. */
    char two[2] = { 'a', 'b' };
    if (write(p[1], two, 2) != 2) perror("write2");
    memset(&out, 0, sizeof(out));
    rc = epoll_wait(ep, &out, 1, 0);
    pd("wait2b-after-write2-expect-IN", rc, rc == 1 ? out.events : 0);
    memset(&out, 0, sizeof(out));
    rc = epoll_wait(ep, &out, 1, 0);
    pd("wait2c-no-read-ET-expect0", rc, rc == 1 ? out.events : 0);
    if (read(p[0], &r, 1) != 1) perror("read");
    if (read(p[0], &r, 1) != 1) perror("read"); /* drain */

    /* Consume whatever the reads above left queued, so the MOD subcase only
     * sees its own registration. */
    while (epoll_wait(ep, &out, 1, 0) == 1)
        ;

    /* MOD subcase: WRITE must be removable */
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLOUT;
    ev.data.fd = p[1];
    rc = epoll_ctl(ep, EPOLL_CTL_ADD, p[1], &ev);
    pd("ADD-p1-IN|OUT", rc, 0);
    memset(&out, 0, sizeof(out));
    rc = epoll_wait(ep, &out, 1, 0);
    pd("wait3-p1-expect-OUT", rc, rc == 1 ? out.events : 0);

    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN; /* drop OUT */
    ev.data.fd = p[1];
    rc = epoll_ctl(ep, EPOLL_CTL_MOD, p[1], &ev);
    pd("MOD-p1-IN-only", rc, 0);
    memset(&out, 0, sizeof(out));
    rc = epoll_wait(ep, &out, 1, 0);
    pd("wait4-p1-after-MOD-no-OUT-expect0", rc, rc == 1 ? out.events : 0);

    /* RDHUP: close write end, read end should see RDHUP */
    close(p[1]);
    /* re-arm p0 with RDHUP interest to observe */
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLRDHUP;
    ev.data.fd = p[0];
    rc = epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &ev);
    pd("MOD-p0-IN|RDHUP", rc, 0);
    memset(&out, 0, sizeof(out));
    rc = epoll_wait(ep, &out, 1, 200);
    pd("wait5-peer-closed-expect-RDHUP", rc, rc == 1 ? out.events : 0);

    close(p[0]);
    close(ep);
    return 0;
}
