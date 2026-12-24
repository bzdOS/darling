/* debug-list-probe.c - the four debug list calls of darlingserver: processes, ports, port set members, queued messages.
 * Each answer comes as a descriptor. It has to hold exactly as many records as the reply announced and then end, and
 * once it is closed the process has to have the descriptors it had before. Every list is asked for twice, first while
 * the space is small, then with answers far larger than a pipe holds (64 KiB) and with a dead name among the ports.
 * The server has one thread: it may neither wait for this reader nor read a queue through a name that has none (a
 * dead name, or a port set asked for its messages).
 * The calls have no public entry: their client wrappers are local symbols of libsystem_kernel, found in its symbol
 * table. Verdict: one "PROBE-OK ..." or "PROBE-FAIL ..." line. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>

/* the records as darlingserver's rpc.h declares them */
struct debug_process { uint32_t pid; uint64_t port_count; };
struct debug_port { uint32_t port_name; uint32_t rights; uint64_t refs; uint64_t messages; };
struct debug_message { uint32_t sender; uint64_t size; };

static int (*list_processes)(uint64_t *, int *);
static int (*list_ports)(uint32_t, uint64_t *, int *);
static int (*list_members)(uint32_t, uint32_t, uint64_t *, int *);
static int (*list_messages)(uint32_t, uint32_t, uint64_t *, int *);

#define SMALL_MEMBERS 2
#define LARGE_PORTS 4000
#define LARGE_MEMBERS 3000
#define MESSAGES 3

#define FAIL(...) do { printf("PROBE-FAIL debug-list: " __VA_ARGS__); printf("\n"); exit(1); } while (0)
#define KERN(call) do { kern_return_t kr_ = (call); if (kr_ != KERN_SUCCESS) FAIL("%s = %d", #call, kr_); } while (0)

static void *kernel_local_symbol(const char *wanted)
{
	for (uint32_t image = 0; image < _dyld_image_count(); image++) {
		const char *path = _dyld_get_image_name(image);
		if (path == NULL || strstr(path, "libsystem_kernel.dylib") == NULL) continue;

		const struct mach_header_64 *header = (const void *)_dyld_get_image_header(image);
		intptr_t slide = _dyld_get_image_vmaddr_slide(image);
		const struct load_command *command = (const void *)(header + 1);
		const struct segment_command_64 *linkedit = NULL;
		const struct symtab_command *symtab = NULL;

		for (uint32_t i = 0; i < header->ncmds; i++) {
			if (command->cmd == LC_SYMTAB) symtab = (const void *)command;
			if (command->cmd == LC_SEGMENT_64 && strncmp(((const struct segment_command_64 *)command)->segname, "__LINKEDIT", 16) == 0)
				linkedit = (const void *)command;
			command = (const void *)((const char *)command + command->cmdsize);
		}
		if (symtab == NULL || linkedit == NULL) return NULL;

		const char *file = (const char *)(uintptr_t)(linkedit->vmaddr + slide - linkedit->fileoff);
		const struct nlist_64 *symbols = (const void *)(file + symtab->symoff);
		const char *strings = file + symtab->stroff;

		for (uint32_t i = 0; i < symtab->nsyms; i++) {
			if ((symbols[i].n_type & N_STAB) != 0 || (symbols[i].n_type & N_TYPE) != N_SECT) continue;
			if (strcmp(strings + symbols[i].n_un.n_strx, wanted) == 0)
				return (void *)(uintptr_t)(symbols[i].n_value + slide);
		}
		return NULL;
	}
	return NULL;
}

static int open_descriptors(void)
{
	int count = 0;
	for (int fd = 0; fd < 4096; fd++)
		if (fcntl(fd, F_GETFD) != -1) count++;
	return count;
}

/* the whole answer up to its end, without ever waiting: an end that does not come is a writer somebody still holds */
static void *read_answer(const char *what, int status, int fd, uint64_t count, size_t record)
{
	if (status != 0) FAIL("%s: status %d", what, status);
	if (fd < 0) FAIL("%s: no descriptor", what);

	size_t expected = count * record, got = 0;
	char *answer = malloc(expected + 1), extra[256];
	if (answer == NULL) FAIL("%s: no memory for %llu records", what, (unsigned long long)count);
	if (fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) == -1) FAIL("%s: fcntl errno %d", what, errno);

	for (;;) {
		ssize_t n = got < expected ? read(fd, answer + got, expected - got) : read(fd, extra, sizeof(extra));
		if (n == 0) break;
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) FAIL("%s: no end of file after %zu of %zu bytes, errno %d", what, got, expected, errno);
		got += n;
	}
	if (got != expected) FAIL("%s: %zu bytes, the reply announced %llu records of %zu", what, got, (unsigned long long)count, record);
	close(fd);
	return answer;
}

static void ask_all(const char *size, mach_port_t set, mach_port_t queued, uint64_t least_ports, uint64_t members,
	mach_port_t dead)
{
	const uint32_t self = getpid();
	const int before = open_descriptors();
	uint64_t count;
	int fd, status;

	for (int turn = 1; turn <= 2; turn++) {
		int found = 0;

		count = 0; fd = -1;
		status = list_processes(&count, &fd);
		struct debug_process *processes = read_answer("processes", status, fd, count, sizeof(*processes));
		for (uint64_t i = 0; i < count; i++)
			if (processes[i].pid == self) found = 1;
		if (!found) FAIL("%s turn %d: processes: own pid %u is not among %llu", size, turn, self, (unsigned long long)count);
		free(processes);

		count = 0; fd = -1;
		status = list_ports(self, &count, &fd);
		struct debug_port *ports = read_answer("ports", status, fd, count, sizeof(*ports));
		if (count < least_ports) FAIL("%s turn %d: ports: %llu, expected at least %llu", size, turn, (unsigned long long)count, (unsigned long long)least_ports);
		int saw_queued = 0, saw_dead = 0;
		for (uint64_t i = 0; i < count; i++) {
			if (ports[i].port_name == queued && ports[i].messages == MESSAGES) saw_queued = 1;
			if (ports[i].port_name == dead && ports[i].rights == MACH_PORT_TYPE_DEAD_NAME && ports[i].messages == 0) saw_dead = 1;
		}
		if (!saw_queued) FAIL("%s turn %d: ports: the port with %d messages is not listed", size, turn, MESSAGES);
		if (dead != MACH_PORT_NULL && !saw_dead) FAIL("%s turn %d: ports: the dead name is not listed", size, turn);
		free(ports);

		count = 0; fd = -1;
		status = list_members(self, set, &count, &fd);
		struct debug_port *listed = read_answer("members", status, fd, count, sizeof(*listed));
		if (count != members) FAIL("%s turn %d: members: %llu, expected %llu", size, turn, (unsigned long long)count, (unsigned long long)members);
		free(listed);

		count = 0; fd = -1;
		status = list_messages(self, queued, &count, &fd);
		struct debug_message *messages = read_answer("messages", status, fd, count, sizeof(*messages));
		if (count != MESSAGES) FAIL("%s turn %d: messages: %llu, expected %d", size, turn, (unsigned long long)count, MESSAGES);
		free(messages);

		/* a port set has no queue of its own */
		count = 0; fd = -1;
		status = list_messages(self, set, &count, &fd);
		free(read_answer("messages of a set", status, fd, count, sizeof(*messages)));
		if (count != 0) FAIL("%s turn %d: messages of a set: %llu", size, turn, (unsigned long long)count);
	}

	/* no such process: an error and no descriptor */
	count = 0; fd = -1;
	status = list_ports(0x7ffffff0u, &count, &fd);
	if (status != -ESRCH || fd != -1) FAIL("%s: unknown pid: status %d fd %d", size, status, fd);

	const int after = open_descriptors();
	if (after != before) FAIL("%s: %d descriptors before, %d after", size, before, after);
	printf("debug-list: %s: both turns read to the end, %d descriptors before and after\n", size, before);
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);

	list_processes = kernel_local_symbol("_dserver_rpc_debug_list_processes");
	list_ports = kernel_local_symbol("_dserver_rpc_debug_list_ports");
	list_members = kernel_local_symbol("_dserver_rpc_debug_list_members");
	list_messages = kernel_local_symbol("_dserver_rpc_debug_list_messages");
	if (!list_processes || !list_ports || !list_members || !list_messages) FAIL("no client wrapper in libsystem_kernel");

	const task_t self = mach_task_self();
	mach_port_t set, queued, port, dead;

	KERN(mach_port_allocate(self, MACH_PORT_RIGHT_PORT_SET, &set));
	for (int i = 0; i < SMALL_MEMBERS; i++) {
		KERN(mach_port_allocate(self, MACH_PORT_RIGHT_RECEIVE, &port));
		KERN(mach_port_move_member(self, port, set));
	}
	KERN(mach_port_allocate(self, MACH_PORT_RIGHT_RECEIVE, &queued));
	KERN(mach_port_insert_right(self, queued, queued, MACH_MSG_TYPE_MAKE_SEND));
	for (int i = 0; i < MESSAGES; i++) {
		mach_msg_header_t message = {
			.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0),
			.msgh_size = sizeof(message),
			.msgh_remote_port = queued,
		};
		KERN(mach_msg(&message, MACH_SEND_MSG, sizeof(message), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL));
	}

	ask_all("small", set, queued, SMALL_MEMBERS + 1, SMALL_MEMBERS, MACH_PORT_NULL);

	for (int i = 0; i < LARGE_PORTS; i++) {
		KERN(mach_port_allocate(self, MACH_PORT_RIGHT_RECEIVE, &port));
		if (i < LARGE_MEMBERS) KERN(mach_port_move_member(self, port, set));
	}
	KERN(mach_port_allocate(self, MACH_PORT_RIGHT_DEAD_NAME, &dead));

	ask_all("large", set, queued, SMALL_MEMBERS + 1 + LARGE_PORTS, SMALL_MEMBERS + LARGE_MEMBERS, dead);

	printf("PROBE-OK debug-list: processes, ports, members and messages, %d ports and %d members\n",
		LARGE_PORTS, LARGE_MEMBERS);
	return 0;
}
