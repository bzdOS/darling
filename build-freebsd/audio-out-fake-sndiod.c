/* Host-side fake sndiod server for the audio-out probe.
 *
 * It speaks just enough of the sndio wire protocol for one playsink stream, so the output sink of the guest can be
 * measured on a machine with no sound card and no root: host libsndio calls geteuid() inside darlingserver (0)
 * and connects to the UNIX socket /tmp/sndio-0/sock0, over which it performs AMSG_AUTH/HELLO/GETPAR/START/
 * DATA/STOP. This server binds that path itself, removes a stale socket only when no listener accepts on it,
 * refuses a live one, and removes only the socket and directory it created when it stops.
 *
 * Usage: audio-out-fake-sndiod <script> <log-path>
 * <script> is a comma-separated list of one entry per connection: "fail" or "<rate>:<chan>:<bits>:<action>",
 * where <action> is "keep", "drop<frames>" (close the stream after that many frames) or "hold" (write the
 * final SINK line like "keep" but do not close the descriptor: it stays open until the fake exits, and the
 * next connection is accepted at once). The last entry repeats.
 * <log-path> is a host path visible in the guest under /Volumes/SystemRoot; each connection appends one
 * "SINK <n> ..." line to <log-path> and its summary to <log-path>.<n>, tagged with " token=<AUDIO_OUT_SINK_TOKEN>"
 * when that variable is set, so the probe accepts only summaries of its own run. Once listening it prints
 * "HOST-READY <socket>" on stdout. */
#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define HOST_DIR "/tmp/sndio-0"
#define HOST_SOCK HOST_DIR "/sock0"

#define AMSG_ACK 0
#define AMSG_GETPAR 1
#define AMSG_SETPAR 2
#define AMSG_START 3
#define AMSG_STOP 4
#define AMSG_DATA 5
#define AMSG_FLOWCTL 6
#define AMSG_MOVE 7
#define AMSG_BYE 11

struct amsg {
    uint32_t cmd, pad;
    union {
        struct {
            uint8_t legacy_mode, xrun, bps, bits, msb, le, sig, pad1;
            uint16_t pchan, rchan;
            uint32_t rate, bufsz, round, appbufsz, reserved[1];
        } par;
        struct { uint32_t size; } data;
        struct { uint8_t drain; } stop;
        struct { int32_t delta; } ts;
        struct { uint16_t mode; uint8_t version, devnum; uint32_t id; char opt[12], who[12]; } hello;
        struct { uint8_t cookie[16]; } auth;
    } u;
};

struct mode {
    int fail;
    unsigned rate, chan, bits, drop;
    int hold;
};

static volatile sig_atomic_t host_stop;
static char host_path[128];
static int host_made_dir, host_bound;
static char host_log_path[256];
static char host_token[64];
static int host_held[16];
static int host_held_n;

static void host_cleanup(void)
{
    for (int i = 0; i < host_held_n; i++)
        close(host_held[i]);
    host_held_n = 0;
    if (host_bound && host_path[0])
        unlink(host_path);
    host_bound = 0;
    if (host_made_dir)
        rmdir(HOST_DIR);
    host_made_dir = 0;
}

/* 1: a listener accepts on this socket; 0: stale socket that nobody listens on; -1: not a socket or unknown */
static int host_socket_state(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISSOCK(st.st_mode))
        return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, path, sizeof(a.sun_path) - 1);
    int r = connect(fd, (struct sockaddr *)&a, sizeof(a));
    int err = errno;
    close(fd);
    if (r == 0)
        return 1;
    return err == ECONNREFUSED ? 0 : -1;
}

static void host_signal(int sig)
{
    (void)sig;
    host_stop = 1;
}

static int read_all(int fd, void *buf, size_t len)
{
    unsigned char *p = buf;
    while (len) {
        ssize_t n = read(fd, p, len);
        if (n <= 0)
            return 0;
        p += n;
        len -= (size_t)n;
    }
    return 1;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = buf;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n <= 0)
            return 0;
        p += n;
        len -= (size_t)n;
    }
    return 1;
}

static struct mode parse_mode(const char *text)
{
    struct mode m = { 0 };
    if (!strcmp(text, "fail")) {
        m.fail = 1;
        return m;
    }
    char action[32] = "keep";
    if (sscanf(text, "%u:%u:%u:%31s", &m.rate, &m.chan, &m.bits, action) != 4)
        return m;
    if (!strncmp(action, "drop", 4))
        m.drop = (unsigned)atoi(action + 4);
    if (!strncmp(action, "hold", 4))
        m.hold = 1;
    if (m.rate < 1 || m.chan < 1 || m.chan > 2 || (m.bits != 8 && m.bits != 16 && m.bits != 24 && m.bits != 32))
        m.fail = 1;
    return m;
}

static void sink_line(FILE *log, int n, const char *fmt, ...)
{
    char body[256], buf[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    size_t len = strlen(body);
    while (len > 0 && (body[len - 1] == '\n' || body[len - 1] == '\r'))
        body[--len] = '\0';
    if (host_token[0])
        snprintf(buf, sizeof(buf), "%s token=%s\n", body, host_token);
    else
        snprintf(buf, sizeof(buf), "%s\n", body);
    fputs(buf, log);
    fflush(log);
    if (host_log_path[0]) {
        char path[300];
        snprintf(path, sizeof(path), "%s.%d", host_log_path, n);
        FILE *one = fopen(path, "w");
        if (one) {
            fputs(buf, one);
            fclose(one);
        }
    }
}

static void serve_conn(int fd, struct mode m, int n, FILE *log)
{
    struct amsg in, out;
    unsigned frames = 0, zero_frames = 0, gaps = 0, run = 0;
    double phase = 0, sine = 0, cosine = 0;
    int started = 0;
    unsigned bps = (m.bits + 7) / 8;
    FILE *capture = tmpfile();

    if (!read_all(fd, &in, sizeof(in)) || ntohl(in.cmd) != 12) {
        fclose(capture);
        return;
    }
    if (!read_all(fd, &in, sizeof(in)) || ntohl(in.cmd) != 10) {
        fclose(capture);
        return;
    }
    if (m.fail) {
        sink_line(log, n, "SINK %d reject\n", n);
        fclose(capture);
        return;
    }
    memset(&out, 0, sizeof(out));
    out.cmd = htonl(AMSG_ACK);
    if (!write_all(fd, &out, sizeof(out))) {
        fclose(capture);
        return;
    }
    sink_line(log, n, "SINK %d hello rate=%u chan=%u bits=%u\n", n, m.rate, m.chan, m.bits);

    while (read_all(fd, &in, sizeof(in))) {
        uint32_t cmd = ntohl(in.cmd);
        if (cmd == AMSG_SETPAR)
            continue;
        if (cmd == AMSG_GETPAR) {
            memset(&out, 0, sizeof(out));
            out.cmd = htonl(AMSG_GETPAR);
            out.u.par.legacy_mode = 1;
            out.u.par.xrun = 1;
            out.u.par.bits = (uint8_t)m.bits;
            out.u.par.bps = (uint8_t)bps;
            out.u.par.sig = 1;
            out.u.par.le = 1;
            out.u.par.msb = 0;
            out.u.par.pchan = htons((uint16_t)m.chan);
            out.u.par.rchan = 0;
            out.u.par.rate = htonl(m.rate);
            out.u.par.appbufsz = htonl(m.rate / 5);
            out.u.par.bufsz = htonl(m.rate / 4);
            out.u.par.round = htonl(64);
            if (!write_all(fd, &out, sizeof(out)))
                break;
            continue;
        }
        if (cmd == AMSG_START) {
            started = 1;
            memset(&out, 0, sizeof(out));
            out.cmd = htonl(AMSG_FLOWCTL);
            out.u.ts.delta = htonl((int32_t)(m.rate));
            if (!write_all(fd, &out, sizeof(out)))
                break;
            continue;
        }
        if (cmd == AMSG_STOP) {
            started = 0;
            memset(&out, 0, sizeof(out));
            out.cmd = htonl(AMSG_STOP);
            if (!write_all(fd, &out, sizeof(out)))
                break;
            break;
        }
        if (cmd == AMSG_BYE)
            break;
        if (cmd != AMSG_DATA) {
            sink_line(log, n, "SINK %d unexpected-cmd %u\n", n, cmd);
            break;
        }
        uint32_t size = ntohl(in.u.data.size);
        if (!size || size > 1 << 20 || size % (bps * m.chan)) {
            sink_line(log, n, "SINK %d bad-data %u\n", n, size);
            break;
        }
        unsigned char *buf = malloc(size);
        if (!buf || !read_all(fd, buf, size)) {
            free(buf);
            break;
        }
        if (started) {
            unsigned got = size / (bps * m.chan);
            for (unsigned f = 0; f < got; f++) {
                const unsigned char *p = buf + (size_t)f * bps * m.chan;
                int zero = 1;
                for (unsigned c = 0; c < bps * m.chan; c++)
                    if (p[c])
                        zero = 0;
                if (zero && frames >= 100) {
                    zero_frames++;
                    if (++run > gaps)
                        gaps = run;
                } else
                    run = 0;
                double value = 0;
                if (bps == 1)
                    value = ((int)p[0] - 128) / 128.0;
                else if (bps == 2) {
                    int16_t s = (int16_t)(p[0] | (p[1] << 8));
                    value = s / 32768.0;
                } else if (bps == 3) {
                    int32_t s = (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16));
                    if (s & 0x800000)
                        s |= ~0xffffff;
                    value = s / 8388608.0;
                } else {
                    int32_t s = (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
                    value = s / 2147483648.0;
                }
                double s = sin(phase), c = cos(phase);
                sine += value * s;
                cosine += value * c;
                phase += 2.0 * 3.14159265358979323846 * 440.0 / m.rate;
                if (phase >= 2.0 * 3.14159265358979323846)
                    phase -= 2.0 * 3.14159265358979323846;
                frames++;
            }
            if (capture)
                fwrite(buf, 1, size, capture);
            memset(&out, 0, sizeof(out));
            out.cmd = htonl(AMSG_FLOWCTL);
            out.u.ts.delta = htonl((int32_t)got);
            write_all(fd, &out, sizeof(out));
            /* the play position moves by these frames: without MOVE the client's par.bufsz window
             * fills after par.bufsz frames and sio_write stops, freezing the stream at 250 ms */
            memset(&out, 0, sizeof(out));
            out.cmd = htonl(AMSG_MOVE);
            out.u.ts.delta = htonl((int32_t)got);
            write_all(fd, &out, sizeof(out));
        }
        free(buf);
        if (m.drop && frames >= m.drop) {
            sink_line(log, n, "SINK %d frames=%u zero_frames=%u gaps=%u sine440=%.4f drop=%u\n",
                      n, frames, zero_frames, gaps,
                      frames ? 2.0 * sqrt(sine * sine + cosine * cosine) / frames : 0.0, frames);
            break;
        }
    }
    if (capture)
        fclose(capture);
    if (!m.drop || frames < m.drop)
        sink_line(log, n, "SINK %d frames=%u zero_frames=%u gaps=%u sine440=%.4f\n",
                  n, frames, zero_frames, gaps,
                  frames ? 2.0 * sqrt(sine * sine + cosine * cosine) / frames : 0.0);
}

static void serve(int fd, struct mode m, int n, FILE *log)
{
    serve_conn(fd, m, n, log);
    if (m.hold && host_held_n < 16) {
        host_held[host_held_n++] = fd;
        return;
    }
    close(fd);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <script> <log-path>\n", argv[0]);
        return 2;
    }
    struct stat st;
    if (lstat(HOST_SOCK, &st) == 0) {
        int state = host_socket_state(HOST_SOCK);
        if (state != 0) {
            fprintf(stderr, "HOST-BUSY %s: %s\n", HOST_SOCK,
                    state > 0 ? "a listener accepts connections" : "occupied by a non-socket");
            return 1;
        }
        /* a socket nobody listens on is a leftover of a killed fake: remove it, then bind the path ourselves */
        if (unlink(HOST_SOCK) != 0) {
            perror(HOST_SOCK);
            return 1;
        }
    } else if (errno != ENOENT) {
        perror(HOST_SOCK);
        return 1;
    }
    if (mkdir(HOST_DIR, 0755) == 0)
        host_made_dir = 1;
    else if (errno != EEXIST) {
        perror(HOST_DIR);
        return 1;
    }
    snprintf(host_path, sizeof(host_path), "%s", HOST_SOCK);
    atexit(host_cleanup);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = host_signal;
    if (sigaction(SIGTERM, &sa, NULL) || sigaction(SIGINT, &sa, NULL) || sigaction(SIGHUP, &sa, NULL)) {
        perror("sigaction");
        return 1;
    }
    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0) {
        perror("socket");
        return 1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, host_path, sizeof(addr.sun_path) - 1);
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror(host_path);
        close(listener);
        return 1;
    }
    host_bound = 1; /* cleanup may remove only the socket this process bound */
    if (listen(listener, 8) != 0) {
        perror(host_path);
        close(listener);
        return 1;
    }
    FILE *log = fopen(argv[2], "w");
    if (!log) {
        perror(argv[2]);
        return 1;
    }
    snprintf(host_log_path, sizeof(host_log_path), "%s", argv[2]);
    const char *token = getenv("AUDIO_OUT_SINK_TOKEN");
    if (token && *token)
        snprintf(host_token, sizeof(host_token), "%s", token);
    struct mode *modes = NULL;
    int count = 0, cap = 0;
    char *copy = strdup(argv[1]);
    for (char *tok = strtok(copy, ","); tok; tok = strtok(NULL, ",")) {
        if (count == cap) {
            cap = cap ? cap * 2 : 8;
            modes = realloc(modes, (size_t)cap * sizeof(*modes));
        }
        modes[count++] = parse_mode(tok);
    }
    free(copy);
    printf("HOST-READY %s\n", HOST_SOCK);
    fflush(stdout);
    int n = 0;
    while (!host_stop) {
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR && !host_stop)
                continue;
            break;
        }
        if (host_stop) {
            close(fd);
            break;
        }
        struct mode m = modes[n < count ? n : count - 1];
        serve(fd, m, ++n, log);
    }
    fclose(log);
    free(modes);
    close(listener);
    host_cleanup();
    host_path[0] = 0;
    return 0;
}
