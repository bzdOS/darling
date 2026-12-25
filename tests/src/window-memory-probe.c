/* window-memory-probe: the Wayland window shared-memory pool is memory, not a file on disk.
 * Loads the vendored backend and calls _wayland_window_create_shm_fd directly: no window, no
 * compositor. fstatfs of the pool descriptor must fail while a real file has a file system;
 * the pool's size and shared visibility, an occupied name and the unlinked name are checked too.
 * Prints one CASE line per check with measured values, then PROBE-OK / PROBE-FAIL. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

#define BACKEND "/System/Library/Frameworks/AppKit.framework/Versions/C/Resources/" \
    "Backends/Wayland.backend/Contents/MacOS/Wayland"
#define NAME_FMT "/wayland-window-shm-%d-%d"
#define POOL_SIZE 65536
#define NAME_SPAN 64

typedef int (*create_shm_fn)(size_t);

static int bad;

static void shm_name(char *buf, size_t cap, int index)
{
	snprintf(buf, cap, NAME_FMT, (int) getpid(), index);
}

static void fail(const char *why)
{
	printf("CASE load FAILED %s\n", why);
	printf("PROBE-FAIL window-memory\n");
	exit(1);
}

int main(void)
{
	void *h = dlopen(BACKEND, RTLD_LAZY);
	if (h == NULL)
		fail(dlerror() ? dlerror() : "dlopen");
	create_shm_fn create = (create_shm_fn) dlsym(h, "_wayland_window_create_shm_fd");
	if (create == NULL)
		fail("dlsym _wayland_window_create_shm_fd");

	char name[64];
	for (int i = 0; i < NAME_SPAN; i++) {
		shm_name(name, sizeof name, i);
		shm_unlink(name);
	}

	char control[128];
	snprintf(control, sizeof control, "/tmp/window-memory-control-%d", (int) getpid());
	int cfd = open(control, O_RDWR | O_CREAT | O_EXCL, 0600);
	struct statfs fs;
	errno = 0;
	int frc = cfd >= 0 ? fstatfs(cfd, &fs) : -1;
	int ferr = errno;
	int control_ok = frc == 0;
	printf("CASE disk-file-control %s rc=%d errno=%d type=%s\n", control_ok ? "OK" : "FAIL",
	    frc, ferr, control_ok ? fs.f_fstypename : "-");
	if (!control_ok)
		bad++;
	if (cfd >= 0) {
		close(cfd);
		unlink(control);
	}
	if (!control_ok) {
		printf("PROBE-FAIL window-memory\n");
		return 1;
	}

	int fd = create(POOL_SIZE);
	errno = 0;
	frc = fd >= 0 ? fstatfs(fd, &fs) : -1;
	ferr = errno;
	int memory_ok = fd >= 0 && frc < 0;
	printf("CASE not-a-disk-file %s fd=%d fstatfs=%d errno=%d\n", memory_ok ? "OK" : "FAIL",
	    fd, frc, ferr);
	if (!memory_ok)
		bad++;
	if (fd >= 0)
		close(fd);

	fd = create(POOL_SIZE);
	struct stat st;
	int sok = fd >= 0 && fstat(fd, &st) == 0 && st.st_size == POOL_SIZE;
	void *m1 = fd >= 0 ? mmap(NULL, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
	void *m2 = fd >= 0 ? mmap(NULL, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
	unsigned char first = 0, last = 0;
	if (m1 != MAP_FAILED && m2 != MAP_FAILED) {
		((unsigned char *) m1)[0] = 0x5a;
		((unsigned char *) m1)[POOL_SIZE - 1] = 0xa5;
		first = ((unsigned char *) m2)[0];
		last = ((unsigned char *) m2)[POOL_SIZE - 1];
	}
	int share_ok = sok && m1 != MAP_FAILED && m2 != MAP_FAILED && first == 0x5a && last == 0xa5;
	printf("CASE size-and-share %s fd=%d size=%lld first=0x%02x last=0x%02x\n",
	    share_ok ? "OK" : "FAIL", fd, sok ? (long long) st.st_size : -1LL, first, last);
	if (!share_ok)
		bad++;
	if (m1 != MAP_FAILED)
		munmap(m1, POOL_SIZE);
	if (m2 != MAP_FAILED)
		munmap(m2, POOL_SIZE);
	if (fd >= 0)
		close(fd);

	shm_name(name, sizeof name, 2);
	int taken = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
	fd = taken >= 0 ? create(POOL_SIZE) : -1;
	errno = 0;
	frc = fd >= 0 ? fstatfs(fd, &fs) : -1;
	ferr = errno;
	int taken_ok = taken >= 0 && fd >= 0 && fd != taken && frc < 0;
	printf("CASE taken-name %s taken=%d fd=%d fstatfs=%d errno=%d\n", taken_ok ? "OK" : "FAIL",
	    taken, fd, frc, ferr);
	if (!taken_ok)
		bad++;
	if (fd >= 0)
		close(fd);
	if (taken >= 0) {
		close(taken);
		shm_unlink(name);
	}

	fd = create(POOL_SIZE);
	int enoent = 0;
	for (int i = 0; i < 6; i++) {
		shm_name(name, sizeof name, i);
		errno = 0;
		int probe_fd = shm_open(name, O_RDWR, 0);
		if (probe_fd < 0 && errno == ENOENT)
			enoent++;
		if (probe_fd >= 0)
			close(probe_fd);
	}
	if (fd >= 0)
		close(fd);
	int clean_ok = fd >= 0 && enoent == 6;
	printf("CASE no-name-left %s fd=%d enoent=%d of=6\n", clean_ok ? "OK" : "FAIL", fd, enoent);
	if (!clean_ok)
		bad++;

	printf("%s window-memory\n", bad ? "PROBE-FAIL" : "PROBE-OK");
	return bad ? 1 : 0;
}
