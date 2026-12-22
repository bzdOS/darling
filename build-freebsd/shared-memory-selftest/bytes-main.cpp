static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

int main() {
	const size_t P = getpagesize();
	int go[2], back[2]; if (pipe(go) || pipe(back)) abort();
	int fd = shm_open(SHM_ANON, O_RDWR, 0600); if (fd < 0 || ftruncate(fd, 8 * P)) abort();
	char* a = (char*)mmap(NULL, 4 * P, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	char* w = (char*)mmap(NULL, 2 * P, PROT_READ, MAP_SHARED, fd, 6 * P);
	DarlingServer::Process self{getpid()};
	auto n = [&](const char* at, size_t len, uint64_t off) { return self.sharedMemoryBytes((uintptr_t)at, len, off); };
	CHECK(n(a, 4 * P, 0) == 4 * P);            // untouched mapping
	a[0] = 1; a[3 * P] = 1;
	CHECK(n(a, 4 * P, 0) == 4 * P);
	CHECK(n(a + P, 2 * P, P) == 2 * P);        // sub-range
	CHECK(n(a, 4 * P, P) == 0);                // other window of the object
	CHECK(n(w, 2 * P, 6 * P) == 2 * P);        // read-only window at an offset
	mprotect(a + 2 * P, P, PROT_READ);
	CHECK(n(a, 4 * P, 0) == 4 * P);            // split by protection
	pid_t child = fork(); if (child == 0) { char c; read(go[0], &c, 1); _exit(0); }
	CHECK(n(a, 4 * P, 0) == 4 * P);            // shared with a child
	DarlingServer::Process other{child};
	CHECK(other.sharedMemoryBytes((uintptr_t)a, 4 * P, 0) == 4 * P); // another process's map
	write(go[1], "x", 1); waitpid(child, NULL, 0);
	mmap(a + P, P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
	CHECK(n(a, 4 * P, 0) == 3 * P);            // one page overwritten
	CHECK(n(a + P, P, P) == 0);
	mmap(a, 4 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, 0);
	CHECK(n(a, 4 * P, 0) == 0);                // copy-on-write mapping of the same object
	munmap(a, 4 * P);
	CHECK(n(a, 4 * P, 0) == 0);                // nothing there
	mmap(a, 4 * P, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
	a[0] = 1;
	CHECK(n(a, 4 * P, 0) == 0);                // address reused by anonymous memory
	char name[64]; snprintf(name, sizeof(name), "/shm-bytes-test.%d", getpid());
	int named = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600); if (named < 0 || ftruncate(named, 4 * P)) abort();
	mmap(a, 4 * P, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, named, 0);
	CHECK(n(a, 4 * P, 0) == 0);                // address reused by a named shm
	shm_unlink(name);
	char* many = (char*)mmap(NULL, 2000 * P, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
	for (int i = 0; i < 2000; i += 2) mprotect(many + i * P, P, PROT_READ | PROT_WRITE);
	mmap(a, 4 * P, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
	CHECK(n(a, 4 * P, 0) == 4 * P);            // a map that does not fit the first read
	printf("bytes: %s\n", fails ? "FAIL" : "OK");
	return fails != 0;
}
