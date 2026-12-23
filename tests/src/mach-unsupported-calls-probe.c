/* mach-unsupported-calls-probe.c - Mach subroutines the server has no implementation for must answer the
 * caller, not end the server. A process without privileges calls them one after another; each call is checked
 * for its return code and followed by a server round trip. The last line "probe: <call>" of a run without a
 * verdict names the call that took the server down. Verdict: PROBE-OK or PROBE-FAIL. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/mach_voucher.h>
#include <mach/memory_entry.h>
#include <mach/task_special_ports.h>

/* libsystem_kernel entry points without a header declaration */
extern kern_return_t _kernelrpc_mach_task_is_self(mach_port_t, boolean_t *);
extern boolean_t mach_task_is_self(mach_port_t);

static int calls, failures;

static void after(const char *what, kern_return_t got, kern_return_t want)
{
	calls++;
	if (got != want) {
		failures++;
		printf("probe: %s: returned %d, expected %d\n", what, got, want);
	}

	mach_port_t p = MACH_PORT_NULL;
	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) != KERN_SUCCESS) {
		printf("PROBE-FAIL the server is gone after %s\n", what);
		exit(1);
	}
	mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1);
}

#define EXPECT(want, call) do { printf("probe: %s\n", #call); after(#call, (call), (want)); } while (0)

static void check(const char *what, int ok)
{
	if (!ok) {
		failures++;
		printf("probe: %s\n", what);
	}
}

/* task_restartable_ranges_synchronize() has no libsystem_kernel entry point here */
static kern_return_t restartable_synchronize(void)
{
	union {
		mach_msg_header_t header;
		struct {
			mach_msg_header_t header;
			NDR_record_t ndr;
			kern_return_t code;
			mach_msg_trailer_t trailer;
		} reply;
	} msg;
	memset(&msg, 0, sizeof(msg));
	msg.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
	msg.header.msgh_remote_port = mach_task_self();
	msg.header.msgh_local_port = mig_get_reply_port();
	msg.header.msgh_size = sizeof(mach_msg_header_t);
	msg.header.msgh_id = 8001;
	kern_return_t kr = mach_msg(&msg.header, MACH_SEND_MSG | MACH_RCV_MSG, sizeof(mach_msg_header_t), sizeof(msg),
		msg.header.msgh_local_port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	return kr != KERN_SUCCESS ? kr : msg.reply.code;
}

static void host_calls(mach_port_t host)
{
	integer_t info[68];
	mach_msg_type_number_t count = 68;
	memset(info, 0xff, sizeof(info));
	EXPECT(KERN_SUCCESS, host_info(host, HOST_SCHED_INFO, info, &count));
	check("HOST_SCHED_INFO gave no quantum", count == 2 && info[0] > 0 && info[1] > 0);
	count = 68;
	EXPECT(KERN_INVALID_ARGUMENT, host_info(host, HOST_RESOURCE_SIZES, info, &count));
	count = 68;
	memset(info, 0xff, sizeof(info));
	EXPECT(KERN_SUCCESS, host_info(host, HOST_CAN_HAS_DEBUGGER, info, &count));
	check("HOST_CAN_HAS_DEBUGGER says there is one", count == 1 && info[0] == 0);
	count = 68;
	EXPECT(KERN_SUCCESS, host_info(host, HOST_VM_PURGABLE, info, &count));

	/* the host port is not the privileged one: an argument of the wrong kind, not a dead server */
	mach_port_t port = MACH_PORT_NULL;
	char boot_info[4096];
	EXPECT(KERN_INVALID_HOST, host_default_memory_manager(host, &port, 0));
	EXPECT(KERN_INVALID_HOST, host_get_boot_info(host, boot_info));
	EXPECT(KERN_INVALID_HOST, host_get_UNDServer(host, &port));
	EXPECT(KERN_INVALID_HOST, host_set_UNDServer(host, MACH_PORT_NULL));
	EXPECT(KERN_INVALID_HOST, host_reboot(host, 0));

	lockgroup_info_array_t groups = NULL;
	hash_info_bucket_array_t buckets = NULL;
	mach_zone_name_array_t names = NULL;
	mach_zone_info_array_t zones = NULL;
	mach_memory_info_array_t memory = NULL;
	mach_msg_type_number_t na = 0, nb = 0, nc = 0;
	EXPECT(KERN_NOT_SUPPORTED, host_lockgroup_info(host, &groups, &na));
	security_token_t token = {{0, 0}};
	audit_token_t audit = {{0}};
	EXPECT(KERN_INVALID_SECURITY, host_security_set_task_token(host, mach_task_self(), token, audit, host));
	EXPECT(KERN_FAILURE, host_virtual_physical_table_info(host, &buckets, &na));
	EXPECT(KERN_INVALID_HOST, mach_memory_info(host, &names, &na, &zones, &nb, &memory, &nc));
	EXPECT(KERN_INVALID_ARGUMENT, mach_memory_object_memory_entry(host, TRUE, 4096, VM_PROT_READ, MACH_PORT_NULL, &port));
	EXPECT(KERN_INVALID_ARGUMENT, mach_memory_object_memory_entry_64(host, TRUE, 4096, VM_PROT_READ, MACH_PORT_NULL, &port));
	EXPECT(KERN_NOT_SUPPORTED, mach_zone_force_gc(host));
	EXPECT(KERN_INVALID_HOST, mach_zone_info(host, &names, &na, &zones, &nb));
	mach_zone_name_t zone_name = {"none"};
	mach_zone_info_t zone_info;
	EXPECT(KERN_INVALID_HOST, mach_zone_info_for_largest_zone(host, &zone_name, &zone_info));
	EXPECT(KERN_INVALID_HOST, mach_zone_info_for_zone(host, zone_name, &zone_info));
	vm_offset_t response = 0, log = 0;
	mach_msg_type_number_t response_len = 0, log_len = 0;
	kern_return_t op = 0;
	EXPECT(KERN_INVALID_HOST, kext_request(host, 0, 0, 0, &response, &response_len, &log, &log_len, &op));
	EXPECT(KERN_INVALID_HOST, mach_vm_wire(host, mach_task_self(), 0, 0, VM_PROT_NONE));
	vm_address_t address = 0;
	EXPECT(KERN_INVALID_HOST, vm_allocate_cpm(host, mach_task_self(), &address, 4096, 0));
	EXPECT(KERN_INVALID_ARGUMENT, thread_wire(host, mach_thread_self(), TRUE));
}

static void processor_calls(mach_port_t host)
{
	mach_port_t port = MACH_PORT_NULL, control = MACH_PORT_NULL, set = MACH_PORT_NULL;
	int word = 0;
	EXPECT(KERN_INVALID_ARGUMENT, processor_control(host, &word, 1));
	EXPECT(KERN_INVALID_ARGUMENT, processor_exit(host));
	EXPECT(KERN_INVALID_ARGUMENT, processor_start(host));
	EXPECT(KERN_INVALID_ARGUMENT, processor_get_assignment(host, &port));
	EXPECT(KERN_FAILURE, processor_set_create(host, &port, &control));

	/* a name port: the routines that want the control port get none */
	EXPECT(KERN_SUCCESS, processor_set_default(host, &set));
	EXPECT(KERN_FAILURE, processor_set_destroy(set));
	EXPECT(KERN_INVALID_ARGUMENT, processor_set_max_priority(set, 0, FALSE));
	EXPECT(KERN_INVALID_ARGUMENT, processor_set_policy_control(set, 1, &word, 1, FALSE));
	EXPECT(KERN_INVALID_ARGUMENT, processor_set_policy_disable(set, 1, FALSE));
	EXPECT(KERN_INVALID_ARGUMENT, processor_set_policy_enable(set, 1));
	unsigned int total = 0;
	vm_size_t space = 0, resident = 0, max_used = 0;
	vm_offset_t max_addr = 0;
	EXPECT(KERN_NOT_SUPPORTED, processor_set_stack_usage(set, &total, &space, &resident, &max_used, &max_addr));
	mach_port_t *list = NULL;
	mach_msg_type_number_t n = 0;
	EXPECT(KERN_INVALID_ARGUMENT, processor_set_tasks(set, &list, &n));
	EXPECT(KERN_INVALID_ARGUMENT, processor_set_tasks_with_flavor(set, 3, &list, &n));
	EXPECT(KERN_INVALID_ARGUMENT, processor_set_threads(set, &list, &n));
}

static void task_calls(mach_port_t host)
{
	mach_port_t self = mach_task_self(), port = MACH_PORT_NULL, set = MACH_PORT_NULL, mine = MACH_PORT_NULL;
	mach_port_allocate(self, MACH_PORT_RIGHT_RECEIVE, &mine);

	char path[1024] = "/usr/bin/true";
	EXPECT(KERN_NO_ACCESS, task_create_suid_cred(self, path, 0, &port));
	EXPECT(KERN_INVALID_NAME, task_dyld_process_info_notify_deregister(self, MACH_PORT_NULL));
	EXPECT(KERN_FAILURE, task_dyld_process_info_notify_deregister(self, mine));
	EXPECT(KERN_NOT_SUPPORTED, task_dyld_process_info_notify_register(self, mine));
	EXPECT(KERN_NOT_SUPPORTED, task_generate_corpse(self, &port));
	EXPECT(KERN_SUCCESS, task_get_assignment(self, &set));
	natural_t state[614] = {0};
	mach_msg_type_number_t n = 614;
	EXPECT(KERN_INVALID_ARGUMENT, task_get_state(self, 4, state, &n));
	EXPECT(KERN_INVALID_ARGUMENT, task_set_state(self, 4, state, 0));
	vm_address_t corpse = 0;
	uint32_t corpse_size = 0;
	mach_vm_address_t corpse64 = 0;
	mach_vm_size_t corpse_size64 = 0;
	EXPECT(KERN_INVALID_ARGUMENT, task_map_corpse_info(self, self, &corpse, &corpse_size));
	EXPECT(KERN_INVALID_ARGUMENT, task_map_corpse_info_64(self, self, &corpse64, &corpse_size64));

	/* the server releases the name reference it took for the call; mach_task_is_self() itself would answer
	 * without asking the server, so this is the message behind it */
	boolean_t is_self = FALSE;
	EXPECT(KERN_SUCCESS, _kernelrpc_mach_task_is_self(self, &is_self));
	check("the task port is not the caller's own", is_self);

	task_purgable_info_t purgeable;
	EXPECT(KERN_SUCCESS, task_purgable_info(self, &purgeable));
	dyld_kernel_image_info_t image;
	memset(&image, 0, sizeof(image));
	image.load_addr = 0x1000;
	EXPECT(KERN_SUCCESS, task_register_dyld_image_infos(self, &image, 1));
	EXPECT(KERN_SUCCESS, task_unregister_dyld_image_infos(self, &image, 1));
	EXPECT(KERN_SUCCESS, restartable_synchronize());

	uint32_t before = 0, now = 0;
	EXPECT(KERN_SUCCESS, task_get_exc_guard_behavior(self, &before));
	EXPECT(KERN_INVALID_VALUE, task_set_exc_guard_behavior(self, 0x100));
	EXPECT(KERN_SUCCESS, task_set_exc_guard_behavior(self, 0x01));
	EXPECT(KERN_SUCCESS, task_get_exc_guard_behavior(self, &now));
	check("the guard behaviour was not kept", now == 0x01);
	EXPECT(KERN_SUCCESS, task_set_exc_guard_behavior(self, before));

	int word[16] = {0}, old_limit = 0;
	EXPECT(KERN_INVALID_ARGUMENT, task_set_info(self, 17 /* TASK_DYLD_INFO */, word, 5));
	EXPECT(KERN_FAILURE, task_set_phys_footprint_limit(self, 100, &old_limit));
	EXPECT(KERN_INVALID_ARGUMENT, task_terminate(host));
	EXPECT(KERN_FAILURE, task_terminate(self));
	n = 16;
	EXPECT(KERN_INVALID_ARGUMENT, task_info(host, TASK_BASIC_INFO, word, &n));
}

/* a suspension token holds a task reference that resume must give back */
static void suspension_token_call(void)
{
	pid_t child = fork();
	if (child == 0) {
		sleep(60);
		_exit(0);
	}
	mach_port_t task = MACH_PORT_NULL, token = MACH_PORT_NULL;
	kern_return_t kr = child > 0 ? task_for_pid(mach_task_self(), child, &task) : KERN_FAILURE;
	if (kr != KERN_SUCCESS) {
		printf("probe: no task port for a child (%d), suspension token not checked\n", kr);
	} else {
		EXPECT(KERN_SUCCESS, task_suspend2(task, &token));
		EXPECT(KERN_SUCCESS, task_resume2(token));
	}
	if (child > 0) {
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
	}
}

static void thread_calls(mach_port_t host)
{
	mach_port_t self = mach_task_self(), thread = MACH_PORT_NULL;
	natural_t state[614] = {0}, out[614];
	mach_msg_type_number_t n = 614, out_n = 614;

	/* the host port names no thread, so these say the same whatever a thread port would get */
	EXPECT(KERN_INVALID_ARGUMENT, act_get_state(host, 4, state, &n));
	EXPECT(KERN_INVALID_ARGUMENT, act_set_state(host, 4, state, 0));
	EXPECT(KERN_INVALID_ARGUMENT, thread_abort(host));
	EXPECT(KERN_INVALID_ARGUMENT, thread_convert_thread_state(host, 1, 4, state, 0, out, &out_n));
	EXPECT(KERN_INVALID_ARGUMENT, thread_create(host, &thread));
	EXPECT(KERN_NOT_SUPPORTED, thread_create(self, &thread));
	EXPECT(KERN_NOT_SUPPORTED, thread_create_running(self, 4, state, 0, &thread));
	EXPECT(KERN_SUCCESS, thread_set_mach_voucher(mach_thread_self(), MACH_VOUCHER_NULL));
	n = 16;
	EXPECT(KERN_INVALID_ARGUMENT, thread_info(host, THREAD_BASIC_INFO, (thread_info_t)out, &n));
	/* thread_terminate() moves the caller's send right to its argument, whatever it answers: target_act is a
	 * thread_act_consume_ref_t, a mach_port_move_send_t (thread_act.defs, mach_types.defs). It gets a right of its
	 * own, and the probe's count of the host port stays what it was. */
	mach_port_urefs_t held = 0, left = 0;
	mach_port_get_refs(self, host, MACH_PORT_RIGHT_SEND, &held);
	EXPECT(KERN_INVALID_ARGUMENT, thread_terminate(mach_host_self()));
	mach_port_get_refs(self, host, MACH_PORT_RIGHT_SEND, &left);
	check("thread_terminate() did not take exactly the right it was given", held != 0 && left == held);
}

static void memory_calls(mach_port_t host)
{
	mach_port_t self = mach_task_self(), object = MACH_PORT_NULL;
	mach_vm_address_t page = 0;
	const mach_vm_size_t size = 4096;
	EXPECT(KERN_SUCCESS, mach_vm_allocate(self, &page, size, VM_FLAGS_ANYWHERE));

	EXPECT(KERN_NOT_SUPPORTED, mach_vm_behavior_set(self, page, size, VM_BEHAVIOR_DEFAULT));
	EXPECT(KERN_NOT_SUPPORTED, mach_vm_inherit(self, page, size, VM_INHERIT_NONE));
	EXPECT(KERN_INVALID_ARGUMENT, mach_vm_inherit(self, page, size, 99));
	vm_machine_attribute_val_t value = 0;
	EXPECT(KERN_NOT_SUPPORTED, mach_vm_machine_attribute(self, page, size, MATTR_CACHE, &value));
	int words[64] = {0};
	mach_msg_type_number_t n = 16;
	EXPECT(KERN_NOT_SUPPORTED, mach_vm_page_info(self, page, VM_PAGE_INFO_BASIC, (vm_page_info_t)words, &n));
	integer_t disposition = 0, refs = 0;
	EXPECT(KERN_NOT_SUPPORTED, mach_vm_page_query(self, page, &disposition, &refs));
	mach_vm_size_t dispositions = 1;
	EXPECT(KERN_NOT_SUPPORTED, mach_vm_page_range_query(self, page, size, (mach_vm_address_t)(uintptr_t)words,
		&dispositions));
	static mach_vm_read_entry_t list;
	EXPECT(KERN_NOT_SUPPORTED, mach_vm_read_list(self, list, 0));

	int access = 0;
	uint32_t reads = 0, writes = 0;
	int purgeable_state = 0;
	EXPECT(KERN_INVALID_ARGUMENT, mach_memory_entry_access_tracking(host, &access, &reads, &writes));
	EXPECT(KERN_INVALID_ARGUMENT, mach_memory_entry_ownership(host, self, 0, 0));
	EXPECT(KERN_INVALID_ARGUMENT, mach_memory_entry_purgable_control(host, 0, &purgeable_state));

	/* a port that names no map */
	vm_region_basic_info_data_64_t region;
	mach_msg_type_number_t region_n = VM_REGION_BASIC_INFO_COUNT_64;
	mach_vm_address_t at = page;
	mach_vm_size_t length = 0;
	EXPECT(KERN_INVALID_ARGUMENT, mach_vm_region(host, &at, &length, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&region,
		&region_n, &object));
	EXPECT(KERN_INVALID_TASK, mach_vm_msync(host, page, size, VM_SYNC_ASYNCHRONOUS));
	memory_object_size_t entry_size = size;
	EXPECT(KERN_INVALID_TASK, mach_make_memory_entry_64(host, &entry_size, page, VM_PROT_READ, &object, MACH_PORT_NULL));
	EXPECT(KERN_SUCCESS, mach_vm_deallocate(self, page, size));
}

/* The handler of a message is chosen by its id alone, so a port of another kind reaches it as no object at all:
 * the call answers an error, and releasing the object that is not there does nothing. */
static void wrong_port_calls(mach_port_t host)
{
	mach_port_t self = mach_task_self(), thread = mach_thread_self(), name = MACH_PORT_NULL, object = MACH_PORT_NULL;

	/* mach_task_is_self() asks the server about every port but mach_task_self(), a name port among them */
	boolean_t is_self = FALSE;
	EXPECT(KERN_INVALID_ARGUMENT, _kernelrpc_mach_task_is_self(host, &is_self));
	check("the host port is the caller's own task", !mach_task_is_self(host));
	EXPECT(KERN_SUCCESS, task_get_special_port(self, TASK_NAME_PORT, &name));
	check("the name port of the caller is not its own task", name != self && mach_task_is_self(name));

	integer_t words[16] = {0};
	boolean_t get_default = FALSE;
	mach_msg_type_number_t n = TASK_CATEGORY_POLICY_COUNT;
	EXPECT(KERN_INVALID_ARGUMENT, task_policy_get(host, TASK_CATEGORY_POLICY, words, &n, &get_default));
	n = TASK_CATEGORY_POLICY_COUNT;
	EXPECT(KERN_INVALID_ARGUMENT, task_policy_get(thread, TASK_CATEGORY_POLICY, words, &n, &get_default));
	n = 16;
	EXPECT(KERN_INVALID_ARGUMENT, task_info(thread, MACH_TASK_BASIC_INFO, words, &n));
	n = 16;
	EXPECT(KERN_INVALID_ARGUMENT, thread_info(self, THREAD_BASIC_INFO, words, &n));
	n = 1;
	EXPECT(KERN_INVALID_ARGUMENT, thread_policy_get(host, THREAD_PRECEDENCE_POLICY, words, &n, &get_default));
	EXPECT(KERN_INVALID_ARGUMENT, thread_abort_safely(host));

	natural_t state[614] = {0};
	n = 42 /* x86_THREAD_STATE64_COUNT */;
	EXPECT(KERN_INVALID_ARGUMENT, thread_get_state(host, 4 /* x86_THREAD_STATE64 */, state, &n));
	EXPECT(KERN_INVALID_ARGUMENT, thread_set_state(host, 4, state, 42));

	vm_region_basic_info_data_64_t region;
	mach_msg_type_number_t region_n = VM_REGION_BASIC_INFO_COUNT_64;
	mach_vm_address_t at = 0;
	mach_vm_size_t length = 0;
	EXPECT(KERN_INVALID_ARGUMENT, mach_vm_region(thread, &at, &length, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&region,
		&region_n, &object));
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	mach_port_t host = mach_host_self();

	host_calls(host);
	processor_calls(host);
	task_calls(host);
	thread_calls(host);
	memory_calls(host);
	wrong_port_calls(host);
	suspension_token_call();

	if (failures) {
		printf("PROBE-FAIL %d of %d calls answered otherwise\n", failures, calls);
		return 1;
	}
	printf("PROBE-OK %d calls answered, the server is alive\n", calls);
	return 0;
}
