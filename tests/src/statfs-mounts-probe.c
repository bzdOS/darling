/* statfs-mounts-probe: statfs, fstatfs and getfsstat describe the file systems that exist, not a made-up entry: a real
 * type and size for "/", the same file system through a descriptor, and a mount table with exactly one "/" whose
 * entries are all absolute paths. Prints MNT lines and one PROBE-OK / PROBE-FAIL line. */
#include <sys/param.h>
#include <sys/mount.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int bad;

static void check(int ok, const char *what)
{
	if (ok)
		return;
	printf("MNT failed: %s\n", what);
	bad++;
}

static void show(const char *tag, const struct statfs *s)
{
	printf("MNT %s type=%s on=%s from=%s bsize=%u blocks=%llu free=%llu flags=0x%x fsid=%d,%d\n", tag,
	    s->f_fstypename, s->f_mntonname, s->f_mntfromname, (unsigned)s->f_bsize,
	    (unsigned long long)s->f_blocks, (unsigned long long)s->f_bfree, (unsigned)s->f_flags,
	    s->f_fsid.val[0], s->f_fsid.val[1]);
}

int main(void)
{
	struct statfs root, by_fd, one, *all;
	int fd, total, got, i, roots = 0;

	memset(&root, 0, sizeof(root));
	check(statfs("/", &root) == 0, "statfs(/)");
	show("statfs", &root);
	check(strcmp(root.f_fstypename, "darling") != 0, "statfs(/) names a made-up file system");
	check(root.f_bsize > 0 && root.f_blocks > 0, "statfs(/) has no size");
	check(strcmp(root.f_mntonname, "/") == 0, "statfs(/) is not mounted on /");
	check((root.f_flags & MNT_ROOTFS) != 0, "statfs(/) lacks MNT_ROOTFS");

	memset(&by_fd, 0, sizeof(by_fd));
	fd = open("/", O_RDONLY);
	check(fd >= 0 && fstatfs(fd, &by_fd) == 0, "fstatfs");
	show("fstatfs", &by_fd);
	check(memcmp(&by_fd.f_fsid, &root.f_fsid, sizeof(root.f_fsid)) == 0 &&
	    strcmp(by_fd.f_mntonname, "/") == 0, "fstatfs and statfs disagree about /");

	total = getfsstat(NULL, 0, MNT_NOWAIT);
	printf("MNT getfsstat count=%d\n", total);
	check(total > 0, "getfsstat count");
	if (total > 0) {
		all = calloc((size_t)total, sizeof(*all));
		got = all ? getfsstat(all, total * (int)sizeof(*all), MNT_NOWAIT) : -1;
		check(got > 0 && got <= total, "getfsstat table");
		for (i = 0; i < got; i++) {
			if (i < 8)
				show("entry", &all[i]);
			check(all[i].f_mntonname[0] == '/', "mount point is not absolute");
			roots += strcmp(all[i].f_mntonname, "/") == 0;
		}
		check(roots == 1, "not exactly one entry is mounted on /");
		memset(&one, 0, sizeof(one));
		check(getfsstat(&one, (int)sizeof(one), MNT_NOWAIT) == 1 && one.f_mntonname[0] == '/',
		    "getfsstat with room for one entry");
		free(all);
	}

	if (bad)
		printf("PROBE-FAIL statfs-mounts failures=%d\n", bad);
	else
		printf("PROBE-OK statfs-mounts mounts=%d type=%s\n", total, root.f_fstypename);
	fflush(stdout);
	return bad != 0;
}
