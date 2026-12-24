/* root-prefix-probe.c - a host directory whose name merely starts like the guest root's is outside the guest root.
 *
 * START_AI_HEADER
 * MODULE: tests/src/root-prefix-probe.c
 * PURPOSE: The guest root is a host directory, "<root>", and the guest sees the rest of the host under
 *   /Volumes/SystemRoot. A comparison of host paths which forgets to look where a name ends takes "<root>-x" for a part
 *   of "<root>" and tells the guest "-x", a path that names nothing.
 * INTERFACE: no arguments (the program runs itself as "told"). Makes one directory next to the guest root and removes
 *   it. Prints "ok <check>" or "FAIL <check> ..." per check and one verdict line, exit 0 or 3:
 *   PROBE-OK root-prefix-probe checks=<N>
 *   PROBE-FAIL root-prefix-probe failed=<N>/<N>
 *   The guest root has to be a directory of the host's /tmp, or of the host directory named by ROOT_PREFIX_PARENT.
 * END_AI_HEADER
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "root-prefix-probe"
#define HOST_ROOT "/Volumes/SystemRoot"

static int total, failed;

static void check(const char* name, const char* got, const char* wanted) {
	++total;
	if (got != NULL && strcmp(got, wanted) == 0) {
		printf("ok %s\n", name);
		return;
	}
	++failed;
	printf("FAIL %s got=%s wanted=%s\n", name, got != NULL ? got : strerror(errno), wanted);
}

/* START_PROBE_FIND_ROOT */
/* the name the guest root has in the host directory `parent`: the entry which is the same directory as "/" */
static int find_root(const char* parent, char* name, size_t size) {
	struct dirent* entry;
	struct stat root, st;
	char path[MAXPATHLEN];
	int found = 0;
	DIR* dir = opendir(parent);

	if (dir == NULL || stat("/", &root) != 0) {
		return 0;
	}
	while (!found && (entry = readdir(dir)) != NULL) {
		if (entry->d_name[0] == '.') {
			continue;
		}
		snprintf(path, sizeof(path), "%s/%s", parent, entry->d_name);
		if (lstat(path, &st) == 0 && st.st_dev == root.st_dev && st.st_ino == root.st_ino) {
			found = strlcpy(name, entry->d_name, size) < size;
		}
	}
	closedir(dir);
	return found;
}
/* END_PROBE_FIND_ROOT */

static const char* descriptor_path(const char* path, char* out) {
	int fd = open(path, O_RDONLY);
	int ret;

	if (fd < 0) {
		return NULL;
	}
	ret = fcntl(fd, F_GETPATH, out);
	close(fd);
	return ret == 0 ? out : NULL;
}

/* one line of what a program started as `path` says about itself; `option` is its first argument */
static const char* told(const char* path, const char* option, char* out, size_t size) {
	char* arguments[] = { (char*)path, (char*)option, NULL };
	int ends[2], status;
	size_t length = 0;
	ssize_t n;
	pid_t child;

	if (pipe(ends) != 0 || (child = fork()) < 0) {
		return NULL;
	}
	if (child == 0) {
		dup2(ends[1], STDOUT_FILENO);
		close(ends[0]);
		close(ends[1]);
		execv(path, arguments);
		_exit(127);
	}
	close(ends[1]);
	while (length + 1 < size && (n = read(ends[0], out + length, size - 1 - length)) > 0) {
		length += (size_t)n;
	}
	out[length] = '\0';
	close(ends[0]);
	if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		snprintf(out, size, "(status %#x)", status);
		return out;
	}
	out[strcspn(out, "\n")] = '\0';
	return out;
}

static int write_program(const char* path, const char* text, const char* from) {
	char block[16384];
	ssize_t n = 0;
	int in = from != NULL ? open(from, O_RDONLY) : -1;
	int out = open(path, O_WRONLY | O_CREAT | O_EXCL, 0755);
	int ok = out >= 0 && (from == NULL || in >= 0);

	if (ok && text != NULL) {
		ok = write(out, text, strlen(text)) == (ssize_t)strlen(text);
	}
	while (ok && in >= 0 && (n = read(in, block, sizeof(block))) > 0) {
		ok = write(out, block, (size_t)n) == n;
	}
	if (in >= 0) {
		close(in);
	}
	if (out >= 0) {
		close(out);
	}
	return ok && n == 0;
}

int main(int argc, char** argv) {
	const char* given = getenv("ROOT_PREFIX_PARENT");
	char parent[MAXPATHLEN], real[MAXPATHLEN], name[256], beside[MAXPATHLEN], program[MAXPATHLEN], script[MAXPATHLEN];
	char self[MAXPATHLEN], got[MAXPATHLEN * 2], text[MAXPATHLEN * 2];
	uint32_t size = sizeof(self);
	struct stat up, st;

	if (_NSGetExecutablePath(self, &size) != 0) {
		return 3;
	}
	if (argc > 1 && strcmp(argv[1], "image") == 0) {
		printf("%s\n", self);
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "name") == 0) {
		printf("%s\n", argv[0]);
		return 0;
	}

	snprintf(parent, sizeof(parent), HOST_ROOT "%s", given != NULL ? given : "/tmp");
	if (descriptor_path(parent, real) == NULL || !find_root(real, name, sizeof(name))) {
		printf("PROBE-FAIL " NAME " the guest root is not in %s\n", parent);
		return 3;
	}
	/* "/" inside the root, and a name which ends where the root's does */
	check("root", descriptor_path("/", got), "/");
	snprintf(beside, sizeof(beside), "%s/%s", real, name);
	check("root_from_outside", descriptor_path(beside, got), "/");
	check("inside", descriptor_path("/usr/lib/dyld", got), "/usr/lib/dyld");

	snprintf(beside, sizeof(beside), "%s/%s-x%d", real, name, (int)getpid());
	snprintf(program, sizeof(program), "%s/program", beside);
	snprintf(script, sizeof(script), "%s/script", beside);
	snprintf(text, sizeof(text), "#!%s name\n", program);
	if (mkdir(beside, 0755) != 0) {
		printf("PROBE-FAIL " NAME " mkdir %s: %s\n", beside, strerror(errno));
		return 3;
	}
	check("files", write_program(program, NULL, self) && write_program(script, text, NULL) ? "made" : NULL, "made");

	check("descriptor", descriptor_path(beside, got), beside);
	if (chdir(beside) == 0) {
		check("getcwd", getcwd(got, sizeof(got)), beside);
		check("relative", descriptor_path("program", got), program);
		/* a walk that starts next to the root is not held inside it */
		check("parent", stat("..", &up) == 0 && stat(real, &st) == 0 && up.st_ino == st.st_ino && up.st_dev == st.st_dev
			? "same" : NULL, "same");
		chdir("/");
	} else {
		check("chdir", NULL, beside);
	}
	check("image", told(program, "image", got, sizeof(got)), program);
	check("interpreter", told(script, NULL, got, sizeof(got)), program);

	unlink(script);
	unlink(program);
	if (rmdir(beside) != 0) {
		check("cleanup", NULL, "removed");
	}
	if (failed == 0) {
		printf("PROBE-OK " NAME " checks=%d\n", total);
		return 0;
	}
	printf("PROBE-FAIL " NAME " failed=%d/%d\n", failed, total);
	return 3;
}
