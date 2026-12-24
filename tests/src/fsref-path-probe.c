/* fsref-path-probe: a file reference, as FSPathMakeRef and FSRefMakePath use it, gives back the file it was made
 * from: the path from the root whatever the directory is by then, a link that was not to be followed, the target of
 * one that was. A missing file is ENOENT, and a reference that was never made is refused. Prints FSR lines and one
 * PROBE-OK / PROBE-FAIL line. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* the two calls take the 80 bytes of an FSRef and answer with 0 or the negative error */
extern int sys_name_to_handle(const char *name, void *ref, int follow);
extern int sys_handle_to_name(void *ref, char *name);

static int cases;
static char failed[256];

static void check(const char *name, int ok, long value)
{
	cases++;
	if (!ok && strlen(failed) < 200) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("FSR %s %s value=%ld\n", name, ok ? "ok" : "bad", value);
	fflush(stdout);
}

/* makes a reference to made, leaves the directory and asks where it points: the inode that wanted has is expected */
static void round_trip(const char *name, const char *made, int follow, const char *dir, const struct stat *wanted)
{
	uint64_t ref[10] = { 0 };
	char path[4096] = "";
	struct stat st;
	int rc;

	chdir(dir);
	rc = sys_name_to_handle(made, ref, follow);
	chdir("/");
	if (rc == 0)
		rc = sys_handle_to_name(ref, path);
	if (rc == 0 && (path[0] != '/' || lstat(path, &st) != 0 || st.st_ino != wanted->st_ino))
		rc = 1;
	check(name, rc == 0, rc);
}

int main(void)
{
	char dir[] = "/private/tmp/fsref.XXXXXX";
	char file[64], link[64], dangling[64], missing[64], path[4096];
	uint64_t ref[10] = { 0 };
	struct stat st, link_st;
	int32_t never_made[3] = { -100, 5, 0 };
	int fd, rc;

	if (!mkdtemp(dir)) {
		printf("PROBE-FAIL fsref-path: mkdtemp %d\n", errno);
		return 1;
	}
	snprintf(file, sizeof file, "%s/f", dir);
	snprintf(link, sizeof link, "%s/l", dir);
	snprintf(dangling, sizeof dangling, "%s/d", dir);
	snprintf(missing, sizeof missing, "%s/none", dir);
	fd = open(file, O_WRONLY | O_CREAT, 0600);
	close(fd);
	symlink("f", link);
	symlink("nowhere", dangling);
	stat(file, &st);
	lstat(dangling, &link_st);

	round_trip("relative", "f", 1, dir, &st);
	round_trip("absolute", file, 1, "/", &st);
	round_trip("followed-link", "l", 1, dir, &st);
	round_trip("dangling-link", dangling, 0, "/", &link_st);

	rc = sys_name_to_handle(missing, ref, 1);
	check("missing", rc == -ENOENT, rc);

	rc = sys_name_to_handle(file, ref, 1);
	unlink(file);
	if (rc == 0)
		rc = sys_handle_to_name(ref, path);
	check("removed", rc == -ENOENT, rc);

	/* last, as a reference that is taken on trust ends the process */
	memset(ref, 0, sizeof ref);
	memcpy(ref, never_made, sizeof never_made);
	rc = sys_handle_to_name(ref, path);
	check("never-made", rc == -ENOENT, rc);
	never_made[1] = 1000000;
	memcpy(ref, never_made, sizeof never_made);
	rc = sys_handle_to_name(ref, path);
	check("out-of-range", rc == -ENOENT, rc);

	unlink(link);
	unlink(dangling);
	rmdir(dir);
	if (failed[0])
		printf("PROBE-FAIL fsref-path:%s\n", failed);
	else
		printf("PROBE-OK fsref-path: %d cases\n", cases);
	fflush(stdout);
	return failed[0] != 0;
}
