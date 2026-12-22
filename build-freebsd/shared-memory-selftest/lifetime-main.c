#define SZ 16384
typedef dtape_map_shared_descriptor_t D;
static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

static int open_fds(void) { int n = 0; for (int i = 3; i < 4096; i++) if (fcntl(i, F_GETFD) != -1) n++; return n; }
/* make_memory_entry(NAMED_CREATE): the port is the first holder */
static D* entry_create(void) { int fd = shm_open(SHM_ANON, O_RDWR, 0600); if (fd < 0 || ftruncate(fd, SZ)) abort(); return dtape_map_shared_descriptor_create(fd, SZ); }
/* mach_vm_map of the port: hold, map, record, unhold */
static void* entry_map(D* d) {
	if (!dtape_map_shared_descriptor_hold(d)) abort();
	void* p = mmap(NULL, SZ, PROT_READ | PROT_WRITE, MAP_SHARED, d->memfd, 0);
	if (p == MAP_FAILED) abort();
	dtape_map_shared_descriptor_retain(d);
	dtape_map_shared_descriptor_unhold(d);
	return p;
}
/* any later shared-memory operation */
static void tick(void) { D* d = entry_create(); dtape_map_shared_descriptor_unhold(d); }

int main(void) {
	dtape_mutex_lock(&dtape_shared_descriptor_lock); dtape_mutex_unlock(&dtape_shared_descriptor_lock);
	int base = open_fds();

	D* d = entry_create(); dtape_map_shared_descriptor_unhold(d);
	CHECK(open_fds() == base); /* never mapped */

	d = entry_create(); void* p = entry_map(d);
	munmap(p, SZ); dtape_map_shared_descriptor_unhold(d); /* unmap, then drop the port */
	CHECK(open_fds() == base); CHECK(d->memfd == -1);
	CHECK(!dtape_map_shared_descriptor_hold(d)); /* a stale record cannot revive it */
	dtape_map_shared_descriptor_release(d);

	d = entry_create(); p = entry_map(d);
	dtape_map_shared_descriptor_unhold(d); /* drop the port, keep the mapping */
	CHECK(open_fds() == base + 1); tick(); CHECK(open_fds() == base + 1);
	CHECK(dtape_map_shared_descriptor_hold(d)); /* re-share from the address */
	CHECK(d->holders == 1); dtape_map_shared_descriptor_unhold(d);
	CHECK(open_fds() == base + 1);
	munmap(p, SZ); tick();
	CHECK(open_fds() == base); CHECK(d->memfd == -1);
	dtape_map_shared_descriptor_release(d);

	d = entry_create(); p = entry_map(d);
	dtape_map_shared_descriptor_unhold(d);
	dtape_map_shared_descriptor_release(d); /* last record goes while queued */
	CHECK(open_fds() == base); CHECK(TAILQ_EMPTY(&dtape_unheld_descriptors));
	munmap(p, SZ);

	d = entry_create(); p = entry_map(d);
	int go[2]; if (pipe(go)) abort();
	pid_t child = fork(); if (child == 0) { char c; close(go[1]); read(go[0], &c, 1); _exit(0); }
	close(go[0]);
	munmap(p, SZ); dtape_map_shared_descriptor_unhold(d);
	int pipes = 1;
	CHECK(open_fds() == base + pipes + 1); /* the child still maps it */
	close(go[1]); pipes = 0; waitpid(child, NULL, 0); tick();
	CHECK(open_fds() == base); dtape_map_shared_descriptor_release(d);

	/* bound: 200 live unheld mappings, then 5000 create/map/drop port/unmap rounds */
	static D* live[200]; static void* livep[200]; static D* dead[5000];
	for (int i = 0; i < 200; i++) { live[i] = entry_create(); livep[i] = entry_map(live[i]); dtape_map_shared_descriptor_unhold(live[i]); }
	int worst = 0;
	for (int i = 0; i < 5000; i++) {
		dead[i] = entry_create(); void* q = entry_map(dead[i]);
		dtape_map_shared_descriptor_unhold(dead[i]); /* port first: the worst order */
		munmap(q, SZ);
		int extra = open_fds() - base - 200; if (extra > worst) worst = extra;
	}
	printf("live=200 rounds=5000 worst unmapped-but-open=%d\n", worst);
	CHECK(worst <= 200 / 15 + 2);
	for (int i = 0; i < 200; i++) munmap(livep[i], SZ);
	int ops = 0; while (open_fds() > base && ops < 100) { tick(); ops++; }
	printf("burst of 200 unmaps drained in %d operations\n", ops);
	CHECK(open_fds() == base);
	for (int i = 0; i < 200; i++) dtape_map_shared_descriptor_release(live[i]);
	for (int i = 0; i < 5000; i++) dtape_map_shared_descriptor_release(dead[i]);
	CHECK(TAILQ_EMPTY(&dtape_unheld_descriptors));
	printf("lifetime: %s\n", fails ? "FAIL" : "OK");
	return fails != 0;
}
