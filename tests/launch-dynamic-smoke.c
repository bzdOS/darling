/*
 * launch-dynamic-smoke.c — dynamic Mach-O smoke test.
 *
 * purpose:    Verify that mldr can load a dynamically-linked Mach-O through dyld.
 * input:      None (paths resolved from env or defaults).
 * output:     "hello-dynamic\n" printed to stdout if dyld load succeeds;
 *             mldr exits non-zero on failure.
 * sideEffects: Spawns darlingserver child; cleans up on exit.
 *
 * Build: cc -o /tmp/launch-dynamic tests/launch-dynamic-smoke.c
 * Run as root on FreeBSD 15.1.
 *
 * Environment (no defaults — the paths are machine-specific, so say where they
 * are rather than guessing):
 *   DARLING_BUILD_DIR  — build output dir, e.g. /var/darling-build
 *   DARLING_OVERLAY    — darling overlay dir
 *   DARLING_SRC_DIR    — repo root
 *
 * Note on 9p/p9fs + mmap: FreeBSD's virtio-9p driver may return BUS_OBJERR
 * when page-faulting into mmap'd files on the 9p mount.  To avoid this, dyld
 * is copied from the overlay (9p) to /tmp before exec'ing mldr.  Only dyld
 * itself needs copying because it is mmap'd with PROT_EXEC; libSystem and other
 * dylibs are loaded later by dyld using the overlay root path (DYLD_ROOT_PATH),
 * and dyld opens them with read() + mmap() using the file descriptor — which
 * may also fault.  The safest approach is to shadow the critical files.
 *
 * How it differs from launch-smoke.c:
 *   1. Sets __mldr_DYLD_ROOT_PATH to the darling overlay (not PREFIX), so dyld
 *      and libSystem.B.dylib are found at their Mach-O paths.
 *   2. Runs hello-dynamic-macho (LC_LOAD_DYLINKER + LC_LOAD_DYLIB) instead of
 *      the static binary.
 *   3. Uses /var/darling-build as default build dir (matches VM deploy path).
 */
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <dirent.h>
#include "../src/include/darling/env_switch.h"

/* Per-run darlingserver prefix: DARLING_PREFIX (must be /tmp/darling-run.*, made
 * by the run script, which also kills the server and removes the directory) or a
 * fresh mkdtemp directory. Never shared between runs, so cleanup can only ever
 * touch this run's own server. */
static char g_prefix[256];
static char g_sock_path[300];
#define PREFIX        g_prefix
#define SOCK_PATH     g_sock_path
#define LOCAL_OVERLAY "/tmp/darling-local-overlay"

/* For the harnesses that do not derive a staging list (run-smoke, the
 * real-macho tests, guest-probe.sh, chrome-wl-run.sh): every tree a system
 * image can load from. PrivateFrameworks belongs here because AppKit,
 * CoreGraphics and CoreVideo all load Onyx2D out of it, usr/bin because the
 * probes of process creation spawn a program from there, the font directories
 * because text is measured and drawn from their files. */
#define DEFAULT_STAGING_TREES \
    "usr/lib:usr/bin:System/Library/Frameworks:System/Library/PrivateFrameworks:" \
    "System/Library/Fonts:usr/local/share/fonts:usr/local/etc/fonts"

/* Stage one overlay-relative tree into the local cache.
 *
 * Regular files only, via find -type f (which lstat()s and never readlink()s).
 *
 * Do NOT use cp -a / cp -RL here: the overlay lives on the virtiofs mount,
 * whose host server returns a malformed FUSE_READLINK reply (embedded NUL).
 * Every symlink walked fails with EIO *and* leaks a fuse_msgbuf in the FreeBSD
 * FUSE client -- enough of them wires all of RAM and the guest dies in an
 * unrecoverable OOM spiral. */
/* md5 over a tree's per-file md5 list; empty string when the tree is unreadable.
 * The list is SORTED before hashing: find returns directory entries in the
 * filesystem's own order (UFS dirhash in the staged copy, the virtiofs order in
 * the overlay), so the same tree on both sides gave two different hashes and
 * the guard below restaged an intact copy on every run. Measured on this
 * overlay: unsorted usr/lib source=c140a97e staged=1f2d1c01, sorted both
 * 80a401f3. Sorting keeps the guard's meaning without the false mismatch.
 * One md5 process per batch (-exec ... +), not per file: a per-file exec over
 * the trees cost ~5 s per run, more than the check is worth. */
static void tree_md5(const char *dir, char *out, size_t outsz) {
    char cmd[2048];
    FILE *f;
    char line[512];
    out[0] = '\0';
    snprintf(cmd, sizeof(cmd),
             "cd '%s' && find . -type f ! -name '.stage-tree-done' -exec md5 {} + 2>/dev/null | sort | md5sum | cut -d' ' -f1",
             dir);
    f = popen(cmd, "r");
    if (f == NULL) return;
    if (fgets(line, sizeof(line), f) != NULL) {
        size_t n = strcspn(line, "\n");
        line[n] = '\0';
        snprintf(out, outsz, "%s", line);
    }
    pclose(f);
}

static void stage_symlinks(const char *od, const char *rel);

static void stage_tree(const char *od, const char *rel) {
    char src[1024], dst[1024], cmd[2048];
    struct stat st;
    int restaged = 0;

    snprintf(src, sizeof(src), "%s/%s", od, rel);
    snprintf(dst, sizeof(dst), "%s/%s", LOCAL_OVERLAY, rel);

    if (stat(src, &st) < 0) {
        printf("staging: %s is not in the overlay, skipped\n", rel);
        return;
    }

    /* -k is GONE, and a run is why.
     *
     * It was here on an argument, not a measurement. The links are created by
     * a separate pass that owns those names, the archive below is
     * `find . -type f` and so mentions no symlink by construction, and "keep
     * destination entries the archive does not mention" is what a pass like
     * that seems to need. The competing theory was that pax in copy mode
     * deletes destination entries the archive does not contain, so the file
     * pass erased every link the link pass had made.
     *
     * Neither had been tested, and the comment above used to say so. Now one
     * has: launch-dynamic rebuilt without -k, same overlay, same probe.
     *
     *   symlinks under System/Library/Frameworks: 106 found, 106 created, 0 failed
     *   symtest: AppKit     d_type=10        symtest: Resources  d_type=10
     *   rootscan: 6 entries returned by readdir
     *   rootscan: pathsForResourcesOfType:@"backend" -> 1 path(s)
     *
     * Every number is the one -k produced. The deletion theory was wrong, and
     * it was wrong for a reason no amount of reading would have produced: the
     * link pass had never created anything to delete. It failed on mkdir ENOENT
     * (see stage_symlinks), which is why the staged tree held no links either
     * way — the flag was a plausible explanation for an empty result that the
     * flag had no part in.
     *
     * A flag kept on a theory outlives the theory, and outliving it is the
     * dangerous part: it reads as load-bearing to the next reader. */
    /* The tree already staged (STAGE-ONCE): reuse it. Reuse is the default,
     * not a DARLING_KEEP_LOCAL mode: the local overlay is wiped only when a
     * full stage is asked for (DARLING_SMOKE_REFRESH=1) or nothing reusable
     * is there (sentinel missing, see main), and re-running pax here re-read
     * the whole tree over virtiofs on every probe and took the fork probe
     * past its 60 s WAIT. DARLING_KEEP_LOCAL is still accepted, no longer
     * needed. */
    {
        struct stat kst;
        char mark[1100];
        snprintf(mark, sizeof(mark), "%s/.stage-tree-done", dst);
        /* The link pass creates dst before this runs, so a directory alone
         * proves nothing; only the marker written after a finished copy does. */
        if (!darling_env_switch("DARLING_SMOKE_REFRESH") && stat(mark, &kst) == 0) {
            /* Reuse is keyed on the marker, not on content: a copy cut short by
             * an interrupted transfer left a short file behind and every later
             * run kept it (the truncated CFT framework past end of file). Verify
             * the staged tree against the source before trusting the marker. */
            char hsrc[1024], hdst[1024];
            tree_md5(src, hsrc, sizeof(hsrc));
            tree_md5(dst, hdst, sizeof(hdst));
            if (hsrc[0] != '\0' && strcmp(hsrc, hdst) == 0) {
                printf("kept locally: %s\n", dst);
                fprintf(stderr, "STAGE-GUARD kept (%s: marker + tree md5 match)\n", rel);
                return;
            }
            printf("GUARD staged-copy mismatch for %s (source=%s staged=%s) -> restage\n", rel, hsrc, hdst);
            {
                char rcmd[2048];
                snprintf(rcmd, sizeof(rcmd), "rm -rf '%s'", dst);
                (void)system(rcmd);
            }
            /* rm -rf above also erased the root symlinks the link pass created
             * moments earlier (stage_symlinks runs before stage_tree for every
             * tree), and the regular-file copy below does not restore them:
             * without AppKit.framework/Resources CFBundle resolves resourcePath
             * to the framework root, backend discovery finds zero backends and
             * +[NSDisplay currentDisplay] throws. Re-run the link pass for this
             * tree after the copy. */
            restaged = 1;
        }
    }
    snprintf(cmd, sizeof(cmd),
             "mkdir -p '%s' && cd '%s' && find . -type f | pax -rw '%s'",
             dst, src, dst);
    if (system(cmd) == 0) {
        snprintf(cmd, sizeof(cmd), "touch %s/.stage-tree-done", dst);
        (void)system(cmd);
        if (restaged)
            stage_symlinks(od, rel);
    }
    printf("cached locally: %s\n", dst);
}

/* Symlinks: the manifest transfer, and why it exists.
 *
 * stage_tree's `find . -type f` emits REGULAR FILES ONLY, so the staged copy
 * of a framework tree comes out with no symlinks in it at all. Measured on
 * this overlay: 54 under System/Library/Frameworks, 0 in the staged tree.
 *
 * That is not cosmetic. AppKit.framework/Resources is a symlink to
 * Versions/Current/Resources, and CFBundle builds its resource path as
 * <bundle>/Resources/Backends (CFBundle_Resources.c,
 * _CFBundleGetResourceDirForVersion). In the guest that path does not exist
 * at all -- opendir returns ENOENT, not EIO and not an empty listing -- while
 * the same directory reached through Versions/C lists fine. One root run's
 * worth of an exception that reads like a discovery bug and is a staging bug.
 *
 * THE HAZARD THIS AVOIDS, and why the manifest is the shape it is:
 * do NOT use cp -a / cp -RL, and do not let pax walk links. The comment above
 * stage_tree records why: the overlay's virtiofs returns a malformed
 * FUSE_READLINK reply (embedded NUL), every symlink walk fails with EIO *and*
 * leaks a fuse_msgbuf in the FreeBSD FUSE client, and enough of them wire all
 * of RAM and kill the guest in an unrecoverable OOM spiral. That was a real
 * run, and the `find -type f` form is the fix for it.
 *
 * So the links are NOT handed to a recursive copier. Each one is found with
 * lstat(), read with a single readlink() into a buffer we own, and recreated
 * with a single symlink() into the staged tree. That is one readlink per link,
 * with no traversal, no recursion into a link target, and no unbounded walk
 * for a buggy server to leak on. readlink() is the call that leaks; calling it
 * exactly 54 times is not the failure mode the OOM was.
 *
 * symlink() does not require its target to exist, so the links may be created
 * in any order: AppKit.framework/Resources -> Versions/Current/Resources and
 * Versions/Current -> C resolve at opendir time, not at creation time.
 *
 * The walk uses lstat and never stats a link, so it does not follow into a
 * symlinked directory and cannot loop. Directories are created on demand with
 * mkdir, and an existing destination link is replaced rather than skipped, so
 * the transfer is idempotent across runs.
 *
 * ROLLBACK: DARLING_STAGE_SYMLINKS=0 stages regular files only, which is
 * byte-for-byte the behaviour before this function existed. If a run ever
 * reproduces the EIO/OOM, that one variable is the whole revert. */
struct stage_symlinks_stats {
    unsigned long found;
    unsigned long created;
    unsigned long failed;
    unsigned long mkdirs;
    /* The three outcomes a walk can have, kept apart because they used to be
     * one: directories that would not open, directories that opened, and
     * entries read. "0 found" is only meaningful next to the first two. */
    unsigned long open_failed;
    unsigned long dirs_opened;
    unsigned long entries_seen;
    unsigned long dirs_seen;
    unsigned long mkdir_refused;
    unsigned long depth_capped;
    /* The first entry whose mkdir was refused, kept so the refusal can be
     * examined instead of only counted. A count tells you that sixty
     * descents were skipped; the name and the path tell you why. */
    char first_refused_name[256];
    char first_refused_path[2048];
};

/* When a mkdir is refused, say what the filesystem thinks of every component
 * of the path that was refused.
 *
 * The refusal itself is the datum, and it was a contradiction: this pass
 * builds its destination path component by component immediately before the
 * walk, reports no failure doing so, and then mkdir() of a CHILD of that path
 * answers ENOENT. mkdir answers ENOENT when a component of the path is not a
 * directory, so the question is which one, and opendir() — which had just
 * listed the parent — is a different view of the same world.
 *
 * This is not a guess at the cause. It is the list of facts that turns the
 * contradiction into something readable: for each component, whether it
 * exists, whether it is a directory, and whether it is a symlink. A component
 * that is a symlink is the interesting case, because mkdir() on a path that
 * traverses one depends on resolving it, and this walk never resolves
 * anything — it lstat()s. A component that does not exist at all is the other
 * interesting case, because it means the build-the-path step did not do what
 * it appears to have done.
 *
 * The name of the refused entry is dumped in hex as well as as text, because
 * a name that is not what it looks like — a trailing space, a stray NUL, a
 * non-ASCII byte that the terminal ate — produces exactly this symptom and
 * would be invisible in a %s.
 */
static void report_refused_path(const char *path, const char *name) {
    char work[2048];
    struct stat cs;
    unsigned i = 0;

    printf("staging:   refused path, component by component:\n");
    snprintf(work, sizeof(work), "%s", path);
    for (char *slash = work; ; ) {
        char *next = strchr(slash + 1, '/');
        int last = (next == NULL);
        if (next != NULL)
            *next = '\0';

        if (work[0] == '\0' || strcmp(work, "/") == 0) {
            i++;
            printf("staging:     [%u] / (root) — assumed to exist\n", i);
        } else if (lstat(work, &cs) < 0) {
            printf("staging:     [%u] %s — DOES NOT EXIST (%s)\n",
                   i, work, strerror(errno));
        } else {
            printf("staging:     [%u] %s — exists, %s%s%s\n", i, work,
                   S_ISDIR(cs.st_mode) ? "dir" :
                   S_ISLNK(cs.st_mode) ? "SYMLINK, not a dir" :
                   S_ISREG(cs.st_mode) ? "regular file, NOT a dir" : "other",
                   S_ISLNK(cs.st_mode) ? "" : "",
                   S_ISDIR(cs.st_mode) ? "" : "  <- mkdir would say ENOENT here");
        }

        if (last)
            break;
        *next = '/';
        slash = next;
        i++;
    }

    if (name != NULL && name[0] != '\0') {
        printf("staging:   entry name as text: \"%s\" (%zu bytes)\n",
               name, strlen(name));
        printf("staging:   entry name in hex:  ");
        for (const unsigned char *p = (const unsigned char *) name; *p; p++)
            printf("%02x ", *p);
        printf("\n");
        /* Anything outside printable ASCII is called out by name, because a
         * name that differs only in a byte the terminal swallows is the same
         * symptom as a name that differs in its spelling. */
        for (const unsigned char *p = (const unsigned char *) name; *p; p++) {
            if (*p < 0x20 || *p >= 0x7f) {
                printf("staging:   ^ non-printable byte %02x at offset %zu —"
                       " the name is not what it looks like\n", *p,
                       (size_t) (p - (const unsigned char *) name));
                break;
            }
        }
    }
}

static int stage_symlinks_walk(const char *src, const char *dst, unsigned depth,
                               struct stage_symlinks_stats *st) {
    DIR *d = opendir(src);
    struct dirent *de;

    if (d == NULL) {
        /* A directory that will not open here is not worth aborting for: the
         * regular-file pass has already copied what it could, and a link we
         * cannot reach is a link we would not have copied correctly either.
         *
         * It IS worth counting, though. This path used to be silent, and
         * silence made it indistinguishable from the two other things a walk
         * can legitimately report — a directory that opened and held no
         * links, and a directory whose entries were all read and classified
         * as non-links. A run in which one whole tree reported "0 found"
         * while the source plainly held a hundred symlinks looked exactly
         * like a tree with no symlinks in it, and sent the reading somewhere
         * else entirely. The count below is what tells the three apart. */
        st->open_failed++;
        printf("staging:   opendir(%s) failed: %s\n", src, strerror(errno));
        return 0;
    }

    st->dirs_opened++;

    while ((de = readdir(d)) != NULL) {
        char sp[2048], dp[2048], target[1024];
        struct stat lst;

        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;

        st->entries_seen++;

        snprintf(sp, sizeof(sp), "%s/%s", src, de->d_name);
        snprintf(dp, sizeof(dp), "%s/%s", dst, de->d_name);

        /* lstat, always: a stat here would follow a link and could walk into
         * whatever it points at, including a loop. */
        if (lstat(sp, &lst) < 0)
            continue;

        if (S_ISLNK(lst.st_mode)) {
            ssize_t n = readlink(sp, target, sizeof(target) - 1);
            st->found++;
            if (n < 0) {
                st->failed++;
                printf("staging: readlink(%s) failed: %s\n", de->d_name,
                       strerror(errno));
                continue;
            }
            target[n] = '\0';
            /* mkdir -p the parent, one level at a time, by hand: no shell, no
             * recursion into anything, and the path is ours. */
            {
                char *slash = dp;
                while ((slash = strchr(slash + 1, '/')) != NULL) {
                    *slash = '\0';
                    if (mkdir(dp, 0755) == 0)
                        st->mkdirs++;
                    *slash = '/';
                }
            }
            unlink(dp); /* an existing link is replaced, not skipped */
            if (symlink(target, dp) == 0)
                st->created++;
            else {
                st->failed++;
                printf("staging: symlink(%s) failed: %s\n", de->d_name,
                       strerror(errno));
            }
            continue;
        }

        if (S_ISDIR(lst.st_mode)) {
            /* Depth cap: the source trees are shallow (a framework is a
             * handful of levels), and a cap costs one comparison and makes
             * the walk impossible to hang on a cyclic bind mount. */
            if (depth >= 12) {
                st->depth_capped++;
                continue;
            }
            st->dirs_seen++;
            /* Was silent, and is the only remaining way a directory can be
             * read and then not descended into. A run reported "1 directory
             * opened, 60 entries read" for a tree that plainly holds 106
             * symlinks, and the two gates above were indistinguishable from
             * each other and from this one. */
            if (mkdir(dp, 0755) < 0 && errno != EEXIST) {
                int saved = errno;
                int first = (st->first_refused_name[0] == '\0');
                st->mkdir_refused++;
                if (first) {
                    snprintf(st->first_refused_name,
                             sizeof(st->first_refused_name), "%s", de->d_name);
                    snprintf(st->first_refused_path,
                             sizeof(st->first_refused_path), "%s", dp);
                }
                printf("staging:   mkdir(%s) failed: %s — not descending\n",
                       dp, strerror(saved));
                /* On the first one only: sixty copies of the same component
                 * table would bury the one that differs. `first` is captured
                 * BEFORE the name is stored — testing the field afterwards
                 * finds it non-empty and the report never runs, which is
                 * what the first version of this did. */
                if (first)
                    report_refused_path(dp, de->d_name);
                continue;
            }
            stage_symlinks_walk(sp, dp, depth + 1, st);
        }
    }

    closedir(d);
    return 0;
}

static void stage_symlinks(const char *od, const char *rel) {
    char src[1024], dst[1024];
    struct stat st;
    struct stage_symlinks_stats stats = {0};
    int enabled = darling_env_value_on_by_default(getenv("DARLING_STAGE_SYMLINKS"));

    if (!enabled) {
        printf("staging: symlinks OFF (DARLING_STAGE_SYMLINKS=0) -- regular"
               " files only, the behaviour before the manifest transfer\n");
        return;
    }

    snprintf(src, sizeof(src), "%s/%s", od, rel);
    snprintf(dst, sizeof(dst), "%s/%s", LOCAL_OVERLAY, rel);

    if (stat(src, &st) < 0)
        return; /* same "not in the overlay" case stage_tree already reports */

    /* mkdir -p, by hand, because this pass now runs FIRST.
     *
     * A single mkdir() on the tree root was enough while stage_tree ran
     * first: it does `mkdir -p` and had already built the path. With the
     * passes reordered this one is called before anything has created
     * LOCAL_OVERLAY/System/Library, so mkdir() on .../Frameworks fails
     * ENOENT, the pass returns, and NOT ONE symlink is created.
     *
     * That failure is quiet in the worst way: the pass prints one line and
     * the run carries on, so the staged tree comes out with no links and
     * everything downstream looks like a different bug. The guest then
     * reported the framework root with four entries and neither link in it,
     * which is what sent this looking at pax.
     *
     * Walking the path ourselves is safe here: the string is ours, built
     * from LOCAL_OVERLAY and the tree name, and it is bounded by the same
     * 2048-byte buffer everything else here uses. */
    {
        char path[2048];
        snprintf(path, sizeof(path), "%s", dst);
        for (char *slash = path; (slash = strchr(slash + 1, '/')) != NULL; ) {
            *slash = '\0';
            if (mkdir(path, 0755) < 0 && errno != EEXIST) {
                printf("staging: %s: mkdir failed: %s\n", path, strerror(errno));
                return;
            }
            *slash = '/';
        }
        /* And the LAST component, which the loop above never reaches: it only
         * truncates at slashes, and the final element of the path has none
         * after it. For .../System/Library/Frameworks that means Library was
         * created and Frameworks was not, so every mkdir of a child then
         * failed ENOENT — the pass reported no failure of its own, the tree
         * looked empty of links, and the reading went to pax and then to the
         * guest. The component table printed on the first refusal is what
         * named it: the parent of the refused child was "DOES NOT EXIST". */
        if (mkdir(path, 0755) < 0 && errno != EEXIST) {
            printf("staging: %s: mkdir failed: %s\n", path, strerror(errno));
            return;
        }
    }

    stage_symlinks_walk(src, dst, 0, &stats);
    printf("staging: symlinks under %s: %lu found, %lu created, %lu failed\n",
           rel, stats.found, stats.created, stats.failed);
    /* The three outcomes, so "0 found" is readable. A tree that opened and
     * read thousands of entries and found no links is a fact about the tree; a
     * tree whose directories would not open is a fact about this pass; the
     * two were the same line of output before. */
    printf("staging:   %s: %lu director%s opened, %lu entr%s read, "
           "%lu open failure%s\n",
           rel, stats.dirs_opened, stats.dirs_opened == 1 ? "y" : "ies",
           stats.entries_seen, stats.entries_seen == 1 ? "y" : "ies",
           stats.open_failed, stats.open_failed == 1 ? "" : "s");
    printf("staging:   %s: %lu director%s seen, %lu mkdir refusal%s, "
           "%lu depth-capped\n",
           rel, stats.dirs_seen, stats.dirs_seen == 1 ? "y" : "ies",
           stats.mkdir_refused, stats.mkdir_refused == 1 ? "" : "s",
           stats.depth_capped);
    if (stats.open_failed > 0 && stats.found == 0)
        printf("staging:   ^ nothing was found because nothing could be opened;"
               " this is a failure of this pass, not an absence of symlinks\n");
}

static const char *build_dir(void) {
    const char *v = getenv("DARLING_BUILD_DIR");
    return v ? v : "/var/darling-build";
}

/* No fallback: a wrong default would send the run at some other machine's
   tree. Missing environment is reported by name at startup. */
static const char *overlay_dir(void) {
    return getenv("DARLING_OVERLAY");
}

static const char *src_dir(void) {
    return getenv("DARLING_SRC_DIR");
}

/* Guest process group, for forwarding termination signals (timeout, ^C). */
static volatile pid_t g_guest_pid = 0;

/* START_SERVER_END_ORDERED */
/*
 * Somebody ordered the end of the run or of its server: a TERM, INT or HUP to this launcher, or SIGURG from whoever
 * is about to stop the server (probe_server_end). Without an order, a server that ends before this launcher asked
 * it to has ended on its own.
 */
static volatile sig_atomic_t g_server_end_ordered = 0;

static void note_server_end_ordered(int sig) {
    (void)sig;
    g_server_end_ordered = 1;
}

static void forward_signal(int sig) {
    note_server_end_ordered(sig);
    if (g_guest_pid > 0)
        kill(-g_guest_pid, sig);
}
/* END_SERVER_END_ORDERED */

/* START_REPORT_DSERVER_END */
/*
 * purpose:  Say how the server ended. An end that nobody asked for is a crash and gets a line of its own: every
 *           verdict of such a run is a verdict about a broken server, whatever the guest printed.
 * input:    st — status from waitpid(); known — 0 when somebody else reaped the server and st says nothing;
 *           asked — what this launcher has done to end it: DSERVER_ASKED_EXIT (closed the lifetime pipe),
 *           DSERVER_ASKED_SIGNAL (sent TERM or KILL)
 */
enum { DSERVER_ASKED_EXIT = 1, DSERVER_ASKED_SIGNAL = 2 };

static void report_dserver_end(pid_t dserver_pid, int st, int known, int asked) {
    if (g_server_end_ordered)
        asked |= DSERVER_ASKED_EXIT | DSERVER_ASKED_SIGNAL;
    if (!known) {
        fprintf(stderr, "[launch] DSERVER-EXIT pid=%d status unknown\n", (int)dserver_pid);
    } else if (WIFSIGNALED(st)) {
        /* INT and HUP reach the server with the order when a whole run is stopped by them */
        int stop = WTERMSIG(st) == SIGTERM || WTERMSIG(st) == SIGKILL ||
                   (g_server_end_ordered && (WTERMSIG(st) == SIGINT || WTERMSIG(st) == SIGHUP));
        if (stop && (asked & DSERVER_ASKED_SIGNAL))
            fprintf(stderr, "[launch] DSERVER-EXIT pid=%d signal=%d\n", (int)dserver_pid, WTERMSIG(st));
        else
            fprintf(stderr, "[launch] DSERVER-CRASH pid=%d signal=%d%s%s\n", (int)dserver_pid, WTERMSIG(st),
                    WCOREDUMP(st) ? " core" : "", stop ? " unasked" : "");
    } else if (WEXITSTATUS(st) == 0 && asked) {
        fprintf(stderr, "[launch] DSERVER-EXIT pid=%d graceful\n", (int)dserver_pid);
    } else {
        /* the server leaves with 0 only when the lifetime pipe closes */
        fprintf(stderr, "[launch] DSERVER-CRASH pid=%d status=%d%s\n", (int)dserver_pid, WEXITSTATUS(st),
                WEXITSTATUS(st) == 0 ? " unasked" : "");
    }
}
/* END_REPORT_DSERVER_END */

/* START_GUEST_WAIT */
/*
 * purpose:  Wait for the guest, and name the end of the server when it happens. A guest on a dead server may never
 *           return, and whoever then stops this launcher would get no word of the crash.
 * input:    guest — the guest child; dserver_pid — the server child, set to -1 once it has been reaped here
 * output:   the wait status of the guest
 */
static int wait_for_guest(pid_t guest, pid_t *dserver_pid) {
    for (;;) {
        int st = 0;
        pid_t r = waitpid(-1, &st, 0);
        if (r == guest)
            return st;
        if (r > 0 && r == *dserver_pid) {
            report_dserver_end(r, st, 1, 0);
            *dserver_pid = -1;
        } else if (r < 0 && errno != EINTR) {
            return 0;
        }
    }
}
/* END_GUEST_WAIT */

/*
 * purpose:  Stop this launcher's own darlingserver after the guest is gone.
 * input:    dserver_pid — the server child forked by this launcher;
 *           lifetime_fd — write end of the lifetime pipe (server exits on EOF)
 * output:   none
 * sideEffects: closes lifetime_fd, reaps the server; SIGTERM, then SIGKILL, to
 *           dserver_pid only if it has not exited within 10 s / 5 s.
 */
static void stop_dserver(pid_t dserver_pid, int lifetime_fd) {
    close(lifetime_fd);
    int st, i;
    for (i = 0; i < 100; i++) {
        pid_t r = waitpid(dserver_pid, &st, WNOHANG);
        if (r == dserver_pid || (r < 0 && errno == ECHILD)) {
            report_dserver_end(dserver_pid, st, r == dserver_pid, DSERVER_ASKED_EXIT);
            return;
        }
        usleep(100000);
    }
    fprintf(stderr, "[launch] DSERVER-EXIT pid=%d no exit on pipe close, SIGTERM\n", (int)dserver_pid);
    kill(dserver_pid, SIGTERM);
    for (i = 0; i < 50; i++) {
        pid_t r = waitpid(dserver_pid, &st, WNOHANG);
        if (r != 0) {
            report_dserver_end(dserver_pid, st, r == dserver_pid, DSERVER_ASKED_EXIT | DSERVER_ASKED_SIGNAL);
            return;
        }
        usleep(100000);
    }
    fprintf(stderr, "[launch] DSERVER-EXIT pid=%d SIGKILL\n", (int)dserver_pid);
    kill(dserver_pid, SIGKILL);
    pid_t r;
    while ((r = waitpid(dserver_pid, &st, 0)) < 0 && errno == EINTR)
        ;
    /* it may have crashed before the signal reached it */
    report_dserver_end(dserver_pid, st, r == dserver_pid, DSERVER_ASKED_EXIT | DSERVER_ASKED_SIGNAL);
}

static void cleanup_prefix(void) {
    /* Kill only the darlingserver bound to this run's unique prefix (its argv is
     * "darlingserver <prefix> <uid> <gid> <pipe> <fix_perms>"), wait until it is
     * gone, and only then remove the prefix. A live server's prefix is never removed. */
    char cmd[600];
    if (strncmp(g_prefix, "/tmp/darling-run.", 17) != 0) return;
    snprintf(cmd, sizeof(cmd), "pkill -9 -f '^darlingserver %s ' 2>/dev/null", g_prefix);
    (void)system(cmd);
    snprintf(cmd, sizeof(cmd), "pgrep -f '^darlingserver %s ' >/dev/null 2>&1", g_prefix);
    int i;
    for (i = 0; i < 50; i++) {
        if (system(cmd) != 0) break;
        usleep(100000);
    }
    if (i == 50) { fprintf(stderr, "darlingserver for %s still alive, prefix kept\n", g_prefix); return; }
    {
        /* DARLING_BUILT_TREE=1 also stages launchd at
         * <DARLING_VCHROOT><prefix>/sbin/launchd (the path vchroot's expanded
         * pre-check resolves); remove it with the prefix. */
        const char *ub = getenv("DARLING_BUILT_TREE");
        const char *uv = getenv("DARLING_VCHROOT");
        if (ub && ub[0] == '1' && ub[1] == '\0' && uv && uv[0]) {
            char vcmd[1400];
            snprintf(vcmd, sizeof(vcmd), "rm -rf '%s%s'", uv, g_prefix);
            (void)system(vcmd);
        }
    }
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_prefix);
    (void)system(cmd);
}

/* START_GUEST_ROOT_LAYOUT
 * Contract: the guest root has the top directories every macOS has, at the macOS places: the real ones are under
 * /private, and /tmp, /var and /etc are links into it. So a path and its /private form name one file, and realpath()
 * answers what a program written for macOS expects. None of the staged trees holds these, and a full stage builds the
 * root from nothing: without them mkdtemp() under /tmp or /private/tmp fails with ENOENT. */
static const char *const private_links[] = { "tmp", "var", "etc" };

static int guest_root_laid_out(void) {
    struct stat st;
    for (size_t i = 0; i < sizeof(private_links) / sizeof(private_links[0]); i++) {
        char path[256];
        snprintf(path, sizeof(path), "%s/%s", LOCAL_OVERLAY, private_links[i]);
        if (lstat(path, &st) < 0 || !S_ISLNK(st.st_mode)) return 0;
    }
    return 1;
}

static int lay_out_guest_root(void) {
    static const struct { const char *path; mode_t mode; } dirs[] = {
        { LOCAL_OVERLAY, 0755 },
        { LOCAL_OVERLAY "/private", 0755 },
        { LOCAL_OVERLAY "/private/etc", 0755 },
        { LOCAL_OVERLAY "/private/tmp", 01777 },
        { LOCAL_OVERLAY "/private/var", 0755 },
        { LOCAL_OVERLAY "/private/var/tmp", 01777 },
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        /* chmod: the umask takes the write bits of a shared directory away */
        if ((mkdir(dirs[i].path, dirs[i].mode) < 0 && errno != EEXIST) || chmod(dirs[i].path, dirs[i].mode) < 0) {
            fprintf(stderr, "guest root: %s: %s\n", dirs[i].path, strerror(errno));
            return -1;
        }
    }
    for (size_t i = 0; i < sizeof(private_links) / sizeof(private_links[0]); i++) {
        char target[64], link[256];
        snprintf(target, sizeof(target), "private/%s", private_links[i]);
        snprintf(link, sizeof(link), "%s/%s", LOCAL_OVERLAY, private_links[i]);
        if (symlink(target, link) < 0 && errno != EEXIST) {
            fprintf(stderr, "guest root: %s: %s\n", link, strerror(errno));
            return -1;
        }
    }
    return 0;
}
/* END_GUEST_ROOT_LAYOUT */

/* START_STAGE_KEEP_POLICY
 * Contract: why the local staging cache has to be staged from nothing, or NULL when it is reused: a full stage is
 * asked for (DARLING_SMOKE_REFRESH=1), the sentinel stage_tree cannot run without is missing, or the root was made
 * before it had the macOS layout. Every rm -rf of LOCAL_OVERLAY goes through this, so the start of a run and its
 * cleanup cannot disagree. */
static const char *full_stage_reason(void) {
    struct stat st;
    if (darling_env_switch("DARLING_SMOKE_REFRESH")) return "DARLING_SMOKE_REFRESH=1";
    if (stat(LOCAL_OVERLAY "/usr/lib/libSystem.B.dylib", &st) < 0)
        return "sentinel missing: " LOCAL_OVERLAY "/usr/lib/libSystem.B.dylib";
    if (!guest_root_laid_out()) return "guest root without the /private layout";
    return NULL;
}
/* END_STAGE_KEEP_POLICY */

static void cleanup(void) {
    cleanup_prefix();
    /* The staged local overlay is kept between runs: staging the trees takes
     * minutes and a run does not modify the staged files (the launcher binary
     * is copied again each start). Wiped only by the same rule the start of a
     * run uses (full_stage_reason). */
    if (full_stage_reason() != NULL)
        system("rm -rf " LOCAL_OVERLAY);
}

/*
 * purpose:  Copy a single file from src to dst (mkdir -p for dst parent).
 * input:    src — source path, dst — destination path
 * output:   0 on success, -1 on error (message to stderr)
 * sideEffects: creates dst and all parent directories
 */
static int copy_file(const char *src, const char *dst) {
    /* mkdir -p for the parent directory of dst */
    char parent[512];
    snprintf(parent, sizeof(parent), "%s", dst);
    char *slash = strrchr(parent, '/');
    if (slash) {
        *slash = '\0';
        /* create directory tree (simplified: only one level deep for our use) */
        char cmd[1024];
        snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", parent);
        if (system(cmd) != 0) {
            fprintf(stderr, "mkdir -p %s failed\n", parent);
            return -1;
        }
    }

    int fdin  = open(src, O_RDONLY);
    if (fdin < 0) { perror(src); return -1; }

    /* get size for progress */
    struct stat st;
    if (fstat(fdin, &st) < 0) { perror("fstat"); close(fdin); return -1; }

    int fdout = open(dst, O_WRONLY|O_CREAT|O_TRUNC, 0755);
    if (fdout < 0) { perror(dst); close(fdin); return -1; }

    char buf[65536];
    ssize_t nr;
    while ((nr = read(fdin, buf, sizeof(buf))) > 0) {
        const char *p = buf;
        while (nr > 0) {
            ssize_t nw = write(fdout, p, (size_t)nr);
            if (nw < 0) { perror(dst); close(fdin); close(fdout); return -1; }
            p  += nw;
            nr -= nw;
        }
    }
    close(fdin);
    close(fdout);
    return nr < 0 ? (perror("read"), -1) : 0;
}

int main(void) {
    const char *bd = build_dir();
    const char *od = overlay_dir();
    const char *sd = src_dir();
    if (bd == NULL || od == NULL || sd == NULL) {
        fprintf(stderr, "Set DARLING_BUILD_DIR, DARLING_OVERLAY and DARLING_SRC_DIR\n");
        return 1;
    }

    if (getuid() != 0) {
        fprintf(stderr, "Must run as root\n");
        return 1;
    }

    const char *pe = getenv("DARLING_PREFIX");
    if (pe && strncmp(pe, "/tmp/darling-run.", 17) == 0 && strlen(pe) < sizeof(g_prefix))
        snprintf(g_prefix, sizeof(g_prefix), "%s", pe);
    else {
        snprintf(g_prefix, sizeof(g_prefix), "/tmp/darling-run.XXXXXX");
        if (!mkdtemp(g_prefix)) { perror("mkdtemp"); return 1; }
        chmod(g_prefix, 0755);
    }
    snprintf(g_sock_path, sizeof(g_sock_path), "%s/.darlingserver.sock", g_prefix);
    printf("prefix        : %s\n", g_prefix);

    char dserver[512], mldr[512], binary[512];

    /* DARLING_TEST_BINARY selects which generated test binary to run —
     * e.g. hello-bind-macho, which exercises real symbol binding against
     * libSystem rather than hello-dynamic-macho's raw syscalls. */
    const char *test_bin = getenv("DARLING_TEST_BINARY");
    if (!test_bin || !test_bin[0])
        test_bin = "hello-dynamic-macho";

    snprintf(dserver, sizeof(dserver), "%s/dserver/darlingserver",  bd);
    snprintf(mldr,    sizeof(mldr),    "%s/dserver/mldr-real/mldr", bd);
    snprintf(binary,  sizeof(binary),  "%s/tests/%s", sd, test_bin);

    /* Sanity-check that all three files exist */
    struct stat st;
    int missing = 0;
    if (stat(dserver, &st) < 0) { fprintf(stderr, "Missing: %s\n", dserver); missing = 1; }
    if (stat(mldr,    &st) < 0) { fprintf(stderr, "Missing: %s\n", mldr);    missing = 1; }
    if (stat(binary,  &st) < 0) { fprintf(stderr, "Missing: %s\n", binary);  missing = 1; }
    if (stat(od,      &st) < 0) { fprintf(stderr, "Missing overlay: %s\n", od); missing = 1; }
    if (missing) return 1;

    printf("darlingserver : %s\n", dserver);
    printf("mldr          : %s\n", mldr);
    printf("binary        : %s\n", binary);
    printf("overlay       : %s\n", od);

    time_t launch_t0 = time(NULL);
    fprintf(stderr, "[launch] STAGING begin t=0 epoch=%ld\n", (long)launch_t0);
    mkdir(PREFIX, 0755);

    /*
     * Copy dyld and libSystem.B.dylib from the overlay (9p/p9fs mount) to a
     * local tmpfs path.  FreeBSD's virtio-9p driver may return BUS_OBJERR on
     * page-fault reads from mmap'd 9p-backed files; local copies are safe.
     * We mirror the exact Mach-O paths so __mldr_DYLD_ROOT_PATH still works.
     */
    {
        /* Reuse an existing local copy. Re-reading the ~80MB tree over
         * virtiofs on every run retains ~50MB of fuse_msgbuf in the guest
         * kernel each time (see the FUSE_READLINK note below — the same client
         * holds on to buffers on plain reads too, just far more slowly).
         * Set DARLING_SMOKE_REFRESH=1 to force a fresh copy. */
        /* The mode is announced on a STAGE-GUARD line with its reason, so a log
         * says why it staged or reused without reading this file. A kept root
         * is still compared tree by tree (stage_tree: marker + md5). */
        const char *why_full = full_stage_reason();
        if (why_full != NULL) {
            fprintf(stderr, "STAGE-GUARD full (%s)\n", why_full);
            system("rm -rf " LOCAL_OVERLAY);
        } else {
            fprintf(stderr, "STAGE-GUARD keep-local auto (sentinel present, no refresh; per-tree marker+md5 decides kept/restage)\n");
        }
        if (lay_out_guest_root() != 0) return 1;

        /* Which trees to stage is no longer a hand-written list. It comes from
         * the transitive dylib closure of the test binary, computed host-side
         * by check-guest-dylib-compat.py --closure --emit-staging-trees and
         * handed over in DARLING_STAGING_TREES (colon-separated, paths relative
         * to the overlay).
         *
         * This list used to be hardcoded to usr/lib, System/Library/Frameworks
         * and private/etc, and that cost a root run: AppKit pulls in Onyx2D out
         * of System/Library/PrivateFrameworks, which was on none of them, and
         * the guest died on a bare "image not found". Nothing about that
         * failure looked like a staging bug, which is why a list curated by
         * hand from two examples is the wrong shape for this.
         *
         * The default is only for the harnesses that do not run that preflight
         * (run-smoke, the real-macho tests); the probe passes its own derived
         * list. It is announced, never silent: a staging list nobody derived is
         * the exact condition that produced the Onyx2D run, and whoever reads
         * the log should be able to see which mode produced it without reading
         * this file. */
fprintf(stderr, "[launch] STAGE-STEP pre-trees t=%lds\n", (long)(time(NULL) - launch_t0));
                const char *trees = getenv("DARLING_STAGING_TREES");
        if (trees == NULL || trees[0] == '\0') {
            printf("staging trees: NOT derived -- using the built-in default; "
                   "run the probe's preflight to derive them from the closure\n");
            trees = DEFAULT_STAGING_TREES;
        } else {
            printf("staging trees: derived from the closure -- %s\n", trees);
        }

        /* Copy the trees the closure lands in. Copying a whole tree rather than
         * only the closure's own files is deliberate: the tree is a superset of
         * the closure, so this cannot regress a run that works today, and it is
         * the granularity that has always been staged here.
         *
         * A tree the overlay does not have is skipped, not an error: a test
         * binary with a small closure has no PrivateFrameworks, and the probe
         * preflight is the thing that must notice a MISSING tree, not this. */
        /* TWO PASSES, LINKS FIRST, and the order is the point rather than an
         * implementation detail.
         *
         * The guest's directory enumeration hands back a PREFIX of a listing
         * and drops the tail (WORKAROUND-344.md §9, measured six ways), so
         * where an entry sits in the listing decides whether the guest ever
         * sees it at all. A staged entry's position is its creation order, and
         * inode numbers are handed out in creation order too — so a link
         * created after every regular file lands at the END of the listing,
         * outside the window.
         *
         * That is what happened, and it was filed as a different bug. The
         * framework root came back from the guest as `. .. Versions pad-01 …`
         * with AppKit and Resources absent, both of them symlinks that were
         * present on disk and resolved. Not missing — last. A long argument
         * concluded the emulation was dropping symlink entries and that two
         * causes were indistinguishable; the staging order explains it with no
         * second hypothesis at all, and this is the change that follows.
         *
         * So: every link in every tree, then every regular file. The two
         * passes write disjoint sets of names, so the order cannot lose
         * anything, and the link pass copies no data so it is the cheap one to
         * do first.
         *
         * The link pass stays a separate, separately-disableable step and
         * never moves inside stage_tree, so reverting to regular-files-only
         * remains one variable. See the comment above stage_symlinks. */
        {
            const char *t = trees;
            while (*t) {
                const char *sep = strchr(t, ':');
                size_t len = sep ? (size_t)(sep - t) : strlen(t);
                if (len > 0) {
                    char tree[512];
                    if (len >= sizeof(tree)) len = sizeof(tree) - 1;
                    memcpy(tree, t, len);
                    tree[len] = '\0';
                    stage_symlinks(od, tree);
                }
                if (sep == NULL) break;
                t = sep + 1;
            }

            t = trees;
            while (*t) {
                const char *sep = strchr(t, ':');
                size_t len = sep ? (size_t)(sep - t) : strlen(t);
                if (len > 0) {
                    char tree[512];
                    if (len >= sizeof(tree)) len = sizeof(tree) - 1;
                    memcpy(tree, t, len);
                    tree[len] = '\0';
                    stage_tree(od, tree);
                }
                if (sep == NULL) break;
                t = sep + 1;
            }
        }

        /* A cached copy makes every copy above a no-op, so their exit status
         * is not evidence. Verify the two files we cannot run without. */
        struct stat lst;
        if (stat(LOCAL_OVERLAY "/usr/lib/dyld", &lst) < 0) {
            fprintf(stderr, "Failed to copy dyld to local overlay\n");
            return 1;
        }
        if (stat(LOCAL_OVERLAY "/usr/lib/libSystem.B.dylib", &lst) < 0) {
            fprintf(stderr, "Failed to copy libSystem.B.dylib to local overlay\n");
            return 1;
        }

        /* etc (master.passwd/pwd.db/group) -- real Foundation code calls
         * getpwuid()/getpwnam() (e.g. for NSHomeDirectory()-for-root and
         * similar lookups) which resolve through the vchroot'd overlay, not
         * the guest's own /etc. Without a passwd db there the lookup just
         * fails, but some callers don't handle that failure -- worth caching
         * same as usr/lib above. od's "etc" is a symlink (Darwin-style
         * etc -> private/etc); go straight to the real target so this does
         * not need a readlink over virtiofs.
         *
         * NOT part of the closure -- no dylib is loaded out of here. It is
         * staged for the data, not for the loader, so it stays out of the
         * derived list and must not be lost when that list replaces the
         * hardcoded one. */
fprintf(stderr, "[launch] STAGE-STEP trees t=%lds\n", (long)(time(NULL) - launch_t0));
                char etc_src[512];
        snprintf(etc_src, sizeof(etc_src), "%s/private/etc", od);
        struct stat etc_st;
        if (stat(etc_src, &etc_st) == 0) {
            char etc_cmd[1024];
            snprintf(etc_cmd, sizeof(etc_cmd),
                     "mkdir -p '%s/etc' && cd '%s' && "
                     "find . -maxdepth 1 -type f | pax -rw '%s/etc'",
                     LOCAL_OVERLAY, etc_src, LOCAL_OVERLAY);
            (void)system(etc_cmd);
            printf("etc cached locally: %s/etc\n", LOCAL_OVERLAY);
        }

        /* Time zone data. tzload() opens /etc/localtime and /var/db/timezone/zoneinfo/<zone> through the
         * overlay. With neither staged every localtime()/tzset() fails all of them and (libc resets its cached
         * mtime on failure) retries all of them on the next call: a storm of opens, and a deep tzload frame
         * (a struct state on the stack) on every thread that formats a time. Staged for the data like etc above:
         * the zoneinfo tree as it is (its symlinks stay symlinks), the /etc/localtime symlink, which the
         * regular-file copy of etc skips, and /usr/share/zoneinfo -> /var/db/timezone/zoneinfo (CoreFoundation's TZDIR). */
fprintf(stderr, "[launch] STAGE-STEP etc t=%lds\n", (long)(time(NULL) - launch_t0));
                char tz_src[512];
        snprintf(tz_src, sizeof(tz_src), "%s/private/var/db/timezone", od);
        struct stat tz_st;
        char tz_mark[600];
        snprintf(tz_mark, sizeof(tz_mark), "%s/var/db/timezone/.stage-tree-done", LOCAL_OVERLAY);
        /* Same reuse as stage_tree: a finished copy (marker) is kept unless a
         * full stage was asked for; the overlay wipe above already removed it
         * under DARLING_SMOKE_REFRESH=1. */
        if (!darling_env_switch("DARLING_SMOKE_REFRESH") &&
            stat(tz_mark, &tz_st) == 0) {
            printf("time zone data kept locally: %s/var/db/timezone\n", LOCAL_OVERLAY);
        } else if (stat(tz_src, &tz_st) == 0) {
            char tz_cmd[1536];
            snprintf(tz_cmd, sizeof(tz_cmd),
                     "mkdir -p '%s/var/db' && cd '%s/private/var/db' && pax -rw timezone '%s/var/db' && "
                     "mkdir -p '%s/etc' && cp -P '%s/private/etc/localtime' '%s/etc/localtime' && "
                     "mkdir -p '%s/usr/share' && ln -sfn /var/db/timezone/zoneinfo '%s/usr/share/zoneinfo'",
                     LOCAL_OVERLAY, od, LOCAL_OVERLAY, LOCAL_OVERLAY, od, LOCAL_OVERLAY, LOCAL_OVERLAY, LOCAL_OVERLAY);
            if (system(tz_cmd) == 0) {
                snprintf(tz_cmd, sizeof(tz_cmd), "touch %s", tz_mark);
                (void)system(tz_cmd);
                printf("time zone data cached locally: %s/var/db/timezone\n", LOCAL_OVERLAY);
            }
        }

fprintf(stderr, "[launch] STAGE-STEP tz t=%lds\n", (long)(time(NULL) - launch_t0));
                /* Copy the Mach-O test binary too — it's on the same 9p mount */
        char local_binary[512];
        snprintf(local_binary, sizeof(local_binary), "%s/%s", LOCAL_OVERLAY, test_bin);
        if (copy_file(binary, local_binary) != 0) {
            fprintf(stderr, "Failed to copy %s\n", test_bin);
            return 1;
        }
fprintf(stderr, "[launch] STAGE-STEP binary t=%lds\n", (long)(time(NULL) - launch_t0));
                /* Redirect binary to local copy */
        snprintf(binary, sizeof(binary), "%s", local_binary);
        printf("binary cached locally: %s\n", binary);

        /* START_EXTRA_BINARIES
         * DARLING_TEST_EXTRA_BINARIES: colon-separated names under tests/, copied next to the test binary for a program
         * that starts other programs inside the guest. The old copy goes first: a copy that fails must leave nothing to
         * run rather than the build of an earlier tree. */
        for (const char *extra = getenv("DARLING_TEST_EXTRA_BINARIES"); extra != NULL && *extra != '\0';) {
            size_t len = strcspn(extra, ":");
            if (len > 0 && len < 128 && memchr(extra, '/', len) == NULL) {
                char extra_src[640], extra_dst[640];
                snprintf(extra_src, sizeof(extra_src), "%s/tests/%.*s", sd, (int)len, extra);
                snprintf(extra_dst, sizeof(extra_dst), "%s/%.*s", LOCAL_OVERLAY, (int)len, extra);
                (void)unlink(extra_dst);
                if (copy_file(extra_src, extra_dst) != 0)
                    fprintf(stderr, "Failed to copy %.*s\n", (int)len, extra);
            }
            extra += len;
            if (*extra == ':')
                extra++;
        }
        /* END_EXTRA_BINARIES */

        /*
         * Chrome staging: when running chrome-macho, stage the embedded
         * Chrome framework into $LOCAL/Frameworks (so the guest sees it at
         * /Frameworks/Google Chrome for Testing Framework.framework/...) and
         * create a /tmp/Frameworks symlink so Chrome's @loader_path/../
         * resolution works.
         *
         * Skip the staging when the test isn't chrome-macho, when CHROME_APP
         * isn't set, or when the framework is already cached. Use
         * DARLING_SMOKE_REFRESH=1 to force a re-stage.
         */
        if (strcmp(test_bin, "chrome-macho") == 0) {
            const char *chrome_app = getenv("CHROME_APP");
            if (chrome_app && chrome_app[0]) {
                char fw_src[1024], fw_dst[1024];
                snprintf(fw_src, sizeof(fw_src),
                         "%s/Contents/Frameworks/Google Chrome for Testing Framework.framework",
                         chrome_app);
                snprintf(fw_dst, sizeof(fw_dst),
                         "%s/Frameworks/Google Chrome for Testing Framework.framework",
                         LOCAL_OVERLAY);
                struct stat fw_st, fw_src_st;
                char fw_file[1400], fw_src_file[1400];
                snprintf(fw_file, sizeof(fw_file), "%s/Versions/Current/Google Chrome for Testing Framework", fw_dst);
                snprintf(fw_src_file, sizeof(fw_src_file), "%s/Versions/Current/Google Chrome for Testing Framework", fw_src);
                int fw_missing = (stat(fw_file, &fw_st) < 0) || (stat(fw_src_file, &fw_src_st) < 0);
                int fw_size_mismatch = (!fw_missing) && (fw_st.st_size != fw_src_st.st_size);
                int need_stage = darling_env_switch("DARLING_SMOKE_REFRESH") || fw_missing || fw_size_mismatch;
                if (need_stage) {
                    char stage_cmd[1536];
                    /* The framework's top-level entry is itself a symlink
                     * ("Google Chrome for Testing Framework.framework" ->
                     * "Versions/Current/...").  find -type f would skip it
                     * and pax -rw would then deposit Versions/ at the
                     * FRAMEWORKS root instead of inside the framework dir —
                     * "/tmp/.../Frameworks/Versions/..." not
                     * "/tmp/.../Frameworks/Google Chrome for Testing
                     * Framework.framework/Versions/...".  dyld then can't
                     * resolve the framework at the path Chrome asks for.
                     *
                     * Fix: create fw_dst first (so pax -rw copies INTO it),
                     * not just its parent Frameworks/. */
                    snprintf(stage_cmd, sizeof(stage_cmd),
                             "cd '%s' && "
                             "mkdir -p '%s' && "
                             "find . -type f | pax -rw '%s'",
                             fw_src, fw_dst, fw_dst);
                    int r = system(stage_cmd);
                    if (r != 0) {
                        fprintf(stderr, "Chrome framework stage failed (rc=%d)\n", r);
                        return 1;
                    }
                    /* Restore the top-level symlinks that pax's -type f skip
                     * would otherwise drop. Without these, dyld cannot
                     * resolve Chrome's @loader_path/Google Chrome for Testing
                     * Framework which depends on the framework's root symlink.
                     *
                     * Order matters: Versions/Current must be created FIRST,
                     * because the framework root symlink points to
                     * Versions/Current/<file>.
                     *
                     * Each symlink is created via a separate system() call —
                     * a single sh -c "&&"-chained command silently returns
                     * the first failure's exit code but, more importantly,
                     * here we have observed `ln` exit 0 yet no symlink
                     * appearing, suggesting a parse-quirk with the &&-chain
                     * inside /bin/sh under load-dynamic's system(). */
                    char link_cmd[1024];
                    int lr;
                    snprintf(link_cmd, sizeof(link_cmd),
                             "ln -sf '154.0.8029.0' '%s/Versions/Current'",
                             fw_dst);
                    lr = system(link_cmd);
                    if (lr != 0) fprintf(stderr, "  link Versions/Current rc=%d\n", lr);
                    snprintf(link_cmd, sizeof(link_cmd),
                             "ln -sf 'Versions/Current/Google Chrome for Testing Framework' "
                             "'%s/Google Chrome for Testing Framework'",
                             fw_dst);
                    lr = system(link_cmd);
                    if (lr != 0) fprintf(stderr, "  link framework root rc=%d\n", lr);
                    snprintf(link_cmd, sizeof(link_cmd),
                             "ln -sf 'Versions/Current/Helpers' '%s/Helpers'",
                             fw_dst);
                    lr = system(link_cmd);
                    snprintf(link_cmd, sizeof(link_cmd),
                             "ln -sf 'Versions/Current/Libraries' '%s/Libraries'",
                             fw_dst);
                    lr = system(link_cmd);
                    snprintf(link_cmd, sizeof(link_cmd),
                             "ln -sf 'Versions/Current/Resources' '%s/Resources'",
                             fw_dst);
                    lr = system(link_cmd);
                    if (fw_missing) {
                        printf("GUARD staged framework missing staged copy %s\n", fw_file);
                    } else if (fw_size_mismatch) {
                        printf("GUARD staged framework size mismatch source=%lld staged=%lld\n", (long long)fw_src_st.st_size, (long long)fw_st.st_size);
                    }
                    printf("Chrome framework staged: %s\n", fw_dst);
                } else {
                    printf("Chrome framework already staged (DARLING_SMOKE_REFRESH=1 to re-stage)\n");
                }

                /* START_HIDE_CRASHPAD_HELPER
                 * The stand must not spawn the crashpad helper at all: hide it
                 * in the staged overlay copy only (the bundle on disk is not
                 * touched). Idempotent, and it runs even when staging was
                 * skipped, so a kept overlay is covered too. */
                {
                    char hide_cmd[1400];
                    snprintf(hide_cmd, sizeof(hide_cmd),
                             "if [ -e '%s/Helpers/chrome_crashpad_handler' ]; then "
                             "mv '%s/Helpers/chrome_crashpad_handler' "
                             "'%s/Helpers/chrome_crashpad_handler.stand-hidden'; fi",
                             fw_dst, fw_dst, fw_dst);
                    (void)system(hide_cmd);
                }
                /* END_HIDE_CRASHPAD_HELPER */

                /* START_CRASHPAD_HANDLER_STUB
                 * purpose:  keep the crash reporter off without the real helper.
                 *           No switch or environment variable turns crashpad
                 *           off in this build: --disable-breakpad,
                 *           --disable-crash-reporter and CHROME_HEADLESS=1 are
                 *           already in argv and crashpad still forks. With the
                 *           helper hidden, crashpad's posix_spawnp fails and
                 *           CHECKs (spawn_subprocess.cc:222) before the
                 *           handler start can fail gracefully. An immediate-
                 *           exit stand-in at the same path makes the spawn
                 *           succeed; the handshake then fails and Chrome
                 *           carries on without a handler.
                 * input:    fw_dst -- the staged framework directory.
                 * output:   none.
                 * sideEffects: writes the stand-in in the staged overlay only
                 *           (the bundle on disk is not touched). */
                {
                    char stub_cmd[1400];
                    snprintf(stub_cmd, sizeof(stub_cmd),
                             "if [ ! -e '%s/Helpers/chrome_crashpad_handler' ] && "
                             "[ -x '%s/usr/bin/true' ]; then "
                             "cp '%s/usr/bin/true' '%s/Helpers/chrome_crashpad_handler' && "
                             "chmod 755 '%s/Helpers/chrome_crashpad_handler'; fi",
                             fw_dst, LOCAL_OVERLAY, LOCAL_OVERLAY, fw_dst, fw_dst);
                    (void)system(stub_cmd);
                }
                /* END_CRASHPAD_HANDLER_STUB */

                /* A stale /tmp/Frameworks directory (left over from an old
                 * hand-staging) shadows the symlink we're about to create
                 * and gets in the way of Chrome's "@loader_path/../Frameworks"
                 * lexical resolution. Nuke any such directory before linking. */
                (void)system("rm -rf /tmp/Frameworks");
                /* Symlink /tmp/Frameworks -> ../Frameworks. Chrome's
                 * @loader_path resolution: "<chrome-exe>/../Frameworks" =
                 * "<chrome-exe-dir>/../Frameworks". With the symlink in
                 * place, that path lexically resolves to the staged tree. */
                if (symlink("../Frameworks", "/tmp/Frameworks") < 0 && errno != EEXIST) {
                    perror("symlink /tmp/Frameworks");
                    /* non-fatal: Chrome may still find it via guest /Frameworks */
                }
            } else {
                printf("CHROME_APP not set — chrome-macho will fail to find framework\n");
            }
        }

        /* update od to point to the local copy */
        od = LOCAL_OVERLAY;
    }

    /*
     * DARLING_GUEST_EXPOSE: colon-separated absolute HOST directories that the
     * guest must see at the SAME path. The guest's "/" is the local overlay
     * (guest paths are rewritten to <overlay><path>), which cleanup() wipes on
     * every start, so nothing can be pre-placed there. For each entry a
     * symlink <overlay><dir> -> <dir> is created after staging; the kernel
     * follows it to the real directory. Meant for the compositor socket
     * directory (XDG_RUNTIME_DIR): the guest only connect()s through it. Do not
     * use it for a directory the guest walks (realpath): the guest reads the
     * link's target as a guest path, which is the link itself.
     */
    {
        const char *expose = getenv("DARLING_GUEST_EXPOSE");
        if (expose && expose[0]) {
            char list[2048];
            snprintf(list, sizeof(list), "%s", expose);
            char *sp = NULL;
            for (char *dir = strtok_r(list, ":", &sp); dir != NULL;
                 dir = strtok_r(NULL, ":", &sp)) {
                if (dir[0] != '/') {
                    fprintf(stderr, "expose: %s is not absolute, skipped\n", dir);
                    continue;
                }
                char link[1100], parent[1100];
                snprintf(link, sizeof(link), "%s%s", LOCAL_OVERLAY, dir);
                snprintf(parent, sizeof(parent), "%s", link);
                char *slash = strrchr(parent, '/');
                if (slash && slash != parent) {
                    *slash = '\0';
                    char mk[1200];
                    snprintf(mk, sizeof(mk), "mkdir -p '%s'", parent);
                    (void)system(mk);
                }
                if (symlink(dir, link) < 0 && errno != EEXIST)
                    fprintf(stderr, "expose: symlink %s -> %s: %s\n", link, dir, strerror(errno));
                else
                    printf("exposed to guest: %s -> %s\n", link, dir);
            }
        }
    }

    /*
     * DARLING_GUEST_DEV: colon-separated device names; unset means null, zero and
     * urandom, which every guest root has like /tmp, and an empty value means none.
     * Only these appear in the guest /dev, never the whole host /dev. Each is a symlink
     * <overlay>/dev/<name> -> /Volumes/SystemRoot/dev/<name>: vchroot resolves the
     * absolute target inside the guest, and /Volumes/SystemRoot switches to the
     * host root, so open() reaches the host device and realpath() ends at
     * /Volumes/SystemRoot/dev/<name> instead of looping on /dev/<name>.
     */
    {
        const char *dv = getenv("DARLING_GUEST_DEV");
        if (!dv)
            dv = "null:zero:urandom";
        if (dv[0]) {
            char list[512];
            snprintf(list, sizeof(list), "%s", dv);
            char ddir[1100];
            snprintf(ddir, sizeof(ddir), "%s/dev", LOCAL_OVERLAY);
            if (mkdir(ddir, 0755) < 0 && errno != EEXIST)
                fprintf(stderr, "guest dev: mkdir %s: %s\n", ddir, strerror(errno));
            /* realpath() lstat()s every component of the link target; /Volumes
             * must exist in the guest for /Volumes/SystemRoot to be reached */
            char vdir[1100];
            snprintf(vdir, sizeof(vdir), "%s/Volumes", LOCAL_OVERLAY);
            if (mkdir(vdir, 0755) < 0 && errno != EEXIST)
                fprintf(stderr, "guest dev: mkdir %s: %s\n", vdir, strerror(errno));
            char *sp = NULL;
            for (char *n = strtok_r(list, ":", &sp); n != NULL; n = strtok_r(NULL, ":", &sp)) {
                if (strcmp(n, "null") && strcmp(n, "zero") && strcmp(n, "urandom") && strcmp(n, "random")) {
                    fprintf(stderr, "guest dev: %s not allowed, skipped\n", n);
                    continue;
                }
                char link[1200], target[128];
                snprintf(link, sizeof(link), "%s/%s", ddir, n);
                snprintf(target, sizeof(target), "/Volumes/SystemRoot/dev/%s", n);
                if (symlink(target, link) < 0 && errno != EEXIST)
                    fprintf(stderr, "guest dev: symlink %s -> %s: %s\n", link, target, strerror(errno));
                else
                    printf("guest device: /dev/%s -> %s\n", n, target);
            }
        }
    }

    /*
     * DARLING_GUEST_MKDIR: colon-separated guest paths created as real
     * directories in the local overlay (a profile directory). DARLING_GUEST_COPY:
     * colon-separated host=guest pairs; the host file is copied to the guest
     * path (a local page). Real files, not links: the guest resolves a link's
     * target as a guest path, so a link to the same path loops (readlink gives
     * the path back, realpath() runs into ELOOP, and Chromium then ignores
     * --user-data-dir). Links are fine for a socket, which is only connect()ed.
     */
    {
        const char *mk = getenv("DARLING_GUEST_MKDIR");
        if (mk && mk[0]) {
            char list[2048];
            snprintf(list, sizeof(list), "%s", mk);
            char *sp = NULL;
            for (char *dir = strtok_r(list, ":", &sp); dir != NULL;
                 dir = strtok_r(NULL, ":", &sp)) {
                char cmd[1400];
                snprintf(cmd, sizeof(cmd), "mkdir -p '%s%s' && chmod 0700 '%s%s'",
                         LOCAL_OVERLAY, dir, LOCAL_OVERLAY, dir);
                (void)system(cmd);
                printf("guest directory: %s\n", dir);
            }
        }
        const char *cp = getenv("DARLING_GUEST_COPY");
        if (cp && cp[0]) {
            char list[2048];
            snprintf(list, sizeof(list), "%s", cp);
            char *sp = NULL;
            for (char *pair = strtok_r(list, ":", &sp); pair != NULL;
                 pair = strtok_r(NULL, ":", &sp)) {
                char *eq = strchr(pair, '=');
                if (!eq) continue;
                *eq = '\0';
                char cmd[2400];
                snprintf(cmd, sizeof(cmd),
                         "mkdir -p \"$(dirname '%s%s')\" && cp '%s' '%s%s'",
                         LOCAL_OVERLAY, eq + 1, pair, LOCAL_OVERLAY, eq + 1);
                (void)system(cmd);
                printf("guest file: %s <- %s\n", eq + 1, pair);
            }
        }
    }

    /*
     * Pipe handshake: pass write-end fd to darlingserver as argv[4].
     * darlingserver writes "." when its child (the real server process) is
     * ready to accept connections.
     */
fprintf(stderr, "[launch] STAGE-STEP pre-dserver t=%lds\n", (long)(time(NULL) - launch_t0));
            int pipefd[2];
    if (pipe(pipefd) < 0) { perror("pipe"); return 1; }
    /* Lifetime pipe: the server holds the read end, only this launcher the write
     * end (close-on-exec, so the guest never gets it). When the launcher closes it
     * or dies, the server sees EOF and exits (darlingserver-lifetime-pipe.patch). */
    int lifetime[2];
    if (pipe2(lifetime, O_CLOEXEC) < 0) { perror("pipe2"); return 1; }

    /* START_SERVER_END_ORDER_HANDLER */
    /* set before the server exists, so that no order about it is lost; an ignored signal where nobody listens */
    struct sigaction urg;
    memset(&urg, 0, sizeof(urg));
    urg.sa_handler = note_server_end_ordered;
    urg.sa_flags = SA_RESTART;
    sigemptyset(&urg.sa_mask);
    sigaction(SIGURG, &urg, NULL);
    /* END_SERVER_END_ORDER_HANDLER */

    pid_t dserver_pid = fork();
    if (dserver_pid < 0) { perror("fork"); return 1; }

    if (dserver_pid == 0) {
        /* Child: exec darlingserver */
        close(pipefd[0]);
        close(lifetime[1]);
        {
            int fl = fcntl(lifetime[0], F_GETFD);
            if (fl >= 0) fcntl(lifetime[0], F_SETFD, fl & ~FD_CLOEXEC);
            char lfstr[16];
            snprintf(lfstr, sizeof(lfstr), "%d", lifetime[0]);
            setenv("DSERVER_LIFETIME_FD", lfstr, 1);
        }

        /*
         * darlingserver hands this path to dyld via the vchroot_path RPC; dyld
         * then rewrites *every* macOS path it resolves as <vchroot> + <path>.
         * Without it darlingserver falls back to the installed overlay
         * (/usr/local/darling-overlay), which does not exist in this harness,
         * so /usr/lib/libSystem.B.dylib would never be found.
         */
        /* START_BUILT_TREE_LAUNCHER
         * contract: DARLING_BUILT_TREE=1 (darling.toml [env]) points the server
         * at the built tree's vchroot (DARLING_VCHROOT) instead of the staging
         * overlay od; any other value (including unset) keeps od. An empty
         * DARLING_VCHROOT with the flag on is a setup error, not a fallback.
         */
        {
            const char *use_built = getenv("DARLING_BUILT_TREE");
            const char *built_vchroot = getenv("DARLING_VCHROOT");
            if (use_built && use_built[0] == '1' && use_built[1] == '\0') {
                if (!built_vchroot || !built_vchroot[0]) {
                    fprintf(stderr, "DARLING_BUILT_TREE=1 but DARLING_VCHROOT is empty\n");
                    _exit(1);
                }
                setenv("DARLING_VCHROOT_PATH", built_vchroot, 1);
                printf("vchroot       : %s (built tree)\n", built_vchroot);
            } else {
                setenv("DARLING_VCHROOT_PATH", od, 1);
            }
        }
        /* END_BUILT_TREE_LAUNCHER */
        /* START_BUILT_TREE_LAUNCHD
         * contract: DARLING_BUILT_TREE=1 (darling.toml [env]) makes the stage
         * stage the built launchd ($DARLING_OVERLAY/sbin/launchd) into the
         * per-run prefix (<prefix>/sbin/launchd) before the server is exec'd:
         * the server boots the init process through vchroot as
         * <prefix> + "/sbin/launchd" (DARLINGSERVER_INIT_PROCESS) and the
         * prefix ships none, so without the copy every built-tree run dies at
         * vchroot's "Target executable not found". md5 of the copy goes on a
         * PROVENANCE line so a run is traceable to the exact file it staged
         * (compare with md5 of $DARLING_OVERLAY/sbin/launchd). Any other value
         * (including unset) stages nothing. A missing source or a failed copy
         * is a setup error, not a fallback.
         */
        {
            const char *use_built = getenv("DARLING_BUILT_TREE");
            const char *built_overlay = getenv("DARLING_OVERLAY");
            if (use_built && use_built[0] == '1' && use_built[1] == '\0') {
                char lsrc[1024], ldst[1080], lcmd[2300], md5line[512];
                FILE *mf;
                /* od already points at the local staging copy here (no sbin in
                 * it); the built tree is named by DARLING_OVERLAY. */
                if (!built_overlay || !built_overlay[0]) {
                    fprintf(stderr, "DARLING_BUILT_TREE=1 but DARLING_OVERLAY is empty\n");
                    _exit(1);
                }
                snprintf(lsrc, sizeof(lsrc), "%s/sbin/launchd", built_overlay);
                snprintf(ldst, sizeof(ldst), "%s/sbin/launchd", PREFIX);
                snprintf(lcmd, sizeof(lcmd),
                         "mkdir -p '%s/sbin' && cp '%s' '%s'", PREFIX, lsrc, ldst);
                if (system(lcmd) != 0 || stat(ldst, &st) < 0) {
                    fprintf(stderr, "DARLING_BUILT_TREE=1 but %s is missing or not copyable\n", lsrc);
                    _exit(1);
                }
                printf("launchd staged : %s\n", ldst);
                /* The vchroot pre-check (access("<prefix>" "<init path>")) runs
                 * as a guest process: mldr expands every guest path as
                 * <vchroot root> + <path>, so the check resolves to
                 * <DARLING_VCHROOT><prefix>/sbin/launchd (overlay/tmp is a
                 * symlink to overlay/private/tmp), not to the plain prefix
                 * path above. Stage the file there too, or the check fails
                 * with "Target executable not found" despite the copy above. */
                const char *built_vchroot = getenv("DARLING_VCHROOT");
                if (built_vchroot && built_vchroot[0]) {
                    char lvdst[1600];
                    snprintf(lvdst, sizeof(lvdst), "%s%s/sbin/launchd", built_vchroot, PREFIX);
                    snprintf(lcmd, sizeof(lcmd),
                             "mkdir -p '%s' && cp '%s' '%s'", lvdst, lsrc, lvdst);
                    if (system(lcmd) != 0 || stat(lvdst, &st) < 0) {
                        fprintf(stderr, "DARLING_BUILT_TREE=1 but %s is not stageable\n", lvdst);
                        _exit(1);
                    }
                }
                snprintf(lcmd, sizeof(lcmd), "md5 -q '%s'", ldst);
                mf = popen(lcmd, "r");
                if (mf != NULL && fgets(md5line, sizeof(md5line), mf) != NULL) {
                    md5line[strcspn(md5line, "\n")] = '\0';
                    printf("PROVENANCE launchd_staged=%s\n", md5line);
                } else {
                    printf("PROVENANCE launchd_staged=UNKNOWN\n");
                }
                if (mf != NULL) pclose(mf);
                { char dbg[1200]; snprintf(dbg,sizeof(dbg),"ls -la '%s/sbin' '%s' 2>&1; echo ---", PREFIX, ldst); system(dbg); }
                fflush(stdout);
            }
        }
        /* END_BUILT_TREE_LAUNCHD */
        /* DARLING_MLDR_PATH (darling.toml [env]): the mldr a guest execve/posix_spawn runs. Without it
         * darlingserver answers its compiled-in LIBEXEC path, an installed mldr that is not this build.
         * A value already in the environment wins; otherwise the mldr this launcher itself runs. */
        if (!getenv("DARLING_MLDR_PATH") || !getenv("DARLING_MLDR_PATH")[0])
            setenv("DARLING_MLDR_PATH", mldr, 1);

        char pipestr[16], uidstr[16], gidstr[16];
        snprintf(pipestr, sizeof(pipestr), "%d", pipefd[1]);
        snprintf(uidstr,  sizeof(uidstr),  "%d", (int)getuid());
        snprintf(gidstr,  sizeof(gidstr),  "%d", (int)getgid());

        /* argv: darlingserver <prefix> <uid> <gid> <pipe_fd> <fix_perms> */
        execl(dserver, "darlingserver",
              PREFIX, uidstr, gidstr, pipestr, "0",
              (char*)NULL);
        perror("execl darlingserver");
        _exit(1);
    }

    /* Parent: wait for darlingserver to signal ready */
    fprintf(stderr, "[launch] DSERVER pid=%d\n", (int)dserver_pid);
    close(pipefd[1]);
    close(lifetime[0]);
    char buf[2];
    ssize_t n = read(pipefd[0], buf, 1);
    close(pipefd[0]);
    if (n <= 0) {
        fprintf(stderr, "darlingserver did not signal readiness (n=%zd)\n", n);
        cleanup();
        return 1;
    }
    printf("darlingserver signaled ready\n");

    /* Poll for UNIX socket to appear (darlingserver forks a child that binds it) */
    int waited = 0;
    while (stat(SOCK_PATH, &st) < 0 || !S_ISSOCK(st.st_mode)) {
        if (waited++ > 50) {
            fprintf(stderr, "Socket %s did not appear after 5s\n", SOCK_PATH);
            cleanup();
            return 1;
        }
        usleep(100000); /* 100 ms */
    }
    printf("darlingserver socket ready: %s\n", SOCK_PATH);

    /*
     * Set up mldr environment:
     *   __mldr_sockpath       — where mldr finds darlingserver
     *   __mldr_DYLD_ROOT_PATH — mldr prepends this to LC_LOAD_DYLINKER path
     *                           ("/usr/lib/dyld") → overlay/usr/lib/dyld
     *                           mldr also rewrites this to DYLD_ROOT_PATH so
     *                           dyld itself resolves libSystem.B.dylib correctly.
     */
    setenv("__mldr_sockpath",       SOCK_PATH, 1);
    /* START_BUILT_TREE_DYLD
     * contract: DARLING_BUILT_TREE=1 (darling.toml [env]) points mldr at the
     * built tree's dyld root (DARLING_DYLD_ROOT) instead of the staging
     * overlay od; any other value (including unset) keeps od. An empty
     * DARLING_DYLD_ROOT with the flag on is a setup error, not a fallback.
     */
    {
        const char *use_built = getenv("DARLING_BUILT_TREE");
        const char *dyld_root = getenv("DARLING_DYLD_ROOT");
        if (use_built && use_built[0] == '1' && use_built[1] == '\0') {
            if (!dyld_root || !dyld_root[0]) {
                fprintf(stderr, "DARLING_BUILT_TREE=1 but DARLING_DYLD_ROOT is empty\n");
                cleanup();
                return 1;
            }
            setenv("__mldr_DYLD_ROOT_PATH", dyld_root, 1);
            printf("dyld root     : %s (built tree)\n", dyld_root);
        } else {
            setenv("__mldr_DYLD_ROOT_PATH", od, 1);
        }
    }
    /* END_BUILT_TREE_DYLD */

    /* Chrome / dlopen-probe: inject darling-extras.dylib so the ~969 framework
     * symbols Chrome references but Darling's (stub/partial) frameworks don't
     * export resolve at bind time. Real implementations are not shadowed
     * because the extras dylib only defines symbols the source framework lacks. */
    if (strcmp(test_bin, "chrome-macho") == 0 ||
        strcmp(test_bin, "dlopen-probe-macho") == 0 ||
        strcmp(test_bin, "chrome-dlopen-probe-macho") == 0) {
        setenv("DYLD_INSERT_LIBRARIES", "/usr/lib/darling-extras.dylib", 1);
        /* dyld-trace: separate add-image probe. Prepends to the existing
         * DYLD_INSERT_LIBRARIES so the constructor runs first and the
         * per-image trace is visible alongside Chrome's load activity. */
        const char *cur = getenv("DYLD_INSERT_LIBRARIES");
        char combined[1024];
        snprintf(combined, sizeof(combined), "/usr/lib/dyld-trace.dylib%s%s",
                 cur ? ":" : "", cur ? cur : "");
        setenv("DYLD_INSERT_LIBRARIES", combined, 1);
    }

    /* No launchd in this prefix: guests start with a NULL bootstrap port. darling-bootstrap.dylib (built by
     * build-freebsd/build-bootstrap-shim.sh) serves bootstrap_check_in/look_up from inside the guest.
     * DARLING_NO_BOOTSTRAP_SHIM=1 turns the insertion off. */
    if (!darling_env_switch("DARLING_NO_BOOTSTRAP_SHIM") &&
        (strcmp(test_bin, "chrome-macho") == 0 || strcmp(test_bin, "bootstrap-probe-macho") == 0 ||
         strcmp(test_bin, "rendezvous-bootstrap-probe-macho") == 0 ||
         strcmp(test_bin, "fileport-makefd-probe-macho") == 0)) {
        const char *cur = getenv("DYLD_INSERT_LIBRARIES");
        char combined[1024];
        snprintf(combined, sizeof(combined), "/usr/lib/darling-bootstrap.dylib%s%s",
                 cur ? ":" : "", cur ? cur : "");
        setenv("DYLD_INSERT_LIBRARIES", combined, 1);
    }

    /* DARLING_INSERT_EXTRA: guest path(s) appended to DYLD_INSERT_LIBRARIES (debug hooks, e.g. build-freebsd/throw-trace-hook.sh). */
    if (getenv("DARLING_INSERT_EXTRA") && *getenv("DARLING_INSERT_EXTRA")) {
        const char *cur = getenv("DYLD_INSERT_LIBRARIES");
        char combined[1024];
        snprintf(combined, sizeof(combined), "%s%s%s", cur ? cur : "", cur ? ":" : "", getenv("DARLING_INSERT_EXTRA"));
        setenv("DYLD_INSERT_LIBRARIES", combined, 1);
    }

    /* Chrome: force dyld to print load/search activity so we can see which
     * dependent dylib dlopen fails to resolve ("image not found"). */
    if (strcmp(test_bin, "chrome-macho") == 0 ||
        strcmp(test_bin, "dlopen-probe-macho") == 0 ||
        strcmp(test_bin, "chrome-dlopen-probe-macho") == 0) {
        setenv("DYLD_PRINT_LIBRARIES", "1", 1);
        setenv("DYLD_PRINT_FILES", "1", 1);
        setenv("DYLD_PRINT_SEARCHING", "1", 1);
        setenv("DYLD_PRINT_RPATHS", "1", 1);
    }

    printf("Running: %s %s\n", mldr, binary);
    fflush(stdout);

    /*
     * Put mldr in its own process group before exec.
     *
     * When dyld halts it calls abort_with_payload(), whose Darling
     * implementation ends in kill(0, SIGABRT) — pid 0 meaning *the entire
     * process group*. Without this, that blast also takes out darlingserver
     * (forked above, so same group), the invoking shell, and any truss
     * attached — which drops dyld's diagnostics before they reach the log and
     * yields nonsense exit codes, making one deterministic failure look like a
     * flaky one.
     */

    /* DARLING_TEST_ARGS — space-separated argv[1..] for the TARGET binary
     * (not mldr itself). mldr forwards everything past its own argv[1]
     * (the target path) straight through as the target's argv — see
     * mldr.c's "adjust argv (remove mldr's argv[0])" comment. */
    char *extra_argv[32];
    int extra_argc = 0;
    char args_buf[1024];
    const char *test_args = getenv("DARLING_TEST_ARGS");
    if (test_args && test_args[0]) {
        snprintf(args_buf, sizeof(args_buf), "%s", test_args);
        char *saveptr = NULL;
        for (char *tok = strtok_r(args_buf, " ", &saveptr);
             tok != NULL && extra_argc < 30;
             tok = strtok_r(NULL, " ", &saveptr)) {
            extra_argv[extra_argc++] = tok;
        }
    }

    char *mldr_argv[2 + 32 + 1];
    int i = 0;
    mldr_argv[i++] = mldr;
    mldr_argv[i++] = binary;
    for (int j = 0; j < extra_argc; j++)
        mldr_argv[i++] = extra_argv[j];
    mldr_argv[i] = NULL;

    fprintf(stderr, "[launch] STAGING end / GUEST-EXEC pid=%d t=%lds\n",
            (int)getpid(), (long)(time(NULL) - launch_t0));
    fflush(stderr);
    fflush(stdout);

    /* The guest runs as a child in its own process group (the setpgid reason
     * above); the launcher waits for it and then stops its own darlingserver.
     * Termination signals sent to the launcher go on to the guest group. */
    pid_t guest = fork();
    if (guest < 0) { perror("fork guest"); stop_dserver(dserver_pid, lifetime[1]); return 1; }
    if (guest == 0) {
        if (setpgid(0, 0) < 0)
            perror("setpgid");
        execv(mldr, mldr_argv);
        perror("execv mldr");
        _exit(127);
    }
    setpgid(guest, guest);
    g_guest_pid = guest;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = forward_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    int gst = wait_for_guest(guest, &dserver_pid);
    fprintf(stderr, "[launch] GUEST-EXIT pid=%d status=0x%x t=%lds\n",
            (int)guest, gst, (long)(time(NULL) - launch_t0));
    if (dserver_pid > 0)
        stop_dserver(dserver_pid, lifetime[1]);
    else
        close(lifetime[1]);

    if (WIFSIGNALED(gst)) {
        /* Same wait status for the caller as the exec'd guest gave before;
         * no launcher core. */
        int sig = WTERMSIG(gst);
        struct rlimit rl = { 0, 0 };
        setrlimit(RLIMIT_CORE, &rl);
        signal(sig, SIG_DFL);
        sigset_t m;
        sigemptyset(&m);
        sigaddset(&m, sig);
        sigprocmask(SIG_UNBLOCK, &m, NULL);
        kill(getpid(), sig);
        _exit(128 + sig);
    }
    return WIFEXITED(gst) ? WEXITSTATUS(gst) : 1;
}
