/* stub-verbose-probe: STUB_VERBOSE is a switch like the others. A generated stub says that it was called when the
 * value means on and says nothing when it is off: empty, "0", "no", "off" or "false". An off value does not reach the
 * program at all; the name without "=" and a name that only begins the same way stay as they were.
 * Each case is a new image of this probe with its own environment, which calls one stub and prints what it sees. One
 * verdict line: PROBE-OK stub-verbose: N cases, or PROBE-FAIL stub-verbose: the names of the failed cases. */
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define IMAGE "/System/Library/Frameworks/MediaAccessibility.framework/Versions/A/MediaAccessibility"
#define SYMBOL "MAAudibleMediaPrefResetAll"
#define NOTICE "STUB: " SYMBOL " called\n"

static const struct sample {
    const char *name;
    const char *add[4];
    int speaks;
    const char *seen; /* the entries of the case the program still has, in order */
} samples[] = {
    {"zero-is-off", {"SV_BEFORE=1", "STUB_VERBOSE=0", "SV_AFTER=2"}, 0, "ENV [SV_BEFORE=1]\nENV [SV_AFTER=2]\n"},
    {"zero-last-is-off", {"SV_BEFORE=1", "STUB_VERBOSE=0"}, 0, "ENV [SV_BEFORE=1]\n"},
    {"empty-is-off", {"STUB_VERBOSE=", "SV_AFTER=2"}, 0, "ENV [SV_AFTER=2]\n"},
    {"no-is-off", {"STUB_VERBOSE=no"}, 0, ""},
    {"off-is-off", {"STUB_VERBOSE=off"}, 0, ""},
    {"false-is-off", {"STUB_VERBOSE=FALSE"}, 0, ""},
    {"one-is-on", {"STUB_VERBOSE=1"}, 1, "ENV [STUB_VERBOSE=1]\n"},
    {"name-alone-is-kept", {"STUB_VERBOSE", "SV_AFTER=2"}, 0, "ENV [STUB_VERBOSE]\nENV [SV_AFTER=2]\n"},
    {"longer-name-is-kept", {"STUB_VERBOSE2=0", "SV_AFTER=2"}, 0, "ENV [STUB_VERBOSE2=0]\nENV [SV_AFTER=2]\n"},
};

static int ours(const char *entry)
{
    return !strncmp(entry, "STUB_VERBOSE", 12) || !strncmp(entry, "SV_", 3);
}

static int child(void)
{
    void *image = dlopen(IMAGE, RTLD_NOW);
    void *(*stub)(void) = image ? (void *(*)(void))dlsym(image, SYMBOL) : NULL;
    char **e;
    if (!stub) {
        printf("no stub: %s\n", dlerror());
        return 3;
    }
    for (e = environ; *e; e++)
        if (ours(*e))
            printf("ENV [%s]\n", *e);
    stub();
    printf("END\n");
    return 0;
}

/* runs the image again with the inherited environment plus the entries of the case; returns the wait status */
static int run(char *self, const struct sample *s, char *out, size_t size)
{
    static char *env[1024];
    char *argv[] = {self, "child", NULL};
    size_t n = 0, got = 0;
    int fd[2], status = -1, i;
    ssize_t r;
    pid_t pid;
    char **e;

    for (e = environ; *e && n < sizeof env / sizeof env[0] - 5; e++)
        if (!ours(*e))
            env[n++] = *e;
    for (i = 0; i < 4 && s->add[i]; i++)
        env[n++] = (char *)s->add[i];
    env[n] = NULL;

    out[0] = 0;
    if (pipe(fd))
        return -1;
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        dup2(fd[1], 1);
        close(fd[0]);
        close(fd[1]);
        execve(self, argv, env);
        _exit(127);
    }
    close(fd[1]);
    while (got < size - 1 && (r = read(fd[0], out + got, size - 1 - got)) > 0)
        got += r;
    out[got] = 0;
    close(fd[0]);
    if (pid < 0 || waitpid(pid, &status, 0) != pid)
        return -1;
    return status;
}

int main(int argc, char **argv)
{
    static char self[1024], out[4096], want[512], failed[512];
    uint32_t size = sizeof self;
    unsigned i, count = sizeof samples / sizeof samples[0];

    if (argc > 1 && !strcmp(argv[1], "child"))
        return child();
    if (_NSGetExecutablePath(self, &size)) {
        printf("PROBE-FAIL stub-verbose: no-path\n");
        return 1;
    }
    for (i = 0; i < count; i++) {
        const struct sample *s = &samples[i];
        int status = run(self, s, out, sizeof out), ok;
        snprintf(want, sizeof want, "%s%sEND\n", s->seen, s->speaks ? NOTICE : "");
        /* a loud stub may bring the notices of others along: ask for its own line and the entry */
        ok = status == 0 && (s->speaks ? strstr(out, s->seen) && strstr(out, NOTICE) : !strcmp(out, want));
        printf("stub-verbose %s %s status=%d\n", ok ? "ok" : "BAD", s->name, status);
        if (!ok) {
            printf("stub-verbose wanted <<%s>> got <<%s>>\n", want, out);
            strncat(failed, " ", sizeof failed - strlen(failed) - 1);
            strncat(failed, s->name, sizeof failed - strlen(failed) - 1);
        }
    }
    if (failed[0]) {
        printf("PROBE-FAIL stub-verbose:%s\n", failed);
        return 1;
    }
    printf("PROBE-OK stub-verbose: %u cases\n", count);
    return 0;
}
