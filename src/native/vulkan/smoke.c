/* Host test of the bridge, no guest: called directly, and through this system's Vulkan loader as its only driver. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define FAIL(...) do { printf("BRIDGE-SMOKE FAIL " __VA_ARGS__); printf("\n"); exit(1); } while (0)
#define CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) FAIL("%s = %d", #x, r_); } while (0)

typedef PFN_vkVoidFunction (VKAPI_PTR* gipa_fn)(VkInstance, const char*);

static const char* const surface_extensions[] = { "VK_KHR_surface", "VK_EXT_metal_surface" };

static int has(const VkExtensionProperties* list, uint32_t n, const char* name)
{
	for (uint32_t i = 0; i < n; i++)
		if (!strcmp(list[i].extensionName, name))
			return 1;
	return 0;
}

static VkInstanceCreateInfo instance_request(void)
{
	static VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1 };
	return (VkInstanceCreateInfo){ .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
		.enabledExtensionCount = 2, .ppEnabledExtensionNames = surface_extensions };
}

static void direct(const char* bridge)
{
	void* library = dlopen(bridge, RTLD_NOW | RTLD_LOCAL);
	if (!library)
		FAIL("dlopen %s", dlerror());
	VkResult (*negotiate)(uint32_t*) = (VkResult (*)(uint32_t*))dlsym(library, "vk_icdNegotiateLoaderICDInterfaceVersion");
	gipa_fn gipa = (gipa_fn)dlsym(library, "vk_icdGetInstanceProcAddr");
	gipa_fn physical = (gipa_fn)dlsym(library, "vk_icdGetPhysicalDeviceProcAddr");
	if (!negotiate || !gipa || !physical)
		FAIL("entry points missing");
	uint32_t version = 7;
	CHECK(negotiate(&version));

	PFN_vkEnumerateInstanceExtensionProperties enumerate = (PFN_vkEnumerateInstanceExtensionProperties)
		gipa(NULL, "vkEnumerateInstanceExtensionProperties");
	uint32_t n = 0;
	CHECK(enumerate(NULL, &n, NULL));
	VkExtensionProperties* list = calloc(n, sizeof(*list));
	CHECK(enumerate(NULL, &n, list));
	if (!has(list, n, "VK_KHR_surface") || !has(list, n, "VK_EXT_metal_surface"))
		FAIL("platform surface extensions not shown");
	if (has(list, n, "VK_EXT_debug_utils") || has(list, n, "VK_EXT_debug_report"))
		FAIL("an extension with a callback is shown");
	uint32_t short_room = 1;
	if (enumerate(NULL, &short_room, list) != VK_INCOMPLETE || short_room != 1)
		FAIL("short array is not VK_INCOMPLETE");
	PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
	VkInstanceCreateInfo info = instance_request();
	VkAllocationCallbacks callbacks = { 0 };
	VkInstance instance = VK_NULL_HANDLE;
	if (create(&info, &callbacks, &instance) != VK_ERROR_INITIALIZATION_FAILED)
		FAIL("allocation callbacks accepted");
	CHECK(create(&info, NULL, &instance));
	if (*(uintptr_t*)instance != 0x01CDC0DE)
		FAIL("instance has no loader magic in its first word");
	((PFN_vkDestroyInstance)gipa(instance, "vkDestroyInstance"))(instance, NULL);

	// asked past the loader, the driver has the extension and would hand its command out: the bridge must not
	const char* debug = "VK_EXT_debug_utils";
	info = instance_request();
	info.enabledExtensionCount = 1;
	info.ppEnabledExtensionNames = &debug;
	CHECK(create(&info, NULL, &instance));
	if (gipa(instance, "vkCreateDebugUtilsMessengerEXT"))
		FAIL("a hidden command is handed out");

	// the loader has a second way to ask for the commands of a physical device: the same answers there
	static const char* const both[] = { "vkEnumerateDeviceExtensionProperties", "vkCreateDevice",
	                                    "vkGetPhysicalDeviceProperties" };
	for (size_t i = 0; i < sizeof(both) / sizeof(both[0]); i++)
		if (!physical(instance, both[i]) || physical(instance, both[i]) != gipa(instance, both[i]))
			FAIL("%s: the two entry points answer differently", both[i]);
	if (physical(instance, "vkDestroyInstance") || physical(instance, "vkCreateDebugUtilsMessengerEXT"))
		FAIL("a command of no physical device is handed out as one");
	((PFN_vkDestroyInstance)gipa(instance, "vkDestroyInstance"))(instance, NULL);
	printf("BRIDGE-DIRECT pass instance_extensions=%u\n", n);
}

static void through_loader(void)
{
	// a loader built for this system does not know the guest platform's surface: asked of the bridge in direct() only
	VkInstanceCreateInfo info = instance_request();
	info.enabledExtensionCount = 1;
	VkInstance instance;
	CHECK(vkCreateInstance(&info, NULL, &instance));
	uint32_t count = 8;
	VkPhysicalDevice gpus[8];
	CHECK(vkEnumeratePhysicalDevices(instance, &count, gpus));
	if (!count)
		FAIL("no physical device");
	VkPhysicalDeviceProperties properties;
	vkGetPhysicalDeviceProperties(gpus[0], &properties);

	uint32_t n = 0;
	CHECK(vkEnumerateDeviceExtensionProperties(gpus[0], NULL, &n, NULL));
	VkExtensionProperties* list = calloc(n, sizeof(*list));
	CHECK(vkEnumerateDeviceExtensionProperties(gpus[0], NULL, &n, list));
	if (!has(list, n, "VK_KHR_swapchain"))
		FAIL("no VK_KHR_swapchain");
	if (has(list, n, "VK_EXT_device_memory_report"))
		FAIL("an extension with a callback is shown");

	float priority = 1;
	VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
		.pQueuePriorities = &priority };
	const char* swapchain = "VK_KHR_swapchain";
	VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
		.pQueueCreateInfos = &queue_info, .enabledExtensionCount = 1, .ppEnabledExtensionNames = &swapchain };
	VkDevice device;
	CHECK(vkCreateDevice(gpus[0], &device_info, NULL, &device));
	VkQueue queue;
	vkGetDeviceQueue(device, 0, 0, &queue);

	const VkDeviceSize size = 1 << 16;
	VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
		.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
	VkBuffer buffer;
	CHECK(vkCreateBuffer(device, &buffer_info, NULL, &buffer));
	VkMemoryRequirements need;
	vkGetBufferMemoryRequirements(device, buffer, &need);
	VkPhysicalDeviceMemoryProperties memories;
	vkGetPhysicalDeviceMemoryProperties(gpus[0], &memories);
	const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	uint32_t type = 0;
	while (type < memories.memoryTypeCount &&
	       !((need.memoryTypeBits >> type & 1) && (memories.memoryTypes[type].propertyFlags & wanted) == wanted))
		type++;
	VkMemoryAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
		.memoryTypeIndex = type };
	VkDeviceMemory memory;
	CHECK(vkAllocateMemory(device, &allocate, NULL, &memory));
	CHECK(vkBindBufferMemory(device, buffer, memory, 0));
	uint32_t* mapped;
	CHECK(vkMapMemory(device, memory, 0, size, 0, (void**)&mapped));
	memset(mapped, 0, size);

	VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	VkCommandPool pool;
	CHECK(vkCreateCommandPool(device, &pool_info, NULL, &pool));
	VkCommandBufferAllocateInfo command_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.commandPool = pool, .commandBufferCount = 1 };
	VkCommandBuffer command;
	CHECK(vkAllocateCommandBuffers(device, &command_info, &command));
	VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	CHECK(vkBeginCommandBuffer(command, &begin));
	vkCmdFillBuffer(command, buffer, 0, size, 0xD0D0D0D0u);
	CHECK(vkEndCommandBuffer(command));
	VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
		.pCommandBuffers = &command };
	CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
	CHECK(vkQueueWaitIdle(queue));
	for (size_t i = 0; i < size / 4; i++)
		if (mapped[i] != 0xD0D0D0D0u)
			FAIL("mapped word %zu is %#x", i, mapped[i]);

	printf("BRIDGE-LOADER pass gpu=\"%s\" api=%u.%u device_extensions=%u filled=%llu\n", properties.deviceName,
	       VK_API_VERSION_MAJOR(properties.apiVersion), VK_API_VERSION_MINOR(properties.apiVersion), n,
	       (unsigned long long)size);
	vkDestroyCommandPool(device, pool, NULL);
	vkUnmapMemory(device, memory);
	vkDestroyBuffer(device, buffer, NULL);
	vkFreeMemory(device, memory, NULL);
	vkDestroyDevice(device, NULL);
	vkDestroyInstance(instance, NULL);
}

int main(int argc, char** argv)
{
	if (argc != 2)
		FAIL("usage: smoke <bridge.so>");
	direct(argv[1]);
	through_loader();
	printf("BRIDGE-SMOKE pass\n");
	return 0;
}
