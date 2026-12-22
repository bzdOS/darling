/* shared-unmap-probe.c - a shared region that the guest has unmapped must be gone for the server too.
 *
 * A guest ends a mapping with a plain system call, so the server is not told. For every way of ending one the
 * probe writes "old" into a region, removes the mapping and the memory entry, leaves ordinary memory holding
 * "new" at the same address and asks for that address again, by mach_make_memory_entry_64(VM_SHARE) and by
 * mach_vm_remap. Seeing "old" means the server still holds the destroyed region.
 * The controls keep sharing by address working, including a window at an offset into the entry.
 * Last, N regions are created and destroyed (also by a process that exits and one that execs) and the probe
 * prints SHM-RELEASE-HOLD and waits, so that the descriptors the server holds can be counted from outside. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/memory_object_types.h>

#define PAGE 4096
#define LEN (4 * PAGE)
#define RW (VM_PROT_READ | VM_PROT_WRITE)
#define RELEASE_REGIONS 256
#define CHILD_REGIONS 64

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

enum { BY_MACH_VM_DEALLOCATE, BY_VM_DEALLOCATE, BY_MUNMAP, BY_VM_MAP_OVERWRITE, BY_MMAP_FIXED, WAYS };
static const char* const way_name[WAYS] = { "mach_vm_deallocate", "vm_deallocate", "munmap", "mach_vm_map FIXED|OVERWRITE", "mmap MAP_FIXED" };

static mach_vm_address_t map_entry(mach_port_t entry, mach_vm_size_t size, memory_object_offset_t offset, vm_prot_t prot) {
    mach_vm_address_t at = 0;
    kern_return_t kr = mach_vm_map(mach_task_self(), &at, size, 0, VM_FLAGS_ANYWHERE, entry, offset, FALSE, prot, prot, VM_INHERIT_NONE);
    return kr == KERN_SUCCESS ? at : 0;
}

/* a new region holding "old", mapped once */
static mach_port_t region_create(mach_vm_address_t* at) {
    memory_object_size_t size = LEN;
    mach_port_t entry = MACH_PORT_NULL;
    kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &size, 0, MAP_MEM_NAMED_CREATE | RW, &entry, MACH_PORT_NULL);
    *at = (kr == KERN_SUCCESS) ? map_entry(entry, LEN, 0, RW) : 0;
    if (!*at) {
        printf("FAIL: cannot create a region: kr=%d\n", kr);
        failures++;
        return MACH_PORT_NULL;
    }
    strcpy((char*)*at, "old");
    return entry;
}

static void drop(mach_port_t port) { mach_port_deallocate(mach_task_self(), port); }

static int put_anonymous(mach_vm_address_t at, size_t len) {
    return mmap((void*)at, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == (void*)at;
}

/* ends the mapping at `at` in one of the ways and leaves ordinary memory there */
static int remove_mapping(int way, mach_vm_address_t at) {
    switch (way) {
    case BY_MACH_VM_DEALLOCATE:
        return mach_vm_deallocate(mach_task_self(), at, LEN) == KERN_SUCCESS && put_anonymous(at, LEN);
    case BY_VM_DEALLOCATE:
        return vm_deallocate(mach_task_self(), (vm_address_t)at, LEN) == KERN_SUCCESS && put_anonymous(at, LEN);
    case BY_MUNMAP:
        return munmap((void*)at, LEN) == 0 && put_anonymous(at, LEN);
    case BY_VM_MAP_OVERWRITE: {
        mach_vm_address_t same = at;
        return mach_vm_map(mach_task_self(), &same, LEN, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, MACH_PORT_NULL, 0, FALSE,
            RW, VM_PROT_ALL, VM_INHERIT_DEFAULT) == KERN_SUCCESS && same == at;
    }
    default:
        return put_anonymous(at, LEN);
    }
}

/* the entry the server makes for [at, at + len), mapped read-write; 0 if it refuses */
static mach_vm_address_t share_by_address(mach_vm_address_t at, mach_vm_size_t len) {
    memory_object_size_t size = len;
    mach_port_t entry = MACH_PORT_NULL;
    if (mach_make_memory_entry_64(mach_task_self(), &size, at, RW | MAP_MEM_VM_SHARE, &entry, MACH_PORT_NULL) != KERN_SUCCESS)
        return 0;
    mach_vm_address_t got = map_entry(entry, len, 0, RW);
    drop(entry);
    return got;
}

static mach_vm_address_t remap(mach_vm_address_t at, mach_vm_size_t len) {
    mach_vm_address_t to = 0;
    vm_prot_t cur = 0, max = 0;
    kern_return_t kr = mach_vm_remap(mach_task_self(), &to, len, 0, VM_FLAGS_ANYWHERE, mach_task_self(), at, FALSE, &cur, &max, VM_INHERIT_NONE);
    return kr == KERN_SUCCESS ? to : 0;
}

static void unmap(mach_vm_address_t at, size_t len) { if (at) munmap((void*)at, len); }

static void controls(void) {
    mach_vm_address_t at, got;
    mach_port_t entry = region_create(&at);
    if (!entry) return;
    strcpy((char*)at + 2 * PAGE, "two");
    drop(entry); /* the mapping alone keeps the region */

    got = share_by_address(at, LEN);
    CHECK(got && !strcmp((char*)got, "old"), "control: a live mapping cannot be shared by address");
    if (got) {
        strcpy((char*)got + 100, "back");
        CHECK(!strcmp((char*)at + 100, "back"), "control: the second mapping is not shared with the first");
    }
    unmap(got, LEN);
    got = share_by_address(at + 2 * PAGE, PAGE);
    CHECK(got && !strcmp((char*)got, "two"), "control: page 2 of a live mapping cannot be shared by address");
    unmap(got, PAGE);
    unmap(at, LEN);

    /* a window at an offset keeps its offset when remapped, and its protection */
    entry = region_create(&at);
    if (!entry) return;
    strcpy((char*)at + PAGE, "one");
    mach_vm_address_t window = map_entry(entry, PAGE, PAGE, RW);
    got = window ? remap(window, PAGE) : 0;
    CHECK(got && !strcmp((char*)got, "one"), "control: remap of a window at page 1 shows \"%s\"", got ? (char*)got : "(failed)");
    unmap(got, PAGE);
    unmap(window, PAGE);

    mach_vm_address_t ro = map_entry(entry, LEN, 0, VM_PROT_READ);
    got = ro ? remap(ro, LEN) : 0;
    CHECK(got && !strcmp((char*)got, "old"), "control: remap of a read-only mapping");
    if (got) {
        mach_vm_address_t rw = share_by_address(got, LEN);
        CHECK(!rw, "control: a remapped read-only mapping was shared read-write");
        unmap(rw, LEN);
    }
    unmap(got, LEN);
    unmap(ro, LEN);
    unmap(at, LEN);
    drop(entry);
}

static void removal_case(int way, int port_first) {
    const char* order = port_first ? "port first" : "mapping first";
    mach_vm_address_t at;
    mach_port_t entry = region_create(&at);
    if (!entry) return;
    if (port_first) drop(entry);
    if (!remove_mapping(way, at)) {
        CHECK(0, "%s: could not replace the mapping", way_name[way]);
        return;
    }
    if (!port_first) drop(entry);
    strcpy((char*)at, "new");

    mach_vm_address_t got = share_by_address(at, LEN);
    const char* by_entry = got ? (const char*)got : "(refused)";
    CHECK(!got || !strcmp(by_entry, "new"), "%s, %s: memory entry of the address shows \"%s\"", way_name[way], order, by_entry);
    unmap(got, LEN);

    got = remap(at, LEN);
    const char* by_remap = got ? (const char*)got : "(failed)";
    CHECK(got && !strcmp(by_remap, "new"), "%s, %s: remap of the address shows \"%s\"", way_name[way], order, by_remap);
    unmap(got, LEN);
    unmap(at, LEN);
}

static void partial_overwrite(void) {
    mach_vm_address_t at, got;
    mach_port_t entry = region_create(&at);
    if (!entry) return;
    strcpy((char*)at + 2 * PAGE, "two");
    drop(entry);
    CHECK(put_anonymous(at, PAGE), "partial: cannot overwrite page 0");
    strcpy((char*)at, "new");

    got = share_by_address(at, LEN);
    CHECK(!got || !strcmp((char*)got, "new"), "partial: memory entry of the whole range shows \"%s\"", (char*)got);
    unmap(got, LEN);
    got = share_by_address(at + 2 * PAGE, PAGE);
    CHECK(got && !strcmp((char*)got, "two"), "partial: the untouched page cannot be shared by address");
    unmap(got, PAGE);
    got = remap(at, LEN);
    CHECK(!got || !strcmp((char*)got, "new"), "partial: remap of the whole range shows \"%s\"", (char*)got);
    unmap(got, LEN);
    unmap(at, LEN);
}

/* n regions created, used and destroyed in every way and order */
static void churn(int n) {
    for (int i = 0; i < n; i++) {
        mach_vm_address_t at;
        mach_port_t entry = region_create(&at);
        if (!entry) return;
        int port_first = i & 1;
        if (port_first) drop(entry);
        if (!remove_mapping(i % WAYS, at)) {
            CHECK(0, "churn: could not remove mapping %d", i);
            return;
        }
        if (!port_first) drop(entry);
        /* the ordinary memory stays: an address handed out again would replace what the server recorded for it */
    }
}

/* a held entry keeps its region while nothing maps it, however much else comes and goes */
static void held_entry(void) {
    mach_vm_address_t at;
    mach_port_t entry = region_create(&at);
    if (!entry) return;
    unmap(at, LEN);
    churn(32);
    mach_vm_address_t got = map_entry(entry, LEN, 0, RW);
    CHECK(got && !strcmp((char*)got, "old"), "control: an entry nothing maps lost its memory");
    unmap(got, LEN);
    drop(entry);
}

/* a region the kernel's map shows in several pieces is still one region */
static void split_region(void) {
    mach_vm_address_t at, got = 0;
    mach_port_t entry = region_create(&at);
    if (!entry) return;
    drop(entry);
    CHECK(mprotect((void*)(at + PAGE), PAGE, PROT_READ) == 0, "control: cannot split a region");
    memory_object_size_t size = LEN;
    mach_port_t shared = MACH_PORT_NULL;
    if (mach_make_memory_entry_64(mach_task_self(), &size, at, VM_PROT_READ | MAP_MEM_VM_SHARE, &shared, MACH_PORT_NULL) == KERN_SUCCESS) {
        got = map_entry(shared, LEN, 0, VM_PROT_READ);
        drop(shared);
    }
    CHECK(got && !strcmp((char*)got, "old"), "control: a split region cannot be shared by address");
    unmap(got, LEN);
    unmap(at, LEN);
}

/* a child that leaves CHILD_REGIONS regions mapped and ends by exit or by exec */
static void child_leaves_regions(const char* self, int use_exec) {
    pid_t pid = fork();
    if (pid == 0) {
        for (int i = 0; i < CHILD_REGIONS; i++) {
            mach_vm_address_t at;
            mach_port_t entry = region_create(&at);
            if (!entry) _exit(2);
            if (i & 1) drop(entry);
        }
        if (use_exec) {
            char* const argv[] = { (char*)self, (char*)"after-exec", NULL };
            execv(self, argv);
            _exit(3);
        }
        _exit(0);
    }
    int status = 0;
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
        "child (%s) status 0x%x", use_exec ? "exec" : "exit", status);
}

static void sub_range_remap(void) {
    mach_vm_address_t at;
    mach_port_t entry = region_create(&at);
    if (!entry) return;
    strcpy((char*)at + 2 * PAGE, "two");
    mach_vm_address_t got = remap(at + 2 * PAGE, PAGE);
    CHECK(got && !strcmp((char*)got, "two"), "sub-range remap");
    if (got) {
        strcpy((char*)got + 100, "back");
        CHECK(!strcmp((char*)at + 2 * PAGE + 100, "back"), "sub-range remap is not shared");
    }
    unmap(got, PAGE);
    unmap(at, LEN);
    drop(entry);
}

int main(int argc, char** argv) {
    setbuf(stdout, NULL);
    if (argc > 1 && !strcmp(argv[1], "after-exec")) return 0;

    controls();
    for (int way = 0; way < WAYS; way++)
        for (int port_first = 0; port_first < 2; port_first++)
            removal_case(way, port_first);
    partial_overwrite();
    held_entry();
    split_region();

    churn(RELEASE_REGIONS);
    child_leaves_regions(argv[0], 0);
    child_leaves_regions(argv[0], 1);
    /* later operations on shared memory: each lets the server look at a few of the ones it still keeps */
    for (int i = 0; i < 64; i++) {
        mach_vm_address_t at;
        mach_port_t entry = region_create(&at);
        if (!entry) break;
        unmap(at, LEN);
        drop(entry);
    }
    printf("SHM-RELEASE-HOLD destroyed=%d\n", RELEASE_REGIONS + 2 * CHILD_REGIONS);
    sleep(20);

    /* last, and only when all else passed: a server without sub-range support dies on it */
    if (!failures) sub_range_remap();

    if (failures) {
        printf("PROBE-FAIL shared-unmap: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PROBE-OK shared-unmap\n");
    return 0;
}
