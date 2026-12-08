/*
 * epoll_ctl_flags_probe.c — probe for epoll_ctl flags/mod semantics (step 1, no fix).
 *
 * Guest-side (Linux ABI, runs under mldr trap) probe:
 *   1) epoll_create1(0)
 *   2) pipe(); write 1 byte to pipe[1] (makes pipe[0] readable)
 *   3) epoll_ctl(ADD, pipe[0], EPOLLIN|EPOLLET|EPOLLRDHUP)   -- ET+RDHUP requested
 *   4) epoll_wait -> expect EPOLLIN (readable)
 *   5) drain 1 byte; epoll_wait(timeout=0) -> expect 0 (ET: no re-report without new data)
 *      [on broken trap EV_CLEAR not set => level-triggered kqueue re-reports => BUG]
 *   6) epoll_ctl(MOD, pipe[0], EPOLLIN)  -- drop EPOLLOUT wasn't asked, but also drop RDHUP/ET
 *      then check: write-side pipe[1] is writable; register interest was only IN.
 *      With broken MOD (upsert only, no EV_DELETE of WRITE): if we had ADDed WRITE earlier
 *      it would linger. So do a second subcase:
 *   6b) epoll_ctl(ADD, pipe[1], EPOLLIN|EPOLLOUT) on write end, confirm EPOLLOUT reported,
 *       then epoll_ctl(MOD, pipe[1], EPOLLIN) only, epoll_wait -> expect NO EPOLLOUT.
 *       [on broken trap WRITE filter stays registered => EPOLLOUT still reported => BUG]
 *   7) RDHUP: close pipe[1] (peer write half), epoll_wait on pipe[0] ->
 *      expect EPOLLRDHUP|EPOLLHUP|EPOLLIN (EOF). On broken trap RDHUP bit not tracked
 *      and not surfaced => EPOLLRDHUP missing => BUG.
 *
 * Build (Linux, static): cc -static -O2 -Wall -o epoll_ctl_flags_probe epoll_ctl_flags_probe.c
 * Run under mldr: ./mldr ./epoll_ctl_flags_probe
 *
 * Expected on CURRENT (broken) trap (static analysis, run deferred):
 *   ADD pipe[0] EPOLLIN|EPOLLET|EPOLLRDHUP -> ok (but EPOLLET/RDHUP silently dropped)
 *   wait1 events=0x1 (EPOLLIN only)          -- RDHUP not requested in effect
 *   drain+wait2 events=0x1 (EPOLLIN again)    -- BUG: level-triggered, EV_CLEAR missing
 *   ADD pipe[1] EPOLLIN|EPOLLOUT -> ok; wait3 has EPOLLOUT
 *   MOD pipe[1] EPOLLIN only -> ok (but WRITE filter not removed, upsert-only)
 *   wait4 events includes EPOLLOUT             -- BUG: WRITE still registered
 *   close peer; wait5 events=0x11 (EPOLLIN|EPOLLHUP) -- BUG: EPOLLRDHUP(0x2000) missing
 *
 * Expected AFTER fix:
 *   wait2 events=0x0 (ET: no re-report)
 *   wait4 events has no EPOLLOUT
 *   wait5 events includes 0x2000 EPOLLRDHUP
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/syscall.h>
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
