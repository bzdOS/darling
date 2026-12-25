/* vulkan-bridge-probe.c - the guest's Vulkan ICD is a real path to this host's driver.
 * No Vulkan loader or headers here: the three ICD entry points are resolved with dlopen/dlsym,
 * every Vulkan command comes from vk_icdGetInstanceProcAddr, and the declarations below are
 * the subset of the ABI that this probe needs.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_SUCCESS 0
#define VK_STRUCTURE_TYPE_APPLICATION_INFO 0
#define VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO 2
#define VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO 3
#define VK_STRUCTURE_TYPE_SUBMIT_INFO 4
#define VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO 5
#define VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO 12
#define VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO 39
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO 40
#define VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO 42
#define VK_BUFFER_USAGE_TRANSFER_SRC_BIT 0x00000001
#define VK_BUFFER_USAGE_TRANSFER_DST_BIT 0x00000002
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT 0x00000002
#define VK_MEMORY_PROPERTY_HOST_COHERENT_BIT 0x00000004
#define VK_MAX_MEMORY_TYPES 32
#define VK_MAX_MEMORY_HEAPS 16

typedef void* VkInstance;
typedef void* VkPhysicalDevice;
typedef void* VkDevice;
typedef void* VkQueue;
typedef void* VkBuffer;
typedef void* VkDeviceMemory;
typedef void* VkCommandPool;
typedef void* VkCommandBuffer;
typedef void* VkFence;
typedef uint64_t VkDeviceSize;
typedef uint32_t VkResult;
typedef void (*PFN_vkVoidFunction)(void);

typedef struct VkApplicationInfo {
	uint32_t sType;
	const void* pNext;
	const char* pApplicationName;
	uint32_t applicationVersion;
	const char* pEngineName;
	uint32_t engineVersion;
	uint32_t apiVersion;
} VkApplicationInfo;

typedef struct VkInstanceCreateInfo {
	uint32_t sType;
	const void* pNext;
	uint32_t flags;
	const VkApplicationInfo* pApplicationInfo;
	uint32_t enabledLayerCount;
	const char* const* ppEnabledLayerNames;
	uint32_t enabledExtensionCount;
	const char* const* ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct VkDeviceQueueCreateInfo {
	uint32_t sType;
	const void* pNext;
	uint32_t flags;
	uint32_t queueFamilyIndex;
	uint32_t queueCount;
	const float* pQueuePriorities;
} VkDeviceQueueCreateInfo;

typedef struct VkDeviceCreateInfo {
	uint32_t sType;
	const void* pNext;
	uint32_t flags;
	uint32_t queueCreateInfoCount;
	const VkDeviceQueueCreateInfo* pQueueCreateInfos;
	uint32_t enabledLayerCount;
	const char* const* ppEnabledLayerNames;
	uint32_t enabledExtensionCount;
	const char* const* ppEnabledExtensionNames;
	const void* pEnabledFeatures;
} VkDeviceCreateInfo;

typedef struct VkBufferCreateInfo {
	uint32_t sType;
	const void* pNext;
	uint32_t flags;
	VkDeviceSize size;
	uint32_t usage;
	uint32_t sharingMode;
	uint32_t queueFamilyIndexCount;
	const uint32_t* pQueueFamilyIndices;
} VkBufferCreateInfo;

typedef struct VkMemoryRequirements {
	VkDeviceSize size;
	VkDeviceSize alignment;
	uint32_t memoryTypeBits;
} VkMemoryRequirements;

typedef struct VkMemoryType { uint32_t propertyFlags; uint32_t heapIndex; } VkMemoryType;
typedef struct VkMemoryHeap { VkDeviceSize size; uint32_t flags; } VkMemoryHeap;

typedef struct VkPhysicalDeviceMemoryProperties {
	uint32_t memoryTypeCount;
	VkMemoryType memoryTypes[VK_MAX_MEMORY_TYPES];
	uint32_t memoryHeapCount;
	VkMemoryHeap memoryHeaps[VK_MAX_MEMORY_HEAPS];
} VkPhysicalDeviceMemoryProperties;

/* Only the fields up to deviceName are read; vkGetPhysicalDeviceProperties writes the full
 * structure, so callers hand it a full-size buffer. */
typedef struct VkDevicePropertiesHead {
	uint32_t apiVersion, driverVersion, vendorID, deviceID, deviceType;
	char deviceName[256];
} VkDevicePropertiesHead;

typedef struct VkMemoryAllocateInfo {
	uint32_t sType;
	const void* pNext;
	VkDeviceSize allocationSize;
	uint32_t memoryTypeIndex;
} VkMemoryAllocateInfo;

typedef struct VkBufferCopy { VkDeviceSize srcOffset, dstOffset, size; } VkBufferCopy;

typedef struct VkCommandPoolCreateInfo {
	uint32_t sType;
	const void* pNext;
	uint32_t flags;
	uint32_t queueFamilyIndex;
} VkCommandPoolCreateInfo;

typedef struct VkCommandBufferAllocateInfo {
	uint32_t sType;
	const void* pNext;
	VkCommandPool commandPool;
	uint32_t level;
	uint32_t commandBufferCount;
} VkCommandBufferAllocateInfo;

typedef struct VkCommandBufferBeginInfo {
	uint32_t sType;
	const void* pNext;
	uint32_t flags;
	const void* pInheritanceInfo;
} VkCommandBufferBeginInfo;

typedef struct VkSubmitInfo {
	uint32_t sType;
	const void* pNext;
	uint32_t waitSemaphoreCount;
	const void* pWaitSemaphores;
	const uint32_t* pWaitDstStageMask;
	uint32_t commandBufferCount;
	const VkCommandBuffer* pCommandBuffers;
	uint32_t signalSemaphoreCount;
	const void* pSignalSemaphores;
} VkSubmitInfo;

typedef VkResult (*negotiate_fn)(uint32_t*);
typedef PFN_vkVoidFunction (*gipa_fn)(VkInstance, const char*);

static int checks, failed;

#define CHECK(name, cond) do { \
	checks++; \
	if (cond) { printf("VK-BRIDGE ok %s\n", name); } \
	else { failed++; printf("VK-BRIDGE FAIL %s line=%d\n", name, __LINE__); } \
	fflush(stdout); \
} while (0)

int main(void)
{
	const size_t bytes = 4096;
	void* lib = dlopen("/usr/local/lib/darling/libdarling_vulkan_icd.dylib", RTLD_NOW | RTLD_LOCAL);
	if (!lib) {
		CHECK("dlopen", 0);
		printf("PROBE-FAIL bad=%d checks=%d dlerror=%s\n", failed, checks, dlerror());
		return 1;
	}
	CHECK("dlopen", 1);

	negotiate_fn negotiate = (negotiate_fn)dlsym(lib, "vk_icdNegotiateLoaderICDInterfaceVersion");
	gipa_fn gipa = (gipa_fn)dlsym(lib, "vk_icdGetInstanceProcAddr");
	CHECK("icd-entry-points", negotiate && gipa);
	if (!negotiate || !gipa) {
		printf("PROBE-FAIL bad=%d checks=%d\n", failed, checks);
		return 1;
	}
	uint32_t version = 7; /* in: the newest interface a loader knows; out: the one agreed on */
	CHECK("negotiate", negotiate(&version) == VK_SUCCESS && version >= 4);

	VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = 0x401000 /* 1.1 */ };
	VkInstanceCreateInfo inst_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
	VkResult (*create_instance)(const VkInstanceCreateInfo*, const void*, VkInstance*) =
		(void*)gipa(NULL, "vkCreateInstance");
	CHECK("proc-vkCreateInstance", create_instance != NULL);
	if (!create_instance) { printf("PROBE-FAIL bad=%d checks=%d\n", failed, checks); return 1; }

	VkInstance instance = NULL;
	VkResult r = create_instance(&inst_info, NULL, &instance);
	CHECK("create-instance", r == VK_SUCCESS && instance != NULL);
	if (r != VK_SUCCESS || !instance) { printf("PROBE-FAIL bad=%d checks=%d\n", failed, checks); return 1; }

	VkResult (*enumerate_gpus)(VkInstance, uint32_t*, VkPhysicalDevice*) =
		(void*)gipa(instance, "vkEnumeratePhysicalDevices");
	void (*get_props)(VkPhysicalDevice, void*) = (void*)gipa(instance, "vkGetPhysicalDeviceProperties");
	VkResult (*create_device)(VkPhysicalDevice, const VkDeviceCreateInfo*, const void*, VkDevice*) =
		(void*)gipa(instance, "vkCreateDevice");
	void (*get_queue)(VkDevice, uint32_t, uint32_t, VkQueue*) = (void*)gipa(instance, "vkGetDeviceQueue");
	VkResult (*create_buffer)(VkDevice, const VkBufferCreateInfo*, const void*, VkBuffer*) =
		(void*)gipa(instance, "vkCreateBuffer");
	void (*get_buffer_memory)(VkDevice, VkBuffer, VkMemoryRequirements*) =
		(void*)gipa(instance, "vkGetBufferMemoryRequirements");
	void (*get_memory_props)(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties*) =
		(void*)gipa(instance, "vkGetPhysicalDeviceMemoryProperties");
	VkResult (*allocate_memory)(VkDevice, const VkMemoryAllocateInfo*, const void*, VkDeviceMemory*) =
		(void*)gipa(instance, "vkAllocateMemory");
	VkResult (*bind_buffer_memory)(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) =
		(void*)gipa(instance, "vkBindBufferMemory");
	VkResult (*map_memory)(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, uint32_t, void**) =
		(void*)gipa(instance, "vkMapMemory");
	void (*unmap_memory)(VkDevice, VkDeviceMemory) = (void*)gipa(instance, "vkUnmapMemory");
	VkResult (*create_pool)(VkDevice, const VkCommandPoolCreateInfo*, const void*, VkCommandPool*) =
		(void*)gipa(instance, "vkCreateCommandPool");
	VkResult (*alloc_commands)(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*) =
		(void*)gipa(instance, "vkAllocateCommandBuffers");
	VkResult (*begin_command)(VkCommandBuffer, const VkCommandBufferBeginInfo*) =
		(void*)gipa(instance, "vkBeginCommandBuffer");
	void (*copy_buffer)(VkCommandBuffer, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*) =
		(void*)gipa(instance, "vkCmdCopyBuffer");
	VkResult (*end_command)(VkCommandBuffer) = (void*)gipa(instance, "vkEndCommandBuffer");
	VkResult (*queue_submit)(VkQueue, uint32_t, const VkSubmitInfo*, VkFence) =
		(void*)gipa(instance, "vkQueueSubmit");
	VkResult (*queue_wait)(VkQueue) = (void*)gipa(instance, "vkQueueWaitIdle");
	void (*destroy_buffer)(VkDevice, VkBuffer, const void*) = (void*)gipa(instance, "vkDestroyBuffer");
	void (*free_memory)(VkDevice, VkDeviceMemory, const void*) = (void*)gipa(instance, "vkFreeMemory");
	void (*destroy_pool)(VkDevice, VkCommandPool, const void*) = (void*)gipa(instance, "vkDestroyCommandPool");
	void (*destroy_device)(VkDevice, const void*) = (void*)gipa(instance, "vkDestroyDevice");
	void (*destroy_instance)(VkInstance, const void*) = (void*)gipa(instance, "vkDestroyInstance");

	CHECK("proc-all",
	      enumerate_gpus && get_props && create_device && get_queue && create_buffer &&
	      get_buffer_memory && get_memory_props && allocate_memory && bind_buffer_memory &&
	      map_memory && unmap_memory && create_pool && alloc_commands && begin_command &&
	      copy_buffer && end_command && queue_submit && queue_wait && destroy_buffer &&
	      free_memory && destroy_pool && destroy_device && destroy_instance);
	if (!enumerate_gpus || !get_props || !create_device || !get_queue || !create_buffer ||
	    !get_buffer_memory || !get_memory_props || !allocate_memory || !bind_buffer_memory ||
	    !map_memory || !create_pool || !alloc_commands || !begin_command || !copy_buffer ||
	    !end_command || !queue_submit || !queue_wait || !destroy_buffer || !free_memory ||
	    !destroy_pool || !destroy_device || !destroy_instance) {
		printf("PROBE-FAIL bad=%d checks=%d\n", failed, checks);
		return 1;
	}

	uint32_t count = 0;
	r = enumerate_gpus(instance, &count, NULL);
	VkPhysicalDevice gpus[8] = { 0 };
	if (r == VK_SUCCESS && count > 0 && count <= 8)
		r = enumerate_gpus(instance, &count, gpus);
	CHECK("enumerate-physical-devices", r == VK_SUCCESS && count > 0);
	if (r != VK_SUCCESS || count == 0) {
		printf("VK-BRIDGE FAIL no-physical-device: no Vulkan device on the host (lavapipe is required)\n");
		failed++;
		destroy_instance(instance, NULL);
		printf("PROBE-FAIL bad=%d checks=%d\n", failed, checks);
		return 1;
	}

	char props[1024];
	memset(props, 0, sizeof(props));
	get_props(gpus[0], props);
	const VkDevicePropertiesHead* head = (const VkDevicePropertiesHead*)props;
	CHECK("device-name", head->deviceName[0] != '\0');
	printf("VK-BRIDGE ok device-name name=%s api=%u\n", head->deviceName, head->apiVersion);

	float priority = 1.0f;
	VkDeviceQueueCreateInfo qinfo = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &priority };
	VkDeviceCreateInfo dinfo = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.queueCreateInfoCount = 1, .pQueueCreateInfos = &qinfo };
	VkDevice device = NULL;
	r = create_device(gpus[0], &dinfo, NULL, &device);
	CHECK("create-device", r == VK_SUCCESS && device != NULL);
	if (r != VK_SUCCESS || !device) { destroy_instance(instance, NULL); printf("PROBE-FAIL bad=%d checks=%d\n", failed, checks); return 1; }
	VkQueue queue = NULL;
	get_queue(device, 0, 0, &queue);
	CHECK("get-queue", queue != NULL);

	VkBufferCreateInfo src_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = bytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT };
	VkBufferCreateInfo dst_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = bytes, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
	VkBuffer src = NULL, dst = NULL;
	r = create_buffer(device, &src_info, NULL, &src);
	if (r == VK_SUCCESS) r = create_buffer(device, &dst_info, NULL, &dst);
	CHECK("create-buffers", r == VK_SUCCESS && src && dst);

	VkMemoryRequirements need = { 0 };
	VkPhysicalDeviceMemoryProperties mem = { 0 };
	if (src && dst) {
		get_buffer_memory(device, src, &need);
		get_memory_props(gpus[0], &mem);
	}
	const uint32_t wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	uint32_t type = 0;
	while (type < mem.memoryTypeCount &&
	       !((need.memoryTypeBits >> type & 1) && (mem.memoryTypes[type].propertyFlags & wanted) == wanted))
		type++;
	CHECK("memory-type", type < mem.memoryTypeCount);

	if (!need.alignment)
		need.alignment = 1; /* no buffer: said above, the rest is not asked */
	VkDeviceSize stride = (need.alignment + bytes - 1) / need.alignment * need.alignment;
	VkMemoryAllocateInfo alloc_info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = stride + bytes, .memoryTypeIndex = type };
	VkDeviceMemory memory = NULL;
	if (type < mem.memoryTypeCount)
		r = allocate_memory(device, &alloc_info, NULL, &memory);
	CHECK("allocate-memory", r == VK_SUCCESS && memory != NULL);
	if (memory && src && dst) {
		r = bind_buffer_memory(device, src, memory, 0);
		if (r == VK_SUCCESS) r = bind_buffer_memory(device, dst, memory, stride);
		CHECK("bind-buffers", r == VK_SUCCESS);
	}
	uint32_t* mapped = NULL;
	if (memory)
		r = map_memory(device, memory, 0, stride + bytes, 0, (void**)&mapped);
	CHECK("map-memory", r == VK_SUCCESS && mapped != NULL);

	int match = 0;
	if (mapped && queue) {
		for (size_t i = 0; i < bytes / 4; i++)
			mapped[i] = (uint32_t)(0x10000000u + i * 7u);
		VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
		VkCommandPool pool = NULL;
		r = create_pool(device, &pool_info, NULL, &pool);
		VkCommandBufferAllocateInfo cb_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
			.commandPool = pool, .commandBufferCount = 1 };
		VkCommandBuffer command = NULL;
		if (r == VK_SUCCESS) r = alloc_commands(device, &cb_info, &command);
		VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
		if (r == VK_SUCCESS) r = begin_command(command, &begin);
		VkBufferCopy region = { .srcOffset = 0, .dstOffset = 0, .size = bytes };
		if (r == VK_SUCCESS) copy_buffer(command, src, dst, 1, &region);
		if (r == VK_SUCCESS) r = end_command(command);
		VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
			.commandBufferCount = 1, .pCommandBuffers = &command };
		if (r == VK_SUCCESS) r = queue_submit(queue, 1, &submit, NULL);
		if (r == VK_SUCCESS) r = queue_wait(queue);
		CHECK("cmd-copy-buffer", r == VK_SUCCESS);
		if (r == VK_SUCCESS) {
			match = 1;
			const uint32_t* readback = (const uint32_t*)((char*)mapped + stride);
			for (size_t i = 0; i < bytes / 4; i++)
				if (readback[i] != (uint32_t)(0x10000000u + i * 7u)) { match = 0; break; }
		}
		CHECK("copy-readback", match);
		if (pool) destroy_pool(device, pool, NULL);
	}
	if (mapped) unmap_memory(device, memory);
	if (memory) free_memory(device, memory, NULL);
	if (src) destroy_buffer(device, src, NULL);
	if (dst) destroy_buffer(device, dst, NULL);
	destroy_device(device, NULL);
	destroy_instance(instance, NULL);
	CHECK("destroy", 1);

	printf(failed ? "PROBE-FAIL bad=%d checks=%d\n" : "PROBE-OK bad=%d checks=%d\n", failed, checks);
	return failed != 0;
}
